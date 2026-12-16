#!/usr/bin/env python3
"""Make the remote-head screen: the radio's mirror on the left, the RM-08's face buttons on the right.
Writes main/layout.rle and main/layout_down.rle (every button drawn pressed), RGB565 RLE as tools/mksplash.py, and
main/buttons.h (each button's rectangle, as the user sees the screen, and what it sends).

    python3 tools/mklayout.py
"""
import struct
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
W, H = 1024, 600
BG, FACE, FACE_DOWN, EDGE, TEXT = "#0B0D10", "#1B2027", "#4DA3FF", "#2C333D", "#F0F3F6"
FONT = str(ROOT / "assets/BarlowSemiCondensed-Medium.ttf")
LOGO = (24, 14, 60)  # x, y, size of the toroid mark (animated on the panel)
ICON = (948, 16, 60, 60)  # x, y, w, h: the settings/info icon, top right (a close icon there on that page)
NET = (876, 16)  # x, y: the network icon (Wi-Fi strength or Ethernet), left of it, ICON's size
MIRROR = (360, 92, 640, 480)  # x, y, w, h: the radio's 320x240 at 2x, on the right under the Ferrite lockup

# (label, x, y, w, h, kind, code): kind "key" = link KEY code (short/long press), "knob" = steps per tap
X0, X1, GAP = 24, 328, 16
SWAP = (X0, 92, X1 - X0, 48)  # x, y, w, h: the Radio | Mic switch, on top of the keys it swaps
KEYS_Y = SWAP[1] + SWAP[3] + 12  # the keys under it, down to the radio area's foot (572)
RH = (572 - KEYS_Y - 3 * GAP) // 4
rows = [KEYS_Y + i * (RH + GAP) for i in range(4)]
half = (X1 - X0 - GAP) // 2
third = (X1 - X0 - 2 * GAP) // 3
BUTTONS = [
    ("MENU", X0, rows[0], half, RH, "key", 30),
    ("EXIT", X0 + half + GAP, rows[0], half, RH, "key", 31),
    ("BAND", X0, rows[1], half, RH, "key", 28),
    ("—", X0 + half + GAP, rows[1], half, RH, "key", 27),
    ("◀", X0, rows[2], third, RH, "knob", -1),
    ("PUSH", X0 + third + GAP, rows[2], third, RH, "key", 29),
    ("▶", X0 + 2 * (third + GAP), rows[2], third, RH, "knob", 1),
    ("▲", X0, rows[3], half, RH, "key", 7),
    ("▼", X0 + half + GAP, rows[3], half, RH, "key", 8),
]

# The mic's keypad (the hand mic's keys, as ferrite_core::mic::code sends them to the UI; no APRS, never PTT), swapped
# in for the face buttons by the header's Radio | Mic switch.
mw = (X1 - X0 - 3 * 8) // 4          # four across: the mic's top keys
dw = (X1 - X0 - 2 * 8) // 3          # three across: the number pad
mh = (572 - KEYS_Y - 5 * 8) // 6
mrow = [KEYS_Y + i * (mh + 8) for i in range(6)]
MIC_BUTTONS = [(lab, X0 + i * (mw + 8), mrow[0], mw, mh, "key", c)
               for i, (lab, c) in enumerate([("P1", 0), ("P2", 1), ("V/M", 2), ("A/B", 3)])]
MIC_BUTTONS += [(lab, X0 + i * (mw + 8), mrow[1], mw, mh, "key", c)
                for i, (lab, c) in enumerate([("MENU", 6), ("▲", 7), ("▼", 8), ("EXIT", 9)])]
for r, keys in enumerate([[("1", 10), ("2", 11), ("3", 12)], [("4", 14), ("5", 15), ("6", 16)],
                          [("7", 18), ("8", 19), ("9", 20)], [("*", 13), ("0", 17), ("#", 21)]]):
    MIC_BUTTONS += [(lab, X0 + i * (dw + 8), mrow[2 + r], dw, mh, "key", c) for i, (lab, c) in enumerate(keys)]


