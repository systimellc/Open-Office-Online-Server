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
 * uitext.c - the texts a browser is shown, in the language it asks for
 * (see uitext.h)
 *
 * Where the texts come from. English is built in (uitext_gen.h, made by
 * tools/mk_lang.py from lang/en-US.lang): the program has it without any
 * file, and every other language falls back to it. Every other language is
 * a DLL of its own, lang\<tag>\wopiui.dll next to the service, made from
 * lang/<tag>.lang: a string table and nothing else, which the platform
 * reads without running anything of it (plat_ui_load) and hands over as
 * records - per text a 16-bit number, a 16-bit length, both little-endian,
 * and the UTF-8 bytes. A language whose DLL is missing is not offered; a
 * DLL made from another catalog (its string 0, the fingerprint of the keys,
 * is not UI_CATALOG) is refused, because its numbers would name other
 * texts.
 *
 * What is checked of a DLL's data before a page shows it: every record lies
 * inside the data, its number is one of the catalog, and its text is UTF-8
 * without control characters. A record that fails is left out - the page
 * shows the English text there - and counted in the start's report.
 */
#include "uitext.h"
#include "plat.h"
#include "text.h"
#include "dscacc.h"   /* every table through its descriptor (rule 21) */

/* ---- the tables of uitext_gen.h, as descriptors ------------------------ */

#define UI_DSC_OF(lit) { sizeof(lit) - 1, DSC$K_DTYPE_T, DSC$K_CLASS_S, (char *) (lit) }
#define UI_EN_ROW(id, lit) [id] = UI_DSC_OF(lit),
#define UI_KEY_ROW(id, lit) [id] = UI_DSC_OF(lit),
#define UI_TAG_ROW(i, tag, rtl) [i] = UI_DSC_OF(tag),
#define UI_RTL_ROW(i, tag, rtl) [i] = (rtl),

/* another name of a language range and the tag it stands for (ui_alias) */
typedef struct tag_alias {
    const struct dsc$descriptor *from, *to;
} tag_alias;

/* Every table below is reached through its array descriptor (README,
 * coding standard 21): by the accessors english, key_at, tag_at, text_at
 * and data_at, and by arr_u8/arr_int/arr_u16, each of which tests the
 * place against its table. */
static const struct dsc$descriptor g_english_[UI_COUNT] = { UI_ENGLISH(UI_EN_ROW) };
static const struct dsc$descriptor g_keys_[UI_COUNT] = { UI_KEYS(UI_KEY_ROW) };
static const struct dsc$descriptor g_tags_[UI_NLANG] = { UI_LANGS(UI_TAG_ROW) };
static const unsigned char g_rtl_[UI_NLANG] = { UI_LANGS(UI_RTL_ROW) };
static const $ARRAY(g_english, g_english_);
static const $ARRAY(g_keys, g_keys_);
static const $ARRAY(g_tags, g_tags_);
static const $ARRAY(g_rtl, g_rtl_);

/* every language's texts, as views: of g_english, or of the language's
 * data - row lang of UI_COUNT texts (text_at) */
static struct dsc$descriptor g_text_[UI_NLANG * UI_COUNT];
static const $ARRAY(g_text, g_text_);
/* what a language DLL gave, kept for as long as the process runs */
static buf g_data_[UI_NLANG];
static const $ARRAY(g_data, g_data_);
static int g_have_[UI_NLANG];
static const $ARRAY(g_have, g_have_);
/* 1 for a text whose key ends in .html: it has markup of its own */
static unsigned char g_html_[UI_COUNT];
static const $ARRAY(g_html, g_html_);
/* the numbers in the order of their keys, for ui_id */
static unsigned short g_order_[UI_COUNT];
static const $ARRAY(g_order, g_order_);

/*
* Function: english
*
* Description: The English text of number id (uitext_gen.h).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       id         size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *english(size_t id)
{
    return (const struct dsc$descriptor *) arr_ref(&g_english, id, sizeof(struct dsc$descriptor));
}

/*
* Function: key_at
*
* Description: The key of text number id (uitext_gen.h).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       id         size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *key_at(size_t id)
{
    return (const struct dsc$descriptor *) arr_ref(&g_keys, id, sizeof(struct dsc$descriptor));
}

/*
* Function: tag_at
*
* Description: The language tag of language lang of the table (uitext_gen.h).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lang       size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static const struct dsc$descriptor *tag_at(size_t lang)
{
    return (const struct dsc$descriptor *) arr_ref(&g_tags, lang, sizeof(struct dsc$descriptor));
}

/*
* Function: text_at
*
* Description: Where text id of language lang is kept: a view of the English
*              text or of the language's data.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lang       size_t    -               IN
*       id         size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static struct dsc$descriptor *text_at(size_t lang, size_t id)
{
    /* the row is tested on its own: an id beyond UI_COUNT would otherwise
     * land in the next language's row, inside the table */
    PROGRAM_ERROR_IF(id >= UI_COUNT, "no text of the catalog");
    return (struct dsc$descriptor *) arr_ref(&g_text, lang * UI_COUNT + id, sizeof(struct dsc$descriptor));
}

