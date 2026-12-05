#!/usr/bin/env python3
"""
Builds the Wi-Fi transfer page the firmware serves as it is, from
/usr/share/web/index.html, and the list of the strings it shows.

    web/index.html      the template: three placeholders, and {{...}} markers
    web/icons/*.svg     one Lucide glyph per file
    web/img/*.png       the logo and the favicon
        |
        v
    web/build/index.html            the finished page: installed into the
                                    image by Buildroot's sonix-player package,
                                    and openable in a browser as it is
    src/system/net/webstrings.h     every marker's text, for the player to
                                    translate into config.json (wifitransfer.c)

A single file, so a page with no stylesheet or script to fetch cannot
half-load on a flaky link.

The markers are the page's text, in the source language (the key the language
files translate). The finished page carries the key and translates itself
when it loads, from the config.json the player writes:

    {{text}}      in the markup: the text, as it is; the page swaps every text
                  node and title/aria-label that is a key for its translation
    {{text}}      inside a <script>, in a '...' string of HTML: the string is
                  broken open around H("text"), the translation HTML-escaped
    "{{js|text}}" a whole string literal in a <script>: T("text"), the
                  translation as it is

Both outputs are checked in, so building the player does NOT need Python.
Re-run this whenever the page, an icon or an image changes:

    python3 tools/build_webpage.py
"""

import base64
import json
import os
import re
import sys
from html import escape as html_escape

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WEB = os.path.join(REPO_ROOT, "web")
TEMPLATE = os.path.join(WEB, "index.html")
ICON_DIR = os.path.join(WEB, "icons")
IMG_DIR = os.path.join(WEB, "img")
BUILD = os.path.join(WEB, "build", "index.html")
OUT_H = os.path.join(REPO_ROOT, "src", "system", "net", "webstrings.h")


def symbol_id(filename: str) -> str:
    """upload-web.svg -> upload, chevron-left.svg -> chevron-left.

    The "-web" suffix says where an icon is used, not what it is, so it does
    not belong in the id the page refers to.
    """
    name = os.path.splitext(filename)[0]
    return name[:-4] if name.endswith("-web") else name


def inline_icons() -> str:
    """Every icon as a <symbol>, presentation attributes stripped.

    The stroke and fill live in one CSS rule on .svgicon instead. They are
    inheritable, so they reach into the <use> content and each glyph takes the
    colour of whatever it sits in.
    """
    out = []
    for filename in sorted(os.listdir(ICON_DIR)):
        if not filename.endswith(".svg"):
            continue

        with open(os.path.join(ICON_DIR, filename), encoding="utf-8") as f:
            svg = f.read()

        open_tag = re.search(r"<svg\b[^>]*>", svg)
        if not open_tag:
            sys.exit("%s: no <svg> element" % filename)

        viewbox = re.search(r'viewBox="([^"]+)"', open_tag.group(0))
        viewbox = viewbox.group(1) if viewbox else "0 0 24 24"

        inner = svg[open_tag.end():svg.rindex("</svg>")].strip()
        inner = re.sub(r"\s+", " ", inner)

        out.append('<symbol id="%s" viewBox="%s">%s</symbol>' % (symbol_id(filename), viewbox, inner))

    if not out:
        sys.exit("no icons in %s" % ICON_DIR)
    return "\n".join(out)


def data_url(name: str) -> str:
    path = os.path.join(IMG_DIR, name)
    with open(path, "rb") as f:
        raw = f.read()
    ext = os.path.splitext(name)[1].lower()
    mime = {".png": "image/png", ".jpg": "image/jpeg", ".jpeg": "image/jpeg",
            ".gif": "image/gif", ".svg": "image/svg+xml", ".webp": "image/webp"}.get(ext)
    if not mime:
        sys.exit("%s: do not know the type" % name)
    return "data:%s;base64,%s" % (mime, base64.b64encode(raw).decode("ascii"))


