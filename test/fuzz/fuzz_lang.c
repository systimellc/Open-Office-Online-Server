/*
 * Copyright (C) Bruli, 2026
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, see
 * <https://www.gnu.org/licenses/>.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

/*
 * fuzz_lang.c - the texts of the pages (uitext.c) against bytes from outside
 *
 * The Accept-Language header is every browser's to write, and the server
 * parses it for every page it sends; the arguments of a text (a file
 * name, a host's answer) are someone else's too. What must hold:
 *
 *   ui_pick     chooses a language of the table, always; a range of
 *               weight 1 put first wins, whatever follows; ranges of
 *               weight 0 added anywhere change nothing; the same list
 *               given twice (two header lines) chooses what it chose once
 *   ui_put      puts an argument into a page escaped: no character of it
 *               can end the text or an attribute
 *   ui_json     gives the texts of a script with nothing that could end
 *               the script element they are put in, whatever the prefix
 *   ui_expand   copies a part of a page without markers as it is
 *
 * Every language of the table is there, as the service has them when all
 * their DLLs are installed: a file per language with the catalog's
 * fingerprint (posix_plat.c reads them in place of the DLLs).
 */
#include "fuzz.h"
#include "uitext.h"
#include <unistd.h>

/* the tags of the table, from the generated header: ui_tag answers for a
 * language only once it is loaded */
#define FZ_TAG(i, tag, rtl) tag,
static const char *const k_tags[UI_NLANG] = { UI_LANGS(FZ_TAG) };

/* once: a language file for every language of the table, then ui_init */
static void languages(void)
{
    static int done;
    char dir[] = "/tmp/wopi-fuzz-lang-XXXXXX", path[256];
    $DESCRIPTOR_D(report);
    int lang;
    if (done) return;
    done = 1;
    FZ_REQUIRE(mkdtemp(dir) != NULL, "a folder for the language files");
    for (lang = 1; lang < UI_NLANG; lang++) {
        static const char fp[] = UI_CATALOG;
        unsigned char head[4] = { 0, 0, (unsigned char) (sizeof fp - 1), 0 };
        FILE *f;
        snprintf(path, sizeof path, "%s/%s.ui", dir, k_tags[lang]);
        f = fopen(path, "wb");
        FZ_REQUIRE(f != NULL, "a language file");
        fwrite(head, 1, 4, f);
        fwrite(fp, 1, sizeof fp - 1, f);
        fclose(f);
    }
    setenv("WOPI_UI_DIR", dir, 1);
    FZ_REQUIRE(ui_init(0, &report), "ui_init");
    for (lang = 0; lang < UI_NLANG; lang++) FZ_REQUIRE(ui_loaded(lang), "every language is there");
    str$free1_dx(&report);
    /* read once, kept in memory: the files are not needed any more */
    for (lang = 1; lang < UI_NLANG; lang++) {
        snprintf(path, sizeof path, "%s/%s.ui", dir, k_tags[lang]);
        unlink(path);
    }
    rmdir(dir);
    unsetenv("WOPI_UI_DIR");
}

/* the language ui_pick chooses for the lines given, in turn */
static int pick(const struct dsc$descriptor *a, const struct dsc$descriptor *b)
{
    ui_choice c;
    int lang;
    ui_choice_init(&c);
    ui_pick(&c, a);
    if (b) ui_pick(&c, b);
    lang = ui_choice_lang(&c);
    FZ_REQUIRE(lang >= 0 && lang < UI_NLANG, "the choice is a language of the table");
    return lang;
}