/*
* Function: data_at
*
* Description: The data the DLL of language lang gave (a buf, kept while the
*              process runs).
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lang       size_t    -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-18  Bruli       Claude       New: every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static buf *data_at(size_t lang)
{
    return (buf *) arr_ref(&g_data, lang, sizeof(buf));
}

/*
* Function: ui_clean
*
* Description: 1 if a text of a DLL may be put into a page: UTF-8, and no
*              control character (a line break included - a text of the catalog
*              is one line).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       s          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if s is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ui_clean(const struct dsc$descriptor *s)
{
    DSC_IN(s);
    unsigned short i;
    if (!s->dsc$w_length || !utf8_valid_dx(s)) return 0;
    for (i = 0; i < s->dsc$w_length; i++)
        if (ch_at(s, i) < 0x20 || ch_at(s, i) == 0x7f) return 0;
    return 1;
}

/*
* Function: ui_parse
*
* Description: Takes the records of a language DLL (plat_ui_load) as the texts
*              of lang: each a view of data, which must live as long as the
*              views. The catalog's fingerprint must be there and be
*              UI_CATALOG; a record outside data ends the reading, a record
*              with a number beyond the catalog or a text that is not clean
*              (ui_clean) is left out and counted in *dropped. 1 if the
*              language is taken, 0 if not - its texts are then English.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       lang       int                 -               IN
*       data       dsc64$descriptor *  const           IN
*       dropped    unsigned int *      -               OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if data is not
*               a valid descriptor.
*               Changes g_text_.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ui_parse(int lang, const struct dsc64$descriptor *data, unsigned int *dropped)
{
    DSC64_IN(data);
    static const $DESCRIPTOR(catalog, UI_CATALOG);
    uint64_t off = 0;
    int fingerprint = 0;
    unsigned int i;
    *dropped = 0;
    for (i = 0; i < UI_COUNT; i++) *text_at(lang, i) = *english(i);
    for (;;) {
        unsigned int id, len;
        struct dsc$descriptor text;
        if (off == data->dsc64$q_length) break;
        /* byte by byte (rd_le16): the records follow each other without
         * alignment; the four bytes of the head must be there */
        if (data->dsc64$q_length - off < 4u) return 0;
        id = rd_le16(data, off);
        len = rd_le16(data, off + 2u);
        if (data->dsc64$q_length - off - 4 < len) return 0;
        if (!$VMS_STATUS_SUCCESS(dsc64_text(&text, data, off + 4, len))) return 0;
        off += 4u + len;
        if (id == UI_CATALOG_ID) {
            if (str$compare_eql(&text, &catalog) != 0) return 0;
            fingerprint = 1;
        } else if (id < UI_COUNT && ui_clean(&text)) {
            *text_at(lang, id) = text;
        } else {
            (*dropped)++;
        }
    }
    return fingerprint;
}

/*
* Function: ui_init
*
* Description: Makes the texts ready, before the first request: English from
*              the program, then every other language whose DLL the platform
*              finds and that is of this catalog (ui_parse). report gets one
*              line for the log: which languages there are, and which were
*              refused and why. 1 always - English is there in every case.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       zone       unsigned int      -               IN
*       report     dsc$descriptor *  -               IN/OUT
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if report is
*               not a valid descriptor.
*               Changes g_data_, g_have_, g_html_, g_order_ and g_text_.
*               Through plat_ui_load, ui_parse: loads libraries into the
*               process.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_init(unsigned int zone, struct dsc$descriptor *report)
{
    DSC_IN(report);
    static const $DESCRIPTOR(k_html, ".html");
    static const $DESCRIPTOR(k_lead, "languages: en-US");
    static const $DESCRIPTOR(k_sp, " ");
    /* each item of the two lists comes with the blank before it */
    static const $DESCRIPTOR(k_refused, "; refused (not of this catalog, or damaged):");
    static const $DESCRIPTOR(k_dropped, "; texts left out:");
    static const $DESCRIPTOR(k_colon, ":");
    $DESCRIPTOR_D(refused);
    $DESCRIPTOR_D(dropped_list);
    unsigned int i, j;
    int lang;
    for (i = 0; i < UI_COUNT; i++) {
        unsigned short n = key_at(i)->dsc$w_length;
        struct dsc$descriptor tail;
        *text_at(0, i) = *english(i);
        /* the key's last bytes, as long as ".html": a view, compared as a
         * whole (STR$COMPARE_EQL - no blank padding of the shorter) */
        dsc_part(&tail, key_at(i), n > k_html.dsc$w_length ? n - k_html.dsc$w_length : 0, k_html.dsc$w_length);
        arr_set_u8(&g_html, i, (unsigned) (n > k_html.dsc$w_length && str$compare_eql(&tail, &k_html) == 0));
        /* insertion sort by key: once, a few hundred keys */
        for (j = i; j > 0 && str$compare(key_at(arr_u16(&g_order, j - 1)), key_at(i)) > 0; j--) arr_set_u16(&g_order, j, arr_u16(&g_order, j - 1));
        arr_set_u16(&g_order, j, (uint32_t) i);
    }
    arr_set_int(&g_have, (size_t) 0, 1);
    str$copy_dx(report, &k_lead);
    for (lang = 1; lang < UI_NLANG; lang++) {
        unsigned int dropped = 0;
        arr_set_int(&g_have, (size_t) lang, 0);
        buf_init(data_at((size_t) lang), zone, 4u << 20);
        if (!plat_ui_load(tag_at((size_t) lang), UI_COUNT, data_at((size_t) lang))) {
            buf_free(data_at((size_t) lang));
            for (i = 0; i < UI_COUNT; i++) *text_at(lang, i) = *english(i);
            continue;
        }
        if (data_at((size_t) lang)->failed || !ui_parse(lang, &data_at((size_t) lang)->d, &dropped)) {
            str$concat(&refused, &refused, &k_sp, tag_at((size_t) lang), DSC_END);
            buf_free(data_at((size_t) lang));
            for (i = 0; i < UI_COUNT; i++) *text_at(lang, i) = *english(i);
            continue;
        }
        arr_set_int(&g_have, (size_t) lang, 1);
        str$concat(report, report, &k_sp, tag_at((size_t) lang), DSC_END);
        if (dropped) {
            str$concat(&dropped_list, &dropped_list, &k_sp, tag_at((size_t) lang), &k_colon, DSC_END);
            dsc_append_u64(&dropped_list, dropped);
        }
    }
    if (refused.dsc$w_length) str$concat(report, report, &k_refused, &refused, DSC_END);
    if (dropped_list.dsc$w_length) str$concat(report, report, &k_dropped, &dropped_list, DSC_END);
    str$free1_dx(&refused);
    str$free1_dx(&dropped_list);
    return 1;
}

