#!/usr/bin/env node
// Shows the Box screens in a browser: the frames of this host preview (preview.c), which draws them with the firmware's
// own UI sources, side by side for the three boards. The local look loop speechkit-box-screens runs it.
//
//   node firmware/tests/ui_preview/serve.mjs    ->  http://127.0.0.1:5399/            every screen
//                                                   http://127.0.0.1:5399/settings    one screen on every board
//   ?lang=de|en|es|fr|zh-Hans|ar     ?design=classic|watch (default: what each board ships with)
//
// The start fetches LVGL at the commit of its release and builds the preview into ~/.cache/kombify; a change to the
// sources needs a new start. Compiler: CC, else cc, else zig, which mise installs (Windows has no cc).
import { execFileSync, spawn, spawnSync } from "node:child_process";
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, readFileSync, readdirSync, renameSync, rmSync } from "node:fs";
import { createServer } from "node:http";
import os from "node:os";
import path from "node:path";

const here = import.meta.dirname;
const windows = process.platform === "win32";
const LVGL = { version: "9.3.0", commit: "c033a98afddd65aaafeebea625382a94020fe4a7" };   // dependencies.lock names the version
const ZIG = "zig@0.15.2";
const LANGS = ["en", "de", "es", "fr", "zh-Hans", "ar"];
const BOARDS = [
  { name: "Round 1.85C", program: "preview", width: 360, design: "classic", panel: { classic: "360x360rt", watch: "360x360rtw" }, langs: LANGS },
  { name: "C6 AMOLED", program: "preview-c6", width: 368, design: "watch", panel: { classic: "368x448t", watch: "368x448tw" }, langs: LANGS },
  { name: "RLCD 4.2", program: "preview", width: 400, design: "classic", panel: { classic: "400x300mh", watch: "400x300mhw" }, langs: LANGS, touch: false },
];

const cache = path.join(os.homedir(), ".cache", "kombify");
const slash = (file) => file.replaceAll("\\", "/");

/** The environment that gives build.sh its compiler. */
function toolchain() {
  if (process.env.CC) return process.env;
  if (!windows && spawnSync("cc", ["--version"], { stdio: "ignore" }).status === 0) return process.env;
  // From the home directory: the pin is here, not in the configuration of the checkout.
  const mise = (...args) => execFileSync("mise", args, { cwd: os.homedir(), encoding: "utf8", stdio: ["ignore", "pipe", "inherit"] }).trim();
  mise("install", ZIG);
  const root = mise("where", ZIG);
  const variable = Object.keys(process.env).find((name) => name.toUpperCase() === "PATH") ?? "PATH";
  return { ...process.env, CC: "zig cc", [variable]: [root, path.join(root, "bin"), process.env[variable]].join(path.delimiter) };
}

function lvglSource() {
  const target = path.join(cache, `lvgl-v${LVGL.version}`);
  if (existsSync(path.join(target, "lvgl.h"))) return target;
  const partial = `${target}.partial`;
  rmSync(partial, { recursive: true, force: true });
  mkdirSync(partial, { recursive: true });
  const git = (...args) => execFileSync("git", args, { cwd: partial, stdio: ["ignore", 2, 2] });
  git("init", "--quiet");
  git("fetch", "--quiet", "--depth", "1", "https://github.com/lvgl/lvgl.git", LVGL.commit);
  git("checkout", "--quiet", "--detach", LVGL.commit);
  rmSync(target, { recursive: true, force: true });
  renameSync(partial, target);
  return target;
}

const run = (command, args, options = {}) => new Promise((resolve, reject) => {
  const child = spawn(command, args, { stdio: ["ignore", "pipe", "pipe"], ...options });
  let out = "", err = "";
  child.stdout.on("data", (chunk) => { out += chunk; });
  child.stderr.on("data", (chunk) => { err = (err + chunk).slice(-4000); });
  child.on("error", reject);
  child.on("close", (code) => resolve({ code, out, err }));
});

