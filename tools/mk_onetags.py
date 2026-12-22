#!/usr/bin/env python3
# Copyright (C) Bruli, 2026
#
# This library is free software; you can redistribute it and/or
# modify it under the terms of the GNU Lesser General Public
# License as published by the Free Software Foundation; either
# version 2.1 of the License, or (at your option) any later version.
#
# This library is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
# Lesser General Public License for more details.
#
# You should have received a copy of the GNU Lesser General Public
# License along with this library; if not, see
# <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: LGPL-2.1-or-later
"""mk_onetags.py - makes web/onetags.css

OneNote draws a note tag as a small picture beside its paragraph: a
check box, a star, a question mark. A section keeps only the picture's
number (NoteTagShape, [MS-ONE] 2.3.86: 0 none, 1 to 143), and what each
number means is a table of words there - "Yellow-star check box",
"Pushpin". This script draws each of them: drawings of this project's
own after those words, not OneNote's.

Why a style sheet, and why a drawing a variable. The tags of a paragraph
are its background (onehtml.c, tag_attrs; web/onenote.js, tagsDraw): no
element for them stands among the text, where the cursor would run into
it and the editing page would read it as text. A paragraph names its
drawings - "background-image: var(--t3), var(--t100)" -, and the drawings
themselves, some 60 KB, are loaded once and kept by the browser instead
of being written beside every paragraph. The variables:

    --t<shape>    the drawing of a shape
    --t<shape>d   a check box's, ticked: only the shapes that can be
                  ticked have one, so a tag of another kind that says it
                  is done - which they all do - shows as it is
    --tx          for a number the table does not have

The sheet also holds how the tags stand beside their paragraph.

"make check" asks whether the sheet in the repository is the one this
script makes:

    python3 tools/mk_onetags.py            writes the sheet
    python3 tools/mk_onetags.py --check    exit status 1 if it differs
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SHEET = os.path.join(HERE, "..", "web", "onetags.css")

BLUE, GREEN, YELLOW, RED = "#2b7cd3", "#2f8f3a", "#d99a00", "#d13438"
GREY, ORANGE, PINK, PALE = "#605e5c", "#e97b1e", "#e667a0", "#ffeaa0"


def line(d, colour, width=1.4, fill="none"):
    """a path drawn with a line"""
    return "<path d='%s' fill='%s' stroke='%s' stroke-width='%s'/>" % (d, fill, colour, width)


def area(d, colour):
    """a path filled"""
    return "<path d='%s' fill='%s'/>" % (d, colour)


def disc(x, y, r, fill, stroke=None):
    return "<circle cx='%s' cy='%s' r='%s' fill='%s'%s/>" % (
        x, y, r, fill, " stroke='%s' stroke-width='1.4'" % stroke if stroke else "")


def sign(text, colour, size=9, y=11.2):
    """a letter or a digit in the middle"""
    return ("<text x='8' y='%s' font-size='%s' font-family='Arial,sans-serif' font-weight='bold' text-anchor='middle' "
            "fill='%s'>%s</text>" % (y, size, colour, text))


# what stands in a check box, in its colour
IN_BOX = {
    None: lambda c: "",
    "star": lambda c: area("M8 3.6l1.3 2.8 3 .4-2.2 2.1.5 3L8 10.5l-2.6 1.4.5-3L3.7 6.8l3-.4z", c),
    "bang": lambda c: area("M7.1 3.7h1.8l-.4 5h-1z", c) + disc(8, 11, 1, c),
    "arrow": lambda c: line("M4.5 8h7M8.5 5l3 3-3 3", c, 1.6),
    "person": lambda c: disc(8, 6, 1.9, c) + area("M4.5 12.2c0-4.5 7-4.5 7 0z", c),
    "flag": lambda c: line("M5.5 12.3v-8.5", c) + area("M5.5 3.8h6l-1.5 2 1.5 2h-6z", c),
    "1": lambda c: sign("1", c), "2": lambda c: sign("2", c), "3": lambda c: sign("3", c),
}


def box(what, c):
    """a check box, open and ticked: ticked, what stands in it pales under
    the tick, so that it still says which it is"""
    frame = line("M2 2h12v12H2z", c, 1.5, "#fff")
    inner = IN_BOX[what](c)
    tick = line("M4.3 8.3l2.7 2.7 5-6.2", c if what is None else "#323130", 2)
    return frame + inner, frame + ("<g opacity='.35'>%s</g>" % inner if inner else "") + tick


STAR = "M8 1.3l2 4.4 4.8.6-3.5 3.3.9 4.8L8 12l-4.2 2.4.9-4.8L1.2 6.3 6 5.7z"
STAR8 = "M8 1l1.5 3.4L13 3l-1.4 3.5L15 8l-3.4 1.5L13 13l-3.5-1.4L8 15l-1.5-3.4L3 13l1.4-3.5L1 8l3.4-1.5L3 3l3.5 1.4z"
CROSS = "M3.8 3.8l8.4 8.4M12.2 3.8l-8.4 8.4"
RAYS = ("M8 1v1.7M8 13.3V15M1 8h1.7M13.3 8H15M3 3l1.3 1.3M11.7 11.7L13 13M13 3l-1.3 1.3M4.3 11.7L3 13")
BUBBLE = "M2 2.5h12v8.5H8.5L5.5 14v-3H2z"
PAPER = "M3.5 1.5h9v13h-9z"
CLOCK = disc(11.8, 11.8, 3.2, "#fff", BLUE) + line("M11.8 10v1.9l1.3.8", BLUE, 1)

# what the colours blue, green and yellow each have, by name
PLAIN = {
    "circle1": lambda c: disc(8, 8, 6.2, "#fff", c) + sign("1", c),
    "circle2": lambda c: disc(8, 8, 6.2, "#fff", c) + sign("2", c),
    "circle3": lambda c: disc(8, 8, 6.2, "#fff", c) + sign("3", c),
    "star8": lambda c: area(STAR8, c),
    "check": lambda c: line("M2.5 8.5l4 4 7-9", c, 2.4),
    "circle": lambda c: disc(8, 8, 6, c),
    "down": lambda c: line("M8 2.5v11M3.5 9L8 13.5 12.5 9", c, 2),
    "left": lambda c: line("M13.5 8h-11M7 3.5L2.5 8 7 12.5", c, 2),
    "right": lambda c: line("M2.5 8h11M9 3.5L13.5 8 9 12.5", c, 2),
    "up": lambda c: line("M8 13.5v-11M3.5 7L8 2.5 12.5 7", c, 2),
    "solidarrow": lambda c: area("M2 5.7h6V2.5L14.5 8 8 13.5v-3.2H2z", c),
    "solidtarget": lambda c: disc(8, 8, 6.2, "#fff", c) + disc(8, 8, 3.4, c),
    "target": lambda c: disc(8, 8, 6.2, "#fff", c) + disc(8, 8, 3.4, "#fff", c) + disc(8, 8, 1.1, c),
    "star": lambda c: area(STAR, c),
    "sun": lambda c: disc(8, 8, 3.2, c) + line(RAYS, c),
    "triangle": lambda c: area("M8 2l6.5 12h-13z", c),
    "umbrella": lambda c: area("M8 1.8A6.5 6.5 0 0114.5 8.3h-13A6.5 6.5 0 018 1.8z", c) +
                          line("M8 8v4.7a1.5 1.5 0 01-3 0", c),
    "crossdots": lambda c: line("M5 5l6 6M11 5l-6 6", c, 2) + "".join(
        disc(x, y, 1.1, c) for x, y in ((8, 2.2), (8, 13.8), (2.2, 8), (13.8, 8))),
    "cross": lambda c: line(CROSS, c, 2.4),
}
# in the order of the table ([MS-ONE] 2.3.86); a "box" one can be ticked
BLUES = ("box1 circle1 box2 circle2 box3 circle3 star8 check circle down left solidtarget star sun target triangle "
         "umbrella up crossdots cross")                                           # 28 to 47
GREENS = ("box1 circle1 box2 circle2 box3 circle3 star8 check circle down left right solidarrow star sun target "
          "triangle umbrella up crossdots cross")                                 # 48 to 68
YELLOWS = ("box1 circle1 box2 circle2 box3 circle3 star8 check circle down left right solidtarget sun target "
           "triangle umbrella up crossdots cross")                                # 69 to 88


def person(x, y, c):
    return disc(x, y, 2.3, c) + area("M%s %sc0-5.5 8.4-5.5 8.4 0z" % (x - 4.2, y + 8), c)


def calendar(c):
    return line("M2 3.5h12V14H2zM2 6.5h12M5 2v2.5M11 2v2.5", c, 1.3, "#fff")


def follow(shade):
    """a follow-up flag, the paler the later; ticked a green tick"""
    flag = line("M4 14.5v-13", RED, 1.6) + area("M4 2h9l-2 3 2 3H4z", RED)
    return "<g opacity='%s'>%s</g>" % (shade, flag), line("M2.5 8.5l4 4 7-9", GREEN, 2.4)


def shapes():
    """{shape: (drawing, ticked drawing or None)}"""
    out = {}

    def one(n, drawing, ticked=None):
        assert n not in out, n
        out[n] = (drawing, ticked)
    n = 1
    for what in (None, "star", "bang", "arrow"):
        for c in (GREEN, YELLOW, BLUE):
            one(n, *box(what, c))
            n += 1
    one(13, area(STAR, "#f2b705"))
    one(14, line("M4 14.5v-13", BLUE, 1.6) + area("M4 2h9l-2 3 2 3H4z", BLUE))
    one(15, sign("?", BLUE, 15, 13.5))
    one(16, PLAIN["right"](BLUE))
    one(17, area("M6.6 1.3h2.8l-.6 8.7H7.2z", RED) + disc(8, 13, 1.6, RED))
    one(18, sign("@", BLUE, 13, 12))
    one(19, calendar(BLUE) + area("M8.5 9H12v3H8.5z", RED))
    one(20, disc(8, 8, 6.2, "#fff", RED) + line("M8 4.3V8l2.6 1.7", RED))
    one(21, line("M6 11c0-1.6-2-2.6-2-5.2a4 4 0 018 0c0 2.6-2 3.6-2 5.2z", YELLOW, 1.3, PALE) +
        line("M6.5 13h3M7 14.8h2", GREY, 1.2))
    one(22, line("M6 1.8h4L9.5 6.3 12 9H4l2.5-2.7zM8 9v5.5", RED, 1.3, "#f7c6c8"))
    one(23, line("M2 8l6-5.5L14 8M4 7v7h8V7M7 14v-3.5h2V14", GREEN, 1.4))
    one(24, line(BUBBLE, YELLOW, 1.3, PALE))
    one(25, disc(8, 8, 6.2, PALE, YELLOW) + disc(5.8, 6.5, .9, GREY) + disc(10.2, 6.5, .9, GREY) +
        line("M5 9.5c1 2.2 5 2.2 6 0", GREY, 1.2))
    one(26, line("M6 9.5L4.5 15 8 13l3.5 2L10 9.5", BLUE, 1.3, "#cfe3f7") + disc(8, 5.8, 4, PALE, YELLOW))
    one(27, disc(4.8, 8, 2.8, "#fff", YELLOW) + line("M7.6 8h6.9M11.5 8v2.6M14.3 8v2.2", YELLOW, 1.6))
    n = 28
    for c, names in ((BLUE, BLUES), (GREEN, GREENS), (YELLOW, YELLOWS)):
        for name in names.split():
            if name.startswith("box"):
                one(n, *box(name[3:], c))
            else:
                one(n, PLAIN[name](c))
            n += 1
    for shade in ("1", ".8", ".65", ".5", ".35"):
        one(n, *follow(shade))
        n += 1
    for what, cs in (("person", (BLUE, YELLOW, GREEN)), ("flag", (BLUE, RED, GREEN))):
        for c in cs:
            one(n, *box(what, c))
            n += 1
    for c in (RED, "#f2c811", BLUE, GREEN, ORANGE, PINK):
        one(n, area("M3 2h10a1 1 0 011 1v10a1 1 0 01-1 1H3a1 1 0 01-1-1V3a1 1 0 011-1z", c))
        n += 1
    letter = line("M1.5 3.5h13v9h-13zM1.5 4L8 9l6.5-5", BLUE, 1.3, "#fff")
    one(106, letter)
    one(107, line("M1.5 3.5h13v9h-13zM1.5 4L8 9l6.5-5M1.5 12.5l4.5-5M14.5 12.5L10 7.5", GREY, 1.2, "#fff"))
    one(108, line("M1.5 6.5L8 2l6.5 4.5V14h-13zM1.5 6.5L8 11l6.5-4.5", GREY, 1.3, "#fff"))
    one(109, line("M4.7 1.5h6.6v13H4.7zM4.7 4h6.6M4.7 11.5h6.6M7.5 13h1", GREY, 1.3, "#fff"))
    one(110, line("M3 2l2.5.5.5 3L4.5 7c.9 2 2.5 3.5 4.5 4.5L10.5 10l3 .5.5 2.5c-1 1.5-2.5 1.5-4 1C6 13 3 10 2 "
                  "6c-.5-1.5 0-3 1-4z", GREY, 1.2) + disc(12, 4, 3, "#fff", BLUE) + line("M12 2.5V4l1 .7", BLUE, 1))
    one(111, line(BUBBLE, BLUE, 1.3, "#fff") + sign("?", BLUE, 9, 10))
    one(112, line("M11 4.5l-5 5a1.2 1.2 0 001.7 1.7l5-5a2.6 2.6 0 00-3.7-3.7L3.8 7.7a4 4 0 005.7 5.7l4-4",
                  GREY, 1.2))
    one(113, disc(8, 8, 6.2, PALE, YELLOW) + disc(5.8, 6.5, .9, GREY) + disc(10.2, 6.5, .9, GREY) +
        line("M5 11.5c1-2.2 5-2.2 6 0", GREY, 1.2))
    one(114, person(6, 5.5, GREEN) + line("M9.5 1.5h5v3.5h-2.5l-1.2 1.2V5H9.5z", BLUE, 1, "#fff"))
    one(115, person(6, 5.5, BLUE) + area("M12.2 3h1.8l-.4 6h-1z", RED) + disc(13.1, 11.3, 1.1, RED))
    one(116, person(11, 5, "#8fbbe8") + person(5.5, 6, BLUE))
    one(117, line("M3 12c1.7-1 1.7-3 1.7-5a3.3 3.3 0 016.6 0c0 2 0 4 1.7 5zM7 14.2h2M8 3.7V2", YELLOW, 1.3, PALE))
    one(118, line("M1.5 3h13v10h-13z", BLUE, 1.3, "#fff") + disc(5.2, 6.2, 1.5, BLUE) +
        area("M2.8 11c0-3.5 4.8-3.5 4.8 0z", BLUE) + line("M9.5 6.5H12.5M9.5 9.5H12.5", GREY, 1.1))
    one(119, line("M8 7.5V15M8 12.5c-2 0-3-1-3.5-2.5M8 11.5c2 0 3-1 3.5-2.5", GREEN, 1.3) + disc(8, 4.6, 3.2, RED))
    one(120, calendar(BLUE) + CLOCK)
    one(121, line("M6 12V3.7l7-1.5v8.3", BLUE, 1.4) + disc(4.4, 12, 1.8, BLUE) + disc(11.4, 10.5, 1.8, BLUE))
    one(122, line("M2 3h12v10H2zM5 3v10M11 3v10M2 6.3h3M2 9.7h3M11 6.3h3M11 9.7h3", GREY, 1.2, "#fff"))
    one(123, area("M3 4h4v4c0 2-1 3.5-3 4.2l-.6-1C4.7 10.5 5 9.5 5 8H3zM9 4h4v4c0 2-1 3.5-3 4.2l-.6-1c1.3-.7 "
                  "1.6-1.7 1.6-3.2H9z", BLUE))
    globe = disc(8, 8, 6.2, "#dcebfa", BLUE) + line("M2 8h12M8 2C4.2 5.5 4.2 10.5 8 14M8 2c3.8 3.5 3.8 8.5 0 12",
                                                    BLUE, 1)
    one(124, globe)
    one(125, globe + line("M9.5 13.5l3-3M9.7 11l-1.2 1.2a1.4 1.4 0 002 2l1.2-1.2M12.3 13l1.7-1.7a1.4 1.4 0 "
                          "00-2-2L10.8 10.5", "#323130", 1.2))
    one(126, line("M3.5 3h9v7h-9zM1.5 13h13L13 10H3z", GREY, 1.3, "#fff"))
    one(127, area("M8 1c.8 0 1.2 1 1.2 2v3l5.3 3.5V11l-5.3-1.5v3l1.5 1.2V15L8 14.2 5.3 15v-1.3l1.5-1.2v-3L1.5 11V9"
                  ".5L6.8 6V3C6.8 2 7.2 1 8 1z", BLUE))
    one(128, line("M1.8 11.5V8.3l1.7-.8L5 4h6l1.5 3.5 1.7.8v3.2zM3.5 7.5h9", RED, 1.2, "#f7c6c8") +
        disc(4.7, 11.8, 1.5, GREY) + disc(11.3, 11.8, 1.5, GREY))
    one(129, line("M3.7 7.5L4.7 3h1.6L7 7.5M12.3 7.5L11.3 3H9.7L9 7.5M7.2 9.5h1.6", GREY, 1.3) +
        disc(4.5, 10.7, 2.8, "#fff", GREY) + disc(11.5, 10.7, 2.8, "#fff", GREY))
    one(130, line("M2 2.5h12v8H2zM8 10.5v2M5 14.5l3-2 3 2", GREY, 1.3, "#fff") + line("M4.5 8l2-2 1.5 1 3-2.5", ORANGE))
    one(131, line("M5 7V5a3 3 0 016 0v2", GREY, 1.5) + line("M3.5 7h9v7h-9z", YELLOW, 1.3, PALE) + disc(8, 10.3, 1, GREY))
    one(132, line("M8 4C6 2.5 3.5 2.5 1.5 3v9.5c2-.5 4.5-.5 6.5 1 2-1.5 4.5-1.5 6.5-1V3C12.5 2.5 10 2.5 8 4zM8 4v9.5",
                  BLUE, 1.2, "#fff"))
    one(133, line("M3.5 1.5h8v12h-8zM2.3 4.5h2M2.3 7.5h2M2.3 10.5h2", ORANGE, 1.3, "#fff") + CLOCK)
    one(134, line(PAPER + "M5.5 5h5M5.5 8h5M5.5 11h5", GREY, 1.2, "#fff"))
    one(135, line("M1.8 3h3.4v10H1.8zM5.2 3h3.4v3", ORANGE, 1.2, "#fff") + disc(10.3, 9.3, 3.2, "#fff", BLUE) +
        line("M12.7 11.7L15 14", BLUE, 1.8))
    one(136, line("M2.7 13.3l1-3.7 7-7 2.7 2.7-7 7zM9 4.3L11.7 7", BLUE, 1.3, "#cfe3f7"))
    one(137, sign("$", GREEN, 15, 13.3))
    one(138, disc(6, 6, 4, PALE, YELLOW) + disc(10.5, 10.5, 4, PALE, YELLOW))
    one(139, line(PAPER + "M5.5 4.5h5M5.5 7.5h3", GREY, 1.2, "#fff") + CLOCK)
    one(140, area("M9.7 1L3.3 9.2h3.9L6 15l6.7-8.5H8.6z", "#f2b705"))
    one(141, line("M4.5 12.5a3 3 0 01-.2-6 4 4 0 017.7-.5 3.3 3.3 0 01-.2 6.5z", BLUE, 1.3, "#dcebfa"))
    one(142, area("M8 14C3 10.5 1.4 8.3 1.4 5.7A3.4 3.4 0 018 4.3a3.4 3.4 0 016.6 1.4C14.6 8.3 13 10.5 8 14z", RED))
    one(143, "".join(disc(x, y, 2.3, "#f2b705") for x, y in ((8, 3.300), (11.8, 5.600), (11.8, 10.400), (8, 12.700),
                                                             (4.2, 10.400), (4.2, 5.600))) + disc(8, 8, 2.8, "#8a5a2b"))
    assert sorted(out) == list(range(1, 144)), "a shape of the table is missing"
    return out


def url(drawing):
    """the drawing as a data: address, with what CSS and an address keep for
    themselves written as %XX"""
    svg = ("<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16' stroke-linecap='round' stroke-linejoin='round'>"
           "%s</svg>" % drawing)
    for c, e in (("%", "%25"), ("#", "%23"), ("<", "%3C"), (">", "%3E")):
        svg = svg.replace(c, e)
    return 'url("data:image/svg+xml,%s")' % svg


HEAD = """/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onetags.css - the drawings of OneNote's note tags, and how they stand
 * beside their paragraphs. Made by tools/mk_onetags.py: change it there.
 */