/*
* Function: ui_done
*
* Description: Gives back what ui_init took: the data of every language DLL.
*              From then on every language is English again, as before ui_init
*              - a text asked for late (a message written while the service
*              stops) is the English one, never a view of freed data. Called
*              when the service stops, after the last request.
*
* Parameters:
*
*       None
*
* Side effects: Changes g_data_, g_have_ and g_text_.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
void ui_done(void)
{
    unsigned int i;
    int lang;
    for (lang = 1; lang < UI_NLANG; lang++) {
        if (!arr_int(&g_have, (size_t) lang)) continue;
        /* first the language is no longer there, then its texts point at
         * the English ones, and only then is the data they pointed at
         * given back */
        arr_set_int(&g_have, (size_t) lang, 0);
        for (i = 0; i < UI_COUNT; i++) *text_at(lang, i) = *english(i);
        buf_free(data_at((size_t) lang));
    }
}

/*
* Function: ui_loaded
*
* Description: 1 if lang is a language of the table whose texts are here
*              (English always), else 0.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lang       int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_loaded(int lang)
{
    return lang >= 0 && lang < UI_NLANG && arr_int(&g_have, (size_t) lang);
}

/*
* Function: ui_tag
*
* Description: The tag of lang (de-DE): what a page names its language by (html
*              lang). English for a number that is not a language.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lang       int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor *ui_tag(int lang)
{
    return tag_at(ui_loaded(lang) ? (size_t) lang : 0u);
}

/*
* Function: ui_rtl
*
* Description: 1 if lang is written from right to left (Arabic, Hebrew): its
*              pages say dir="rtl".
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lang       int       -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_rtl(int lang)
{
    return ui_loaded(lang) ? arr_u8(&g_rtl, (size_t) lang) : 0;
}

/*
* Function: ui_choice_init
*
* Description: A choice before any Accept-Language header: no language yet.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       c          ui_choice *  -               OUT
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*
* Copyright: (C) Bruli, 2026
*
*/
void ui_choice_init(ui_choice *c)
{
    c->lang = -1;
    c->q = 0;
}

