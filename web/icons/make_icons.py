#!/usr/bin/env python3
"""Icône de Polar Doctor : une voile au pôle, entourée de sa demi-polaire.

    python3 web/icons/make_icons.py          (depuis la racine du dépôt)

Écrit, tout est versionné :
  web/icons/icon.svg           source, coins arrondis
  web/icons/icon-small.svg     variante 16-32 px (sans grille, trait plus épais) = favicon.svg
  web/icons/icon-full.svg      plein cadre (apple-touch-icon : iOS arrondit lui-même)
  web/icons/icon-maskable.svg  plein cadre, motif réduit dans la zone sûre (Android)
  web/icons/*.png              rendus 512 / 192 / 180
  web/icons/favicon.ico        16, 32, 48 (onglet)
  web/icons/polar_doctor.ico   16 à 256 (exécutable Windows, via web/polar_doctor.rc)
  web/icons.h                  favicon, PNG et manifeste embarqués dans le serveur

Rendu par Firefox headless (le moteur SVG d'ImageMagick ignore dégradés et détourages) : deux
captures, sur fond noir et sur fond blanc, dont l'écart donne la transparence. Dépendances :
firefox, Pillow (avec libimagequant), numpy.
"""
import functools, http.server, math, os, shutil, subprocess, sys, threading
import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.dirname(HERE)
BLUE0, BLUE1, CORAL = '#2f7cf6', '#0b3a8c', '#ff6b5e'

# Demi-polaire type : (TWA °, vitesse relative)
PTS = [(32, .42), (40, .62), (52, .80), (70, .92), (90, .98), (105, 1.0), (125, .93), (145, .80), (165, .68), (180, .64)]
PX, PY, R = 170, 248, 250                      # pôle et rayon, repère 512 × 512


def polar_path():
    def xy(a, r):
        t = math.radians(a)
        return (PX + R * r * math.sin(t), PY - R * r * math.cos(t))
    P = [xy(a, r) for a, r in PTS]
    d = f'M{P[0][0]:.1f},{P[0][1]:.1f}'
    for i in range(len(P) - 1):                # Catmull-Rom → Bézier cubiques
        p0 = P[i - 1] if i else P[i]; p1, p2 = P[i], P[i + 1]; p3 = P[i + 2] if i + 2 < len(P) else P[i + 1]
        c1 = (p1[0] + (p2[0] - p0[0]) / 6, p1[1] + (p2[1] - p0[1]) / 6)
        c2 = (p2[0] - (p3[0] - p1[0]) / 6, p2[1] - (p3[1] - p1[1]) / 6)
        d += f' C{c1[0]:.1f},{c1[1]:.1f} {c2[0]:.1f},{c2[1]:.1f} {p2[0]:.1f},{p2[1]:.1f}'
    return d


def icon_svg(full=False, small=False, scale=1.0):
    rx = 0 if full else 112
    rings = '' if small else ''.join(
        f'<path d="M{PX},{PY - r} A{r},{r} 0 0 1 {PX},{PY + r}" fill="none" stroke="#fff" '
        f'stroke-opacity=".15" stroke-width="7"/>' for r in (90, 180, 270))
    sail = (f'<path d="M{PX},{PY - 150} C{PX + 40},{PY - 70} {PX + 78},{PY + 10} {PX + 92},{PY + 92} '
            f'L{PX},{PY + 92} Z" fill="#fff"/>'
            f'<path d="M{PX - 8},{PY - 112} L{PX - 8},{PY + 70} L{PX - 62},{PY + 70} Z" fill="#fff" fill-opacity=".75"/>')
    curve = (f'<path d="{polar_path()}" fill="none" stroke="{CORAL}" stroke-width="{44 if small else 30}" '
             f'stroke-linecap="round" stroke-linejoin="round"/>')
    k = f' transform="translate({256 * (1 - scale):.1f} {256 * (1 - scale):.1f}) scale({scale})"' if scale != 1 else ''
    return ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 512 512">'
            f'<defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="{BLUE0}"/>'
            f'<stop offset="1" stop-color="{BLUE1}"/></linearGradient>'
            f'<clipPath id="c"><rect width="512" height="512" rx="{rx}"/></clipPath></defs>'
            f'<rect width="512" height="512" rx="{rx}" fill="url(#g)"/>'
            f'<g clip-path="url(#c)"><g{k}>{rings}{sail}{curve}</g></g></svg>\n')


