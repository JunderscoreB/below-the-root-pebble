#!/usr/bin/env python3
"""
Pack extracted Below the Root (1984 DOS) binary assets into compact Pebble raw
resources under resources/data/ for streaming via resource_load_byte_range().
"""
import os
import re
import struct

ROOT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REF_DIR = os.environ.get(
    "BTR_REF_DIR",
    os.path.abspath(os.path.join(ROOT_DIR, "..", "..", "below-the-root-private", "reference", "BTROOT")),
)
OUT_DIR = os.path.join(ROOT_DIR, "resources", "data")
DS_BASE = 0x07E20


def _title_word(w: str) -> str:
    if not w:
        return w
    if w.upper() == "D'OL":
        return "D'ol"
    if w.upper() == "OF":
        return "of"
    if "'" in w:
        parts = w.split("'")
        return parts[0][:1].upper() + parts[0][1:].lower() + "'" + "'".join(p.lower() for p in parts[1:])
    return w[:1].upper() + w[1:].lower()


def format_title_case(s: str) -> str:
    return " ".join(_title_word(w) for w in s.strip().split())


def format_trait_line(raw: bytes) -> str:
    txt = raw.decode("ascii", errors="ignore").strip()
    parts = [format_title_case(p) for p in txt.split("--") if p.strip()]
    return "\u2014".join(parts)


def format_item_name(raw: bytes) -> str:
    txt = raw.decode("ascii", errors="ignore").strip()
    for prefix in ("A ", "AN ", "THE "):
        if txt.upper().startswith(prefix):
            txt = txt[len(prefix):].strip()
            break
    return format_title_case(txt)


def extract_music_bin(img: bytes) -> bytes:
    """Decode the 10 2-voice PCjr songs from BTROOT.EXE (DS:0x8F10..0x9154)."""
    ptrs = [struct.unpack_from("<H", img, 0x10F75 + i * 2)[0] for i in range(10)]
    header = bytearray()
    body = bytearray()
    header_size = 10 * 6
    for si in range(10):
        p = DS_BASE + ptrs[si]
        end = DS_BASE + ptrs[si + 1] if si < 9 else 0x10F75
        raw = img[p:end]
        v1 = []
        v2 = []
        i = 0
        t1 = 0
        t2 = 0
        while i < len(raw):
            if raw[i] == 0xFF:
                break
            if raw[i] == 0x63:
                i += 1
                continue
            n = raw[i]
            d = raw[i + 1]
            i += 2
            midi = 0 if n == 0 else (89 - n)
            if t1 <= t2:
                v1.append((midi, d))
                t1 += d
            else:
                v2.append((midi, d))
                t2 += d
        v1_off = header_size + len(body)
        for m, d in v1:
            body.extend((m & 0xFF, d & 0xFF))
        v2_off = header_size + len(body)
        for m, d in v2:
            body.extend((m & 0xFF, d & 0xFF))
        header.extend(struct.pack("<HBHB", v1_off, len(v1), v2_off, len(v2)))
    return bytes(header + body)


