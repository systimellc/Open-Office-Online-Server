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
 * lok_abi.h - declarations of the LibreOfficeKit C ABI
 *
 * Written from the member order of upstream
 * include/LibreOfficeKit/LibreOfficeKit.h and checked against LibreOffice
 * 24.2 (structure sizes reported by nSize, every function used here
 * called successfully). Own declarations rather than the upstream header,
 * because the worker needs no other LibreOffice SDK file.
 *
 * Both classes only ever grow at the end; nSize tells which members a
 * given LibreOffice provides, and the worker checks it before it calls
 * anything (LOK_HAS in lokworker.c). A conversion needs
 * documentLoadWithOptions and saveAs, early members of the two classes;
 * editing goes as far as getView, and a workbook's sheets as far as
 * getPartInfo (whether a sheet is hidden; without it, none is taken for
 * hidden), and a presentation's sidebar as far as sendDialogEvent (without
 * it, the transitions and animations are refused). The members between are declared so that the offsets are
 * right, as upstream's ABI test numbers them (getPartInfo is the 42nd
 * function, desktop/qa/desktop_lib/test_desktop_lib.cxx), and are not
 * called. The entry point is libreofficekit_hook_2, the one that takes
 * a user profile.
 */
#ifndef LOK_ABI_H
#define LOK_ABI_H
#include <stddef.h>
#include <stdbool.h>
typedef struct lok_office lok_office;
typedef struct lok_doc lok_doc;
typedef void (*lok_callback)(int type, const char *payload, void *data);
typedef int  (*lok_poll_cb)(void *data, int timeoutUs);
typedef void (*lok_wake_cb)(void *data);
typedef struct lok_office_class {
    size_t nSize;
    void (*destroy)(lok_office *);
    lok_doc *(*documentLoad)(lok_office *, const char *url);
    char *(*getError)(lok_office *);
    lok_doc *(*documentLoadWithOptions)(lok_office *, const char *url, const char *options);
    void (*freeError)(char *);
    void (*registerCallback)(lok_office *, lok_callback, void *);
    char *(*getFilterTypes)(lok_office *);
    void (*setOptionalFeatures)(lok_office *, unsigned long long);
    void (*setDocumentPassword)(lok_office *, const char *, const char *);
    char *(*getVersionInfo)(lok_office *);
    int (*runMacro)(lok_office *, const char *);
    bool (*signDocument)(lok_office *, const char *, const unsigned char *, const int, const unsigned char *, const int);
    void (*runLoop)(lok_office *, lok_poll_cb, lok_wake_cb, void *);
} lok_office_class;
struct lok_office { lok_office_class *pClass; };
typedef struct lok_doc_class {
    size_t nSize;
    void (*destroy)(lok_doc *);
    int (*saveAs)(lok_doc *, const char *url, const char *format, const char *filterOptions);
    int (*getDocumentType)(lok_doc *);
    int (*getParts)(lok_doc *);
    char *(*getPartPageRectangles)(lok_doc *);
    int (*getPart)(lok_doc *);
    void (*setPart)(lok_doc *, int);
    char *(*getPartName)(lok_doc *, int);
    void (*setPartMode)(lok_doc *, int);
    void (*paintTile)(lok_doc *, unsigned char *buf, const int cw, const int ch, const int tx, const int ty, const int tw, const int th);
    int (*getTileMode)(lok_doc *);
    void (*getDocumentSize)(lok_doc *, long *w, long *h);
    void (*initializeForRendering)(lok_doc *, const char *args);
    void (*registerCallback)(lok_doc *, lok_callback, void *);
    void (*postKeyEvent)(lok_doc *, int type, int charCode, int keyCode);
    void (*postMouseEvent)(lok_doc *, int type, int x, int y, int count, int buttons, int modifier);
    void (*postUnoCommand)(lok_doc *, const char *cmd, const char *args, bool notify);
    void (*setTextSelection)(lok_doc *, int type, int x, int y);
    char *(*getTextSelection)(lok_doc *, const char *mime, char **usedMime);
    bool (*paste)(lok_doc *, const char *mime, const char *data, size_t n);
    void (*setGraphicSelection)(lok_doc *, int type, int x, int y);
    void (*resetSelection)(lok_doc *);
    char *(*getCommandValues)(lok_doc *, const char *cmd);
    void (*setClientZoom)(lok_doc *, int tpw, int tph, int ttw, int tth);
    void (*setClientVisibleArea)(lok_doc *, int x, int y, int w, int h);
    int (*createView)(lok_doc *);
    void (*destroyView)(lok_doc *, int);
    void (*setView)(lok_doc *, int);
    int (*getView)(lok_doc *);
    int (*getViewsCount)(lok_doc *);
    unsigned char *(*renderFont)(lok_doc *, const char *, const char *, int *, int *);
    char *(*getPartHash)(lok_doc *, int);
    /* with a mode after the part (0: the slides themselves) - LibreOffice
     * 24.2 has it; called with the arguments of the declaration without
     * it, 24.2 paints nothing (tried) */
    void (*paintPartTile)(lok_doc *, unsigned char *buf, const int part, const int mode, const int cw, const int ch,
                          const int tx, const int ty, const int tw, const int th);
    bool (*getViewIds)(lok_doc *, int *ids, size_t n);
    void (*setOutlineState)(lok_doc *, bool column, int level, int index, bool hidden);
    void (*paintWindow)(lok_doc *, unsigned id, unsigned char *buf, const int x, const int y, const int w, const int h);
    void (*postWindow)(lok_doc *, unsigned id, int action, const char *data);
    void (*postWindowKeyEvent)(lok_doc *, unsigned id, int type, int charCode, int keyCode);
    void (*postWindowMouseEvent)(lok_doc *, unsigned id, int type, int x, int y, int count, int buttons, int modifier);
    void (*setViewLanguage)(lok_doc *, int id, const char *language);
    void (*postWindowExtTextInputEvent)(lok_doc *, unsigned id, int type, const char *text);
    char *(*getPartInfo)(lok_doc *, int part);
    /* from here to sendDialogEvent declared for their offsets only, as
     * LibreOffice 24.2's header has them; not called. selectPart and
     * moveSelectedParts are what LibreOffice's own pages move slides
     * with - and in 24.2 through LibreOfficeKit they ended the process
     * ("Unspecified Application Error", tried): the worker moves a slide
     * with .uno:MovePageUp and its relatives instead (lokworker.c). */
    void (*paintWindowDPI)(lok_doc *, unsigned id, unsigned char *buf, const int x, const int y, const int w,
                           const int h, const double dpi);
    bool (*insertCertificate)(lok_doc *, const unsigned char *, const int, const unsigned char *, const int);
    bool (*addCertificate)(lok_doc *, const unsigned char *, const int);
    int (*getSignatureState)(lok_doc *);
    size_t (*renderShapeSelection)(lok_doc *, char **);
    void (*postWindowGestureEvent)(lok_doc *, unsigned id, const char *type, int x, int y, int offset);
    int (*createViewWithOptions)(lok_doc *, const char *options);
    void (*selectPart)(lok_doc *, int part, int select);
    void (*moveSelectedParts)(lok_doc *, int position, bool duplicate);
    void (*resizeWindow)(lok_doc *, unsigned id, const int w, const int h);
    int (*getClipboard)(lok_doc *, const char **, size_t *, char ***, size_t **, char ***);
    int (*setClipboard)(lok_doc *, const size_t, const char **, const size_t *, const char **);
    int (*getSelectionType)(lok_doc *);
    void (*removeTextContext)(lok_doc *, unsigned id, int before, int after);
    /* An event for a widget of a window LibreOffice describes to its pages
     * as JSON (LOK_CALLBACK_JSDIALOG): {"id": <widget>, "cmd": ..., "data":
     * ..., "type": <its kind>}. Window 0 is the sidebar of the view that is
     * current (setView) - the transitions and the animations of a slide
     * are set there, and nowhere else (lokworker.c, "The sidebar"). */
    void (*sendDialogEvent)(lok_doc *, unsigned long long id, const char *args);
} lok_doc_class;
struct lok_doc { lok_doc_class *pClass; };
typedef lok_office *(*lok_hook2)(const char *installPath, const char *userProfileUrl);

/* setOptionalFeatures: a report of changed areas names their part and mode
 * ("x, y, w, h, part, mode") - LibreOfficeKitEnums.h, LibreOfficeKitOptionalFeatures */
#define LOK_FEATURE_PART_IN_INVALIDATION_CALLBACK (1ULL << 2)

#endif