def draw(path, down, buttons=None, mic=False):
    buttons = buttons or BUTTONS
    logo = Path(tempfile.mkdtemp()) / "logo.png"
    subprocess.run(["rsvg-convert", "-w", str(LOGO[2]), str(ROOT / "assets/ferrite-logo.svg"), "-o", str(logo)], check=True)
    cmd = ["magick", "-size", f"{W}x{H}", f"xc:{BG}", str(logo), "-gravity", "NorthWest",
           "-geometry", f"+{LOGO[0]}+{LOGO[1]}", "-composite",
           "-font", str(ROOT / "assets/BarlowSemiCondensed-SemiBold.ttf"), "-pointsize", "44", "-fill", TEXT,
           "-annotate", f"+{LOGO[0] + LOGO[2] + 14}+{LOGO[1] + 3}", "FERRITE",
           "-font", FONT, "-pointsize", "44", "-fill", "#9AA3AE",
           "-annotate", f"+{LOGO[0] + LOGO[2] + 186}+{LOGO[1] + 3}", "TOUCH",
           "-fill", "#000000", "-stroke", EDGE, "-strokewidth", "2",
           "-draw", f"rectangle {MIRROR[0]-2},{MIRROR[1]-2} {MIRROR[0]+MIRROR[2]+1},{MIRROR[1]+MIRROR[3]+1}"]
    sx, sy, sw, sh = SWAP  # the switch: its two halves, the one shown lit
    cmd += ["-fill", FACE, "-stroke", EDGE, "-strokewidth", "2",
            "-draw", f"roundrectangle {sx},{sy} {sx+sw-1},{sy+sh-1} 12,12"]
    lit = sx + (sw // 2 if mic else 0)
    cmd += ["-fill", "#1D3550", "-stroke", "#4DA3FF", "-draw", f"roundrectangle {lit},{sy} {lit+sw//2-1},{sy+sh-1} 12,12"]
    for i, lab in enumerate(["Radio", "Mic"]):
        on = (i == 1) == mic
        cmd += ["(", "-size", f"{sw//2}x{sh}", "xc:none", "-font", FONT, "-pointsize", "30",
                "-fill", "#9FD0FF" if on else "#9AA3AE", "-gravity", "center", "-annotate", "+0+0", lab, ")",
                "-gravity", "NorthWest", "-geometry", f"+{sx + i * (sw // 2)}+{sy}", "-composite"]
    for label, x, y, w, h, kind, code in buttons:
        cmd += ["-fill", FACE_DOWN if down else FACE, "-stroke", FACE_DOWN if down else EDGE, "-strokewidth", "2",
                "-draw", f"roundrectangle {x},{y} {x+w-1},{y+h-1} 14,14"]
        cx, cy = x + w / 2, y + h / 2
        fill = BG if down else TEXT
        if len(label) == 1 and label in "◀▶▲▼":  # arrows as shapes (the font has none)
            s = 18 if h > 85 else 13
            pts = {"◀": [(cx + s * .7, cy - s), (cx + s * .7, cy + s), (cx - s, cy)],
                   "▶": [(cx - s * .7, cy - s), (cx - s * .7, cy + s), (cx + s, cy)],
                   "▲": [(cx - s, cy + s * .7), (cx + s, cy + s * .7), (cx, cy - s)],
                   "▼": [(cx - s, cy - s * .7), (cx + s, cy - s * .7), (cx, cy + s)]}[label]
            cmd += ["-stroke", "none", "-fill", fill, "-draw",
                    "polygon " + " ".join(f"{px:.0f},{py:.0f}" for px, py in pts)]
        elif label == "—":
            cmd += ["-stroke", "none", "-fill", fill, "-draw", f"rectangle {cx-24:.0f},{cy-3:.0f} {cx+24:.0f},{cy+3:.0f}"]
        else:
            cmd += ["-stroke", "none", "-fill", fill, "-font", FONT, "-pointsize", "34", "-gravity", "NorthWest",
                    "-annotate", f"+{x}+{y}", ""]  # placeholder keeps gravity state simple
            pt = "26" if w < 90 and len(label) > 3 else "34"
            cmd += ["(", "-size", f"{w}x{h}", "xc:none", "-font", FONT, "-pointsize", pt, "-fill", fill,
                    "-gravity", "center", "-annotate", "+0+0", label, ")", "-gravity", "NorthWest",
                    "-geometry", f"+{x}+{y}", "-composite"]
    preview = ROOT / "assets" / (path.stem.replace("_", "-") + "-preview.png")
    cmd += [str(preview)]
    subprocess.run(cmd, check=True)
    tmp = Path(tempfile.mkdtemp()) / "raw"
    subprocess.run(["magick", str(preview), "-rotate", "180", "-depth", "8", f"rgb:{tmp}"], check=True)
    raw = tmp.read_bytes()
    px = [((raw[i] >> 3) << 11) | ((raw[i + 1] >> 2) << 5) | (raw[i + 2] >> 3) for i in range(0, len(raw), 3)]
    out = bytearray()
    i = 0
    while i < len(px):
        j = i
        while j < len(px) and px[j] == px[i] and j - i < 0xFFFF:
            j += 1
        out += struct.pack("<HH", j - i, px[i])
        i = j
    path.write_bytes(out)
    print(f"{path.name}: {len(out)} bytes")


def logo_frames():
    """Frame 0: the logo as it is. Frames 1..14: one bright winding running round, the rest dimmed."""
    import re
    src = (ROOT / "assets/ferrite-logo.svg").read_text()
    lines = re.findall(r'<line [^>]*/>', src)
    frames = []
    for k in range(len(lines) + 1):
        svg = src
        if k:
            g = "".join(f'<line stroke="{"#9FD0FF" if i == k - 1 else "#4DA3FF" if abs(i - (k - 1)) == 1 else "#23415F"}"'
                        + l[5:] for i, l in enumerate(lines))
            svg = re.sub(r'(<g [^>]*>).*?(</g>)', lambda m: m.group(1) + g + m.group(2), src, flags=re.S)
        t = Path(tempfile.mkdtemp())
        (t / "f.svg").write_text(svg)
        subprocess.run(["rsvg-convert", "-w", str(LOGO[2]), str(t / "f.svg"), "-o", str(t / "f.png")], check=True)
        subprocess.run(["magick", "-size", f"{LOGO[2]}x{LOGO[2]}", f"xc:{BG}", str(t / "f.png"), "-composite",
                        "-depth", "8", f"rgb:{t / 'raw'}"], check=True)
        raw = (t / "raw").read_bytes()
        frames.append(b"".join(struct.pack("<H", ((raw[i] >> 3) << 11) | ((raw[i + 1] >> 2) << 5) | (raw[i + 2] >> 3))
                               for i in range(0, len(raw), 3)))
    (ROOT / "main/logo_anim.bin").write_bytes(b"".join(frames))
    print(f"logo_anim.bin: {len(frames)} frames of {LOGO[2]}x{LOGO[2]}")
    return len(frames)


def rgb565(png_or_raw_path, w, h, bg=BG):
    t = Path(tempfile.mkdtemp())
    subprocess.run(["magick", "-size", f"{w}x{h}", f"xc:{bg}", str(png_or_raw_path), "-gravity", "center", "-composite",
                    "-depth", "8", f"rgb:{t / 'raw'}"], check=True)
    raw = (t / "raw").read_bytes()
    return b"".join(struct.pack("<H", ((raw[i] >> 3) << 11) | ((raw[i + 1] >> 2) << 5) | (raw[i + 2] >> 3))
                    for i in range(0, len(raw), 3))


def icons():
    """icons.bin: gear up, gear pressed, close up, close pressed: ICON w x h RGB565 each, unrotated."""
    import math
    w, h = ICON[2], ICON[3]
    out = b""
    for kind in ("gear", "close"):
        for down in (False, True):
            ink = BG if down else "#C9D1D9"
            plate = f'<rect x="1" y="1" width="{w-2}" height="{h-2}" rx="14" fill="{FACE_DOWN if down else FACE}" stroke="{FACE_DOWN if down else EDGE}" stroke-width="2"/>'
            c = w / 2
            if kind == "gear":
                teeth = "".join(f'<rect x="{c-4.5:.1f}" y="{c-19:.1f}" width="9" height="10" rx="2" fill="{ink}" '
                                f'transform="rotate({a} {c} {c})"/>' for a in range(0, 360, 45))
                body = (f'{teeth}<circle cx="{c}" cy="{c}" r="13" fill="{ink}"/>'
                        f'<circle cx="{c}" cy="{c}" r="5.5" fill="{FACE_DOWN if down else FACE}"/>')
            else:
                d = 11
                body = (f'<path d="M{c-d},{c-d} L{c+d},{c+d} M{c+d},{c-d} L{c-d},{c+d}" stroke="{ink}" '
                        f'stroke-width="5" stroke-linecap="round"/>')
            svg = f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}">{plate}{body}</svg>'
            t = Path(tempfile.mkdtemp())
            (t / "i.svg").write_text(svg)
            subprocess.run(["rsvg-convert", str(t / "i.svg"), "-o", str(t / "i.png")], check=True)
            out += rgb565(t / "i.png", w, h)
    # 4..9: the network, on the header's background: no network, Wi-Fi with 1-4 of its arcs lit, Ethernet
    lit, off, c = "#9FD0FF", "#2C333D", w / 2
    def wifi(n, slash=False):
        arcs = ""
        for i, r in enumerate((6, 13, 20, 27)):
            col = lit if i < n else off
            if i == 0:
                arcs += f'<circle cx="{c}" cy="{h-14}" r="4.5" fill="{col}"/>'
                continue
            import math
            a = math.radians(45)
            x0, y0 = c - r * math.sin(a), h - 14 - r * math.cos(a)
            x1 = c + r * math.sin(a)
            arcs += (f'<path d="M{x0:.1f},{y0:.1f} A{r},{r} 0 0 1 {x1:.1f},{y0:.1f}" stroke="{col}" stroke-width="5" '
                     f'fill="none" stroke-linecap="round"/>')
        if slash:
            arcs += f'<path d="M{c-18},{h-42} L{c+18},{h-8}" stroke="#E5534B" stroke-width="5" stroke-linecap="round"/>'
        return arcs
    eth = (f'<rect x="{c-17}" y="{h/2-15}" width="34" height="26" rx="4" fill="none" stroke="{lit}" stroke-width="4"/>'
           f'<rect x="{c-8}" y="{h/2+11}" width="16" height="8" fill="{lit}"/>'
           + "".join(f'<rect x="{c-11+i*6}" y="{h/2-9}" width="3" height="9" fill="{lit}"/>' for i in range(4)))
    def leds(act):  # a socket's two lights: link (green, always on here) and activity (amber, flickering)
        return (f'<circle cx="{c-12}" cy="{h/2+21}" r="3.5" fill="#4CC38A"/>'
                f'<circle cx="{c+12}" cy="{h/2+21}" r="3.5" fill="{"#E8B44C" if act else off}"/>')
    eth = eth.replace(f'y="{h/2-15}"', f'y="{h/2-19}"').replace(f'y="{h/2+11}"', f'y="{h/2+7}"').replace(
        f'y="{h/2-9}"', f'y="{h/2-13}"')
    for body in [wifi(0, True)] + [wifi(n) for n in range(1, 5)] + [eth + leds(False), eth + leds(True)]:
        svg = (f'<svg xmlns="http://www.w3.org/2000/svg" width="{w}" height="{h}"><rect width="{w}" height="{h}" '
               f'fill="{BG}"/>{body}</svg>')
        t = Path(tempfile.mkdtemp())
        (t / "i.svg").write_text(svg)
        subprocess.run(["rsvg-convert", str(t / "i.svg"), "-o", str(t / "i.png")], check=True)
        out += rgb565(t / "i.png", w, h)
    (ROOT / "main/icons.bin").write_bytes(out)
    print(f"icons.bin: 11 icons of {w}x{h}")