def extract_extra_ui_strings(img: bytes) -> list[bytes]:
    """Extract UI/lore strings directly from BTROOT.EXE (string IDs 188..216)."""
    # 5 quester traits at img[0x7905..0x79BE], 0xFF-delimited
    traits_raw = [s for s in img[0x7905:0x79C0].split(b"\xff") if s.strip()][:5]
    assert len(traits_raw) == 5
    traits = [format_trait_line(s).encode("utf-8") for s in traits_raw]

    # 5 quester names at img[0x3480..0x349E], 0xFF-delimited
    names_raw = [s for s in img[0x3480:0x349F].split(b"\xff") if s.strip()][:5]
    assert len(names_raw) == 5
    names = [format_title_case(s.decode("ascii")).encode("utf-8") for s in names_raw]

    # 15 item names at img[0x2011..0x2110], 0xFF-delimited
    items_raw = [s for s in img[0x2011:0x2110].split(b"\xff") if s.strip()][:15]
    assert len(items_raw) == 15
    items = [format_item_name(s).encode("utf-8") for s in items_raw]

    # Demo copyright line (ID 213) from img[0x110..0x185]
    cp_seg = img[0x110:0x185].decode("ascii", errors="ignore")
    cp_match = re.search(r"Windham Classics.*?All Rights Reserved", cp_seg)
    cp_str = "Windham Classics  (C) 1984  All Rights Reserved" if cp_match else ""

    # Demo captions 1 & 2 (IDs 214, 215) from img[0x43DD..0x4490]
    demo_parts = img[0x43DD:0x4490].split(b"\xff")
    d_full = " ".join(
        " ".join(p.decode("ascii", errors="ignore").split())
        for p in demo_parts[:2]
    )
    split_at = d_full.find("Set forth")
    if split_at > 0:
        demo1 = d_full[:split_at].strip()
        demo2 = d_full[split_at:].strip()
    else:
        demo1 = d_full
        demo2 = ""

    # Raamo victory text (ID 216) from img[0x4EE2..0x4F80]
    vic_start = img.find(b"I AM RAAMO", 0x4ED0, 0x4F00)
    assert vic_start >= 0
    vic_parts = img[vic_start : vic_start + 0xA0].split(b"\xff")[:4]
    victory = " ".join(" ".join(p.decode("ascii", errors="ignore").split()) for p in vic_parts)

    return traits + names + items + [
        cp_str.encode("utf-8"),
        demo1.encode("utf-8"),
        demo2.encode("utf-8"),
        victory.encode("utf-8"),
    ]


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    exe = open(os.path.join(REF_DIR, "BTROOT.EXE"), "rb").read()
    img = exe[512:]
    spr = open(os.path.join(REF_DIR, "SPRITE.DAT"), "rb").read()

    # 1. rooms.bin: 512 rooms x 256 bytes = 131,072 bytes (SPRITE.DAT sectors 12..267)
    rooms_bin = spr[12 * 512 : (12 + 256) * 512]
    assert len(rooms_bin) == 512 * 256
    with open(os.path.join(OUT_DIR, "rooms.bin"), "wb") as f:
        f.write(rooms_bin)

    # 2. tilesets.bin: above-ground (2304 B) + underground/interior (2304 B) = 4,608 bytes
    ts_above = img[DS_BASE + 0x53E7 : DS_BASE + 0x53E7 + 0x900]
    ts_below = img[DS_BASE + 0x5CE7 : DS_BASE + 0x5CE7 + 0x900]
    assert len(ts_above) == 2304 and len(ts_below) == 2304
    with open(os.path.join(OUT_DIR, "tilesets.bin"), "wb") as f:
        f.write(ts_above + ts_below)

    # 3. sprites.bin: 34 built-in NPC/creature frames + 5 questers x 25 frames = 159 x 64 B = 10,176 bytes
    npc_sprites = img[DS_BASE + 0x68E7 : DS_BASE + 0x68E7 + 34 * 64]
    quester_sprites = bytearray()
    for q in range(5):
        sec = 268 + q * 4
        quester_sprites.extend(spr[sec * 512 : sec * 512 + 25 * 64])
    sprites_bin = npc_sprites + bytes(quester_sprites)
    assert len(sprites_bin) == 159 * 64
    with open(os.path.join(OUT_DIR, "sprites.bin"), "wb") as f:
        f.write(sprites_bin)

    # 4. world_meta.bin:
    #    [0..63]      64-byte exterior room existence bitmap (32 x uint16_t LE from CS:0x1df8)
    #    [64..831]    768-byte initial world object table (256 room_lo, 256 x, 256 flags|y from DS:0x65e7)
    #    [832..847]   16-byte item type range table (CS:0x1fe6)
    #    [848..917]   5 x 14-byte quester stat blocks (CS:0x3296)
    #    [918..919]   uint16_t string_count (187 game strings + 29 UI/lore strings = 216)
    #    [920..]      string_count x uint16_t offsets (relative to string_blob start) + null-terminated UTF-8 blob
    ext_bitmap = img[0x1DF8 : 0x1DF8 + 64]
    init_objects = img[DS_BASE + 0x65E7 : DS_BASE + 0x65E7 + 768]
    item_ranges = img[0x1FE6 : 0x1FE6 + 16]

    q_idx = list(img[0x3290:0x3295])
    q_stats = bytearray()
    for end_i in q_idx:
        q_stats.extend(img[0x3296 + end_i - 13 : 0x3296 + end_i + 1])
    assert len(q_stats) == 5 * 14

    raw_strings = img[DS_BASE + 0x4320 : DS_BASE + 0x53E7].split(b"\xff")
    strings = [s for s in raw_strings if len(s) > 0]
    assert len(strings) == 187
    strings.extend(extract_extra_ui_strings(img))
    assert len(strings) == 216

    str_offsets = bytearray()
    str_blob = bytearray()
    for s in strings:
        str_offsets.extend(struct.pack("<H", len(str_blob)))
        str_blob.extend(s + b"\x00")

    meta_bin = (
        ext_bitmap
        + init_objects
        + item_ranges
        + bytes(q_stats)
        + struct.pack("<H", len(strings))
        + bytes(str_offsets)
        + bytes(str_blob)
    )
    with open(os.path.join(OUT_DIR, "world_meta.bin"), "wb") as f:
        f.write(meta_bin)

    # 5. music.bin: 10 2-voice songs from BTROOT.EXE DS:0x8F10..0x9154
    music_bin = extract_music_bin(img)
    with open(os.path.join(OUT_DIR, "music.bin"), "wb") as f:
        f.write(music_bin)

    total = len(rooms_bin) + len(ts_above) + len(ts_below) + len(sprites_bin) + len(meta_bin) + len(music_bin)
    print(f"Packed Pebble resources into {OUT_DIR}:")
    print(f"  rooms.bin      : {len(rooms_bin):6d} bytes (512 rooms)")
    print(f"  tilesets.bin   : {len(ts_above)+len(ts_below):6d} bytes (above + below)")
    print(f"  sprites.bin    : {len(sprites_bin):6d} bytes (34 NPC + 5x25 quester frames)")
    print(f"  world_meta.bin : {len(meta_bin):6d} bytes ({len(strings)} strings, 255 objects, 5 questers)")
    print(f"  music.bin      : {len(music_bin):6d} bytes (10 2-voice songs)")
    print(f"  TOTAL          : {total:6d} bytes ({total/1024:.1f} KB / 256 KB limit)")


if __name__ == "__main__":
    main()
