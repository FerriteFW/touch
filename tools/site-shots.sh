#!/bin/bash
# The web page's screenshots (site/img/), drawn by the firmware's own Touch view code on the PC (tools/host).
set -e
cd "$(dirname "$0")/.."
mkdir -p site/img
t=${TMPDIR:-/tmp}/rm08head-shots; mkdir -p "$t"
for th in dark day night cyber; do
    tools/host/render.sh --touch tools/host/samples/home.txt "$t/touch-$th.png" $th >/dev/null
done
tools/host/render.sh --touch tools/host/samples/home.txt "$t/touch-entry.png" dark 14652 >/dev/null
for f in "$t"/touch-*.png; do magick "$f" -strip -define png:compression-level=9 "site/img/$(basename "$f")"; done
ls -la site/img