/*
* Function: ui_choice_lang
*
* Description: The language the choice came to; English if no header named one
*              that is here.
*
* Parameters:
*
*       Parameter  Datatype     const/volatile  Input/Output/Both
*       c          ui_choice *  const           IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_choice_lang(const ui_choice *c)
{
    return c->lang >= 0 ? c->lang : 0;
}

/*
* Function: ui_find_tag
*
* Description: The language whose tag is tag, compared without regard to case
*              (de-de is de-DE), among those whose texts are here; -1 if none.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       tag        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tag is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ui_find_tag(const struct dsc$descriptor *tag)
{
    DSC_IN(tag);
    int lang;
    for (lang = 0; lang < UI_NLANG; lang++)
        if (arr_int(&g_have, (size_t) lang) && tag_at((size_t) lang)->dsc$w_length == tag->dsc$w_length &&
            str$case_blind_compare(tag_at((size_t) lang), tag) == 0)
            return lang;
    return -1;
}

/*
* Function: ui_alias
*
* Description: The language a range stands for that is not a tag of the table,
*              or the language a bare language name means where the table has
*              it in more than one country: fr is fr-FR, not fr-CA; zh-Hant and
*              zh-HK are the traditional script (zh-TW); es-419 and the
*              countries of Latin America are es-MX; nn and no are nb-NO; sr is
*              the Latin script, the only one there is here; iw and in are the
*              old codes of Hebrew and Indonesian. -1 if range is none of
*              these, or that language is not here.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       range      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if range is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ui_alias(const struct dsc$descriptor *range)
{
    DSC_IN(range);
    /* pairs: what a browser may send, and the tag of the table */
    static const $DESCRIPTOR(a_en, "en");           static const $DESCRIPTOR(t_en_us, "en-US");
    static const $DESCRIPTOR(a_en_au, "en-AU");     static const $DESCRIPTOR(t_en_gb, "en-GB");
    static const $DESCRIPTOR(a_en_nz, "en-NZ");
    static const $DESCRIPTOR(a_en_ie, "en-IE");
    static const $DESCRIPTOR(a_en_za, "en-ZA");
    static const $DESCRIPTOR(a_en_in, "en-IN");
    static const $DESCRIPTOR(a_fr, "fr");           static const $DESCRIPTOR(t_fr_fr, "fr-FR");
    static const $DESCRIPTOR(a_es, "es");           static const $DESCRIPTOR(t_es_es, "es-ES");
    static const $DESCRIPTOR(a_es_419, "es-419");   static const $DESCRIPTOR(t_es_mx, "es-MX");
    static const $DESCRIPTOR(a_es_ar, "es-AR");
    static const $DESCRIPTOR(a_es_bo, "es-BO");
    static const $DESCRIPTOR(a_es_cl, "es-CL");
    static const $DESCRIPTOR(a_es_co, "es-CO");
    static const $DESCRIPTOR(a_es_cr, "es-CR");
    static const $DESCRIPTOR(a_es_cu, "es-CU");
    static const $DESCRIPTOR(a_es_do, "es-DO");
    static const $DESCRIPTOR(a_es_ec, "es-EC");
    static const $DESCRIPTOR(a_es_gt, "es-GT");
    static const $DESCRIPTOR(a_es_hn, "es-HN");
    static const $DESCRIPTOR(a_es_ni, "es-NI");
    static const $DESCRIPTOR(a_es_pa, "es-PA");
    static const $DESCRIPTOR(a_es_pe, "es-PE");
    static const $DESCRIPTOR(a_es_pr, "es-PR");
    static const $DESCRIPTOR(a_es_py, "es-PY");
    static const $DESCRIPTOR(a_es_sv, "es-SV");
    static const $DESCRIPTOR(a_es_us, "es-US");
    static const $DESCRIPTOR(a_es_uy, "es-UY");
    static const $DESCRIPTOR(a_es_ve, "es-VE");
    static const $DESCRIPTOR(a_pt, "pt");           static const $DESCRIPTOR(t_pt_br, "pt-BR");
    static const $DESCRIPTOR(a_zh, "zh");           static const $DESCRIPTOR(t_zh_cn, "zh-CN");
    static const $DESCRIPTOR(a_zh_hans, "zh-Hans");
    static const $DESCRIPTOR(a_zh_sg, "zh-SG");
    static const $DESCRIPTOR(a_zh_hant, "zh-Hant"); static const $DESCRIPTOR(t_zh_tw, "zh-TW");
    static const $DESCRIPTOR(a_zh_hk, "zh-HK");
    static const $DESCRIPTOR(a_zh_mo, "zh-MO");
    static const $DESCRIPTOR(a_no, "no");           static const $DESCRIPTOR(t_nb_no, "nb-NO");
    static const $DESCRIPTOR(a_nn, "nn");
    static const $DESCRIPTOR(a_nb, "nb");
    static const $DESCRIPTOR(a_sr, "sr");           static const $DESCRIPTOR(t_sr, "sr-Latn-RS");
    static const $DESCRIPTOR(a_sr_latn, "sr-Latn");
    static const $DESCRIPTOR(a_iw, "iw");           static const $DESCRIPTOR(t_he, "he-IL");
    static const $DESCRIPTOR(a_in, "in");           static const $DESCRIPTOR(t_id, "id-ID");
    static const tag_alias map_[] = {
        { &a_en, &t_en_us }, { &a_en_au, &t_en_gb }, { &a_en_nz, &t_en_gb }, { &a_en_ie, &t_en_gb },
        { &a_en_za, &t_en_gb }, { &a_en_in, &t_en_gb }, { &a_fr, &t_fr_fr }, { &a_es, &t_es_es },
        { &a_es_419, &t_es_mx }, { &a_es_ar, &t_es_mx }, { &a_es_bo, &t_es_mx }, { &a_es_cl, &t_es_mx },
        { &a_es_co, &t_es_mx }, { &a_es_cr, &t_es_mx }, { &a_es_cu, &t_es_mx }, { &a_es_do, &t_es_mx },
        { &a_es_ec, &t_es_mx }, { &a_es_gt, &t_es_mx }, { &a_es_hn, &t_es_mx }, { &a_es_ni, &t_es_mx },
        { &a_es_pa, &t_es_mx }, { &a_es_pe, &t_es_mx }, { &a_es_pr, &t_es_mx }, { &a_es_py, &t_es_mx },
        { &a_es_sv, &t_es_mx }, { &a_es_us, &t_es_mx }, { &a_es_uy, &t_es_mx }, { &a_es_ve, &t_es_mx },
        { &a_pt, &t_pt_br }, { &a_zh, &t_zh_cn }, { &a_zh_hans, &t_zh_cn }, { &a_zh_sg, &t_zh_cn },
        { &a_zh_hant, &t_zh_tw }, { &a_zh_hk, &t_zh_tw }, { &a_zh_mo, &t_zh_tw }, { &a_no, &t_nb_no },
        { &a_nn, &t_nb_no }, { &a_nb, &t_nb_no }, { &a_sr, &t_sr }, { &a_sr_latn, &t_sr }, { &a_iw, &t_he },
        { &a_in, &t_id },
    };
    static const $ARRAY(map, map_);
    const tag_alias *m;
    size_t i;
    int found = -1;
    for (i = 0; found < 0 && i < arr_count(&map); i++) {
        m = (const tag_alias *) arr_ref(&map, i, sizeof(tag_alias));
        if (m->from->dsc$w_length == range->dsc$w_length && str$case_blind_compare(m->from, range) == 0)
            found = ui_find_tag(m->to);
    }
    return found;
}