/** Builds both programs; the objects of LVGL stay for the next start. */
async function build() {
  const env = toolchain();
  const lvgl = lvglSource();
  const key = createHash("sha256").update(readFileSync(path.join(here, "lv_conf.h"))).update(LVGL.commit).update(env.CC ?? "cc").digest("hex").slice(0, 12);
  const out = path.join(cache, "box-ui-preview", key);
  rmSync(path.join(out, "shots"), { recursive: true, force: true });
  mkdirSync(out, { recursive: true });
  const bash = windows ? path.resolve(execFileSync("git", ["--exec-path"], { encoding: "utf8" }).trim(), "../../../bin/bash.exe") : "bash";
  const jobs = process.env.JOBS ?? String(Math.max(2, Math.floor(os.availableParallelism() / 2)));
  const { code, err } = await run(bash, [slash(path.join(here, "build.sh")), slash(lvgl), slash(out), "en"], { env: { ...env, PANELS: "", JOBS: jobs } });
  if (code !== 0) throw new Error(`build.sh ended with ${code}\n${err}`);
  return out;
}

const rendered = new Map();
/** The frames of one board in one language: { screen name: { id, png } }, and what the preview's layout check says. */
function frames(out, board, design, wanted) {
  const lang = board.langs.includes(wanted) ? wanted : "en";
  const panel = board.panel[design ?? board.design];
  const key = `${panel}/${lang}`;
  if (!rendered.has(key)) rendered.set(key, (async () => {
    const directory = path.join(out, "shots", board.program, panel, lang);
    mkdirSync(directory, { recursive: true });
    const drawn = await run(path.join(out, `${board.program}${windows ? ".exe" : ""}`), [slash(directory), lang, panel]);
    const converted = await run(process.execPath, [path.join(here, "../../tools/ppm2png.mjs"), directory]);
    if (converted.code !== 0) throw new Error(converted.err);
    const screens = new Map(readdirSync(directory).filter((file) => file.endsWith(".png") && file.startsWith(`${lang}-`)).sort()
      .map((file) => [file.slice(lang.length + 1, -4).replace(/^[A-Z]-(?:\d+[a-z]?-)?/, ""), { id: file.slice(lang.length + 1, -4), file: path.join(directory, file) }]));
    if (!screens.size) throw new Error(`${board.name}: no frames\n${drawn.err}`);
    return { lang, screens, faults: drawn.out.split(/\r?\n/).filter((line) => line.startsWith("layout")) };
  })());
  return rendered.get(key);
}

const escape = (text) => String(text).replace(/[&<>"]/g, (sign) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" })[sign]);

const STYLE = `*{box-sizing:border-box}body{margin:0;background:#07090d;color:#edeff5;font:15px/1.4 system-ui,sans-serif}
nav{display:flex;flex-wrap:wrap;gap:4px 14px;padding:10px 20px;border-bottom:1px solid #243049}a{color:#7cc9d3}h1,h2{font-size:17px;margin:0;padding:14px 20px 0}
.boards{display:flex;flex-wrap:wrap;gap:20px;padding:14px 20px;align-items:flex-start}figure{margin:0}figcaption{margin-bottom:8px;color:#c7d0da}
img{display:block;height:auto;width:calc(var(--w)*1px)}p{margin:0;color:#8a93a6;max-width:calc(var(--w)*1px)}.fault{color:#f87171;padding:14px 20px 0;max-width:none}
.all img{width:calc(var(--w)*.5px)}.all p{max-width:calc(var(--w)*.5px)}
@media(max-width:700px){nav,h1,h2,.boards,.fault{padding-left:8px;padding-right:8px}.boards{gap:12px 8px}img{width:calc(var(--w)*.5px)}p{max-width:calc(var(--w)*.5px);font-size:13px}}`;

