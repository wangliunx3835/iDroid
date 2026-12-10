# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate the PrismGuest icon from three faces of an isometric prism."""
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FACES = [
    ("#65E5DC", "M54,24 L80,39 L54,54 L28,39 Z"),
    ("#379FAF", "M28,42 L52,56 L52,84 L28,70 Z"),
    ("#697BDA", "M56,56 L80,42 L80,70 L56,84 Z"),
]
for variant in ("foreground", "monochrome"):
    paths = [f'    <path android:fillColor="{color if variant == "foreground" else "#FFFFFF"}" android:pathData="{path}"/>' for color, path in FACES]
    (ROOT / f'app/res/drawable/ic_launcher_{variant}.xml').write_text(
        '<vector xmlns:android="http://schemas.android.com/apk/res/android" android:width="108dp" android:height="108dp" android:viewportWidth="108" android:viewportHeight="108">\n'
        + '\n'.join(paths) + '\n</vector>\n')
svg = '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 108 108">\n' + '\n'.join(
    f'  <path fill="{c}" d="{d}"/>' for c, d in FACES) + '\n</svg>\n'
(ROOT / 'assets/prismguest-logo.svg').write_text(svg)
