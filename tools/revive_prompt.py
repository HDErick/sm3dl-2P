"""Read the revive prompt artwork from the game's own layout resources."""
from mmap import ACCESS_READ, mmap
from struct import unpack_from


def romfs_file(romfs, path):
    level = 0x1000
    _, _, _, directories, _, _, _, files, _, contents = unpack_from('<10I', romfs, level)
    directory = 0
    *folders, filename = path.split('/')
    for folder in folders:
        child, = unpack_from('<I', romfs, level + directories + directory + 8)
        while child != 0xFFFFFFFF:
            entry = level + directories + child
            length, = unpack_from('<I', romfs, entry + 20)
            if romfs[entry + 24:entry + 24 + length].decode('utf-16-le') == folder:
                directory = child
                break
            child, = unpack_from('<I', romfs, entry + 4)
        else:
            raise ValueError(f'missing RomFS folder {folder}')
    file, = unpack_from('<I', romfs, level + directories + directory + 12)
    while file != 0xFFFFFFFF:
        entry = level + files + file
        _, file, position, size, _, length = unpack_from('<IIQQII', romfs, entry)
        if romfs[entry + 32:entry + 32 + length].decode('utf-16-le') == filename:
            start = level + contents + position
            return romfs[start:start + size]
    raise ValueError(f'missing RomFS file {path}')


def decompress_yaz0(data):
    if data[:4] != b'Yaz0':
        return data
    size, = unpack_from('>I', data, 4)
    output = bytearray()
    offset = 16
    while len(output) < size:
        flags = data[offset]
        offset += 1
        for bit in range(7, -1, -1):
            if len(output) >= size:
                break
            if flags & (1 << bit):
                output.append(data[offset])
                offset += 1
                continue
            hi, lo = data[offset:offset + 2]
            offset += 2
            back = ((hi & 15) << 8 | lo) + 1
            length = (hi >> 4) + 2
            if length == 2:
                length = data[offset] + 18
                offset += 1
            for _ in range(length):
                output.append(output[-back])
    return output


def narc_file(data, filename):
    if data[:4] != b'NARC':
        raise ValueError('expected a NARC layout archive')
    names = 0x10 + unpack_from('<I', data, 0x14)[0]
    data_start = names + unpack_from('<I', data, names + 4)[0] + 8
    table = names + 8
    count, = unpack_from('<H', data, table + 6)
    for directory in range(count):
        offset, index, _ = unpack_from('<IHH', data, table + directory * 8)
        position = table + offset
        while data[position]:
            length = data[position] & 0x7F
            name = data[position + 1:position + 1 + length]
            is_directory = bool(data[position] & 0x80)
            position += 1 + length
            if is_directory:
                position += 2
                continue
            if name == filename:
                start, end = unpack_from('<II', data, 0x1C + index * 8)
                return data[data_start + start:data_start + end]
            index += 1
    raise ValueError(f'missing layout resource {filename.decode()}')