"""

LAYOUT = """
/* The tags of a paragraph (data-tg; onehtml.c, tag_attrs) stand before it,
 * outside its outline's edge, as OneNote draws them: 18 px each, --tn of
 * them. The paragraph is that much wider to the left and its text where it
 * was: moved left by them, as much more to its right, and its text in
 * by them again. So the drawings are its background, the text wraps where
 * it did, and the mark of who wrote it stays in its line. A list's marker
 * comes after them. In a table's cell they stand in the cell, before the
 * text. Printed as they are shown, which a background is not by itself. */
.el p[data-tg],.el table[data-tg]{position:relative;left:calc(var(--tn)*-18px);margin-right:calc(var(--tn)*-18px);
padding-inline-start:calc(var(--tn)*18px);background-repeat:no-repeat;background-size:16px 16px;
background-position:0 1px,18px 1px,36px 1px,54px 1px,72px 1px,90px 1px,108px 1px,126px 1px,144px 1px;
-webkit-print-color-adjust:exact;print-color-adjust:exact}
.el p[data-tg][data-n]{padding-inline-start:calc(var(--tn)*18px + 24px)}
.el p[data-tg][data-n]::before{inset-inline-start:calc(var(--tn)*18px)}
.el td p[data-tg]{left:0;margin-right:0}
/* A page's title with a tag: before the title as before a paragraph, in the
 * middle of its line of 32 px. */
