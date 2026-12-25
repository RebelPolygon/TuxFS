#!/usr/bin/env python3
"""Draws TuxFS's symbolic icons and rasterises them into data/icons/NxN/.

GTK recolours a file called NAME-symbolic.symbolic.png by its alpha channel. As
PNGs the icons need neither an icon theme nor an SVG loader at run time. Only
needed after changing an icon; the results are part of the source.
Requires rsvg-convert."""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
SIZES = (16, 24, 32, 48, 64, 128)

FILE = "M4 1.75h5.2l3.55 3.55v7.95a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1V2.75a1 1 0 0 1 1-1z M9 2v3.5h3.5"
FOLDER = "M1.75 4.25a1 1 0 0 1 1-1h3.1l1.65 1.75h5.75a1 1 0 0 1 1 1v6.25a1 1 0 0 1-1 1H2.75a1 1 0 0 1-1-1z"
LOCK = "M4.25 7h7.5a1.25 1.25 0 0 1 1.25 1.25v4.5a1.25 1.25 0 0 1-1.25 1.25h-7.5a1.25 1.25 0 0 1-1.25-1.25v-4.5a1.25 1.25 0 0 1 1.25-1.25z"
LENS = "M2.5 7a4.5 4.5 0 1 0 9 0a4.5 4.5 0 1 0-9 0z M10.3 10.3L14 14"
SPEAKER = "M2 6.25h2.4L8 3.25v9.5L4.4 9.75H2z"
TRAY = "M2.5 10.25v2.25a1 1 0 0 0 1 1h9a1 1 0 0 0 1-1v-2.25"
REPEAT = "M3 7V6a1.9 1.9 0 0 1 1.9-1.9H12.4 M10.4 2l2.1 2.1-2.1 2.1 M13 9v1a1.9 1.9 0 0 1-1.9 1.9H3.6 M5.6 14l-2.1-2.1 2.1-2.1"

def dot(x, y, r=0.95):
    return f"M{x-r} {y}a{r} {r} 0 1 0 {2*r} 0a{r} {r} 0 1 0 {-2*r} 0z"

def ring(x, y, r):
    return dot(x, y, r)