def c_string(text: str) -> str:
    out = []
    for b in text.encode("utf-8"):
        c = chr(b)
        if c in "\\\"":
            out.append("\\" + c)
        elif c == "?":
            out.append("\\?")  # "??" starts a trigraph in strict C
        elif 32 <= b < 127:
            out.append(c)
        else:
            # Octal, not hex: "\xNN" swallows the hex digits that follow it.
            out.append("\\%03o" % b)
    return '"%s"' % "".join(out)


JS_MARKER = re.compile(r"""(["'])\{\{js\|(.*?)\}\}\1""")
MARKER = re.compile(r"\{\{(.*?)\}\}")
SCRIPT = re.compile(r"(<script\b[^>]*>)(.*?)(</script>)", re.S)


def convert_script(code: str, keys: list) -> str:
    def js(m):
        keys.append(m.group(2))
        return "T(%s)" % json.dumps(m.group(2), ensure_ascii=False)

    code = JS_MARKER.sub(js, code)

    def html(m):
        # Only inside a single-quoted string: that is the quote it breaks out
        # of. Anything else is a marker this script does not know how to
        # place.
        line = code[code.rfind("\n", 0, m.start()) + 1:m.start()]
        if line.replace("\\'", "").count("'") % 2 != 1:
            sys.exit("marker %s is not inside a '...' string" % m.group(0))
        keys.append(m.group(1))
        return "' + H(%s) + '" % json.dumps(m.group(1), ensure_ascii=False)

    return MARKER.sub(html, code)


def convert(page: str) -> tuple:
    keys = []
    out = []
    last = 0
    for m in SCRIPT.finditer(page):
        out.append(page[last:m.start()])
        out.append(m.group(1) + convert_script(m.group(2), keys) + m.group(3))
        last = m.end()
    out.append(page[last:])
    page = "".join(out)

    def markup(m):
        if m.group(1).startswith("js|"):
            sys.exit("%s outside a <script>" % m.group(0))
        keys.append(m.group(1))
        return html_escape(m.group(1), quote=True)

    page = MARKER.sub(markup, page)
    return page, sorted(set(keys))


def main() -> None:
    with open(TEMPLATE, encoding="utf-8") as f:
        page = f.read()

    for placeholder, value in (("<!--ICONS-->", inline_icons()),
                               ("<!--LOGO-->", data_url("logo-web.png")),
                               ("<!--FAVICON-->", data_url("favicon-web.png"))):
        # Exactly one of each, or the page silently loses an icon set or an
        # image.
        if page.count(placeholder) != 1:
            sys.exit("template has %d x %s, want exactly 1" % (page.count(placeholder), placeholder))
        page = page.replace(placeholder, value)

    page, keys = convert(page)
    if "{{" in page:
        sys.exit("a marker was left in the page")

    os.makedirs(os.path.dirname(BUILD), exist_ok=True)
    with open(BUILD, "w", encoding="utf-8") as f:
        f.write(page)

    with open(OUT_H, "w") as f:
        f.write("// Generated by tools/build_webpage.py -- do not edit.\n")
        f.write("//\n")
        f.write("// Every string the Wi-Fi transfer page shows, as the key the language files\n")
        f.write("// translate: the player writes their translations into the page's\n")
        f.write("// config.json (wifitransfer.c). Edit web/index.html and re-run the script.\n\n")
        f.write("#ifndef WEBSTRINGS_H\n#define WEBSTRINGS_H\n\n")
        f.write("static const char *const WEBPAGE_STRINGS[] = {\n")
        for k in keys:
            f.write("\t%s,\n" % c_string(k))
        f.write("\tNULL,\n};\n\n#endif /* WEBSTRINGS_H */\n")

    print("wrote %s (%d KB) and %s (%d strings)" % (BUILD, len(page.encode("utf-8")) // 1024, OUT_H, len(keys)))


if __name__ == "__main__":
    main()
