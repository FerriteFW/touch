#!/bin/bash
# Renders main/live.c on the PC: tools/host/render.sh LINES.txt OUT.png
# or the Touch view (main/touchview.c): tools/host/render.sh --touch LINES.txt OUT.png [night]
set -e
main=tools/host/host.c
if [ "$1" = --touch ]; then main="tools/host/touch.c main/touchview.c"; shift; fi
if [ "$1" = --pages ]; then main="tools/host/pages.c main/touchview.c"; shift; fi
cd "$(dirname "$0")/../.."
out=${TMPDIR:-/tmp}/rm08head-host; mkdir -p "$out"
(cd rust/head-core && PATH=$HOME/.cargo/bin:$PATH cargo build --release --quiet --target x86_64-unknown-linux-gnu)
(cd main && for f in font font_mid font_big font_t font_tb font_n font_dm font_dl icons logo_anim; do objcopy -I binary -O elf64-x86-64 -B i386:x86-64 $f.bin "$out/$f.o"; done)
gcc -O1 $HOST_CFLAGS -Imain -o "$out/host" $main main/draw.c main/live.c "$out"/font*.o "$out"/icons.o "$out"/logo_anim.o \
    rust/head-core/target/x86_64-unknown-linux-gnu/release/libhead_core.a -lm
"$out/host" "$1" "$out/live.ppm" "${@:3}"
magick "$out/live.ppm" "$2"