/*
* Function: ui_match
*
* Description: The language one range of an Accept-Language header asks for,
*              among those that are here; -1 if none. * is English. A range is
*              looked up as RFC 4647 looks up a tag: as it is, then without its
*              last subtag, and so on (de-CH-1996, de-CH, de) - each time as a
*              tag of the table and as a name ui_alias knows. What is left at
*              the end, the language alone, is then the first language of the
*              table with that language (de is de-DE). A range of other
*              characters than letters, digits and hyphens, or longer than a
*              tag can be, asks for nothing.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       range      dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if range is not
*               a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-13  Bruli       Claude       Shorter views made by dsc_part, not by assigning a length or a class
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_match(const struct dsc$descriptor *range)
{
    DSC_IN(range);
    static const $DESCRIPTOR(k_any, "*");
    static const $DESCRIPTOR(k_set, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-");
    struct dsc$descriptor cut;
    int lang, at;
    if (range->dsc$w_length == 1 && str$compare_eql(range, &k_any) == 0) return 0;
    if (!range->dsc$w_length || range->dsc$w_length > 35 || str$find_first_not_in_set(range, &k_set) != 0) return -1;
    /* cut is a view of range, a shorter piece of it at each step - made by
     * dsc_part each time, never by changing a length in place */
    dsc_part(&cut, range, 0, range->dsc$w_length);
    for (;;) {
        if ((lang = ui_find_tag(&cut)) >= 0) return lang;
        if ((lang = ui_alias(&cut)) >= 0) return lang;
        at = dsc_rposition(&cut, '-');
        if (at <= 1) break;
        dsc_part(&cut, range, 0, (size_t) (at - 1));
    }
    /* the language alone: the first of the table that has it */
    for (lang = 0; lang < UI_NLANG; lang++) {
        struct dsc$descriptor primary;
        dsc_part(&primary, tag_at((size_t) lang), 0, tag_at((size_t) lang)->dsc$w_length);
        at = dsc_rposition(&primary, '-');
        if (!arr_int(&g_have, (size_t) lang)) continue;
        /* the tags have one or two hyphens; the language is before the first */
        while (at > 1) {
            dsc_part(&primary, tag_at((size_t) lang), 0, (size_t) (at - 1));
            at = dsc_rposition(&primary, '-');
        }
        if (primary.dsc$w_length == cut.dsc$w_length && str$case_blind_compare(&primary, &cut) == 0) return lang;
    }
    return -1;
}