async function page(out, name, url) {
  const lang = LANGS.includes(url.searchParams.get("lang")) ? url.searchParams.get("lang") : "en";
  const design = ["classic", "watch"].includes(url.searchParams.get("design")) ? url.searchParams.get("design") : null;
  const sets = await Promise.all(BOARDS.map((board) => frames(out, board, design, lang)));
  const ids = new Map(sets.flatMap((set) => [...set.screens].map(([screen, { id }]) => [screen, id])));
  const order = [...ids.keys()].sort((a, b) => ids.get(a) < ids.get(b) ? -1 : 1);
  if (name && !ids.has(name)) return null;
  const query = (changes) => { const next = new URLSearchParams(url.searchParams); for (const [key, value] of Object.entries(changes)) next.set(key, value); return `?${escape(next)}`; };
  const row = (screen) => `<div class="boards">${BOARDS.map((board, index) => {
    const { lang: shown, screens } = sets[index];
    const why = board.touch === false && ids.get(screen).startsWith("S-") ? "No touch: this board has no settings list." : "This board has no such screen.";
    return `<figure style="--w:${board.width}"><figcaption>${escape(board.name)}${shown === lang ? "" : ` (${shown})`}</figcaption>${screens.has(screen)
      ? `<img alt="${escape(`${board.name}: ${screen}`)}" src="/shot/${board.panel[design ?? board.design]}/${shown}/${screen}.png">` : `<p>${why}</p>`}</figure>`;
  }).join("")}</div>`;
  const faults = sets.flatMap((set) => set.faults);
  const body = name ? `<h1>${escape(name)}</h1>${row(name)}`
    : order.map((screen) => `<h2><a href="/${screen}${query({})}">${escape(screen)}</a></h2>${row(screen)}`).join("");
  return `<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width"><title>Box screens${name ? `: ${escape(name)}` : ""}</title><style>${STYLE}</style>
<nav><a href="/${query({})}">All screens</a>${LANGS.map((tag) => tag === lang ? `<strong>${tag}</strong>` : `<a href="${query({ lang: tag })}">${tag}</a>`).join("")}
${["classic", "watch"].map((id) => id === design ? `<strong>${id}</strong>` : `<a href="${query({ design: id })}">${id}</a>`).join("")}</nav>
${faults.map((line) => `<p class="fault">${escape(line)}</p>`).join("")}<main${name ? "" : ' class="all"'}>${body}</main></html>`;
}

let out = null;
createServer(async (request, response) => {
  const url = new URL(request.url, "http://127.0.0.1");
  const send = (status, type, body) => response.writeHead(status, { "content-type": type, "cache-control": "no-store" }).end(body);
  try {
    if (!out) return send(503, "text/plain", "the preview is being built");
    if (url.pathname === "/healthz") return send(200, "text/plain", "ok");
    const shot = url.pathname.match(/^\/shot\/([^/]+)\/([^/]+)\/([^/]+)\.png$/);
    if (shot) {
      const board = BOARDS.find((entry) => Object.values(entry.panel).includes(shot[1]) && entry.langs.includes(shot[2]));
      const picture = board && (await frames(out, board, Object.keys(board.panel).find((id) => board.panel[id] === shot[1]), shot[2])).screens.get(shot[3]);
      return picture ? send(200, "image/png", readFileSync(picture.file)) : send(404, "text/plain", "no such picture");
    }
    const html = await page(out, url.pathname.slice(1), url);
    return html ? send(200, "text/html; charset=utf-8", html) : send(404, "text/plain", "no such screen; / lists all");
  } catch (error) {
    return send(500, "text/plain", String(error.message));
  }
}).listen(Number(process.env.PORT ?? 5399), "127.0.0.1", async () => {
  console.log("building the preview; the first start also compiles LVGL");
  try {
    out = await build();
    console.log("http://127.0.0.1:5399/");
  } catch (error) {
    console.error(error.message);
    process.exit(1);
  }
});