FONT_PT, FONT_FIRST, FONT_LAST = 30, 32, 126


def font(out_name="font.bin", ttf=None, pt=FONT_PT, first=FONT_FIRST, last=FONT_LAST):
    """A font for the panel: u8 height, u8 first, u8 last, then for each char first..last: u8 width, width*height
    alpha bytes (row by row). Every glyph is the same height (ImageMagick's label: box)."""
    ttf = ttf or FONT
    out = bytearray()
    height = None
    for ch in range(first, last + 1):
        c = "\u00b7" if ch == 127 else chr(ch)  # 127: the middle dot of the radio's heads ("VFO · VHF")
        t = Path(tempfile.mkdtemp()) / "g"
        if c == " ":
            info = subprocess.run(["magick", "-font", ttf, "-pointsize", str(pt), "label:0", "-format", "%w %h", "info:"],
                                  check=True, capture_output=True, text=True).stdout.split()
            # a monospace font's space is a digit wide (the radio's columns line up); others a quarter em
            w, hh = int(info[0]) if "Mono" in ttf else max(8, pt // 4), height or int(info[1])
            alpha = bytes(w * hh)
        else:
            text = {"@": "\\@", "\\": "\\\\", "%": "%%"}.get(c, c)
            subprocess.run(["magick", "-background", "black", "-fill", "white", "-font", ttf, "-pointsize", str(pt),
                            f"label:{text}", "-depth", "8", f"gray:{t}"], check=True)
            info = subprocess.run(["magick", "-background", "black", "-fill", "white", "-font", ttf, "-pointsize",
                                   str(pt), f"label:{text}", "-format", "%w %h", "info:"],
                                  check=True, capture_output=True, text=True).stdout.split()
            w, hh = int(info[0]), int(info[1])
            alpha = t.read_bytes()
        height = height or hh
        assert hh == height, (c, hh, height)
        assert w < 256, (c, w)
        out += bytes([w]) + alpha
    (ROOT / "main" / out_name).write_bytes(bytes([height, first, last]) + out)
    print(f"{out_name}: {len(out) + 3} bytes, height {height}")
    return height


def to_rle(preview, path):
    tmp = Path(tempfile.mkdtemp()) / "raw"
    subprocess.run(["magick", str(preview), "-rotate", "180", "-depth", "8", f"rgb:{tmp}"], check=True)
    raw = tmp.read_bytes()
    px = [((raw[i] >> 3) << 11) | ((raw[i + 1] >> 2) << 5) | (raw[i + 2] >> 3) for i in range(0, len(raw), 3)]
    out = bytearray()
    i = 0
    while i < len(px):
        j = i
        while j < len(px) and px[j] == px[i] and j - i < 0xFFFF:
            j += 1
        out += struct.pack("<HH", j - i, px[i])
        i = j
    path.write_bytes(out)
    print(f"{path.name}: {len(out)} bytes")


icons()
font_h = font()
SEMI = str(ROOT / "assets/BarlowSemiCondensed-SemiBold.ttf")
font("font_mid.bin", SEMI, 46)
font("font_big.bin", SEMI, 112, 32, 57)  # space to 9: the frequency's digits, '.', '-', '/' 
# Ferrite's own kit (its UI rule 10) for the Touch view: JetBrains Mono for text, Ferrite Mono Tight for digits
JBM, JBB = str(ROOT / "assets/JetBrainsMono-Medium.ttf"), str(ROOT / "assets/JetBrainsMono-Bold.ttf")
FMT = str(ROOT / "assets/FerriteMonoTight-Bold.ttf")
font("font_t.bin", JBM, 24, 32, 127)   # text: heads, chips, hints
font("font_tb.bin", JBB, 28, 32, 127)  # keys, slot letters, states
font("font_n.bin", JBB, 40, 32, 127)   # a channel's name
font("font_dm.bin", FMT, 50, 32, 57)   # digits: the 10 Hz pair, compact cards, entry
font("font_dl.bin", FMT, 96, 32, 57)  # digits: the active slot's frequency
n_frames = logo_frames()
draw(ROOT / "main/layout.rle", False)
draw(ROOT / "main/layout_down.rle", True)
draw(ROOT / "main/layout_mic.rle", False, MIC_BUTTONS, True)
draw(ROOT / "main/layout_mic_down.rle", True, MIC_BUTTONS, True)
h = ["/* Generated by tools/mklayout.py: the remote head's buttons, as the user sees the screen. */", "#pragma once",
     "typedef struct { short x, y, w, h; char knob; signed char code; const char *name; } button_t;",
     f"#define MIRROR_X {MIRROR[0]}", f"#define MIRROR_Y {MIRROR[1]}",
     f"#define LOGO_X {LOGO[0]}", f"#define LOGO_Y {LOGO[1]}", f"#define LOGO_SIZE {LOGO[2]}",
     f"#define LOGO_FRAMES {n_frames}",
     f"#define ICON_X {ICON[0]}", f"#define ICON_Y {ICON[1]}", f"#define ICON_W {ICON[2]}", f"#define ICON_H {ICON[3]}",
     f"#define FONT_H {font_h}", f"#define FONT_FIRST {FONT_FIRST}", f"#define FONT_LAST {FONT_LAST}",
     f"#define NET_X {NET[0]}", f"#define NET_Y {NET[1]}",
     f"#define SWAP_X {SWAP[0]}", f"#define SWAP_Y {SWAP[1]}", f"#define SWAP_W {SWAP[2]}", f"#define SWAP_H {SWAP[3]}"]
for arr, bl in (("BUTTONS", BUTTONS), ("MIC_BUTTONS", MIC_BUTTONS)):
    h.append(f"static const button_t {arr}[] = {{")
    for label, x, y, w, hh, kind, code in bl:
        name = {"—": "DASH", "◀": "KNOB-", "▶": "KNOB+", "▲": "UP", "▼": "DOWN"}.get(label, label)
        h.append(f'    {{{x}, {y}, {w}, {hh}, {1 if kind == "knob" else 0}, {code}, "{name}"}},')
    h += ["};", f"#define N_{arr} (sizeof {arr} / sizeof {arr}[0])"]
h += [""]
(ROOT / "main/buttons.h").write_text("\n".join(h))