/*
* Function: ui_weight
*
* Description: The weight of a q parameter (q=0.8), as thousandths: 800. The
*              forms of RFC 9110 only - 0 or 1, a point and at most three
*              digits, 1 with only zeros after the point; -1 for anything else
*              (the range is then ignored, as a range with a q it cannot read
*              would be guessed at otherwise).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       v          dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if v is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ui_weight(const struct dsc$descriptor *v)
{
    DSC_IN(v);
    unsigned short n = v->dsc$w_length, i;
    int w, scale = 100;
    if (n < 1 || n > 5 || (ch_at(v, 0) != '0' && ch_at(v, 0) != '1')) return -1;
    w = (ch_at(v, 0) - '0') * 1000;
    if (n == 1) return w;
    if (ch_at(v, 1) != '.') return -1;
    for (i = 2; i < n; i++) {
        if (ch_at(v, i) < '0' || ch_at(v, i) > '9') return -1;
        w += (ch_at(v, i) - '0') * scale;
        scale /= 10;
    }
    return w > 1000 ? -1 : w;
}

/*
* Function: ui_pick
*
* Description: Weighs the ranges of one Accept-Language header (one line of it:
*              a request may spread the list over several, each is given here
*              in turn): a range that names a language that is here replaces
*              the choice if its weight is higher - the first of two of the
*              same weight stays. A weight of 0 says "not this one" and is
*              never chosen. Ranges are separated by commas, a weight follows
*              its range after a semicolon (de-CH;q=0.9); blanks around either
*              are allowed, other parameters ignored.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       c          ui_choice *       -               IN/OUT
*       accept     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if accept is
*               not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*
* Copyright: (C) Bruli, 2026
*
*/
void ui_pick(ui_choice *c, const struct dsc$descriptor *accept)
{
    DSC_IN(accept);
    static const $DESCRIPTOR(k_comma, ",");
    static const $DESCRIPTOR(k_semi, ";");
    static const $DESCRIPTOR(k_q, "q=");
    static const $DESCRIPTOR(k_blanks, " \t");
    static const int first = 0;
    $DESCRIPTOR_D(item);
    $DESCRIPTOR_D(part);
    $DESCRIPTOR_D(range);
    $DESCRIPTOR_D(param);
    int n, k;
    /* at most 64 ranges: a list longer than that is no browser's */
    for (n = 0; n < 64; n++) {
        int w = 1000, lang;
        unsigned short len;
        if (!$VMS_STATUS_SUCCESS(str$element(&item, &n, &k_comma, accept))) break;
        if (!$VMS_STATUS_SUCCESS(str$element(&part, &first, &k_semi, &item))) continue;
        /* STR$TRIM takes the blanks off the end; those in front are
         * stepped over below, in a view */
        if (!$VMS_STATUS_SUCCESS(str$trim(&range, &part, &len))) continue;
        /* the parameters: q=, the others are ignored */
        for (k = 1; k < 8; k++) {
            unsigned short plen;
            int at;
            struct dsc$descriptor value, name, number;
            if (!$VMS_STATUS_SUCCESS(str$element(&part, &k, &k_semi, &item))) break;
            if (!$VMS_STATUS_SUCCESS(str$trim(&param, &part, &plen))) break;
            /* a view from the first character that is no blank (STR$
             * position, 1-based; 0 if all are blanks - and 1 for a string
             * of no characters, as the OpenVMS manual has it: the view is
             * empty either way) */
            at = str$find_first_not_in_set(&param, &k_blanks);
            dsc_part(&value, &param, at > 0 ? (size_t) (at - 1) : param.dsc$w_length, param.dsc$w_length);
            /* "q=" in either case: parameter names are case-insensitive
             * (RFC 9110, 5.6.6) */
            dsc_part(&name, &value, 0, 2);
            if (name.dsc$w_length == 2 && str$case_blind_compare(&name, &k_q) == 0) {
                dsc_part(&number, &value, 2, value.dsc$w_length);
                w = ui_weight(&number);
            }
        }
        {
            struct dsc$descriptor r;
            int at = str$find_first_not_in_set(&range, &k_blanks);
            dsc_part(&r, &range, at > 0 ? (size_t) (at - 1) : range.dsc$w_length, range.dsc$w_length);
            /* a weight of 0, or one that is not a weight (above 1, more
             * than three decimals): not this range */
            if (w <= 0 || (lang = ui_match(&r)) < 0) continue;
            if (c->lang < 0 || (unsigned) w > c->q) {
                c->lang = lang;
                c->q = (unsigned) w;
            }
        }
    }
    str$free1_dx(&item);
    str$free1_dx(&part);
    str$free1_dx(&range);
    str$free1_dx(&param);
}

/*
* Function: ui_text
*
* Description: The text id in lang: the language's own, or the English one
*              where it has none, or for a number that is not a language. An
*              empty text for a number that is not a text.
*
* Parameters:
*
*       Parameter  Datatype  const/volatile  Input/Output/Both
*       lang       int       -               IN
*       id         unsigned  -               IN
*
* Side effects: None.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
const struct dsc$descriptor *ui_text(int lang, unsigned id)
{
    static const $DESCRIPTOR(none, "");
    if (id >= UI_COUNT) return &none;
    /* English straight from the program's table: also before ui_init, for
     * the code that runs before the service starts (and the unit tests) */
    if (lang <= 0 || !ui_loaded(lang)) return english(id);
    return text_at(lang, id);
}

/*
* Function: ui_id
*
* Description: The number of the text whose key is key (page.busy.title), or
*              -1: a binary search in the keys' order (g_order, made by
*              ui_init).
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       key        dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if key is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_id(const struct dsc$descriptor *key)
{
    DSC_IN(key);
    int lo = 0, hi = UI_COUNT - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        int id = (int) arr_u16(&g_order, (size_t) mid);     /* the mid-th key's number */
        int cmp = str$compare(key_at((size_t) id), key);
        /* STR$COMPARE pads the shorter string with blanks: "equal" is made
         * sure of with STR$COMPARE_EQL, which does not */
        if (cmp == 0) return str$compare_eql(key_at((size_t) id), key) == 0 ? id : -1;
        if (cmp < 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

/*
* Function: ui_arg
*
* Description: Where the text has a placeholder {1} ... {9} at its byte off:
*              its number, 1 to 9; 0 if there is none there.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       t          dsc$descriptor *  const           IN
*       off        unsigned short    -               IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if t is not a
*               valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
static int ui_arg(const struct dsc$descriptor *t, unsigned short off)
{
    DSC_IN(t);
    if (off + 3u > t->dsc$w_length || ch_at(t, off) != '{' || ch_at(t, off + 2) != '}') return 0;
    return ch_at(t, off + 1) >= '1' && ch_at(t, off + 1) <= '9' ? ch_at(t, off + 1) - '0' : 0;
}

/*
* Function: ui_put
*
* Description: Appends the text id of lang to b, HTML-escaped - unless its key
*              ends in .html, whose texts have markup of their own (checked by
*              tools/mk_lang.py) and go in as they are. {1}, {2}, {3} are
*              replaced by a1, a2, a3, always escaped; a placeholder without an
*              argument (NULL) is left out. 1, or 0 if b has failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       lang       int               -               IN
*       id         unsigned          -               IN
*       a1         dsc$descriptor *  const           IN
*       a2         dsc$descriptor *  const           IN
*       a3         dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if a1, a2 or a3
*               are not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_put(buf *b, int lang, unsigned id, const struct dsc$descriptor *a1, const struct dsc$descriptor *a2,
           const struct dsc$descriptor *a3)
{
    BLK_IN(b, buf);
    DSC_IN_OPT(a1);
    DSC_IN_OPT(a2);
    DSC_IN_OPT(a3);
    const struct dsc$descriptor *t = ui_text(lang, id);
    const struct dsc$descriptor *args_[3] = { a1, a2, a3 };
    struct dsc$descriptor_a args;      /* the arguments by number, {1} to {3} */
    const struct dsc$descriptor *arg;
    int raw = id < UI_COUNT && arr_u8(&g_html, id);
    unsigned short i, from = 0;
    ARR_OF(args, args_);
    for (i = 0; i < t->dsc$w_length; i++) {
        int n = ui_arg(t, i);
        struct dsc$descriptor piece;
        if (!n) continue;
        dsc_part(&piece, t, from, i - from);
        if (raw) buf_append(b, &piece);
        else buf_append_esc(b, &piece);
        arg = n <= 3 ? (const struct dsc$descriptor *) arr_ptr(&args, (size_t) (n - 1)) : NULL;
        if (arg) buf_append_esc(b, arg);
        from = (unsigned short) (i + 3);
        i = (unsigned short) (i + 2);
    }
    {
        struct dsc$descriptor rest;
        dsc_part(&rest, t, from, t->dsc$w_length - from);
        if (raw) buf_append(b, &rest);
        else buf_append_esc(b, &rest);
    }
    return !b->failed;
}

