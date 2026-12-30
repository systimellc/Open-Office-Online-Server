# Copyright (C) Bruli, 2026
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU General Public License as published by the Free
# Software Foundation, version 3.
#
# This program is distributed in the hope that it will be useful, but
# WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
# or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
# for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# SPDX-License-Identifier: GPL-3.0-only
"""mk_lang.py - the texts a browser is shown, in every language

The texts of the pages - titles, messages, the bars over a document, the
buttons of the editor, the start page - are not in the code. They are in
catalogs, one per language, in lang/:

    lang/en-US.lang      the source: every text, in English
    lang/de-DE.lang      the same keys, in German - and so on, one file
                         per language pack of Windows

A catalog is UTF-8, one text per line:

    # a comment
    page.busy.title = Server busy
    page.host_status.text = The document library answered with an error (HTTP {1}).

{1} ... {9} are filled in by the program (a number, a name), and every
translation has the ones its English text has. A key that ends in .html
holds a text with markup of its own - <b>, <code>, <a href="{1}"> and the
like (TAGS below): its translation has the same tags; every other text is
escaped where it is put into a page.

This script makes from the catalogs:

    src/common/uitext_gen.h   the number of every text (UI_...), the
                              languages, and the English texts - built into
                              the program, so that it has them without any
                              file and falls back to them
    lang/rc/<tag>.rc          the texts of one language as a string table:
                              the resource script of lang\\<tag>\\wopiui.dll,
                              the language DLL the service loads at start
                              (projects\\wopiui.vcxproj). None for English:
                              the program has it.
    projects/languages.props  the languages that have a catalog, as items
                              WopiLanguage: projects\\languages.vcxproj
                              builds wopiui.vcxproj once for each, and
                              the package's project signs the DLLs by it
    installer/wix/Languages.wxs
                              a component for each language DLL, in
                              lang\\<tag>\\ below the installation folder
                              (ComponentGroup cg_languages, Product.wxs)

The number of a text is its place in lang/en-US.lang; string 0 of every
table is the catalog's fingerprint (a hash of the keys in their order), so
that the service refuses a DLL that was made from another catalog instead
of showing the wrong texts under the right numbers.

    python3 -I tools/mk_lang.py               writes all of the above
    python3 -I tools/mk_lang.py --check       exit status 1 if one of them is
                                              not what this script makes, or a
                                              catalog breaks a rule below
    python3 -I tools/mk_lang.py --blobs DIR   also writes DIR/<tag>.ui for the
                                              test build, for every language
                                              but English (what plat_ui_load
                                              hands to uitext.c); with
                                              --check as well (e2e.py)

Every run - with --check or without - also sees that every text the
program names (UI_... in the C sources, {{key}} in web/ and onehtml.c,
'js.key' in the scripts) is in lang/en-US.lang, and that every text there
is named somewhere: a text nobody shows is translated for nothing.

The rules (--check): a catalog has only keys of the English one, each once;
a text has the placeholders and, for .html keys, the tags of the English
one; it is valid UTF-8 without control characters, at most 4000 characters
(a string of a string table holds 4097). A translation that lacks a key
is allowed - the service shows the English text there - and the script
says how many each language lacks.
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
LANG = os.path.join(ROOT, "lang")
HEADER = os.path.join(ROOT, "src", "common", "uitext_gen.h")
RC = os.path.join(LANG, "rc")
PROPS = os.path.join(ROOT, "projects", "languages.props")
WXS = os.path.join(ROOT, "installer", "wix", "Languages.wxs")
SOURCE = "en-US"

# The language packs of Windows (Windows Server takes every one of them):
# tag, name in English, name in the language itself, written right to left.
# Their order is the order of the table in the program; en-US comes first,
# the language every other falls back to.
LANGUAGES = (
    ("en-US", "English (United States)", "English (United States)", 0),
    ("ar-SA", "Arabic (Saudi Arabia)", "العربية (المملكة العربية السعودية)", 1),
    ("bg-BG", "Bulgarian (Bulgaria)", "български (България)", 0),
    ("ca-ES", "Catalan (Spain)", "català (Espanya)", 0),
    ("cs-CZ", "Czech (Czechia)", "čeština (Česko)", 0),
    ("da-DK", "Danish (Denmark)", "dansk (Danmark)", 0),
    ("de-DE", "German (Germany)", "Deutsch (Deutschland)", 0),
    ("el-GR", "Greek (Greece)", "Ελληνικά (Ελλάδα)", 0),
    ("en-GB", "English (United Kingdom)", "English (United Kingdom)", 0),
    ("es-ES", "Spanish (Spain)", "español (España)", 0),
    ("es-MX", "Spanish (Mexico)", "español (México)", 0),
    ("et-EE", "Estonian (Estonia)", "eesti (Eesti)", 0),
    ("eu-ES", "Basque (Spain)", "euskara (Espainia)", 0),
    ("fi-FI", "Finnish (Finland)", "suomi (Suomi)", 0),
    ("fr-CA", "French (Canada)", "français (Canada)", 0),
    ("fr-FR", "French (France)", "français (France)", 0),
    ("gl-ES", "Galician (Spain)", "galego (España)", 0),
    ("he-IL", "Hebrew (Israel)", "עברית (ישראל)", 1),
    ("hr-HR", "Croatian (Croatia)", "hrvatski (Hrvatska)", 0),
    ("hu-HU", "Hungarian (Hungary)", "magyar (Magyarország)", 0),
    ("id-ID", "Indonesian (Indonesia)", "Indonesia (Indonesia)", 0),
    ("it-IT", "Italian (Italy)", "italiano (Italia)", 0),
    ("ja-JP", "Japanese (Japan)", "日本語 (日本)", 0),
    ("ko-KR", "Korean (Korea)", "한국어 (대한민국)", 0),
    ("lt-LT", "Lithuanian (Lithuania)", "lietuvių (Lietuva)", 0),
    ("lv-LV", "Latvian (Latvia)", "latviešu (Latvija)", 0),
    ("nb-NO", "Norwegian Bokmal (Norway)", "norsk bokmål (Norge)", 0),
    ("nl-NL", "Dutch (Netherlands)", "Nederlands (Nederland)", 0),
    ("pl-PL", "Polish (Poland)", "polski (Polska)", 0),
    ("pt-BR", "Portuguese (Brazil)", "português (Brasil)", 0),
    ("pt-PT", "Portuguese (Portugal)", "português (Portugal)", 0),
    ("ro-RO", "Romanian (Romania)", "română (România)", 0),
    ("ru-RU", "Russian (Russia)", "русский (Россия)", 0),
    ("sk-SK", "Slovak (Slovakia)", "slovenčina (Slovensko)", 0),
    ("sl-SI", "Slovenian (Slovenia)", "slovenščina (Slovenija)", 0),
    ("sr-Latn-RS", "Serbian, Latin (Serbia)", "srpski (Srbija)", 0),
    ("sv-SE", "Swedish (Sweden)", "svenska (Sverige)", 0),
    ("th-TH", "Thai (Thailand)", "ไทย (ไทย)", 0),
    ("tr-TR", "Turkish (Turkiye)", "Türkçe (Türkiye)", 0),
    ("uk-UA", "Ukrainian (Ukraine)", "українська (Україна)", 0),
    ("vi-VN", "Vietnamese (Vietnam)", "Tiếng Việt (Việt Nam)", 0),
    ("zh-CN", "Chinese, Simplified (China)", "中文(中国)", 0),
    ("zh-TW", "Chinese, Traditional (Taiwan)", "中文(台灣)", 0),
)

# the markup a .html text may have, and nothing else
TAGS = ("a", "b", "code", "em", "strong", "kbd", "br", "i")
KEY = re.compile(r"^[a-z][a-z0-9_]*(?:\.[a-z0-9_]+)+$")
PLACEHOLDER = re.compile(r"\{([1-9])\}")
MAX_CHARS = 4000


class Fail(Exception):
    pass


def read_catalog(tag):
    """-> list of (key, text, line) in the order of the file"""
    path = os.path.join(LANG, tag + ".lang")
    with open(path, "rb") as f:
        raw = f.read()
    if raw.startswith(b"\xef\xbb\xbf"):
        raise Fail("lang/%s.lang: no byte order mark, please - plain UTF-8" % tag)
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as e:
        raise Fail("lang/%s.lang: not UTF-8 (%s)" % (tag, e))
    out, seen = [], set()
    for n, line in enumerate(text.replace("\r\n", "\n").split("\n"), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        if " = " not in line:
            raise Fail("lang/%s.lang, line %d: not of the form key = text" % (tag, n))
        key, value = line.split(" = ", 1)
        key, value = key.strip(), value.strip()
        if not KEY.match(key):
            raise Fail("lang/%s.lang, line %d: the key %r is not of lower-case words joined by dots" % (tag, n, key))
        if key in seen:
            raise Fail("lang/%s.lang, line %d: %s is there twice" % (tag, n, key))
        if not value:
            raise Fail("lang/%s.lang, line %d: %s has no text" % (tag, n, key))
        bad = [c for c in value if ord(c) < 32 or ord(c) == 127 or 0xd800 <= ord(c) <= 0xdfff]
        if bad:
            raise Fail("lang/%s.lang, line %d: %s holds a control character" % (tag, n, key))
        if len(value.encode("utf-16-le")) // 2 > MAX_CHARS:
            raise Fail("lang/%s.lang, line %d: %s is longer than %d characters" % (tag, n, key, MAX_CHARS))
        seen.add(key)
        out.append((key, value, n))
    return out


def tags_of(text):
    """the markup of a text, as a sorted list of its tags (name and, for a
    link, its target) - or None if it has markup that is not allowed"""
    found = []
    for m in re.finditer(r"<(/?)([a-z]+)((?:\s[^<>]*)?)\s*(/?)>", text):
        name, attrs = m.group(2), m.group(3).strip()
        if name not in TAGS:
            return None
        if attrs and not (name == "a" and re.fullmatch(r'href="\{[1-9]\}"(?: target="_blank" rel="noopener noreferrer")?',
                                                        attrs)):
            return None
        found.append(m.group(1) + name + (" " + attrs if attrs else ""))
    rest = re.sub(r"<(/?)([a-z]+)((?:\s[^<>]*)?)\s*(/?)>", "", text)
    if "<" in rest or ">" in rest:
        return None
    if re.search(r"&(?!(?:amp|lt|gt|quot|#39|nbsp|#8230|#8211|#8212);)", rest):
        return None
    return sorted(found)


def check_text(tag, key, text, english, line):
    if sorted(PLACEHOLDER.findall(text)) != sorted(PLACEHOLDER.findall(english)):
        raise Fail("lang/%s.lang, line %d: %s has the placeholders %s, the English text %s"
                   % (tag, line, key, sorted(set(PLACEHOLDER.findall(text))), sorted(set(PLACEHOLDER.findall(english)))))
    if re.search(r"\{(?![1-9]\})", text):
        raise Fail("lang/%s.lang, line %d: %s has a brace that is no placeholder {1} ... {9}" % (tag, line, key))
    if key.endswith(".html"):
        mine, theirs = tags_of(text), tags_of(english)
        if mine is None:
            raise Fail("lang/%s.lang, line %d: %s has markup that is not allowed (%s)" % (tag, line, key, ", ".join(TAGS)))
        if mine != theirs:
            raise Fail("lang/%s.lang, line %d: %s has the tags %s, the English text %s" % (tag, line, key, mine, theirs))


def load():
    english = read_catalog(SOURCE)
    keys = [k for k, _, _ in english]
    texts = {SOURCE: dict((k, v) for k, v, _ in english)}
    for k, v, n in english:
        check_text(SOURCE, k, v, v, n)
    for tag, _, _, _ in LANGUAGES[1:]:
        if not os.path.exists(os.path.join(LANG, tag + ".lang")):
            continue
        cat = read_catalog(tag)
        for k, v, n in cat:
            if k not in texts[SOURCE]:
                raise Fail("lang/%s.lang, line %d: %s is not a key of lang/%s.lang" % (tag, n, k, SOURCE))
            check_text(tag, k, v, texts[SOURCE][k], n)
        texts[tag] = dict((k, v) for k, v, _ in cat)
    stray = sorted(f for f in os.listdir(LANG) if f.endswith(".lang") and f[:-5] not in [t for t, _, _, _ in LANGUAGES])
    if stray:
        raise Fail("lang/: catalogs of no language this script knows: %s" % ", ".join(stray))
    return keys, texts


def fingerprint(keys):
    """FNV-1a, 32 bit, of the keys in their order: the same keys in the same
    order are the same numbers"""
    h = 0x811c9dc5
    for b in "\n".join(keys).encode("ascii"):
        h = ((h ^ b) * 0x01000193) & 0xffffffff
    return "%08x" % h


def ident(key):
    return "UI_" + key.upper().replace(".", "_")


def c_string(text):
    """a C string literal of UTF-8 bytes, in ASCII: octal escapes for the
    rest (three digits, so that no digit after one is read as part of it)"""
    out = []
    for b in text.encode("utf-8"):
        c = chr(b)
        if c in '"\\' or b < 32 or b > 126 or c == "?":
            out.append("\\%03o" % b)
        else:
            out.append(c)
    return '"' + "".join(out) + '"'


def header(keys, texts):
    fp = fingerprint(keys)
    have = [l for l in LANGUAGES if l[0] in texts]
    out = ["/*",
           " * Copyright (C) Bruli, 2026",
           " * SPDX-License-Identifier: GPL-3.0-only",
           " *",
           " * uitext_gen.h - the numbers of the texts a browser is shown, the",
           " * languages they exist in, and the English texts. Made by",
           " * tools/mk_lang.py from the catalogs in lang/ - change those and run the script; do",
           " * not edit this file. \"make check\" compares the two. uitext.c is the",
           " * code that uses it.",
           " */",
           "#ifndef WOPI_UITEXT_GEN_H",
           "#define WOPI_UITEXT_GEN_H",
           "",
           "/* the fingerprint of the catalog: string 0 of every language DLL */",
           "#define UI_CATALOG \"%s\"" % fp,
           "",
           "/* the texts, by their place in lang/%s.lang */" % SOURCE,
           "enum ui_id {",
           "    UI_CATALOG_ID = 0,"]
    for i, k in enumerate(keys, 1):
        out.append("    %s = %d," % (ident(k), i))
    out += ["    UI_COUNT = %d" % (len(keys) + 1), "};", "",
            "/* the languages there are catalogs of, English first: X(index, tag,",
            " * written right to left) */",
            "#define UI_NLANG %d" % len(have),
            "#define UI_LANGS(X) \\"]
    for i, (tag, _, _, rtl) in enumerate(have):
        out.append("    X(%d, \"%s\", %d)%s" % (i, tag, rtl, " \\" if i + 1 < len(have) else ""))
    out += ["",
            "/* the key of every text, in the order of the numbers: what a page of",
            " * web/ names a text by ({{key}}) */",
            "#define UI_KEYS(X) \\",
            "    X(UI_CATALOG_ID, \"catalog\") \\"]
    for i, k in enumerate(keys):
        out.append("    X(%s, \"%s\")%s" % (ident(k), k, " \\" if i + 1 < len(keys) else ""))
    out += ["",
            "/* the English texts, in the order of the numbers */",
            "#define UI_ENGLISH(X) \\",
            "    X(UI_CATALOG_ID, UI_CATALOG) \\"]
    for i, k in enumerate(keys):
        out.append("    X(%s, %s)%s" % (ident(k), c_string(texts[SOURCE][k]), " \\" if i + 1 < len(keys) else ""))
    out += ["", "#endif"]
    return "\n".join(out) + "\n"


def rc_string(text):
    # a string of a resource script: "" for a quote, \\ for a backslash
    return '"' + text.replace("\\", "\\\\").replace('"', '""') + '"'


def names(tag):
    for t, english, native, _ in LANGUAGES:
        if t == tag:
            return english, native
    raise Fail("no language %s" % tag)


def rc_file(tag, keys, texts):
    fp = fingerprint(keys)
    english = texts[SOURCE]
    mine = texts[tag]
    name = names(tag)[0]
    out = ["// lang\\rc\\%s.rc - the texts of the language DLL lang\\%s\\wopiui.dll" % (tag, tag),
           "// Made by tools/mk_lang.py from lang\\%s.lang - do not edit." % tag,
           "// Every text is there: a text the catalog lacks is the English one.",
           "// The string table is language-neutral (LANGUAGE 0, 0): LoadStringW",
           "// finds it whatever the language of the thread that asks - the DLL is",
           "// one language as a whole, its folder says which.",
           "#pragma code_page(65001)",
           "#include <winver.h>",
           "#include \"version.h\"",
           "LANGUAGE 0, 0",
           "",
           "STRINGTABLE",
           "BEGIN",
           "    0, %s" % rc_string(fp)]
    for i, k in enumerate(keys, 1):
        out.append("    %d, %s" % (i, rc_string(mine.get(k, english[k]))))
    out += ["END",
            "",
            "// the version of the build, as every file of the package has one: an",
            "// upgrade replaces a file by its version (Windows Installer's rules)",
            "VS_VERSION_INFO VERSIONINFO",
            " FILEVERSION     WOPI_VERSION_RC",
            " PRODUCTVERSION  WOPI_VERSION_RC",
            " FILEFLAGSMASK   0x3fL",
            " FILEFLAGS       0x0L",
            " FILEOS          VOS_NT_WINDOWS32",
            " FILETYPE        VFT_DLL",
            " FILESUBTYPE     0x0L",
            "BEGIN",
            "    BLOCK \"StringFileInfo\"",
            "    BEGIN",
            "        BLOCK \"000004b0\"",
            "        BEGIN",
            "            VALUE \"CompanyName\",      \"Systime GmbH\"",
            "            VALUE \"FileDescription\",  %s" % rc_string("Open Office Online Server texts: " + name),
            "            VALUE \"FileVersion\",      WOPI_VERSION_STR",
            "            VALUE \"InternalName\",     \"wopiui\"",
            "            VALUE \"LegalCopyright\",   \"Copyright (C) Bruli, 2026. GPL-3.0-only\"",
            "            VALUE \"OriginalFilename\", \"wopiui.dll\"",
            "            VALUE \"ProductName\",      \"Open Office Online Server\"",
            "            VALUE \"ProductVersion\",   WOPI_VERSION_STR",
            "        END",
            "    END",
            "    BLOCK \"VarFileInfo\"",
            "    BEGIN",
            "        VALUE \"Translation\", 0x0, 1200",
            "    END",
            "END",
            ""]
    return "\n".join(out)


def props_file(tags):
    out = ['<?xml version="1.0" encoding="utf-8"?>',
           "<!-- Copyright (C) Bruli, 2026. SPDX-License-Identifier: GPL-3.0-only -->",
           "<!--",
           "  languages.props - the languages that have a catalog in lang\\ (not",
           "  English, which is in the program): projects\\languages.vcxproj builds",
           "  projects\\wopiui.vcxproj once for each, into",
           "  bin\\<platform>\\<configuration>\\lang\\<tag>\\wopiui.dll. The package's",
           "  project (installer\\wix\\WopiServerSetupWix.wixproj) reads the list too:",
           "  it signs these DLLs with everything else it packs.",
           "  Made by tools/mk_lang.py - do not edit; a new catalog in lang\\ and the",
           "  script run again add a language here and in the package.",
           "-->",
           '<Project xmlns="http://schemas.microsoft.com/developer/msbuild/2003">',
           "  <ItemGroup>"]
    for t in tags:
        out.append('    <WopiLanguage Include="%s" />' % t)
    out += ["  </ItemGroup>", "</Project>", ""]
    return "\n".join(out)


def wix_id(tag):
    return tag.replace("-", "_")


def wxs_file(tags):
    out = ['<?xml version="1.0" encoding="utf-8"?>',
           "<!-- Copyright (C) Bruli, 2026. SPDX-License-Identifier: GPL-3.0-only -->",
           "<!--",
           "  Languages.wxs - the language DLLs: lang\\<tag>\\wopiui.dll below the",
           "  installation folder, where the service looks for them (winplat.c,",
           "  plat_ui_load). One component for each, its file the key path; the",
           "  group cg_languages is part of MainFeature (Product.wxs).",
           "  Made by tools/mk_lang.py from the catalogs in lang\\ - do not edit.",
           "-->",
           '<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi">',
           "  <Fragment>",
           '    <DirectoryRef Id="INSTALLFOLDER">',
           '      <Directory Id="LangDir" Name="lang">']
    for t in tags:
        i = wix_id(t)
        out += ['        <Directory Id="LangDir_%s" Name="%s">' % (i, t),
                '          <Component Id="c_lang_%s" Guid="*" Win64="yes">' % i,
                '            <File Id="fil_lang_%s" Name="wopiui.dll" KeyPath="yes" '
                'Source="$(var.BinDir)\\lang\\%s\\wopiui.dll" />' % (i, t),
                "          </Component>",
                "        </Directory>"]
    out += ["      </Directory>",
            "    </DirectoryRef>",
            "  </Fragment>",
            "  <Fragment>",
            '    <ComponentGroup Id="cg_languages">']
    for t in tags:
        out.append('      <ComponentRef Id="c_lang_%s" />' % wix_id(t))
    out += ["    </ComponentGroup>", "  </Fragment>", "</Wix>", ""]
    return "\n".join(out)


def blob(keys, texts, tag):
    """the format plat_ui_load hands to uitext.c: per text a 16-bit number, a
    16-bit length (both little-endian) and the UTF-8 bytes"""
    out = bytearray()
    pairs = [(0, fingerprint(keys))] + [(i, texts[tag][k]) for i, k in enumerate(keys, 1) if k in texts[tag]]
    for i, t in pairs:
        b = t.encode("utf-8")
        out += bytes((i & 255, i >> 8, len(b) & 255, len(b) >> 8)) + b
    return bytes(out)


def uses():
    """where the program names texts: UI_... in the C sources, {{key}} in the
    page parts of web/ and in onehtml.c, 'js.key' in the scripts"""
    named = {}
    def add(key, where):
        named.setdefault(key, where)
    for top in ("src",):
        for at, _, files in os.walk(os.path.join(ROOT, top)):
            for f in files:
                if not f.endswith((".c", ".h")) or f == "uitext_gen.h":
                    continue
                path = os.path.join(at, f)
                with open(path, encoding="utf-8", errors="replace") as fh:
                    text = re.sub(r"/\*.*?\*/", "", fh.read(), flags=re.S)
                rel = os.path.relpath(path, ROOT)
                for m in re.finditer(r"\bUI_([A-Z0-9_]+)\b", text):
                    add(("C", m.group(1)), rel)
                for m in re.finditer(r"\{\{([a-z0-9_.]+)(?:\|[^}]*)?\}\}", text):
                    add(("K", m.group(1)), rel)
                for m in re.finditer(r"'(js\.[a-z0-9_.]+)'", text):
                    add(("K", m.group(1)), rel)
    web = os.path.join(ROOT, "web")
    for f in sorted(os.listdir(web)):
        with open(os.path.join(web, f), encoding="utf-8") as fh:
            text = re.sub(r"/\*.*?\*/|<!--.*?-->", "", fh.read(), flags=re.S)
            text = re.sub(r"(?m)^\s*//.*$", "", text)
        for m in re.finditer(r"\{\{([a-z0-9_.]+)(?:\|[^}]*)?\}\}", text):
            add(("K", m.group(1)), "web/" + f)
        for m in re.finditer(r"'(js\.[a-z0-9_.]+)'", text):
            add(("K", m.group(1)), "web/" + f)
    return named


def check_uses(keys):
    """every text named is in the catalog, and every text of the catalog is
    named somewhere - a text nobody shows is a text translated for nothing"""
    named = uses()
    idents = dict((ident(k)[3:], k) for k in keys)
    missing = sorted("%s (%s)" % (n, w) for (kind, n), w in named.items()
                     if (kind == "K" and n not in keys) or
                        (kind == "C" and n not in idents and n not in ("CATALOG", "CATALOG_ID", "COUNT", "NLANG",
                                                                       "LANGS", "KEYS", "ENGLISH", "DSC_OF", "EN_ROW",
                                                                       "KEY_ROW", "TAG_ROW", "RTL_ROW",
                                                                       # WOPI's placeholder of a host's UI language
                                                                       "LLCC")))
    if missing:
        raise Fail("texts named that lang/%s.lang does not have: %s" % (SOURCE, ", ".join(missing)))
    used = set(n for (kind, n) in named if kind == "K") | set(idents[n] for (kind, n) in named
                                                              if kind == "C" and n in idents)
    unused = [k for k in keys if k not in used]
    if unused:
        raise Fail("texts of lang/%s.lang that nothing shows: %s" % (SOURCE, ", ".join(unused)))


def outputs(keys, texts):
    files = {HEADER: header(keys, texts)}
    # in the order of the table, English left out: the program has it
    tags = [t for t, _, _, _ in LANGUAGES[1:] if t in texts]
    for tag in tags:
        files[os.path.join(RC, tag + ".rc")] = rc_file(tag, keys, texts)
    files[PROPS] = props_file(tags)
    files[WXS] = wxs_file(tags)
    return files


def main(argv):
    try:
        keys, texts = load()
    except Fail as e:
        print("mk_lang: %s" % e)
        return 1
    files = outputs(keys, texts)
    missing = dict((t, len(keys) - len(texts[t])) for t in texts)
    try:
        check_uses(keys)
    except Fail as e:
        print("mk_lang: %s" % e)
        return 1
    if "--blobs" in argv:
        d = argv[argv.index("--blobs") + 1]
        os.makedirs(d, exist_ok=True)
        for tag in texts:
            if tag == SOURCE:
                continue
            with open(os.path.join(d, tag + ".ui"), "wb") as f:
                f.write(blob(keys, texts, tag))
    if "--check" in argv:
        bad = []
        for path, text in sorted(files.items()):
            try:
                with open(path, encoding="utf-8", newline="") as f:
                    have = f.read().replace("\r\n", "\n")
            except OSError:
                have = None
            if have != text:
                bad.append(os.path.relpath(path, ROOT))
        if os.path.isdir(RC):
            extra = sorted(f for f in os.listdir(RC) if os.path.join(RC, f) not in files)
            bad += ["lang/rc/" + f + " (no catalog)" for f in extra]
        if bad:
            print("mk_lang: not what tools/mk_lang.py makes from lang/*.lang - run the script: %s" % ", ".join(bad))
            return 1
        print("mk_lang: %d texts, %d languages (%s); the header and the string tables are what the catalogs make%s"
              % (len(keys), len(texts), fingerprint(keys),
                 "" if not any(missing.values()) else "; English where a catalog lacks a text: " +
                 ", ".join("%s %d" % (t, n) for t, n in sorted(missing.items()) if n)))
        return 0
    os.makedirs(RC, exist_ok=True)
    for path, text in files.items():
        # the property sheet with the line endings of the other project
        # files (.gitattributes); --check compares without regard to them
        with open(path, "w", encoding="utf-8", newline="\r\n" if path == PROPS else "\n") as f:
            f.write(text)
    for f in os.listdir(RC):
        if os.path.join(RC, f) not in files:
            os.remove(os.path.join(RC, f))
    print("mk_lang: %d texts in %d languages (%s)" % (len(keys), len(texts), fingerprint(keys)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