static void check_pick(const struct dsc$descriptor *in, unsigned char which)
{
    static const $DESCRIPTOR(k_comma, ",");
    static const $DESCRIPTOR(k_zero, ";q=0");
    $DESCRIPTOR_D(first);
    $DESCRIPTOR_D(more);
    int lang = (int) (which % UI_NLANG), once = pick(in, NULL);
    const struct dsc$descriptor *tag = ui_tag(lang);
    FZ_REQUIRE(pick(in, in) == once, "the same list on two lines chooses what it chose on one");
    /* "tag," in front: weight 1, and the first of the highest weight
     * stays. The list may be cut where a descriptor ends - then it is no
     * longer the list the browser sent, and nothing is said. */
    if ($VMS_STATUS_SUCCESS(str$concat(&first, tag, &k_comma, in, DSC_END)) &&
        first.dsc$w_length == tag->dsc$w_length + 1 + in->dsc$w_length)
        FZ_REQUIRE(pick(&first, NULL) == lang, "a language of weight 1 put first is chosen");
    /* ", tag;q=0" at the end: a language that is refused is never chosen
     * and takes nothing away. Only where the list has fewer than 63
     * ranges: the 65th is not read at all (uitext.c reads 64). */
    {
        unsigned short i, commas = 0;
        for (i = 0; i < in->dsc$w_length; i++) commas += in->dsc$a_pointer[i] == ',';
        if (commas < 62 &&
            $VMS_STATUS_SUCCESS(str$concat(&more, in, &k_comma, tag, &k_zero, DSC_END)) &&
            more.dsc$w_length == in->dsc$w_length + 1 + tag->dsc$w_length + 4)
            FZ_REQUIRE(pick(&more, NULL) == once, "a range of weight 0 changes nothing");
    }
    str$free1_dx(&first);
    str$free1_dx(&more);
}

/* no byte that ends a text or an attribute, outside what the text brings */
static void check_put(const struct dsc$descriptor *arg, unsigned char which)
{
    buf b;
    uint64_t i;
    int lang = (int) (which % UI_NLANG);
    buf_init(&b, 0, 0);
    ui_put(&b, lang, UI_BAR_READONLY, arg, NULL, NULL);
    FZ_REQUIRE(!b.failed, "ui_put succeeds");
    for (i = 0; i < b.d.dsc64$q_length; i++) {
        char c = b.d.dsc64$pq_pointer[i];
        FZ_REQUIRE(c != '<' && c != '>' && c != '"' && c != '\'', "the argument is escaped (no < > \" ')");
    }
    buf_free(&b);
}

static void check_json(const struct dsc$descriptor *prefix, unsigned char which)
{
    buf b;
    uint64_t i;
    int lang = (int) (which % UI_NLANG);
    buf_init(&b, 0, 0);
    ui_json(&b, lang, prefix);
    FZ_REQUIRE(!b.failed && b.d.dsc64$q_length >= 2 && b.d.dsc64$pq_pointer[0] == '{' &&
               b.d.dsc64$pq_pointer[b.d.dsc64$q_length - 1] == '}', "ui_json gives an object");
    for (i = 0; i < b.d.dsc64$q_length; i++) {
        char c = b.d.dsc64$pq_pointer[i];
        FZ_REQUIRE(c != '<' && c != '>' && c != '&', "nothing in it could end the script element");
    }
    buf_free(&b);
}

static void check_expand(const uint8_t *data, size_t size, unsigned char which)
{
    buf b;
    size_t i;
    int markers = 0;
    struct dsc64$descriptor t;
    int lang = (int) (which % UI_NLANG);
    dsc64_view(&t, data, size);
    buf_init(&b, 0, 0);
    ui_expand(&b, lang, &t);
    FZ_REQUIRE(!b.failed, "ui_expand succeeds");
    for (i = 0; i + 1 < size; i++) markers |= data[i] == '{' && data[i + 1] == '{';
    if (!markers)
        FZ_REQUIRE(b.d.dsc64$q_length == size && (size == 0 || memcmp(b.d.dsc64$pq_pointer, data, size) == 0),
                   "a part without markers is copied as it is");
    buf_free(&b);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    /* the first byte chooses a language for the statements that need one;
     * the rest is the header, the argument, the prefix, the page */
    unsigned char which = size ? data[0] : 0;
    struct dsc$descriptor in = fz_view(size ? data + 1 : data, size ? size - 1 : 0);
    fz_setup();
    languages();
    {
        FZ_BEGIN();
        check_pick(&in, which);
        check_put(&in, which);
        check_json(&in, which);
        check_expand(size ? data + 1 : data, size ? size - 1 : 0, which);
        FZ_END();
    }
    return 0;
}