/*
* Function: ui_fmt
*
* Description: The text id of lang with {1}, {2}, {3} replaced by a1, a2, a3
*              (NULL: left out), appended to out as it is - for a text that
*              goes on to a routine that escapes it (a page title, a message of
*              page_anc). STR$ status.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       out        dsc$descriptor *  -               IN/OUT
*       lang       int               -               IN
*       id         unsigned          -               IN
*       a1         dsc$descriptor *  const           IN
*       a2         dsc$descriptor *  const           IN
*       a3         dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if out, a1, a2
*               or a3 are not a valid descriptor.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
unsigned int ui_fmt(struct dsc$descriptor *out, int lang, unsigned id, const struct dsc$descriptor *a1,
                    const struct dsc$descriptor *a2, const struct dsc$descriptor *a3)
{
    DSC_IN(out);
    DSC_IN(a1);
    DSC_IN_OPT(a2);
    DSC_IN_OPT(a3);
    const struct dsc$descriptor *t = ui_text(lang, id);
    const struct dsc$descriptor *args_[3] = { a1, a2, a3 };
    struct dsc$descriptor_a args;      /* the arguments by number, {1} to {3} */
    const struct dsc$descriptor *arg;
    unsigned short i, from = 0;
    unsigned int st = SS$_NORMAL;
    ARR_OF(args, args_);
    for (i = 0; i < t->dsc$w_length && $VMS_STATUS_SUCCESS(st); i++) {
        int n = ui_arg(t, i);
        struct dsc$descriptor piece;
        if (!n) continue;
        dsc_part(&piece, t, from, i - from);
        st = str$append(out, &piece);
        arg = n <= 3 ? (const struct dsc$descriptor *) arr_ptr(&args, (size_t) (n - 1)) : NULL;
        if ($VMS_STATUS_SUCCESS(st) && arg) st = str$append(out, arg);
        from = (unsigned short) (i + 3);
        i = (unsigned short) (i + 2);
    }
    if ($VMS_STATUS_SUCCESS(st)) {
        struct dsc$descriptor rest;
        dsc_part(&rest, t, from, t->dsc$w_length - from);
        st = str$append(out, &rest);
    }
    return st;
}

