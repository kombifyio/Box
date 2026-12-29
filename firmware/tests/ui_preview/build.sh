#!/usr/bin/env bash
# Host preview of the Box UI 2 (see preview.c).
#
#   CC="zig cc" tests/ui_preview/build.sh <lvgl-v9.3.0-src> <out-dir> [locale]
#
# Builds LVGL once into <out-dir>/obj (incremental), compiles the real UI
# sources with stubbed ESP-IDF headers and writes one PPM per mockup frame of
# the 1.85C into <out-dir>; tools/ppm2png.mjs turns them into PNGs. Then every
# panel of PANELS runs through the same frames: the boards we ship and sizes no
# board has yet, so a layout that only fits today's panels fails here. IMAGES=1
# also writes their frames, into <out-dir>/<panel>. PANELS= (empty) runs none.
#
# The C6 AMOLED draws its own scene (firmware-c6-amoled/main/c6_ui.c), so it gets
# its own program from the same preview.c, preview-c6, in both designs. A
# checkout without that board (the image build of the S3 boards) leaves it out.
# serve.mjs shows the frames in a browser.
set -euo pipefail
# Git Bash: drive paths (pwd -W), which a Windows compiler reads as they are.
native() { (cd "$1" && { pwd -W 2>/dev/null || pwd; }); }
here="$(native "$(dirname "$0")")"
fw="$(native "$here/../..")"
lvgl="$(native "$1")"
out="$2"
loc="${3:-}"
CC="${CC:-cc}"
mkdir -p "$out/obj/lvgl" "$out/obj/ui"

ext=
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) ext=.exe ;; esac
exe=preview$ext

flags=(-O1 -w -DLV_CONF_INCLUDE_SIMPLE -DLV_LVGL_H_INCLUDE_SIMPLE -I"$here" -I"$lvgl" -I"$lvgl/src")
uiflags=(-include "$here/compat.h" -I"$here/stubs")
for c in kbx_audio kbx_core kbx_net kbx_sensors kbx_ui kbx_voice kbx_wake; do uiflags+=(-I"$fw/components/$c/include"); done

# LVGL objects (only missing ones; an interrupted compile leaves none behind)
mapfile -t srcs < <(cd "$lvgl" && find src -name '*.c' | sort)
missing=()
for s in "${srcs[@]}"; do [ -f "$out/obj/lvgl/${s//\//_}.o" ] || missing+=("$s"); done
[ "${#missing[@]}" -eq 0 ] || printf '%s\n' "${missing[@]}" | xargs -P "${JOBS:-8}" -I{} sh -c '
  o="$0/obj/lvgl/$(echo {} | tr / _)"
  '"$CC"' '"${flags[*]}"' -c "$1/{}" -o "$o.tmp" && mv "$o.tmp" "$o.o"' "$out" "$lvgl"

ui=(kbx_ui/ui_scene.c kbx_ui/caption.c kbx_ui/ui_overlays.c kbx_ui/ui_settings.c kbx_ui/ui_list.c kbx_ui/ui_lan_pair.c kbx_ui/ui_style.c kbx_ui/aura_orb.c kbx_ui/display_profile.c
    kbx_ui/ui_rim.c kbx_ui/ui_home.c kbx_ui/ui_status.c
    kbx_core/i18n.c kbx_core/i18n_table.c
    kbx_ui/assets/kombify_rosette_104.c kbx_ui/assets/kombify_rosette_124.c kbx_ui/assets/kombify_rosette_186.c
    kbx_ui/assets/fonts/kbx_home_44.c kbx_ui/assets/fonts/kbx_home_96.c
    kbx_ui/assets/fonts/kbx_lat_14.c kbx_ui/assets/fonts/kbx_lat_16.c kbx_ui/assets/fonts/kbx_lat_18.c kbx_ui/assets/fonts/kbx_lat_20.c kbx_ui/assets/fonts/kbx_lat_28.c
    kbx_ui/assets/fonts/kbx_zh_14.c kbx_ui/assets/fonts/kbx_zh_16.c kbx_ui/assets/fonts/kbx_zh_18.c kbx_ui/assets/fonts/kbx_zh_20.c
    kbx_ui/assets/fonts/kbx_ar_14.c kbx_ui/assets/fonts/kbx_ar_16.c kbx_ui/assets/fonts/kbx_ar_18.c kbx_ui/assets/fonts/kbx_ar_20.c
    kbx_ui/assets/fonts/kbx_num_56.c)
objs=()
for s in "${ui[@]}"; do objs+=("$out/obj/ui/$(echo "$s" | tr / _).o"); done
{ printf '%s\n' "${ui[@]/#/$fw/components/}"; echo "$here/preview.c"; } | xargs -P "${JOBS:-8}" -I{} sh -c '
  n="{}"; case "$n" in */tests/*) n=preview;; *) n="$(echo "${n#$1/components/}" | tr / _)";; esac
  '"$CC"' '"${flags[*]} ${uiflags[*]}"' -c "{}" -o "$0/obj/ui/$n.o"' "$out" "$fw"
# response file: the LVGL object list exceeds the Windows command line
(cd "$out/obj/lvgl" && ls *.o | sed "s|^|$out/obj/lvgl/|") > "$out/obj/lvgl.rsp"
$CC -o "$out/$exe" "$out/obj/ui/preview.o" "${objs[@]}" @"$out/obj/lvgl.rsp" -lm

c6="$fw/../firmware-c6-amoled/main"
if [ -f "$c6/c6_ui.c" ]; then
  for s in "$c6/c6_ui.c" "$here/preview.c" "$fw/components/kbx_ui/assets/kbx_orb_glow.c"; do
    $CC "${flags[@]}" "${uiflags[@]}" -DKBX_PREVIEW_C6 -I"$c6" -I"$fw/components/kbx_ui" -c "$s" -o "$out/obj/c6-$(basename "$s" .c).o"
  done
  $CC -o "$out/preview-c6$ext" "$out"/obj/c6-*.o "$out"/obj/ui/kbx_core_i18n{,_table}.c.o "$out"/obj/ui/kbx_ui_{caption,ui_list,display_profile}.c.o \
    "$out"/obj/ui/kbx_ui_assets_kombify_rosette_{104,186}.c.o "$out"/obj/ui/kbx_ui_assets_fonts_kbx_{lat,zh,ar}_*.c.o \
    @"$out/obj/lvgl.rsp" -lm
fi

"$out/$exe" "$out" "${loc:-all}" 360x360rt

PANELS="${PANELS-240x240rt 360x360rtw 412x412rt 466x466rt 466x466rtw
  400x300mh 400x300mhw 240x320t 240x320tw 320x240t 368x448t 368x448tw
  480x320t 480x480t 480x480tw 800x480t}"
[ -n "$PANELS" ] || exit 0
printf '%s\n' $PANELS | xargs -P "${JOBS:-8}" -I{} sh -c '
  dir=-; if [ -n "${IMAGES:-}" ]; then dir="$1/{}"; mkdir -p "$dir"; fi
  "$0" "$dir" "$2" {} 2>"$1/obj/{}.log"; rc=$?
  tail -1 "$1/obj/{}.log" >&2; exit $rc' "$out/$exe" "$out" "${loc:-all}"
if [ -f "$out/preview-c6$ext" ]; then
  for p in 368x448tw 368x448t; do
    dir=-; if [ -n "${IMAGES:-}" ]; then dir="$out/c6-$p"; mkdir -p "$dir"; fi
    "$out/preview-c6$ext" "$dir" "${loc:-all}" "$p"
  done
fi