.ttl h3[data-tg]{position:relative;left:calc(var(--tn)*-18px);margin-right:calc(var(--tn)*-18px);
padding-inline-start:calc(var(--tn)*18px);background-repeat:no-repeat;background-size:16px 16px;
background-position:0 8px,18px 8px,36px 8px,54px 8px,72px 8px,90px 8px,108px 8px,126px 8px,144px 8px;
-webkit-print-color-adjust:exact;print-color-adjust:exact}
"""


def sheet():
    rules = []
    for n, (drawing, ticked) in sorted(shapes().items()):
        rules.append("--t%d:%s;" % (n, url(drawing)))
        if ticked:
            rules.append("--t%dd:%s;" % (n, url(ticked)))
    rules.append("--tx:%s;" % url(line("M2 3h6l6 6-5.5 5.5-6-6z", GREY, 1.4, "#fff") + disc(5, 6, 1, GREY)))
    return HEAD + ":root{\n" + "\n".join(rules) + "\n}\n" + LAYOUT


def main(argv):
    text = sheet()
    text.encode("ascii")
    if "--check" in argv:
        have = open(SHEET, encoding="ascii", newline="").read().replace("\r\n", "\n") if os.path.exists(SHEET) else ""
        if have != text:
            print("mk_onetags: web/onetags.css is not what tools/mk_onetags.py makes: run it")
            return 1
        print("onetags.css: is what tools/mk_onetags.py makes (143 shapes, %d bytes)" % len(text))
        return 0
    with open(SHEET, "w", encoding="ascii", newline="\n") as f:
        f.write(text)
    print("mk_onetags: wrote %s (%d bytes)" % (os.path.normpath(SHEET), len(text)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
