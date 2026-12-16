"""Renders the Dora mark (assets/logo/dora-mark.svg) into the MSIX logo PNGs in src/Dora.App/Assets.

Uses headless Microsoft Edge to rasterise, so no extra Python packages are needed beyond Pillow
(for trimming the screenshot to size). Run from the repo root: python tools/make-icons.py
"""
import os
import subprocess
import sys
import tempfile

from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOGO = os.path.join(ROOT, 'assets', 'logo')
OUT = os.path.join(ROOT, 'src', 'Dora.App', 'Assets')
EDGE = r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe'

MARK = open(os.path.join(LOGO, 'dora-mark.svg'), encoding='utf-8').read()
MONO = open(os.path.join(LOGO, 'dora-mark-mono.svg'), encoding='utf-8').read()


def svg_with_viewbox(svg, viewbox):
    return svg.replace('viewBox="0 0 48 48" width="48" height="48"', 'viewBox="%s" width="100%%" height="100%%"' % viewbox)


def main():
    # The icon crop: the mark fills ~80% of the square (Windows icons sit close to their edge).
    icon = svg_with_viewbox(MARK, '6 6 36 36')
    tile = svg_with_viewbox(MARK, '0 0 48 48')
    white = svg_with_viewbox(MONO.replace('#1B1B1F', '#FFFFFF'), '6 6 36 36')
    jobs = []  # (svg, width, height, mark size, file name)
    for scale, px in ((100, 44), (125, 55), (150, 66), (200, 88), (400, 176)):
        jobs.append((icon, px, px, px, 'Square44x44Logo.scale-%d.png' % scale))
    for size in (16, 20, 24, 30, 32, 36, 40, 48, 60, 64, 72, 80, 96, 256):
        for suffix in ('', '_altform-unplated', '_altform-lightunplated'):
            jobs.append((icon, size, size, size, 'Square44x44Logo.targetsize-%d%s.png' % (size, suffix)))
    for scale, px in ((100, 150), (200, 300)):
        jobs.append((tile, px, px, int(px * 0.66), 'Square150x150Logo.scale-%d.png' % scale))
    for scale, (w, h) in ((100, (310, 150)), (200, (620, 300))):
        jobs.append((tile, w, h, int(h * 0.66), 'Wide310x150Logo.scale-%d.png' % scale))
    for scale, (w, h) in ((100, (620, 300)), (200, (1240, 600))):
        jobs.append((tile, w, h, int(h * 0.5), 'SplashScreen.scale-%d.png' % scale))
    jobs.append((icon, 50, 50, 50, 'StoreLogo.png'))
    for scale, px in ((100, 24), (200, 48)):
        jobs.append((white, px, px, px, 'LockScreenLogo.scale-%d.png' % scale))

    # One page, every image at its own spot (one Edge run; tiny windows make headless Edge hang).
    page_width, x, y, row, gap = 1300, 0, 0, 0, 8
    placed, cells = [], []
    for svg, w, h, mark, name in jobs:
        if x + w > page_width:
            x, y, row = 0, y + row + gap, 0
        placed.append((x, y, w, h, name))
        cells.append('<div style="position:absolute;left:%dpx;top:%dpx;width:%dpx;height:%dpx;display:grid;place-items:center">'
                     '<div style="width:%dpx;height:%dpx">%s</div></div>' % (x, y, w, h, mark, mark, svg))
        x += w + gap
        row = max(row, h)
    page_height = y + row
    with tempfile.TemporaryDirectory() as tmp:
        html = os.path.join(tmp, 'icons.html')
        with open(html, 'w', encoding='utf-8') as f:
            f.write('<html><body style="margin:0;background:transparent">%s</body></html>' % ''.join(cells))
        shot = os.path.join(tmp, 'icons.png')
        subprocess.run([EDGE, '--headless=new', '--disable-gpu', '--hide-scrollbars', '--force-device-scale-factor=1',
                        '--default-background-color=00000000', '--screenshot=' + shot,
                        '--window-size=%d,%d' % (page_width, page_height), 'file:///' + html.replace(os.sep, '/')],
                       check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
        atlas = Image.open(shot).convert('RGBA')
        for x, y, w, h, name in placed:
            atlas.crop((x, y, x + w, y + h)).save(os.path.join(OUT, name))
            print(name, w, h)


if __name__ == '__main__':
    sys.exit(main())