def render(name, tmp, port, size=1024):
    """Rendu RGBA de web/icons/<name> en size × size."""
    shots = {}
    for bg in ('000', 'fff'):
        page = f'{name}-{bg}.html'
        with open(os.path.join(tmp, page), 'w') as f:
            f.write(f'<!doctype html><style>html,body{{margin:0;overflow:hidden;background:#{bg}}}'
                    f'img{{display:block}}</style><img src="../{name}" width="{size}" height="{size}">')
        out = os.path.join(tmp, f'{name}-{bg}.png')
        subprocess.run(['firefox', '--headless', '--window-size', f'{size},{size}', '--screenshot', out,
                        f'http://127.0.0.1:{port}/.render/{page}'], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120)
        shots[bg] = np.asarray(Image.open(out).convert('RGB').crop((0, 0, size, size)), dtype=np.float64)
    b, w = shots['000'], shots['fff']
    a = np.clip(1 - (w - b).mean(axis=2) / 255, 0, 1)
    rgb = np.where(a[..., None] > 0, b / np.maximum(a[..., None], 1e-6), 0)
    rgba = np.dstack([np.clip(rgb, 0, 255), a * 255]).round().astype(np.uint8)
    return Image.fromarray(rgba, 'RGBA')


def c_string(name, data):
    """Chaîne C (octets non imprimables en octal à 3 chiffres) : ~3 fois moins lourd qu'un tableau
    hexadécimal. Longueur utile = sizeof NAME - 1."""
    toks = [chr(x) if 32 <= x < 127 and chr(x) not in '"\\?' else f'\\{x:03o}' for x in data]
    lines, cur = [], ''
    for t in toks:
        cur += t
        if len(cur) >= 96:
            lines.append(cur); cur = ''
    if cur:
        lines.append(cur)
    return f'static const char {name}[] =\n' + '\n'.join(f'    "{l}"' for l in lines) + ';\n'


def main():
    svgs = {'icon.svg': icon_svg(), 'icon-small.svg': icon_svg(small=True),
            'icon-full.svg': icon_svg(full=True), 'icon-maskable.svg': icon_svg(full=True, scale=.78)}
    for n, s in svgs.items():
        with open(os.path.join(HERE, n), 'w') as f:
            f.write(s)

    tmp = os.path.join(HERE, '.render')        # sous $HOME : Firefox en snap n'écrit pas dans /tmp
    os.makedirs(tmp, exist_ok=True)
    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *a): pass
    handler = functools.partial(Quiet, directory=HERE)
    srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    try:
        big = {n: render(n, tmp, srv.server_address[1]) for n in svgs}
    finally:
        srv.shutdown(); shutil.rmtree(tmp, ignore_errors=True)

    rs = lambda n, z: big[n].resize((z, z), Image.LANCZOS)
    pngs = {'icon-512.png': rs('icon.svg', 512), 'icon-192.png': rs('icon.svg', 192),
            'apple-touch-icon.png': rs('icon-full.svg', 180).convert('RGB'),
            'icon-maskable-512.png': rs('icon-maskable.svg', 512).convert('RGB')}
    for n, im in pngs.items():                 # palette 256 couleurs (+ alpha) : 3 à 4 fois plus léger
        im.quantize(256, method=Image.Quantize.LIBIMAGEQUANT, dither=Image.Dither.FLOYDSTEINBERG).save(
            os.path.join(HERE, n), optimize=True)

    def ico(path, sizes):
        ims = [rs('icon-small.svg' if z <= 32 else 'icon.svg', z) for z in sizes]
        ims[-1].save(path, sizes=[(z, z) for z in sizes], append_images=ims[:-1])
    ico(os.path.join(HERE, 'favicon.ico'), [16, 32, 48])
    ico(os.path.join(HERE, 'polar_doctor.ico'), [16, 24, 32, 48, 64, 128, 256])

    rd = lambda n: open(os.path.join(HERE, n), 'rb').read()
    with open(os.path.join(WEB, 'icons.h'), 'w') as f:
        f.write('/* Généré par web/icons/make_icons.py : ne pas modifier à la main. */\n'
                '#ifndef POLAR_DOCTOR_ICONS_H\n#define POLAR_DOCTOR_ICONS_H\n\n')
        f.write(c_string('ICON_FAVICON_SVG', svgs['icon-small.svg'].encode()))
        f.write(c_string('ICON_FAVICON_ICO', rd('favicon.ico')))
        f.write(c_string('ICON_192_PNG', rd('icon-192.png')))
        f.write(c_string('ICON_512_PNG', rd('icon-512.png')))
        f.write(c_string('ICON_MASKABLE_PNG', rd('icon-maskable-512.png')))
        f.write(c_string('ICON_APPLE_PNG', rd('apple-touch-icon.png')))
        f.write('\n#endif\n')
    for n in list(pngs) + ['favicon.ico', 'polar_doctor.ico']:
        print(f'{n:24} {os.path.getsize(os.path.join(HERE, n)):7d} octets')
    print(f'{"web/icons.h":24} {os.path.getsize(os.path.join(WEB, "icons.h")):7d} octets')


if __name__ == '__main__':
    sys.exit(main())
