#!/usr/bin/env bash
# Baut den Ordner dist/ für die EXE: Simulator-Seite + three.js und QR-Bibliothek lokal (läuft auch ohne CDN)
set -euo pipefail
cd "$(dirname "$0")"
rm -rf dist tmp && mkdir -p dist/lib tmp
( cd tmp && npm pack three@0.170.0 qrcode-generator@1.4.4 >/dev/null 2>&1 && tar xzf three-0.170.0.tgz && mv package three && tar xzf qrcode-generator-1.4.4.tgz && mv package qr )
mkdir -p dist/lib/three/build dist/lib/three/examples/jsm
cp tmp/three/build/three.module.js dist/lib/three/build/
[ -f tmp/three/build/three.core.js ] && cp tmp/three/build/three.core.js dist/lib/three/build/ || true
for d in controls postprocessing shaders geometries; do cp -r "tmp/three/examples/jsm/$d" dist/lib/three/examples/jsm/; done
cp tmp/qr/qrcode.js dist/lib/qrcode.js
sed -e 's#https://cdn.jsdelivr.net/npm/three@0.170.0/build/three.module.js#./lib/three/build/three.module.js#' \
    -e 's#https://cdn.jsdelivr.net/npm/three@0.170.0/examples/jsm/#./lib/three/examples/jsm/#' \
    -e 's#https://cdn.jsdelivr.net/npm/qrcode-generator@1.4.4/qrcode.js#./lib/qrcode.js#' ../sim/index.html > dist/index.html
grep -q 'cdn.jsdelivr' dist/index.html && { echo "CDN-Link übrig"; exit 1; } || true
rm -rf tmp
du -sh dist