/*
* Function: ui_expand
*
* Description: Appends a page part of web/ (tmpl) to b with every {{key}}
*              replaced by the text of that key in lang, escaped - quotation
*              marks included, so that a key may stand inside an attribute
*              (title="{{editor.save}}"); a .html text goes in as it is.
*              {{key|argument}} puts the argument in place of the text's {1}
*              (escaped). A marker whose key the catalog does not have stays as
*              it is, visible on the page; make check finds every key of web/
*              in the catalog before it gets that far (tools/mk_lang.py). 1, or
*              0 if b has failed.
*
* Parameters:
*
*       Parameter  Datatype            const/volatile  Input/Output/Both
*       b          buf *               -               IN/OUT
*       lang       int                 -               IN
*       tmpl       dsc64$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if tmpl is not
*               a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-13  Bruli       Claude       The key a piece of the marker made by dsc_part, no length assigned
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_expand(buf *b, int lang, const struct dsc64$descriptor *tmpl)
{
    BLK_IN(b, buf);
    DSC64_IN(tmpl);
    static const $DESCRIPTOR(k_open, "{{");
    static const $DESCRIPTOR(k_close, "}}");
    static const $DESCRIPTOR(k_bar, "|");
    static const int first = 1;
    uint64_t from = 0;
    for (;;) {
        struct dsc64$descriptor piece;
        struct dsc$descriptor whole, key;
        uint64_t at = dsc64_find(tmpl, from, &k_open), end;
        int id;
        if (at == DSC64_NONE) break;
        end = dsc64_find(tmpl, at + 2, &k_close);
        /* a key is short; a {{ without its }} close by is no marker */
        struct dsc$descriptor arg;
        int bar;
        if (end == DSC64_NONE || end - at - 2 > 96 ||
            !$VMS_STATUS_SUCCESS(dsc64_text(&whole, tmpl, at + 2, end - at - 2))) {
            dsc64_part(&piece, tmpl, from, at + 2 - from);
            buf_append64(b, &piece);
            from = at + 2;
            continue;
        }
        /* {{key|argument}}: the argument is the text's {1} (a number the
         * page was made with, onehtml.c) */
        bar = str$position(&whole, &k_bar, &first);
        dsc_part(&key, &whole, 0, bar > 0 ? (size_t) (bar - 1) : whole.dsc$w_length);
        if (bar > 0) dsc_part(&arg, &whole, (size_t) bar, DSC_MAX);
        if ((id = ui_id(&key)) < 0) {
            dsc64_part(&piece, tmpl, from, at + 2 - from);
            buf_append64(b, &piece);
            from = at + 2;
            continue;
        }
        dsc64_part(&piece, tmpl, from, at - from);
        buf_append64(b, &piece);
        ui_put(b, lang, (unsigned) id, bar > 0 ? &arg : NULL, NULL, NULL);
        from = end + 2;
    }
    {
        struct dsc64$descriptor rest;
        dsc64_part(&rest, tmpl, from, tmpl->dsc64$q_length - from);
        buf_append64(b, &rest);
    }
    return !b->failed;
}

/*
* Function: ui_json
*
* Description: Appends the texts whose keys begin with prefix (js.) as a JSON
*              object - {"js.copied":"Copied",...} - for the script of a page,
*              which reads it from an element that is not run (<script
*              type="application/json">). Quotation mark and backslash are
*              escaped as JSON escapes them, and <, > and & as < ... as well,
*              so that no text can end the element it stands in. 1, or 0 if b
*              has failed.
*
* Parameters:
*
*       Parameter  Datatype          const/volatile  Input/Output/Both
*       b          buf *             -               IN/OUT
*       lang       int               -               IN
*       prefix     dsc$descriptor *  const           IN
*
* Side effects: Stops the process with a stack dump (dsc_fatal) if prefix is
*               not a valid descriptor.
*               Stops the process with a stack dump (blk_fatal) if b is not a
*               valid buf.
*
* Change history:
*
*   Date        Designer    Coder        What was changed
*   2026-12-06  Bruli       Claude       Written: language DLLs
*   2026-12-12  Bruli       Claude       Its control block parameters checked (BLK_IN)
*   2026-12-18  Bruli       Claude       Every access through its descriptor (dscacc.h, rule 21)
*
* Copyright: (C) Bruli, 2026
*
*/
int ui_json(buf *b, int lang, const struct dsc$descriptor *prefix)
{
    BLK_IN(b, buf);
    DSC_IN(prefix);
    static const $DESCRIPTOR(k_open, "{");
    static const $DESCRIPTOR(k_close, "}");
    static const $DESCRIPTOR(k_comma, ",");
    static const $DESCRIPTOR(k_quote, "\"");
    static const $DESCRIPTOR(k_colon, "\":\"");
    static const $DESCRIPTOR(k_lt, "\\u003c");
    static const $DESCRIPTOR(k_gt, "\\u003e");
    static const $DESCRIPTOR(k_amp, "\\u0026");
    unsigned int id;
    int first = 1;
    buf_append(b, &k_open);
    for (id = 1; id < UI_COUNT; id++) {
        $DESCRIPTOR_D(esc);
        unsigned short i, from = 0;
        struct dsc$descriptor head;
        /* the key's first bytes, as long as the prefix: a view; a key
         * shorter than the prefix gives a shorter view, which is unequal */
        dsc_part(&head, key_at(id), 0, prefix->dsc$w_length);
        if (str$compare_eql(&head, prefix) != 0) continue;
        if (!$VMS_STATUS_SUCCESS(json_text_append(&esc, ui_text(lang, id), DSC_MAX))) {
            str$free1_dx(&esc);
            b->failed = 1;
            break;
        }
        if (!first) buf_append(b, &k_comma);
        first = 0;
        buf_append(b, &k_quote);
        buf_append(b, key_at(id));
        buf_append(b, &k_colon);
        for (i = 0; i < esc.dsc$w_length; i++) {
            unsigned c = ch_at(&esc, i);
            struct dsc$descriptor piece;
            if (c != '<' && c != '>' && c != '&') continue;
            dsc_part(&piece, &esc, from, i - from);
            buf_append(b, &piece);
            buf_append(b, c == '<' ? &k_lt : c == '>' ? &k_gt : &k_amp);
            from = (unsigned short) (i + 1);
        }
        {
            struct dsc$descriptor rest;
            dsc_part(&rest, &esc, from, esc.dsc$w_length - from);
            buf_append(b, &rest);
        }
        buf_append(b, &k_quote);
        str$free1_dx(&esc);
    }
    buf_append(b, &k_close);
    return !b->failed;
}