# name: (stroked paths, filled paths)
ICONS = {
    "lock": (LOCK + " M5 7V5a3 3 0 0 1 6 0v2", dot(8, 10.5)),
    "unlock": (LOCK + " M5 7V4.6a2.9 2.9 0 0 1 5.6-1", dot(8, 10.5)),
    "folder": (FOLDER, ""),
    "file": (FILE, ""),
    "text": (FILE + " M5.4 8h5 M5.4 10.9h5", ""),
    "pdf": (FILE + " M5.6 11.6c1.7-.7 2.5-2.3 2.4-4.2 .2 1.9 1.1 3 2.7 3.1-1.8-.1-3.6.3-5.1 1.1z", ""),
    "image": ("M3 2.75h10a1.25 1.25 0 0 1 1.25 1.25v8a1.25 1.25 0 0 1-1.25 1.25H3A1.25 1.25 0 0 1 1.75 12V4A1.25 1.25 0 0 1 3 2.75z "
              "M2.2 12.2l3.7-3.7 2.2 2.2 2.6-2.9 3.2 3.4", dot(5.4, 5.9, 1.05)),
    "video": ("M3 3.75h6.5a1.25 1.25 0 0 1 1.25 1.25v6a1.25 1.25 0 0 1-1.25 1.25H3A1.25 1.25 0 0 1 1.75 11V5A1.25 1.25 0 0 1 3 3.75z "
              "M10.75 7.2l3.5-2.2v6l-3.5-2.2", ""),
    "audio": (ring(4.4, 12, 1.9) + " " + ring(11.7, 10.5, 1.9) + " M6.3 12V3.7l7.3-1.6v8.4", ""),
    "archive": ("M2.5 2.5h11a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-.5.5h-11A.5.5 0 0 1 2 5V3a.5.5 0 0 1 .5-.5z "
                "M3 5.5v7a1 1 0 0 0 1 1h8a1 1 0 0 0 1-1v-7 M6.4 8.25h3.2", ""),
    "link": (FILE + " M5.6 11.4c.2-2 1.4-2.9 4.2-2.9 M8.4 6.9l1.7 1.6-1.7 1.6", ""),
    "add": ("M8 3v10 M3 8h10", ""),
    "search": (LENS, ""),
    "zoom-in": (LENS + " M7 5v4 M5 7h4", ""),
    "zoom-out": (LENS + " M5 7h4", ""),
    "grid": ("M2.5 2.5h4v4h-4z M9.5 2.5h4v4h-4z M2.5 9.5h4v4h-4z M9.5 9.5h4v4h-4z", ""),
    "list": ("M5.5 4h8 M5.5 8h8 M5.5 12h8", dot(2.6, 4) + dot(2.6, 8) + dot(2.6, 12)),
    "back": ("M10 3L5 8l5 5", ""),
    "forward": ("M6 3l5 5-5 5", ""),
    "down": ("M8 3v9.5 M3.75 8.5L8 12.75l4.25-4.25", ""),
    "up": ("M8 13V3.5 M3.75 7.5L8 3.25l4.25 4.25", ""),
    "sidebar": ("M3 2.75h10A1.25 1.25 0 0 1 14.25 4v8A1.25 1.25 0 0 1 13 13.25H3A1.25 1.25 0 0 1 1.75 12V4A1.25 1.25 0 0 1 3 2.75z "
                "M6.25 2.75v10.5", ""),
    "menu": ("", dot(8, 3, 1.3) + dot(8, 8, 1.3) + dot(8, 13, 1.3)),
    "close": ("M4 4l8 8 M12 4l-8 8", ""),
    "check": ("M3 8.5l3.4 3.4L13 4.6", ""),
    "delete": ("M2.5 4.25h11 M6 4V2.5h4V4 M3.8 4.5l.6 8.3a1 1 0 0 0 1 .95h5.2a1 1 0 0 0 1-.95l.6-8.3 M6.7 7v4 M9.3 7v4", ""),
    "key": (ring(5, 11, 2.9) + " M7.1 8.9L13.5 2.5 M11.2 4.8l2 2 M9 7l1.6 1.6", ""),
    "mount": ("M3 8.5h10a1.25 1.25 0 0 1 1.25 1.25v2.5a1.25 1.25 0 0 1-1.25 1.25H3a1.25 1.25 0 0 1-1.25-1.25v-2.5A1.25 1.25 0 0 1 3 8.5z "
              "M2.6 8.5l1.7-5.2a1 1 0 0 1 .95-.7h5.5a1 1 0 0 1 .95.7l1.7 5.2", dot(11.4, 11)),
    "settings": ("M2.5 4.5h5.9 M12 4.5h1.5 M2.5 11.5h1.6 M7.6 11.5h5.9 " + ring(10.2, 4.5, 1.75) + " " + ring(5.8, 11.5, 1.75), ""),
    "play": ("M4.75 3.2v9.6L12.6 8z", "M4.75 3.2v9.6L12.6 8z"),
    "pause": ("", "M3.8 2.8h3v10.4h-3z M9.2 2.8h3v10.4h-3z"),
    "previous": ("M4 3.5v9", "M13 3v10L5.5 8z"),
    "next": ("M12 3.5v9", "M3 3v10L10.5 8z"),
    "volume": (SPEAKER + " M10.3 5.9a3 3 0 0 1 0 4.2 M12.2 4a5.7 5.7 0 0 1 0 8", ""),
    "mute": (SPEAKER + " M10.6 6.2l3.5 3.6 M14.1 6.2l-3.5 3.6", ""),
    "fullscreen": ("M2.5 6V2.5H6 M10 2.5h3.5V6 M13.5 10v3.5H10 M6 13.5H2.5V10", ""),
    "rotate-left": ("M2.75 2.75V6h3.3 M3 6a5.4 5.4 0 1 1-.3 3.2", ""),
    "rotate-right": ("M13.25 2.75V6h-3.3 M13 6a5.4 5.4 0 1 0 .3 3.2", ""),
    "slideshow": ("M3 2.75h10A1.25 1.25 0 0 1 14.25 4v6A1.25 1.25 0 0 1 13 11.25H3A1.25 1.25 0 0 1 1.75 10V4A1.25 1.25 0 0 1 3 2.75z "
                  "M5 13.75h6", "M6.5 4.8v4.4L10.2 7z"),
    "save": ("M3.5 2.5h7l3 3v7a1 1 0 0 1-1 1h-9a1 1 0 0 1-1-1v-9a1 1 0 0 1 1-1z M5 2.75v3h4.75v-3 M4.9 13.25V9.5h6.2v3.75", ""),
    "wrap": ("M2.5 3.75h11 M2.5 8h8.75a2.2 2.2 0 0 1 0 4.4H7.6 M9.4 10.5l-1.9 1.9 1.9 1.9 M2.5 12.4h2", ""),
    "warning": ("M8 2.25l6.1 10.9H1.9z M8 6.4v3.2", dot(8, 11.4, 0.85)),
    "repeat": (REPEAT, ""),
    "repeat-one": (REPEAT + " M7.4 7.2l1-.6v3", ""),
    "fit": ("M2.5 5.5v-3h3 M10.5 2.5h3v3 M13.5 10.5v3h-3 M5.5 13.5h-3v-3 M5.5 5.5h5v5h-5z", ""),
}

# These point the other way where text runs from right to left. GTK takes the file with
# "-rtl" in its name then.
MIRRORED = ("back", "forward", "sidebar")

def svg(name, mirrored):
    stroke, fill = ICONS[name]
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" viewBox="0 0 16 16">'
            f'<g{" transform='translate(16 0) scale(-1 1)'" if mirrored else ""}>'
            f'<path d="{fill or "M0 0"}" fill="#000"/>'
            f'<path d="{stroke or "M0 0"}" fill="none" stroke="#000" stroke-width="1.5" '
            f'stroke-linecap="round" stroke-linejoin="round"/></g></svg>')

if __name__ == "__main__":
    wanted = [(n, False) for n in ICONS] + [(n, True) for n in MIRRORED]
    for size in SIZES:
        folder = f"{HERE}/{size}x{size}"
        os.makedirs(folder, exist_ok=True)
        before, now = set(os.listdir(folder)), set()
        for name, mirrored in wanted:
            file = f"tuxfs-{name}-symbolic{'-rtl' if mirrored else ''}.symbolic.png"
            subprocess.run(["rsvg-convert", "-w", str(size), "-h", str(size), "-o", f"{folder}/{file}"],
                           input=svg(name, mirrored).encode(), check=True)
            now.add(file)
        for file in before - now:           # of icons that are not defined any more
            if file.startswith("tuxfs-") and file.endswith("-symbolic.symbolic.png"):
                os.remove(f"{folder}/{file}")
    print(len(ICONS), "icons")
