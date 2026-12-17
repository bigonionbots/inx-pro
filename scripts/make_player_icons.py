#!/usr/bin/env python3
"""Makes the audiobook player's icons (src/images/Player*.h) from Google's Material Icons font.

The font (MaterialIcons-Regular.ttf, Apache License 2.0) is not in the repository: get it from
https://github.com/google/material-design-icons/raw/master/font/MaterialIcons-Regular.ttf and pass
its path. Each glyph is drawn at 4x, scaled down and thresholded to 1 bit, and written in the
format of the other icons: rows of whole bytes, MSB first, 0 = ink.

    python3 scripts/make_player_icons.py ~/MaterialIcons-Regular.ttf
"""

import pathlib
import sys

from PIL import Image, ImageDraw, ImageFont

SIZE = 48
SCALE = 4

# Header name, Material Icons code point, what it is.
ICONS = [
    ("PlayerSkipPrevious", 0xE5DC, "first_page: the previous chapter"),
    ("PlayerSkipNext", 0xE5DD, "last_page: the next chapter"),
    ("PlayerReplay10", 0xE059, "replay_10: back 10 seconds"),
    ("PlayerForward30", 0xE057, "forward_30: forward 30 seconds"),
    ("PlayerChapters", 0xE241, "format_list_bulleted: the chapter list"),
    ("PlayerBookmark", 0xE867, "bookmark_border: bookmarks"),
    ("PlayerSpeaker", 0xE050, "volume_up: output, the speaker"),
    ("PlayerHeadphones", 0xF01F, "headphones: output, Bluetooth headphones"),
    ("PlayerSpeed", 0xE9E4, "speed: playback speed"),
    ("PlayerMore", 0xE5D4, "more_vert: the menu"),
    ("PlayerLock", 0xE897, "lock: listening mode"),
    ("PlayerSleep", 0xEF44, "bedtime: the sleep timer"),
    ("PlayerRepeat", 0xE040, "repeat: music, repeat off"),
    ("PlayerRepeatOn", 0xE9D6, "repeat_on: music, repeat the album or playlist"),
    ("PlayerRepeatOneOn", 0xE9D7, "repeat_one_on: music, repeat the track"),
    ("PlayerShuffle", 0xE043, "shuffle: music, shuffle off"),
    ("PlayerShuffleOn", 0xE9E1, "shuffle_on: music, shuffle"),
]


def render(font: ImageFont.FreeTypeFont, code: int) -> Image.Image:
    # Drawn on a larger canvas and centred on its ink: the font's metrics put the glyphs high.
    big = SIZE * SCALE
    canvas = Image.new("L", (big * 2, big * 2), 255)
    ImageDraw.Draw(canvas).text((big // 2, big // 2), chr(code), font=font, fill=0)
    box = Image.eval(canvas, lambda v: 255 - v).getbbox()
    if not box:
        raise SystemExit(f"glyph U+{code:04X} is empty in this font")
    ink = canvas.crop(box)
    image = Image.new("L", (big, big), 255)
    image.paste(ink, ((big - ink.width) // 2, (big - ink.height) // 2))
    return image.resize((SIZE, SIZE), Image.LANCZOS).point(lambda v: 0 if v < 140 else 255, "1")


def header(name: str, comment: str, image: Image.Image) -> str:
    stride = (SIZE + 7) // 8
    data = []
    for y in range(SIZE):
        for byte in range(stride):
            value = 0
            for bit in range(8):
                x = byte * 8 + bit
                white = x >= SIZE or image.getpixel((x, y)) != 0
                value |= (1 if white else 0) << (7 - bit)
            data.append(value)
    rows = [", ".join(f"0x{b:02x}" for b in data[i : i + 19]) for i in range(0, len(data), 19)]
    body = ",\n    ".join(rows)
    return (
        "#pragma once\n#include <cstdint>\n\n"
        f"// {SIZE}x{SIZE}, 1 bit per pixel, MSB first, 0 = ink. Material Icons {comment}\n"
        "// (Apache License 2.0); made by scripts/make_player_icons.py.\n"
        f"static const uint8_t {name}[] = {{\n    {body}}};\n"
    )


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    font = ImageFont.truetype(sys.argv[1], SIZE * SCALE)
    out = pathlib.Path(__file__).resolve().parent.parent / "src" / "images"
    for name, code, comment in ICONS:
        (out / f"{name}.h").write_text(header(name, comment, render(font, code)))
        print(f"{name}.h")


if __name__ == "__main__":
    main()
