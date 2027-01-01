#!/usr/bin/env node
// Bakes the kombify rosette (brand master, never recoloured) into an LVGL
// ARGB8888 image at the exact pixel size a display profile needs, so the
// device never scales the mark at runtime.
//
//   node firmware/tools/gen_rosette.mjs --kubi  bakes the colour Assist mascot only
//   node firmware/tools/gen_rosette.mjs --kubi-mono  bakes the outline for the 1-bit panel (rsvg-convert)
//   node firmware/tools/gen_rosette.mjs [size ...]   default: 104 124 186 (104: RLCD classic and the round face; 124: RLCD watch; 186: C6 watch)
//
// Source: firmware/components/kbx_ui/assets/src/kombify_rosette.png (kombify-Brand
// kombify-rosette-dark). Downscaling is an exact area average in
// premultiplied alpha, so the coloured edges keep their hue and no dark fringe
// appears on the dark ground. Output: components/kbx_ui/assets/kombify_rosette_<size>.c and
// components/kbx_ui/assets/kombify_rosette.h. Pure Node (zlib), no npm packages.
import { execFileSync } from "node:child_process";
import { readFileSync, writeFileSync } from "node:fs";
import { inflateSync } from "node:zlib";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const assets = join(here, "..", "components", "kbx_ui", "assets");
const sizes = process.argv
  .slice(2)
  .map(Number)
  .filter((n) => n > 0);
if (!sizes.length) sizes.push(104, 124, 186);

function decodePng(buf) {
  if (buf.readUInt32BE(0) !== 0x89504e47) throw new Error("not a PNG");
  let off = 8,
    w = 0,
    h = 0,
    depth = 0,
    ctype = 0,
    interlace = 0;
  let palette, transparency;
  const idat = [];
  while (off < buf.length) {
    const len = buf.readUInt32BE(off);
    const type = buf.toString("ascii", off + 4, off + 8);
    const data = buf.subarray(off + 8, off + 8 + len);
    if (type === "IHDR") {
      w = data.readUInt32BE(0);
      h = data.readUInt32BE(4);
      depth = data[8];
      ctype = data[9];
      interlace = data[12];
    } else if (type === "PLTE") palette = data;
    else if (type === "tRNS") transparency = data;
    else if (type === "IDAT") idat.push(data);
    off += 12 + len;
  }
  if (depth !== 8 || (ctype !== 6 && !(ctype === 3 && palette)) || interlace)
    throw new Error("need 8-bit RGBA or indexed non-interlaced PNG");
  const raw = inflateSync(Buffer.concat(idat));
  const bpp = ctype === 3 ? 1 : 4,
    stride = w * bpp,
    out = Buffer.alloc(w * h * bpp);
  for (let y = 0; y < h; y++) {
    const f = raw[y * (stride + 1)];
    const line = raw.subarray(y * (stride + 1) + 1, (y + 1) * (stride + 1));
    for (let x = 0; x < stride; x++) {
      const a = x >= bpp ? out[y * stride + x - bpp] : 0;
      const b = y ? out[(y - 1) * stride + x] : 0;
      const c = x >= bpp && y ? out[(y - 1) * stride + x - bpp] : 0;
      let v = line[x];
      if (f === 1) v += a;
      else if (f === 2) v += b;
      else if (f === 3) v += (a + b) >> 1;
      else if (f === 4) {
        const p = a + b - c,
          pa = Math.abs(p - a),
          pb = Math.abs(p - b),
          pc = Math.abs(p - c);
        v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      }
      out[y * stride + x] = v & 0xff;
    }
  }
  if (ctype === 3) {
    const px = Buffer.alloc(w * h * 4);
    for (let i = 0; i < out.length; i++) {
      const index = out[i];
      palette.copy(px, 4 * i, 3 * index, 3 * index + 3);
      px[4 * i + 3] = transparency?.[index] ?? 255;
    }
    return { w, h, px };
  }
  return { w, h, px: out };
}

// Area-average resample of the source (fit into size x size, centred).
function resample(src, size) {
  const scale = Math.max(src.w, src.h) / size;
  const ox = (size - src.w / scale) / 2,
    oy = (size - src.h / scale) / 2;
  const out = Buffer.alloc(size * size * 4);
  for (let y = 0; y < size; y++) {
    for (let x = 0; x < size; x++) {
      const sx0 = (x - ox) * scale,
        sx1 = (x + 1 - ox) * scale;
      const sy0 = (y - oy) * scale,
        sy1 = (y + 1 - oy) * scale;
      let r = 0,
        g = 0,
        b = 0,
        a = 0;
      for (let sy = Math.max(0, Math.floor(sy0)); sy < Math.min(src.h, Math.ceil(sy1)); sy++) {
        const wy = Math.min(sy + 1, sy1) - Math.max(sy, sy0);
        for (let sx = Math.max(0, Math.floor(sx0)); sx < Math.min(src.w, Math.ceil(sx1)); sx++) {
          const wx = Math.min(sx + 1, sx1) - Math.max(sx, sx0);
          const i = (sy * src.w + sx) * 4,
            al = src.px[i + 3] / 255,
            wgt = wx * wy;
          r += src.px[i] * al * wgt;
          g += src.px[i + 1] * al * wgt;
          b += src.px[i + 2] * al * wgt;
          a += al * wgt;
        }
      }
      const area = scale * scale,
        o = (y * size + x) * 4;
      const A = a / area;
      // LVGL ARGB8888 byte order: B, G, R, A (straight alpha).
      out[o + 0] = a ? Math.round(b / a) : 0;
      out[o + 1] = a ? Math.round(g / a) : 0;
      out[o + 2] = a ? Math.round(r / a) : 0;
      out[o + 3] = Math.round(Math.min(1, A) * 255);
    }
  }
  return out;
}

