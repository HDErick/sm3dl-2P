"""Build the player picker artwork using the local dump's file-select resources."""
import argparse
from pathlib import Path

from revive_prompt import (ACCESS_READ, blend_icon, decompress_yaz0, font_character,
                           mmap, narc_file, romfs_file, tiled_index, unpack_from)


WIDTH, HEIGHT = 320, 240
BUTTON_X, BUTTON_W, BUTTON_H = 24, 272, 64
BUTTON_ROWS = (57, 127)


def texture(archive, name, dark, light):
    data = narc_file(archive, name.encode('ascii') + b'.bclim')
    width, height, fmt = unpack_from('<HHB', data, len(data) - 12)
    if data[-40:-36] != b'CLIM' or fmt not in (2, 12, 13):
        raise ValueError(f'unexpected file-select texture {name}')
    image = []
    for y in range(height):
        line = []
        for x in range(width):
            i = tiled_index(x, y, width)
            if fmt == 2:
                value = 17 * (data[i] >> 4)
                alpha = 17 * (data[i] & 15)
            else:
                value = 17 * ((data[i // 2] >> (4 * (i % 2))) & 15)
                if fmt == 13:
                    value, alpha = 255, value
                else:
                    alpha = 255
            line.append(tint(value, alpha, dark, light))
        image.append(line)
    return image


def tint(value, alpha, dark, light):
    return tuple(a + (b - a) * value // 255 for a, b in zip(dark, light)) + (alpha,)


def draw_text(canvas, text, font, size, center, top, dark, light):
    glyphs = [font_character(font, char) for char in text]
    cell_w = len(glyphs[0][0][0])
    scale = size / cell_w
    x = center - round(sum(glyph[3] for glyph in glyphs) * scale / 2)
    for glyph, left, drawn, advance in glyphs:
        width = min(drawn, cell_w)
        image = [[tint(row[px][0], row[px][3], dark, light)
                  for px in range(width)] for row in glyph]
        if width:
            h, w = round(len(image) * scale), max(1, round(width * scale))
            image = [[image[y * len(image) // h][col * width // w] for col in range(w)]
                     for y in range(h)]
            blend_icon(canvas, image, round(x + left * scale), top)
        x += advance * scale


def button_body(image, width, height):
    """Stretch the middle and mirror the two native rounded end caps."""
    cap = len(image[0])
    return [[image[y * len(image) // height][min(i, width - 1 - i, cap - 1)]
             for i in range(width)] for y in range(height)]


def picker_image(romfs_path):
    with romfs_path.open('rb') as handle, mmap(handle.fileno(), 0, access=ACCESS_READ) as romfs:
        fonts = decompress_yaz0(romfs_file(romfs, 'LocalizedData/UsEnglish/LayoutData/Font.szs'))
        layout = decompress_yaz0(romfs_file(romfs, 'LayoutData/FileSelect.szs'))
    mario = narc_file(fonts, b'MarioFont32.bcfnt')
    message = narc_file(fonts, b'MessageFont14.bcfnt')
    paper = texture(layout, 'MyBGBase', (220, 220, 220), (255, 255, 255))
    canvas = [[paper[y % 8][x % 8] for x in range(WIDTH)] for y in range(HEIGHT)]
    gold = texture(layout, 'MyButton16x64', (180, 95, 0), (255, 196, 0))
    # The file buttons use a bright upper bevel and a narrower highlight at the bottom.
    gold = [[(r, min(255, g + max(0, 35 - 3 * y, 3 * (y - 48))), b, a)
             for r, g, b, a in row] for y, row in enumerate(gold)]
    shadow = texture(layout, 'MyButtonBasicShadow16x64', (220, 140, 0), (220, 140, 0))
    shadow = [[p[:3] + (p[3] * 132 // 255,) for p in row] for row in shadow]
    bar = texture(layout, 'MyFIleSelectGuideBase', (255, 190, 0), (255, 225, 0))
    blend_icon(canvas, [[bar[y * len(bar) // 37][x % 8] for x in range(WIDTH)] for y in range(37)], 0, 203)
    for text, top in zip(('1 PLAYER', '2 PLAYERS'), BUTTON_ROWS):
        blend_icon(canvas, button_body(shadow, BUTTON_W, BUTTON_H), BUTTON_X, top + 2)
        blend_icon(canvas, button_body(gold, BUTTON_W, BUTTON_H), BUTTON_X, top)
        draw_text(canvas, text, mario, 28, 160, top + 19, (255, 200, 0), (220, 220, 220))
        draw_text(canvas, text, mario, 28, 160, top + 17, (100, 0, 0), (255, 255, 255))
    draw_text(canvas, 'SELECT PLAYERS', mario, 24, 160, 19, (100, 0, 0), (255, 255, 255))
    draw_text(canvas, 'A Confirm     B Back', message, 16, 160, 214, (120, 20, 0), (120, 20, 0))
    return canvas


def write_picker_art(romfs_path, header):
    pixels = picker_image(romfs_path)
    lines = ['/* Player picker artwork generated from the local game dump. */\n',
             f'#define PICKER_BUTTON_X {BUTTON_X}\n#define PICKER_BUTTON_W {BUTTON_W}\n',
             f'#define PICKER_BUTTON_H {BUTTON_H}\n',
             f'static const unsigned picker_button_y[2] = {{{BUTTON_ROWS[0]}, {BUTTON_ROWS[1]}}};\n',
             f'static const unsigned short picker_art[{HEIGHT}][{WIDTH}] = {{\n']
    for row in pixels:
        lines.append('    {' + ','.join(f'0x{((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3):04x}'
                                        for r, g, b, _ in row) + '},\n')
    lines.append('};\n')
    text = ''.join(lines)
    if header.is_file() and header.read_text(encoding='ascii') == text:
        return
    temporary = header.with_suffix('.tmp')
    temporary.write_text(text, encoding='ascii')
    temporary.replace(header)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('romfs', type=Path)
    parser.add_argument('header', type=Path)
    args = parser.parse_args()
    write_picker_art(args.romfs, args.header)