def tiled_index(x, y, width):
    tile = (x // 8) + (y // 8) * (width // 8)
    pixel = sum(((x >> bit) & 1) << (2 * bit) | ((y >> bit) & 1) << (2 * bit + 1)
                for bit in range(3))
    return tile * 64 + pixel


def font_character(font, char):
    info = 20
    tglp, widths, cmap = (offset - 8 for offset in unpack_from('<III', font, info + 16))
    cell_w, cell_h = font[tglp + 8:tglp + 10]
    sheet_size, _, fmt, columns, rows, sheet_w, _, pixels = unpack_from('<I6HI', font, tglp + 12)
    code = ord(char)
    index = 0xFFFF
    while cmap >= 0 and index == 0xFFFF:
        first, last, method, _, following = unpack_from('<4HI', font, cmap + 8)
        start = cmap + 20
        if first <= code <= last:
            if method == 0:
                index = unpack_from('<H', font, start)[0] + code - first
            elif method == 1:
                index = unpack_from('<H', font, start + 2 * (code - first))[0]
            elif method == 2:
                count, = unpack_from('<H', font, start)
                pairs = dict(unpack_from('<HH', font, start + 2 + 4 * i) for i in range(count))
                index = pairs.get(code, 0xFFFF)
        cmap = following - 8
    if index == 0xFFFF:
        raise ValueError(f'could not find glyph {char!r}')
    if fmt not in (4, 9, 11):
        raise ValueError(f'unexpected font texture format {fmt}')
    sheet, cell = divmod(index, columns * rows)
    row, column = divmod(cell, columns)
    left = column * (cell_w + 1) + 1
    top = row * (cell_h + 1) + 1
    image = []
    for y in range(top, top + cell_h):
        line = []
        for x in range(left, left + cell_w):
            address = tiled_index(x, y, sheet_w)
            base = pixels + sheet * sheet_size
            if fmt == 4:
                rgba, = unpack_from('<H', font, base + 2 * address)
                color = tuple(17 * ((rgba >> shift) & 15) for shift in (12, 8, 4, 0))
            elif fmt == 9:
                value = font[base + address]
                color = (17 * (value >> 4),) * 3 + (17 * (value & 15),)
            else:
                value = font[base + address // 2] >> (4 * (address % 2))
                color = (255, 255, 255, 17 * (value & 15))
            line.append(color)
        image.append(line)
    while widths >= 0:
        first, last, following = unpack_from('<HHI', font, widths + 8)
        if first <= index <= last:
            left, drawn, advance = unpack_from('<bBb', font, widths + 16 + 3 * (index - first))
            return image, left, drawn, advance
        widths = following - 8
    raise ValueError(f'could not find width for glyph {char!r}')


def font_glyph(font, char):
    return font_character(font, char)[0]


def guide_mask(texture):
    width, height, fmt = unpack_from('<HHB', texture, len(texture) - 12)
    if texture[-40:-36] != b'CLIM' or fmt != 13:  # layout A4
        raise ValueError('expected an A4 guide texture')
    rows = []
    for y in range(height):
        line = []
        for x in range(width):
            i = tiled_index(x, y, width)
            line.append(17 * ((texture[i // 2] >> (4 * (i % 2))) & 15))
        rows.append(line)
    return rows


def load_art(romfs_path):
    with romfs_path.open('rb') as romfs_file_handle, mmap(romfs_file_handle.fileno(), 0, access=ACCESS_READ) as romfs:
        fonts = decompress_yaz0(romfs_file(romfs, 'LocalizedData/UsEnglish/LayoutData/Font.szs'))
        guide = decompress_yaz0(romfs_file(romfs, 'LayoutData/GuideAButton.szs'))
    picture_font = narc_file(fonts, b'PictureFont20.bcfnt')
    faces = [font_glyph(picture_font, char) for char in 'ST']
    button = guide_mask(narc_file(guide, b'MyGuideAButton.bclim'))
    return faces, [[(255, 255, 255, a) for a in row] for row in button]


def fit_icon(image, height):
    opaque = [(x, y) for y, row in enumerate(image) for x, color in enumerate(row) if color[3]]
    left = min(x for x, _ in opaque)
    top = min(y for _, y in opaque)
    source_w = max(x for x, _ in opaque) - left + 1
    source_h = max(y for _, y in opaque) - top + 1
    width = max(1, round(height * source_w / source_h))
    return [[image[top + y * source_h // height][left + x * source_w // width]
             for x in range(width)] for y in range(height)]


def blend_icon(canvas, image, left, top):
    for y, row in enumerate(image):
        for x, (r, g, b, a) in enumerate(row):
            br, bg, bb, ba = canvas[top + y][left + x]
            below = ba * (255 - a) // 255
            total = a + below
            if total:
                canvas[top + y][left + x] = ((r * a + br * below) // total,
                                            (g * a + bg * below) // total,
                                            (b * a + bb * below) // total, total)


def append_sprite(output, image):
    output.append('  {\n')
    for row in image:
        output.append('    {' + ', '.join('{' + ','.join(map(str, color)) + '}' for color in row) + '},\n')
    output.append('  },\n')


def write_revive_art(romfs_path, header):
    source_faces, button = load_art(romfs_path)
    faces = [fit_icon(face, 16) for face in source_faces]
    button = fit_icon(button, 14)
    face_w = max(len(face[0]) for face in faces)
    width, height = face_w + len(button[0]) + 10, 22
    output = ['/* Revive icons extracted from the local game dump by revive_prompt.py. */\n',
              f'#define REVIVE_ART_WIDTH {width}\n#define REVIVE_ART_HEIGHT {height}\n',
              'static const unsigned char revive_art[2][REVIVE_ART_HEIGHT][REVIVE_ART_WIDTH][4] = {\n']
    for face in faces:
        badge = [[(18, 21, 24, 212) if
                  (x - min(max(x, 4), width - 5)) ** 2 + (y - min(max(y, 4), height - 5)) ** 2 <= 16
                  else (0, 0, 0, 0) for x in range(width)] for y in range(height)]
        for image, left in ((face, 3), (button, face_w + 6)):
            blend_icon(badge, image, left, (height - len(image)) // 2)
        append_sprite(output, badge)
    output.append('};\n')
    size = max(22, max(len(face[0]) for face in faces) + 6)
    center = (size - 1) / 2
    output.append(f'#define PORTAL_FACE_SIZE {size}\n')
    output.append('static const unsigned char portal_face_art[2][PORTAL_FACE_SIZE][PORTAL_FACE_SIZE][4] = {\n')
    for face in faces:
        badge = [[(18, 21, 24, 232) if (x - center) ** 2 + (y - center) ** 2 < center ** 2
                  else (0, 0, 0, 0) for x in range(size)] for y in range(size)]
        blend_icon(badge, face, (size - len(face[0])) // 2, (size - len(face)) // 2)
        append_sprite(output, badge)
    output.append('};\n')
    text = ''.join(output)
    if header.is_file() and header.read_text(encoding='ascii') == text:
        return
    temporary = header.with_suffix('.tmp')
    temporary.write_text(text, encoding='ascii')
    temporary.replace(header)
