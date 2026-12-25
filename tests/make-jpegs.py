#!/usr/bin/env python3
# Makes JPEG files of all kinds: make-jpegs.py FOLDER. Needs Pillow.
# SPDX-License-Identifier: AGPL-3.0-or-later
import os
import random
import struct
import sys

from PIL import Image, ImageDraw

if len(sys.argv) != 2 or sys.argv[1].startswith("-"):
    sys.exit("usage: make-jpegs.py FOLDER")
top = sys.argv[1]
for name in ("good", "odd", "broken"):
    os.makedirs(os.path.join(top, name))
r = random.Random(1)
noise = Image.effect_noise((640, 480), 12)
picture = Image.merge("RGB", [Image.blend(Image.linear_gradient("L").resize((640, 480)).rotate(a),
                                          noise, 0.12) for a in (0, 90, 200)])
ImageDraw.Draw(picture).ellipse((200, 100, 420, 320), fill=(250, 210, 60))


def save(name, image=picture, folder="good", **options):
    image.save(os.path.join(top, folder, name), "JPEG", **options)


def write(name, data, folder="good"):
    with open(os.path.join(top, folder, name), "wb") as f:
        f.write(data)


for number, name in enumerate(("444", "422", "420")):
    save(f"sub{name}.jpg", quality=90, subsampling=number)
save("progressive.jpg", quality=90, progressive=True)
save("optimised.jpg", quality=75, optimize=True)
save("gray.jpg", picture.convert("L"), quality=90)
save("restarts.jpg", quality=90, restart_marker_blocks=8)
save("odd-size.jpeg", picture.crop((0, 0, 637, 473)), quality=88)
save("CAMERA.JPG", quality=98)
exif = Image.Exif()
exif[0x0112], exif[0x010f] = 6, "Camera"
save("exif.jpg", quality=90, exif=exif, comment=b"a comment", dpi=(300, 300))

with open(os.path.join(top, "good", "sub420.jpg"), "rb") as f:
    usual = f.read()
write("trailing.jpg", usual + b"something behind the end " * 40)
write("motion-photo.jpg", usual + b"\0\0\0\x18ftypmp42" + r.randbytes(20000))
write("unknown-segment.jpg", usual[:2] + b"\xff\xe5" + struct.pack(">H", 5002) + r.randbytes(5000)
      + usual[2:])

save("cmyk.jpg", picture.convert("CMYK"), "odd", quality=90)
write("no-picture.jpg", b"just a text", "odd")
write("empty.jpg", b"", "odd")
picture.save(os.path.join(top, "odd", "png-in-fact.jpg"), "PNG")
write("cut-off.jpg", usual[:len(usual) // 2], "odd")
write("long-film.jpg", usual + b"\0\0\0\x18ftypmp42" + r.randbytes(4300000), "odd")


def described(change, name):
    """The same file, with something else in the segment that describes the picture"""
    data = bytearray(usual)
    at = data.index(b"\xff\xc0")
    change(data, at)
    write(name, bytes(data), "odd")


def sampled_4_1_1(data, at):
    data[at + 11] = 0x41


def rgb(data, at):
    data[at + 10], data[at + 13], data[at + 16] = b"RGB"


def huge(data, at):
    data[at + 5:at + 9] = b"\xf0\x00\xf0\x00"


described(sampled_4_1_1, "sampled-4-1-1.jpg")
described(rgb, "rgb-with-coarse-colours.jpg")
described(huge, "huge.jpg")
write("damaged.jpg", usual[:len(usual) // 2] + b"\xff\xd9", "broken")
