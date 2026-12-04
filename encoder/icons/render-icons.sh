#!/bin/sh
# Renders the MyOBS Encoder icon from its SVG source (rsvg-convert + Python Pillow). The results are committed.
set -e
cd "$(dirname "$0")"
python3 - <<'PY'
import subprocess
from PIL import Image
sizes = (16, 24, 32, 48, 64, 128, 256)
imgs = []
for s in sizes:
    out = f'/tmp/encoder_{s}.png'
    subprocess.run(['rsvg-convert', '-w', str(s), '-h', str(s), 'encoder.svg', '-o', out], check=True)
    imgs.append(Image.open(out).convert('RGBA'))
    if s in (16, 32, 48, 256):
        imgs[-1].save(f'encoder_{s}.png')
imgs[-1].save('encoder.ico', sizes=[(i.width, i.height) for i in imgs], append_images=imgs[:-1])
PY