// The RLCD inverts brightness. Convert just the drawn lines into a binary
// alpha mask, with no dither or greys left to invert on the device.
if (process.argv.includes("--kubi-mono")) {
  const { w, h, px } = decodePng(
    execFileSync("rsvg-convert", ["-w", "80", "-h", "70", join(assets, "src", "kubi-mono.svg")]),
  );
  const rows = [];
  for (let y = 0; y < h; y++) {
    const row = [];
    for (let x = 0; x < w; x++) {
      const i = (y * w + x) * 4;
      row.push((255 - px[i]) * px[i + 3] > 120 * 255 ? 255 : 0);
    }
    rows.push("    " + row.join(",") + ",");
  }
  writeFileSync(join(assets, "kubi_mono.h"), `/* GENERATED by firmware/tools/gen_rosette.mjs --kubi-mono from assets/src/kubi-mono.svg. */
#pragma once
#include "lvgl.h"

static const LV_ATTRIBUTE_MEM_ALIGN LV_ATTRIBUTE_LARGE_CONST uint8_t kubi_mono_map[] = {
${rows.join("\n")}
};

static const lv_image_dsc_t kubi_mono = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8,
        .w = ${w}, .h = ${h}, .stride = ${w},
    },
    .data_size = sizeof(kubi_mono_map), .data = kubi_mono_map,
};
`);
  process.exit(0);
}

// One flash-backed source, shared by the two boards and their display
// renderers. Direct ARGB avoids a decoded image buffer on the C6.
if (process.argv.includes("--kubi")) {
  const size = 176;
  const px = resample(decodePng(readFileSync(join(assets, "src", "kubi-listening-head.png"))), size);
  const rows = [];
  for (let y = 0; y < size; y++) {
    rows.push("    " + [...px.subarray(y * size * 4, (y + 1) * size * 4)].join(",") + ",");
  }
  writeFileSync(join(assets, "kubi.h"), `/* GENERATED by firmware/tools/gen_rosette.mjs --kubi from assets/src/kubi-listening-head.png. */
#pragma once
#include "lvgl.h"

static const LV_ATTRIBUTE_MEM_ALIGN LV_ATTRIBUTE_LARGE_CONST uint8_t kubi_map[] = {
${rows.join("\n")}
};

static const lv_image_dsc_t kubi_head = {
    .header = {
        .magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888,
        .w = ${size}, .h = ${size}, .stride = ${size * 4},
    },
    .data_size = sizeof(kubi_map), .data = kubi_map,
};
`);
  process.exit(0);
}

const src = decodePng(readFileSync(join(assets, "src", "kombify_rosette.png")));
const banner =
  "/* GENERATED by firmware/tools/gen_rosette.mjs from assets/src/kombify_rosette.png - do not edit. */\n";
for (const size of sizes) {
  const px = resample(src, size);
  let rows = "";
  for (let y = 0; y < size; y++) {
    rows += "    " + [...px.subarray(y * size * 4, (y + 1) * size * 4)].join(",") + ",\n";
  }
  writeFileSync(
    join(assets, `kombify_rosette_${size}.c`),
    banner +
      `#define LV_LVGL_H_INCLUDE_SIMPLE 1\n#include "lvgl.h"\n#include "kombify_rosette.h"\n\n` +
      `static const LV_ATTRIBUTE_MEM_ALIGN LV_ATTRIBUTE_LARGE_CONST uint8_t kombify_rosette_${size}_map[] = {\n${rows}};\n\n` +
      `const lv_image_dsc_t kombify_rosette_${size} = {\n` +
      `    .header = {\n        .magic = LV_IMAGE_HEADER_MAGIC,\n        .cf = LV_COLOR_FORMAT_ARGB8888,\n` +
      `        .w = ${size},\n        .h = ${size},\n        .stride = ${size * 4},\n    },\n` +
      `    .data_size = sizeof(kombify_rosette_${size}_map),\n    .data = kombify_rosette_${size}_map,\n};\n`,
  );
}
writeFileSync(
  join(assets, "kombify_rosette.h"),
  banner +
    "/* kombify rosette, the brand mark at the orb's centre. Full colour, never\n" +
    " * recoloured or filtered (brand book); only its opacity may change. One\n" +
    " * pre-baked size per display profile, no runtime scaling of the mark. */\n" +
    '#pragma once\n#include "lvgl.h"\n\n' +
    sizes.map((s) => `extern const lv_image_dsc_t kombify_rosette_${s};\n`).join(""),
);
console.log(
  `wrote kombify_rosette_{${sizes.join(",")}}.c + kombify_rosette.h from ${src.w}x${src.h}`,
);
