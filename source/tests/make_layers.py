"""Generate tiny PSD/PSB layer records in CTest's working directory."""

from pathlib import Path
from struct import pack
from zlib import compress


def number(n, width=4):
    return n.to_bytes(width, "big")


def counted(data, width=4):
    return number(len(data), width) + data


def tag(key, data):
    return b"8BIM" + key.encode() + counted(data) + bytes(len(data) % 2)


def rectangle(x, y, w, h):
    return pack(">iiii", y, x, y + h, x + w)


def channel(data, w, h):
    rows = [data[i*w:(i+1)*w] for i in range(h)]
    if compression == 0:
        return data
    if compression == 1:  # One literal PackBits run per row.
        return number(w + 1, 2 * version) * h + b"".join(bytes([w - 1]) + row for row in rows)
    if compression == 3:
        data = bytes((b - a) % 256 for row in rows for a, b in zip(b"\0" + row, row))
    return compress(data)


def layer(name, rgb=None, rect=(0, 0, 4, 2), *, hidden=False, opacity=255, blend="norm", clip=False,
          mask=None, group=0, extra=b"", legacy=False, broken=False, flags=0, mask_flags=0):
    _, _, w, h = rect
    planes = []
    for i, value in enumerate(rgb or ()):
        data = bytes([value]) * (w * h) if isinstance(value, int) else value
        planes.append((i if i < 3 else -1, data, w, h))
    mask_data = b""
    if mask:
        x, y, mw, mh, data = mask
        mask_data = rectangle(x, y, mw, mh) + bytes([0, mask_flags, 0, 0])
        planes.append((-2, data, mw, mh))

    header = rectangle(*rect) + number(len(planes), 2)
    body = b""
    for index, data, width, height in planes:
        assert len(data) == width * height
        payload = number(compression, 2) + (b"\0" if broken else channel(data, width, height))
        header += pack(">h", index) + number(len(payload), 4 * version)
        body += payload

    header += b"8BIM" + blend.encode() + bytes([opacity, clip, flags | 2 * hidden, 0])
    label = counted(name.encode("ascii", errors="replace"), 1)
    label += bytes(-len(label) % 4)
    if not legacy:
        unicode_name = name.encode("utf-16be")
        label += tag("luni", number(len(unicode_name) // 2) + unicode_name)
    if group:
        extra += tag("lsct", number(group) + b"8BIM" + blend.encode())
    return header + counted(counted(mask_data) + number(0) + label + extra), body


def write(name, layers, width=4, height=2, bits=8):
    info = pack(">h", len(layers)) + b"".join(h for h, _ in layers) + b"".join(d for _, d in layers)
    info += bytes(len(info) % 2)
    header = pack(">4sH6xHIIHHII", b"8BPS", version, 3, height, width, bits, 3, 0, 0)
    records = counted(counted(info, 4 * version) + number(0), 4 * version)
    # No full-size composite is needed for the canvas-limit case.
    merged = bytes(width * height * 3) if width * height < 10000 else b""
    Path(name + ".psd").write_bytes(header + records + b"\0\0" + merged)


def start(name, **options):
    return layer(name, group=1, rect=(0, 0, 0, 0), **options)


def end():
    return layer("</Layer group>", group=3, rect=(0, 0, 0, 0))


alpha = bytes([128, 64, 0, 255] * 2)
rgba = (240, 20, 35, alpha)
vector = tag("vmsk", number(3) + number(0) + bytes(26))
solid = tag("SoCo", number(16) + bytes(16)) + vector
gradient = tag("GdFl", number(16) + bytes(16)) + vector + tag("vogk", number(1) + number(16))
for version in (1, 2):
    for compression in range(4):
        suffix = f"v{version}c{compression}"
        # PSD records are in reverse display order.
        write(suffix, [
            layer("Backdrop", (0, 0, 255), legacy=True),
            end(),
            layer("Base", (255, 0, 0, bytes([255, 128, 0, 255] * 2))),
            layer("Clip", (0, 255, 0, 255), (1, 0, 3, 2), clip=True),
            end(),
            layer("Masked", (240, 20, 40), mask=(0, 0, 3, 2, bytes([255, 0, 127, 128, 1, 0]))),
            start("Inside", hidden=True, blend="pass"),
            start("组👓", opacity=128),
            layer("隐藏画笔", (10, 20, 30), (-1, 1, 3, 3), hidden=True),
            layer("Adjustment", (99, 99, 99), extra=tag("levl", bytes(16))),
        ])
        write("shape-" + suffix, [
            layer("Solid", rgba, flags=24, extra=solid),
            layer("Gradient", rgba, flags=24, extra=gradient, mask=(0, 0, 4, 2, alpha), mask_flags=8, hidden=True),
        ])

version, compression = 1, 0
write("nogroup", [])
write("groupend", [end()])
write("groupstart", [start("Unmatched")])
write("16", [layer("Large", (1, 2, 3))], bits=16)
write("noname", [layer("", (0, 0, 0))])
write("badname", [layer("oldname", (1, 2, 3), legacy=True, extra=tag("luni", number(99) + b"\0a"))])
write("xlarge", [layer("Large", (30, 70, 110))], 21001, 6554)
write("excess", [layer("blank", rect=(0, 0, 0, 0))] * 2049)
write("deep", [end()] * 65 + [start("deep")] * 65)
write("blend", [layer("gray", (110, 140, 190)), layer("mul", (25, 179, 230), blend="mul "),
                layer("scr", (190, 128, 100), blend="scrn")])
write("badchannel", [layer("red", (140, 0, 0), broken=True)])
write("empty", [layer("empty", rect=(0, 0, 0, 0))])
write("orphan", [layer("orphan", (140, 0, 0), clip=True), layer("normal", (40, 20, 0))])
write("mixed", [layer("base", (140, 0, 0)), layer("badclip", (10, 10, 10), clip=True, extra=tag("levl", b"")),
                layer("topclip", (0, 255, 0), clip=True)])
write("pass", [layer("gray", (20, 70, 130)), end(), layer("mul", (50, 120, 230), blend="mul "),
               start("faded", opacity=128, blend="pass")])
write("hidden", [end(), layer("invisible", (64, 0, 240), hidden=True), start("off group", hidden=True)])
write("lnk", [layer("smart", (120, 90, 3), extra=tag("lnk2", b"abcd"))])

version = 2
write("lnk2", [layer("smart", (120, 90, 3), extra=b"8BIMlnk2" + counted(b"abcd", 8))])
write("lnk64", [layer("smart", (120, 90, 3), extra=b"8B64lnk2" + counted(b"abcd", 8))])
write("pxsd", [layer("normal", (10, 20, 30)), layer("unknown", (120, 90, 3), extra=b"8BIMPxSD" + counted(b"abcd", 8))])
compression = 1
write("shape-skip", [
    layer("Background", (10, 20, 30)),
    layer("Different mask", rgba, flags=24, extra=solid, mask=(0, 0, 4, 2, bytes([127]) * 8), mask_flags=8),
    layer("Offset mask", rgba, flags=24, extra=solid, mask=(1, 0, 4, 2, alpha), mask_flags=8),
    layer("User mask", rgba, flags=24, extra=solid, mask=(0, 0, 4, 2, alpha)),
    layer("Missing alpha", rgba[:3], flags=24, extra=solid),
    layer("Layer effects", rgba, flags=24, extra=solid + tag("lfx2", bytes(12))),
    layer("Unrecognized fill", rgba, flags=24, extra=vector),
    layer("Missing vector path", rgba, flags=24, extra=tag("SoCo", number(16))),
    layer("Modified vector mask", rgba, flags=24, extra=tag("SoCo", number(16)) + tag("vmsk", number(3) + number(2))),
    layer("Non-shape", rgba, mask=(0, 0, 4, 2, alpha), mask_flags=8),
])
