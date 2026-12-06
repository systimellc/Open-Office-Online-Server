/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * uitext.h - the texts a browser is shown, in the language it asks for
 *
 * Every text of a page - a title, a message, the label of a button - has a
 * number (UI_..., uitext_gen.h) and exists in English, built into the
 * program, and in every language whose DLL the service found at its start
 * (lang\<tag>\wopiui.dll; plat_ui_load reads it). A request is answered in
 * the language its browser names first among those (Accept-Language,
 * ui_pick); without one, or with none that is here, in English. A text a
 * language lacks is its English one.
 *
 * The texts are descriptors, views of the English constants or of the data
 * a DLL gave: what a caller gets it must not change, and it lasts as long
 * as the process. The languages are read once, by ui_init at the start,
 * before any request: from then on nothing here changes, and no request
 * waits for another.
 *
 * Writing a text into a page: ui_put escapes it for HTML (a text of a .html
 * key has markup of its own and is put as it is) and puts the arguments in
 * place of {1}, {2}, {3} - escaped, whatever the text. ui_fmt does the same
 * into a string, without escaping, for a text that goes on to a routine
 * that escapes (a page title). ui_expand fills the {{key}} of a page of
 * web/, ui_json gives the texts of a script as a JSON object.
 */
#ifndef WOPI_UITEXT_H
#define WOPI_UITEXT_H

#include "dsc.h"
#include "buf.h"
#include "uitext_gen.h"

/* what Accept-Language headers decided so far: the language and its weight
 * (0..1000, the q of the header times 1000); lang -1 before anything */
typedef struct {
    int      lang;
    unsigned q;
} ui_choice;

int  ui_init(unsigned int zone, struct dsc$descriptor *report);
void ui_done(void);
int  ui_loaded(int lang);
const struct dsc$descriptor *ui_tag(int lang);
int  ui_rtl(int lang);

void ui_choice_init(ui_choice *c);
void ui_pick(ui_choice *c, const struct dsc$descriptor *accept);
int  ui_choice_lang(const ui_choice *c);
int  ui_match(const struct dsc$descriptor *range);

const struct dsc$descriptor *ui_text(int lang, unsigned id);
int  ui_id(const struct dsc$descriptor *key);
int  ui_put(buf *b, int lang, unsigned id, const struct dsc$descriptor *a1, const struct dsc$descriptor *a2,
            const struct dsc$descriptor *a3);
unsigned int ui_fmt(struct dsc$descriptor *out, int lang, unsigned id, const struct dsc$descriptor *a1,
                    const struct dsc$descriptor *a2, const struct dsc$descriptor *a3);
int  ui_expand(buf *b, int lang, const struct dsc64$descriptor *tmpl);
int  ui_json(buf *b, int lang, const struct dsc$descriptor *prefix);

#endif
