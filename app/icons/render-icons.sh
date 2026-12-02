#!/bin/sh
# Renders the icons from their SVG sources (rsvg-convert + Python Pillow). The results are committed.
set -e
cd "$(dirname "$0")"
python3 - <<'PY'
import subprocess
from PIL import Image
sizes = (16, 24, 32, 48, 64, 128, 256)
for name in ('myobs', 'myobs_project'):
    imgs = []
    for s in sizes:
        out = f'/tmp/{name}_{s}.png'
        subprocess.run(['rsvg-convert', '-w', str(s), '-h', str(s), f'{name}.svg', '-o', out], check=True)
        imgs.append(Image.open(out).convert('RGBA'))
        if name == 'myobs' and s in (16, 32, 48, 256):
            imgs[-1].save(f'{name}_{s}.png')
    imgs[-1].save(f'{name}.ico', sizes=[(i.width, i.height) for i in imgs], append_images=imgs[:-1])
PY
