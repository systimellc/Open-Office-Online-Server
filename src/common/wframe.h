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
 * wframe.h - what the service and the worker have to agree on: the
 * worker's exit codes, and the framed RPC with the editing worker
 *
 * The edit worker (lokworker in edit mode) holds one LibreOffice document
 * open and is driven over a pipe by the service. Each message is a frame:
 *
 *     u32 length (big-endian, of type + payload)   u8 type   payload...
 *
 * This file is only the payload codec (build into a buf, read from a byte
 * cursor): pure, no I/O, so it is the same on Windows and in the test
 * build and can be unit-tested. The 4-byte length prefix and the actual
 * read/write on the pipe are the platform's job (plat_edit_* in plat.h),
 * because the handle type differs between Windows and the test build.
 *
 * All integers are big-endian; a string is a u32 byte count followed by
 * the bytes (UTF-8, no NUL). Lengths are bounded by the reader so a
 * hostile or corrupt frame cannot make a caller read out of range or
 * allocate without limit - though both ends here are our own code.
 */
#ifndef WOPI_WFRAME_H
#define WOPI_WFRAME_H

#include "dsc.h"
#include "wopiblk.h"   /* the server's control block ids */
#include "buf.h"

/* frame types - commands (service -> worker) are upper case, replies
 * (worker -> service) lower case, so a mix-up is obvious in a dump */
enum {
    WF_LOAD  = 'L',   /* str input-path, str options         -> WF_LOADED / WF_ERR   */
    WF_VIEW  = 'V',   /* [u8 WF_VIEW_*]: create a view        -> WF_VIEWID            */
    WF_VCLOSE= 'C',   /* u32 view                             -> WF_ACK               */
    WF_TILE  = 'T',   /* u32 view, tile geometry (wframe.c)   -> WF_TILEDATA / WF_ERR */
    WF_KEY   = 'K',   /* u32 view, u8 type, i32 char, i32 key -> WF_ACK               */
    WF_MOUSE = 'M',   /* u32 view, u8 type, i32 x,y,cnt,b,mod -> WF_ACK               */
    WF_UNO   = 'U',   /* u32 view, str command                -> WF_ACK [u8 2, str]   */
    WF_SAVE  = 'S',   /* str output-path, str format          -> WF_SAVED / WF_ERR    */
    WF_SYNC  = 'Y',   /* u32 view, u32 wait ms, u32 seq       -> WF_SYNCED            */
    WF_ARG   = 'A',   /* u32 view, u8 what, str value         -> WF_ACK [u8 1|2, str] */
    WF_LISTS = 'N',   /* (no payload): fonts and styles       -> WF_NAMES             */
    WF_SEL   = 'X',   /* u32 view: the selected text          -> WF_TEXT              */
    WF_PASTE = 'P',   /* u32 view, str text                   -> WF_ACK               */
    WF_CLIENT= 'Z',   /* u32 view, the page's zoom and area   -> WF_HEADERS (below)   */
    WF_PAGES = 'G',   /* (no payload): a text's pages         -> WF_PAGERECTS (below) */
    WF_TEXTSEL='H',   /* u32 view, u8 what, i32 x, i32 y: the
                         text selection, without the mouse    -> WF_ACK (below)       */
    WF_QUIT  = 'Q',   /* (no payload): exit                   -> (none)               */
    WF_OPEN  = 'O',   /* str input-path: the document of a warm
                         worker, its first frame (below)      -> (none)               */

    WF_LOADED   = 'l', /* u32 width, u32 height (document size, twips);
                          from 0.30.580 also u8 kind (WF_KIND_*), u32
                          parts (a workbook's sheets), str the first
                          part's name (at most WF_PART_NAME_MAX bytes) -
                          a worker before sends the two sizes only;
                          from 0.30.610 also u8 drawn: 0 if LibreOffice
                          draws no workbook (lokworker.c, sheet_drawn)  */
    WF_VIEWID   = 'v', /* u32 view id (for WF_VIEW)                      */
    WF_TILEDATA = 't', /* u32 w, u32 h (px), then w*h*4 bytes RGBA       */
    WF_ACK      = 'a', /* (no payload)                                   */
    WF_SAVED    = 's', /* u8 ok, u8 why not: 1 LibreOffice said it
                          failed, 2 it did not say in time, 3 it was
                          not asked (no such format, no file URL) -
                          from 0.30.520, a worker before has no second
                          byte; u8 1 if the worker saves directly from
                          this save on, as LibreOffice did not say when
                          a save was done (lokworker.c, SAVE_NOTIFY_MS) -
                          from 0.30.560                                 */
    WF_SYNCED   = 'y', /* the document and the view, see below            */
    WF_NAMES    = 'n', /* str fonts, str paragraph styles: a name a line  */
    WF_TEXT     = 'x', /* u32 n, n bytes: text, at most WF_TEXT_MAX       */
    WF_HEADERS  = 'h', /* a spreadsheet's column and row headers, below   */
    WF_PAGERECTS= 'g', /* u32 n, then x, y, w, h of n pages (twips)    */
    WF_ERR      = 'e'  /* str message                                    */
};

/*
 * A warm worker (lokworker <lodir> <profile> warm -) loads LibreOffice's
 * library and starts LibreOffice with its profile - what takes the time of
 * a worker's start - before any document is known, and then waits. Its
 * first frame is WF_OPEN, the path of the document; it loads that, and
 * from then on it is an edit worker like one started with its document:
 * WF_LOAD comes next and is answered with WF_LOADED (README, "Warm
 * workers"). The path is taken only if it names a file of the worker's job
 * directory - the directory its profile is in: that directory, one path
 * separator and a name without one, neither "." nor "..". At most
 * WF_PATH_MAX bytes.
 */
#define WF_PATH_MAX 4096u

/*
 * What a document is, as LibreOfficeKit's getDocumentType says
 * (LOK_DOCTYPE_*, the same numbers). The worker reports it with
 * WF_LOADED, and from then on the service and the worker check every
 * event against the kind of its document: a spreadsheet has commands,
 * keys and values a text has not, and the other way round (wf_key_ok,
 * wf_uno_allowed, wf_arg_ok). One list for both would let a page send a
 * text's commands to a spreadsheet, where nobody has watched what they
 * do - the point of the lists is that somebody has.
 *
 * wf_ext_kind: the kind a format is edited as - WF_KIND_TEXT for the
 * text formats, WF_KIND_SHEET for the workbooks, WF_KIND_SLIDES for the
 * presentations (from 0.53.0) - or -1 if documents of that format are not
 * edited. The service compares it with what the
 * worker found: LibreOffice decides by the content and not by the name,
 * and a text named .xlsx would otherwise be opened with the ribbon of a
 * spreadsheet and saved with the filter of one.
 *
 * A workbook was edited only if it had one sheet in 0.30.580; from
 * 0.30.590 on its sheets are switched, added, renamed and deleted
 * (WF_SYNCED, WF_ARG_SHEET...), and a workbook of more than WF_PARTS_MAX
 * sheets is the one that is not edited (WF_LOADED says how many there
 * are). WF_PART_NAME_MAX: bytes of the first sheet's name that WF_LOADED
 * passes on; WF_SHEET_NAME_MAX: bytes of each sheet's name that WF_SYNCED
 * passes on - Excel allows 31 characters, LibreOffice more.
 *
 * A presentation is edited from 0.53.0, a slide at a time: each editor's
 * view shows one slide (WF_SYNCED says which), the page shows the slides
 * beside it, and a slide is gone to by its place and its name
 * (WF_ARG_SLIDE) - as a sheet is. One of more than WF_PARTS_MAX slides is
 * not edited (its reading view shows it all the same).
 */
enum { WF_KIND_TEXT = 0, WF_KIND_SHEET = 1, WF_KIND_SLIDES = 2, WF_KIND_DRAWING = 3, WF_KIND_OTHER = 4 };
/* WF_VIEW's byte, from 0.30.620 (an older service sends none): the view is
 * a reading view's, and is made without online spelling - a reader can
 * correct no word, and Word's reading view underlines none */
#define WF_VIEW_READ 1u
int      wf_ext_kind(const struct dsc$descriptor *ext);
#define WF_PART_NAME_MAX 256u
#define WF_PARTS_MAX 256u
/* WF_TILE's part, with this added (from 0.54.0): the editor's slide as its
 * view shows it while that shows the notes page (WF_ARG_NOTES) - the notes
 * page; without it the slide itself, as the picture beside the slide */
#define WF_TILE_NOTES 0x10000u
#define WF_SHEET_NAME_MAX 100u

/*
 * WF_SYNC - what an editor's page has to know after it has sent input, and
 * now and then without: which areas of the document changed (each area is
 * reported once, to whoever asks first), how large the document is now,
 * and the state of the view - where its cursor is, what is selected, and
 * what the commands of the ribbon would do (is the text bold, which font).
 *
 * LibreOffice applies input when its main loop gets to it and reports
 * what came of it some milliseconds later. "wait ms" is how long the
 * worker may wait for that to have happened before it answers (0: answer
 * with what is there; at most WF_SYNC_WAIT_MAX): it waits for the first
 * report and then until none has come for a moment.
 *
 * The state of a view has a number that goes up whenever something in it
 * changes. A caller that names the number it has is sent the state only
 * if that is no longer it.
 *
 *     WF_SYNCED:  u32 n, n * (i32 x, y, w, h)     areas that changed, twips
 *                 u32 width, u32 height           the document, twips
 *                 u32 seq                         the number of the view's state
 *                 u8  has                         1: the state follows
 *                   u8  cursor shown; i32 x, y, w, h
 *                   u32 n, n * (i32 x, y, w, h)   the selection (at most WF_SEL_MAX)
 *                   u32 n, n * (u8 index, str value)
 *                                                 the command states that have a
 *                                                 value: index into wf_state_name()
 *                   u8  cell                      0: not a spreadsheet; 1: a
 *                                                 spreadsheet's cell, and then
 *                     u8  shown                   0: the cell is being edited
 *                                                 (its text cursor is the cursor
 *                                                 above), or there is none
 *                     i32 x, y, w, h              the cell cursor
 *                     str address                 "B7", "A1:C4" (WF_ADDR_MAX)
 *                     str content                 the cell's as the formula bar
 *                                                 shows it (WF_FX_MAX bytes)
 *                     u8  cut                     1: it is longer and was cut
 *                     u32 part                    the view's sheet, from 0
 *                     u32 n, n * (str name, u8 hidden)
 *                                                 the workbook's sheets, in
 *                                                 their order (at most
 *                                                 WF_PARTS_MAX, a name cut
 *                                                 at WF_SHEET_NAME_MAX bytes)
 *                                                 2: a presentation's (from
 *                                                 0.53.0), and then
 *                     u8  shape                   1: a shape is selected,
 *                     i32 x, y, w, h              and this is its frame,
 *                                                 twips of the slide
 *                     u32 part                    the view's slide, from 0
 *                     u32 n, n * (str name, u8 hidden, u32 changes)
 *                                                 the slides, as a
 *                                                 workbook's sheets above,
 *                                                 and for each a count of
 *                                                 the changes LibreOffice
 *                                                 reported for it: where it
 *                                                 moved, the page paints the
 *                                                 slide's picture beside the
 *                                                 slide again
 *                     u8  notes                   1: the view shows the
 *                                                 slide's notes page (from
 *                                                 0.54.0, WF_ARG_NOTES)
 *                     u32 width, u32 height       the slides' own size, twips
 *                                                 - the size above is the
 *                                                 notes page's while the view
 *                                                 shows it
 *                     u8  pane                    1: the view's animation
 *                                                 pane is open (it was used,
 *                                                 WF_ARG_ANIMATION...), and
 *                       u8  can_add               1: an animation can be
 *                                                 added - a shape is selected
 *                       u32 n, n * (str text, u8 chosen)
 *                                                 the slide's animations as
 *                                                 LibreOffice lists them, in
 *                                                 their order (WF_ANIMS_MAX,
 *                                                 each cut at
 *                                                 WF_ANIM_TEXT_MAX bytes),
 *                                                 and the one chosen
 *
 * A presentation's areas are those of the view's slide: LibreOffice names
 * the slide of every area it reports (lokworker.c, edit_cb), and an area
 * of another slide is no area of what this view shows - it moves that
 * slide's count of changes instead.
 *
 * The sheets are asked of LibreOffice for every WF_SYNC of a workbook -
 * another editor may have added one, renamed or deleted one, and nothing
 * LibreOffice reports says so reliably (24.2: an insertion is told as
 * "the whole document changed" and a size of nothing) - and their state
 * counts as a change of the view's state when they are not what they
 * were.
 *
 * In a spreadsheet the positions of all of it - areas, cursors, the size
 * - are twips as the view counts them at its zoom (WF_CLIENT), which is
 * not quite what another view at another zoom counts: LibreOffice lays
 * out a sheet in whole pixels of the zoom and converts back (a column of
 * 964 twips is 960 at 100 %, 945 at 66 %). The areas and the size are
 * therefore the view's own (lokworker.c, edit_cb).
 */
#define WF_SYNC_WAIT_MAX   250u     /* ms a sync may wait for LibreOffice     */
#define WF_SEL_MAX         128u     /* rectangles of a selection passed on    */
#define WF_STATE_VALUE_MAX 120u     /* bytes of a command's state             */
#define WF_ADDR_MAX         64u     /* bytes of a cell's address              */
/* bytes of a cell's content passed on. Excel takes 32767 characters in a
 * cell; the formula bar of the page shows the first 8 KB of a longer one
 * and does not let it be changed there (it would be cut on its way back) */
#define WF_FX_MAX         8192u

/*
 * WF_CLIENT - a spreadsheet as its page shows it, and the headers that
 * go with that:
 *
 *     u32 view; u32 tile px, u32 tile twips   the zoom: a tile of so many
 *                                             pixels shows so many twips
 *     i32 x, y, w, h                          the area in the window, twips
 *
 * The worker tells LibreOffice both (setClientZoom, setClientVisibleArea)
 * and answers with the labels and the edges of the columns and rows in
 * the area - and around it, half a window on every side, so that what a
 * page scrolls into has its headers before it has asked for them; the
 * first may be one before the area's, as LibreOffice begins counting
 * where it last counted:
 *
 *     WF_HEADERS: columns, then rows, each as
 *                 u32 first                   the index of the first one
 *                                             (0: column A, row 1)
 *                 i32 start                   where it begins
 *                 u32 n, n * (str label, i32 end)
 *                                             its label ("A", "17") and
 *                                             where it ends; at most
 *                                             WF_HDR_MAX of them
 *
 * The edges are in pixels of the view's zoom - the pixels of the page's
 * tiles - as LibreOffice gives them (".uno:ViewRowColumnHeaders").
 *
 * Why the zoom matters: LibreOffice lays out a sheet in whole pixels of a
 * view's zoom and reports cursors and selections in twips converted back
 * from those pixels; the tiles are painted at the zoom of the tile. The
 * two agree only when the view is told the zoom its tiles are painted at
 * - at 66 % a cursor two columns to the right was three pixels off
 * otherwise (LibreOffice 24.2). The area is what Page Up and Page Down
 * move by. A text document is told neither: its twips are the same at
 * every zoom.
 *
 * wf_client_ok: a zoom that wf_tile_ok would take for a tile of that
 * size, and an area within WF_COORD_MAX that is not empty. 1 if within.
 */
#define WF_HDR_MAX       1000u      /* columns or rows of one answer          */
#define WF_HDR_LABEL_MAX    8u      /* bytes of a label: "XFD", "1048576"     */
int      wf_client_ok(uint64_t tpx, uint64_t ttw, uint64_t x, uint64_t y, uint64_t w, uint64_t h);

/* The commands whose state travels to the page, without their ".uno:" -
 * a table of this file's, so that worker, service and page mean the same
 * by a number. LibreOffice reports a state as ".uno:Bold=true",
 * ".uno:CharFontName=Calibri", ".uno:Undo=disabled",
 * ".uno:StatePageNumber=Page 1 of 3" (seen with LibreOffice 24.2); what
 * is not in the table is not kept. wf_state_index: -1 if not in it. */
#define WF_STATES 35
int      wf_state_index(const struct dsc$descriptor *name);
const struct dsc$descriptor *wf_state_name(unsigned i);

/* Commands with a value (WF_ARG). The page names what is to be set and
 * the value as text; LibreOffice is given a command and its arguments as
 * JSON, which is built here and never taken from the page: a command URL
 * or an argument of the page's own choosing is what the list below
 * exists to keep out (see wf_uno_allowed). wf_arg_ok: is the value one
 * for that command, in a document of that kind (WF_KIND_*)?
 * wf_arg_command: the command and its arguments, both NUL-terminated
 * class D strings; 0 if the value is not one. */
enum {
    WF_ARG_FONT = 1,        /* a font's name: text, at most 100 bytes         */
    WF_ARG_SIZE = 2,        /* a font size in points: 1 to 999, one decimal   */
    WF_ARG_COLOR = 3,       /* the colour of the letters: 0 to 16777215
                               (red * 65536 + green * 256 + blue), or -1
                               for the automatic one                          */
    WF_ARG_HIGHLIGHT = 4,   /* the colour behind them, the same; -1: none     */
    WF_ARG_STYLE = 5,       /* a paragraph style's name: text, 100 bytes      */
    /* a spreadsheet's, from 0.30.580 */
    WF_ARG_FILL = 6,        /* the colour of the cells, as for 3; -1: none    */
    WF_ARG_CELL = 7,        /* what the cell at the cursor holds: text of
                               1 to WF_CELL_MAX bytes, no control character
                               - as typed into the formula bar: "=A1*2",
                               "12.5", "Total". A formula of its own does
                               not reach other files (lo_profile.c).         */
    WF_ARG_GOTO = 8,        /* a cell or a range to go to: "B7", "a1:c4" -
                               one to three letters and a row number, and
                               optionally a colon and another such           */
    /* a workbook's sheets, from 0.30.590. A sheet is named by its place
     * and its name as WF_SYNCED gave them - "2:Costs" (wf_sheet_ref) -,
     * and the worker acts on that place only if the sheet there still has
     * that name and is not hidden: with several editors the places move
     * when someone adds or deletes a sheet, and a place alone could delete
     * a sheet nobody chose. */
    WF_ARG_SHEET = 9,       /* go to the sheet                                */
    WF_ARG_SHEET_NEW = 10,  /* a new sheet after it; LibreOffice names it     */
    WF_ARG_SHEET_NAME = 11, /* the view's sheet's new name (wf_sheet_name_ok) */
    WF_ARG_SHEET_DEL = 12,  /* delete the sheet - not the last one shown      */
    /* a presentation's, from 0.53.0: the slide this view shows, named as a
     * sheet is ("2:Slide 3", wf_sheet_ref) and gone to only if the slide
     * at that place still has that name. Not a command: the worker sets
     * the view's part (setPart), and wf_arg_command makes none. */
    WF_ARG_SLIDE = 13,
    /* a presentation's ribbon, from 0.54.0 (README, "Presentations that
     * are edited"). With a command of LibreOffice's, built here: */
    WF_ARG_INSERT = 14,     /* a text box or a shape on the view's slide: a
                               name of wf_insert_name ("textbox",
                               "rectangle", "right-arrow", ...)             */
    WF_ARG_TABLE = 15,      /* a table: "<columns>x<rows>", 1 to
                               WF_TABLE_COLS_MAX by 1 to WF_TABLE_ROWS_MAX  */
    WF_ARG_LAYOUT = 16,     /* the slide's layout: LibreOffice's number of
                               one (wf_layout_ok)                          */
    WF_ARG_SLIDE_SIZE = 17, /* every slide's size: "wide" (16:9) or
                               "standard" (4:3)                            */
    WF_ARG_BACKGROUND = 18, /* the slide's background colour: 0 to 16777215 */
    WF_ARG_PICTURE = 19,    /* a picture from the edit session's folder: the
                               service's name of it, "pic<n>.<png|jpg|gif|
                               bmp>" (wf_picture_name_ok) - never taken from
                               a page: the service sends it after an upload
                               it has checked (app.c, h_edit_picture)       */
    /* Without a command - the worker acts itself (wf_arg_worker): */
    WF_ARG_SLIDE_MOVE = 20, /* the slide to another place:
                               "<to>:<place>:<name>" - the slide named as
                               for WF_ARG_SLIDE, moved only if it still has
                               that name there                              */
    WF_ARG_NOTES = 21,      /* "1": the view shows its slide's notes page
                               (LibreOfficeKit's notes mode), "0": the slide */
    /* the sidebar of the view, driven as LibreOffice's own pages are
     * (lokworker.c, "The sidebar"): */
    WF_ARG_TRANSITION = 22, /* the slide's transition: "<effect>:<variant>",
                               the effect's place in LibreOffice's gallery
                               (0: none) and a variant of it
                               (wf_transition_variants)                    */
    WF_ARG_TRANSITION_TIME = 23, /* its duration, in hundredths of a second:
                               1 to WF_SECONDS_MAX * 100                    */
    WF_ARG_ADVANCE = 24,    /* the next slide comes "click" - on a click -,
                               or after so many hundredths of a second,
                               0 to WF_SECONDS_MAX * 100                    */
    WF_ARG_TRANSITION_ALL = 25, /* "1": the slide's transition for every slide */
    WF_ARG_ANIMATION = 26,  /* an animation added to the selected shape:
                               "<category>:<row>" of LibreOffice's list of
                               effects (wf_animation_ok)                   */
    WF_ARG_ANIM_START = 27, /* the chosen animation starts: "0" on a click,
                               "1" with the one before, "2" after it        */
    WF_ARG_ANIM_TIME = 28,  /* its duration, as WF_ARG_TRANSITION_TIME     */
    WF_ARG_ANIM_DELAY = 29, /* its delay, as WF_ARG_ADVANCE's time          */
    WF_ARG_ANIM_PICK = 30,  /* the animation the three above, and the next,
                               act on: its row in the slide's list, from 0
                               below WF_ANIMS_MAX                           */
    WF_ARG_ANIM_DO = 31,    /* "remove" it, or move it "up" or "down" in
                               the order                                    */
    WF_ARG_ANIM_PANE = 32   /* "1": the page shows the animation pane - the
                               worker opens the view's deck, so that the
                               slide's animations are told (WF_SYNCED)      */
    /* WF_ARG_SHEET_NEW is answered WF_ACK and a byte 1 (from 0.30.650)
     * where LibreOffice added no sheet, by any of three ways
     * (lokworker.c, sheets_grew); a WF_ACK alone where it did.
     * WF_UNO and WF_ARG are answered WF_ACK, a byte 2 and LibreOffice's
     * words (from 0.53.1200) where LibreOffice said it did not carry out
     * the command - "Failed to dispatch .uno:Bold", its error text after
     * postUnoCommand (lokworker.c, uno_refused); the command was taken all
     * the same, and the service says it in its log */
};
#define WF_CELL_MAX WF_FX_MAX
/* "<place>:<name>" - the place a number from 0 below WF_PARTS_MAX without
 * leading zeros, the name 1 to WF_SHEET_NAME_MAX bytes of text without
 * control characters - into its place and a view of its name. 1 if it is
 * one. */
int      wf_sheet_ref(const struct dsc$descriptor *value, unsigned *place, struct dsc$descriptor *name);
/* A sheet's new name, as Excel allows one: 1 to 31 characters of text,
 * none of [ ] : * ? / \, and no apostrophe at its beginning or its end -
 * a name LibreOffice would refuse, or that Excel would not open, is not
 * passed on. 1 if it is one. */
int      wf_sheet_name_ok(const struct dsc$descriptor *name);
#define WF_TABLE_COLS_MAX 20u
#define WF_TABLE_ROWS_MAX 50u
#define WF_SECONDS_MAX    60u
/* The names of WF_ARG_INSERT, in the order the page's gallery shows them:
 * NULL past the last. */
const struct dsc$descriptor *wf_insert_name(unsigned i);
/* "pic" and 1 to 9 digits, a point and one of four extensions: a name the
 * service made (WF_ARG_PICTURE). 1 if it is one. */
int      wf_picture_name_ok(const struct dsc$descriptor *name);
/* LibreOffice's transition gallery as 24.2 to 25.8 show it without
 * OpenGL: WF_TRANSITIONS effects, the first "none", and how many variants
 * each has in the list beside it (0: no list). The worker sees the list's
 * length after it chose an effect and takes another one for a gallery
 * that is not this one (lokworker.c, sb_transition). */
#define WF_TRANSITIONS 16u
unsigned wf_transition_variants(unsigned effect);
/* "<effect>:<variant>" (WF_ARG_TRANSITION): an effect of the gallery and
 * one of its variants - 0 where it has none. 1 and both numbers, or 0. */
int      wf_transition_ref(const struct dsc$descriptor *value, unsigned *effect, unsigned *variant);
/* LibreOffice's list of effects of a category - 0 entrance, 1 emphasis,
 * 2 exit - has so many rows, headings among them (24.2); wf_animation_ok:
 * is "<category>:<row>" one of the effects the page offers? */
#define WF_ANIM_CATEGORIES 3u
unsigned wf_effect_rows(unsigned category);
int      wf_animation_ok(const struct dsc$descriptor *value, unsigned *category, unsigned *row);
/* A presentation's animations that WF_SYNCED passes on, and the bytes of
 * each one's text there */
#define WF_ANIMS_MAX      64u
#define WF_ANIM_TEXT_MAX  120u
/* 1 if the worker acts on the argument itself, without a command of
 * LibreOffice's (WF_ARG_SLIDE, WF_ARG_SLIDE_MOVE, the sidebar's) */
int      wf_arg_worker(unsigned what);
/* "<to>:<place>:<name>" (WF_ARG_SLIDE_MOVE): the place to move to, and the
 * slide as wf_sheet_ref reads it. 1 if it is one. */
int      wf_slide_move_ref(const struct dsc$descriptor *value, unsigned *to, unsigned *place, struct dsc$descriptor *name);
/* a number of hundredths of a second, 0 to WF_SECONDS_MAX * 100, without
 * leading zeros: 1 and the number, or 0 */
int      wf_hundredths(const struct dsc$descriptor *value, unsigned *n);
int      wf_arg_ok(unsigned kind, uint64_t what, const struct dsc$descriptor *value);
int      wf_arg_command(unsigned kind, unsigned what, const struct dsc$descriptor *value, struct dsc$descriptor *cmd,
                        struct dsc$descriptor *args);

/* The selected text that is passed on (WF_TEXT): the first four megabytes
 * of it - a thousand pages - cut between two characters. */
#define WF_TEXT_MAX (4u * 1024u * 1024u)

/* Text that is pasted into a document in one request: at most
 * WF_PASTE_MAX bytes of well-formed UTF-8, lines and tabs and no other
 * control character (wf_paste_ok). It reaches LibreOffice as plain text. */
#define WF_PASTE_MAX 65535u
int      wf_paste_ok(const struct dsc$descriptor *text);

/* Text pasted into a spreadsheet whose cell is not being edited, and
 * that has more than one cell's worth in it - a tab or a line feed, as
 * text copied from Excel or from this editor has (cells separated by
 * tabs, rows by line feeds): LibreOffice opens its "Text Import" dialog
 * for such text (24.2), which nobody can answer in a worker and which it
 * closes unanswered - nothing was pasted. Given an HTML table instead, it
 * takes the rows and cells as they are and recognises numbers in them.
 *
 * wf_paste_is_table: does the text have a tab or a line feed?
 * wf_paste_table: the text as that table, appended to out - a row for
 * each line (an empty last line, as a copied range ends with, is none),
 * a cell for each piece between two tabs, and every character that HTML
 * gives a meaning to written as an entity. The markup is this function's
 * own and nothing of it comes from the page: a table of the page's would
 * be a way to have LibreOffice load what an <img> or a <link> names.
 * 0 if out could not take it. */
int      wf_paste_is_table(const struct dsc$descriptor *text);
int      wf_paste_table(buf *out, const struct dsc$descriptor *text);

/*
 * The pages of a text, for the reading view (from 0.30.600): where each
 * page is in the document, as LibreOffice lays them out one below the
 * other - the page shows from them which page is in the window ("Page 2
 * of 7"). LibreOfficeKit gives them as one string of rectangles in twips,
 *
 *   "284, 284, 12240, 15840; 284, 16408, 12240, 15840"
 *
 * (getPartPageRectangles, seen with LibreOffice 24.2). WF_PAGERECTS
 * carries them as numbers: u32 n, then x, y, w, h of each page, each at
 * most WF_COORD_MAX, at most WF_PAGES_MAX pages - a text of more has its
 * first WF_PAGES_MAX listed, and the reading view counts no further.
 *
 * wf_page_next: the next rectangle of such a string, from *at on, into *r;
 * 1 if there was one. The string is passed as a 64-bit descriptor - a long
 * text has more rectangles than a 32-bit descriptor holds (a 5000-page text
 * is about 150,000 characters of them). It is LibreOffice's text and is read as warily as
 * any: a number has at most ten digits and is taken as WF_COORD_MAX where
 * it is larger, a minus sign makes it 0, and a rectangle without four
 * numbers, or without width or height, is none. Anything but digits,
 * blanks, commas, semicolons and a minus sign ends the list.
 */
#define WF_PAGES_MAX 10000u
/* a page's rectangle: where it begins and how large it is, in twips - four
 * numbers by name, not an array a place could be computed into (README,
 * coding standard 21) */
typedef struct {
    uint32_t x, y, w, h;
} wf_rect;
int      wf_page_next(const struct dsc64$descriptor *list, size_t *at, wf_rect *r);

/* ---- exit codes of the worker (both modes) ------------------------------
 * 0 and the numbers from 10 are the worker's own; everything else is what
 * the system ended the process with - on Windows the status of whatever
 * killed it (0xC0000135: a DLL is missing; 0xC0000005: a crash ...). */
enum {
    WX_OK       = 0,
    WX_ARGS     = 10,   /* arguments missing or not usable                */
    WX_LOAD_LO  = 11,   /* LibreOffice not loadable from its directory    */
    WX_NO_HOOK  = 12,   /* loaded, but no libreofficekit_hook_2           */
    WX_INIT     = 13,   /* LibreOfficeKit did not initialise              */
    WX_LOAD_DOC = 14,   /* the document could not be loaded               */
    WX_EXPORT   = 15,   /* the result could not be written                */
    WX_OLD_LO   = 16,   /* LibreOfficeKit lacks a function the worker uses */
    /* The OneNote view reads sections with this program's own reader
     * (src/one), not with LibreOffice. It used 14 and 15 at first, and the
     * log then blamed LibreOffice for a section the reader could not open -
     * which sent the administrator to the wrong program. Codes of their own
     * keep the log line true; the worker's own reason follows it anyway. */
    WX_ONE_READ  = 17,  /* the OneNote section could not be read          */
    WX_ONE_WRITE = 18   /* its pages could not be written                 */
};
/*
 * "worker exit code <n>: <what that means>" for the log. A bare number
 * sends an administrator to the source code; most of these have one usual
 * cause that can be named. sig: on the test platform, the signal that
 * ended the worker (0: it exited with code). Unknown codes come out as the
 * number alone - large ones in hexadecimal, the form in which Windows
 * documents its status codes.
 */
void wx_text(struct dsc$descriptor *out, unsigned long code, int sig);

/* ---- writer: append fields to a buf (big-endian) ---------------------- */
int wf_u8(buf *b, unsigned v);
int wf_u32(buf *b, uint32_t v);
int wf_i32(buf *b, int32_t v);
int wf_bytes(buf *b, const struct dsc64$descriptor *data);   /* bytes only */
int wf_str(buf *b, const struct dsc$descriptor *s);   /* u32 len + bytes  */

/* ---- reader: a cursor over a payload (the type byte already taken) ---- */
typedef struct wfrd {
    blk_head blk;                 /* block id, length (dsc.h, "control blocks") */
    struct dsc64$descriptor src;   /* the payload being read (a view)     */
    uint64_t pos;                  /* the next byte, as an offset into it */
    int bad;                 /* set once a read runs past the end         */
} wfrd;
#define wfrd_BID BLK$K_WFRD

void     wf_read_init(wfrd *r, const struct dsc64$descriptor *payload);
unsigned wf_get_u8(wfrd *r);
uint32_t wf_get_u32(wfrd *r);
int32_t  wf_get_i32(wfrd *r);
/* a view of the next len bytes (not copied) into out; 0, an empty view and
 * a failed read if the payload is shorter */
int      wf_get_bytes(wfrd *r, size_t len, struct dsc64$descriptor *out);
/* a view of a u32-prefixed string into d (class S view over the cursor);
 * 0 and a failed read if it runs past the end or is longer than a
 * descriptor can hold */
int      wf_get_str(wfrd *r, struct dsc$descriptor *d);
/* true only if every read so far stayed in range and the cursor is spent */
int      wf_ok(const wfrd *r);
int      wf_done(const wfrd *r);

/* The UNO commands an editor may send (WF_UNO). An exact-match allowlist,
 * checked by the service before forwarding and again by the worker before
 * dispatching: postUnoCommand dispatches any URL it is given, not only
 * argument-free ".uno:" commands - "macro:" and "vnd.sun.star.script:" URLs
 * run Basic or script code, and a command URL can carry arguments
 * (".uno:InsertGraphic?FileName:string=..."), which would let an editing user
 * pull files the worker can read into the document and save them to the
 * host. Only argument-free formatting and editing commands are listed; add
 * a command here when the editor gains a button for it. The list is one
 * per kind of document (WF_KIND_*): a text has its paragraphs, a
 * spreadsheet its cells, rows and number formats, and some commands are
 * both's. 1 if allowed in a document of that kind. */
int      wf_uno_allowed(unsigned kind, const struct dsc$descriptor *cmd);
/* Can this input change the document? The service asks, for every event
 * it passes on, to know whether the document has something to save. It
 * used to take every area LibreOffice reported as changed for a change of
 * the document - and LibreOffice reports areas when it has laid out a
 * page or underlined a word it cannot spell: a document that was only
 * opened was "unsaved" and was written back to its library.
 * Keys that move the cursor or select, Escape, the mouse (LibreOffice
 * moves no text by dragging it when it is driven this way - tried with
 * 24.2) and "select all" change nothing; everything else may.
 *
 * A spreadsheet adds keys that change nothing by themselves: F2 starts
 * the editing of a cell, Return and Tab move the cell cursor - or end the
 * editing of a cell, whose typing has been counted already. Taken for
 * changes, every walk through a sheet with Return would have had it
 * saved back to its library, a new version each time. Selecting a column
 * or a row is what "select all" is. In a spreadsheet the mouse can
 * change something after all: a selection dragged with it is moved, and
 * so is what the corner of the cell cursor is dragged over (filled). The
 * page does not send those drags (editor.js); a page that did would have
 * the change shown and saved with the next one.
 *
 * A presentation's mouse changes the document: a shape is dragged
 * elsewhere, a handle of its frame makes it larger. The service counts a
 * release of the button after a move with it down as a change (app.c,
 * h_edit_input) - which is also how a selection is drawn over the text of
 * a shape: that is then saved once more than it had to be. Its arrow keys
 * move a selected shape (wf_key_edits counts them). */
int      wf_key_edits(unsigned kind, uint64_t ch, uint64_t code);
int      wf_uno_edits(const struct dsc$descriptor *cmd);

/*
 * The reading view (from 0.30.620): text is selected and copied, and
 * nothing else reaches LibreOffice. Not by the mouse: a press on a word
 * that is selected and a move drag it elsewhere, a click ticks a check
 * box of a form, a press on a picture and a move shift it - and readers
 * of one version share one document (app.c, doc_key): what one of them
 * did, the others would see. So the selection is set where it is wanted
 * by LibreOfficeKit's setTextSelection, which moves the cursor or one end
 * of the selection to a point and does nothing else (WF_TEXTSEL): what 0
 * the selection begins there, 1 it ends there, 2 the cursor goes there
 * and nothing is selected (LOK_SETTEXTSELECTION_START, _END, _RESET);
 * wf_textsel_ok: within those and WF_COORD_MAX.
 *
 * Besides: the keys that move the cursor with Shift, which select
 * (wf_read_key_ok - not without it: the cursor of a reading view is not
 * shown, and the keys scroll the window), and three commands that select
 * - all of the text, the word at the cursor, the sentence
 * (wf_read_uno_allowed; LibreOffice 24.2 tried with each, the document
 * unmodified after).
 *
 * A workbook's reading view (from 0.30.650) has no setTextSelection - a
 * spreadsheet selects cells, not text - and no mouse either: a selection
 * dragged with it is moved, the corner of the cell cursor fills, a double
 * click edits the cell, a click opens the list of an AutoFilter. The page
 * finds the cell at a point by the grid's headers and goes there by
 * name (WF_ARG_GOTO: ".uno:GoToCell", "B7" or "A1:C4"), to a sheet by its
 * tab (WF_ARG_SHEET) - wf_read_arg_ok; the keys move the cell cursor, with
 * and without Shift and Ctrl, and Return and Tab move it on
 * (wf_read_key_ok with the kind); the commands that select are all, the
 * column and the row of the cursor (wf_read_uno_allowed).
 */
int      wf_textsel_ok(uint64_t what, uint64_t x, uint64_t y);
int      wf_read_key_ok(unsigned kind, uint64_t type, uint64_t ch, uint64_t code);
int      wf_read_uno_allowed(unsigned kind, const struct dsc$descriptor *cmd);
int      wf_read_arg_ok(unsigned kind, uint64_t what);

/*
 * The formats of editing, in one table for the three places that have to
 * agree: discovery (which extensions get the "edit" action), the service
 * (for which documents the editor opens) and the worker (how a document
 * is saved). They once disagreed - discovery and the service offered
 * editing for 23 extensions, the worker could save six: an .rtf opened in
 * the editor, took the user's changes, and every save failed.
 *
 * wf_save_filter: the name of LibreOffice's export filter for an
 * extension (lower case, without the dot), or NULL if documents of that
 * format are not saved - the format a document was opened in is the
 * format it is saved in, so there is no filter for a format LibreOffice
 * only reads, and none yet for those whose round trip nobody has tested
 * (the binary formats, RTF) or that carry what a save might lose (the
 * template types).
 *
 * The macro-enabled Word format (.docm) is saved with LibreOffice's
 * "MS Word 2007 XML VBA" filter. LibreOffice keeps the document's macro
 * project as it found it and writes it back - every stream of it, seen
 * with 24.2 (e2e.py, the real worker) - and runs none of it: a document
 * is loaded without macro execution. What it does not keep is a
 * signature on the macros (word/vbaProjectSignature.bin): a document
 * edited here has unsigned macros, as one edited anywhere does whose
 * editor cannot sign them. That is the expected outcome (the owner's
 * decision for 0.30); the README says so.
 *
 * wf_editable: is editing offered for the extension? Not for everything
 * the worker can save: offered are the text formats, from 0.30.580 the
 * workbooks (.xlsx and .ods) with their sheets, and from 0.53.0 the
 * presentations (.pptx and .odp) with their slides - the editor shows a
 * slide at a time and the slides beside it. Not the macro-enabled
 * workbook (.xlsm) and presentation (.pptm) yet: what LibreOffice keeps of
 * their macros has not been checked as it was for .docm; nor the binary
 * formats (.ppt), whose round trip nobody has tested.
 */
const struct dsc$descriptor *wf_save_filter(const struct dsc$descriptor *ext);
int      wf_editable(const struct dsc$descriptor *ext);

/*
 * What a tile request, a key and a mouse event may be: the bounds of what
 * the editor page asks for and sends. Like the commands above they are
 * checked by the service before a request reaches the worker, and by the
 * worker again before it reaches LibreOffice - whose reaction to values
 * no user interface would produce nobody has examined. One tile request
 * for a single twip on 4096 x 4096 pixels ended the worker, and with it
 * the session of everybody editing that document.
 *
 * The values are taken as the 64-bit numbers the service parses from the
 * request, so that nothing is narrowed before it has been checked.
 */
#define WF_TILE_MAX_PX 1024u         /* a tile's side; the page asks for 256 */
#define WF_COORD_MAX   0x3FFFFFFFu   /* a position in twips: beyond any
                                        document, and position + size
                                        still fits an int                 */

/* A tile: 1..WF_TILE_MAX_PX pixels a side, at a position up to
 * WF_COORD_MAX, showing its area at a zoom of 1 % to 800 % (15 twips are
 * one pixel at 100 %) in each direction - the page rounds the two sides
 * of an edge tile separately, so they need not agree. 1 if within. */
int      wf_tile_ok(uint64_t x, uint64_t y, uint64_t tw, uint64_t th, uint64_t cw, uint64_t ch);

/* A key: pressed (0) or released (1); a character that is one (a Unicode
 * scalar value, so no half of a surrogate pair) and a key code without
 * the modifier bits VCL keeps above the low twelve - with those,
 * LibreOffice's own shortcuts would be within reach. The exception is
 * what moves the cursor: the arrows, Home, End, Page Up and Page Down
 * may come with Shift (the selection grows), with Ctrl (by words, to the
 * ends of the document) or with both; and, from 0.30.580, Return and Tab
 * with Shift - in a spreadsheet they move the cell cursor up and to the
 * left, in a text they are a line break and the step back out of an
 * indented list.
 *
 * The function keys (F1 768 .. F26 793) are refused, but for F2 in a
 * spreadsheet, which starts the editing of the cell: the others are
 * LibreOffice's help, its dialogs and its views, none of which a worker
 * has a use for. 1 if within, in a document of that kind (WF_KIND_*). */
#define WF_KEY_SHIFT 0x1000u         /* com.sun.star.awt.KeyModifier, as VCL  */
#define WF_KEY_CTRL  0x2000u         /* puts them above the key's own code    */
#define WF_KEY_F2    769u            /* com.sun.star.awt.Key.F2               */
int      wf_key_ok(unsigned kind, uint64_t type, uint64_t ch, uint64_t code);

/* A mouse event: button down (0), up (1) or a move (2), at a position up
 * to WF_COORD_MAX, a single, double or triple click, with the left
 * button - or, for a move, none - and without modifiers other than
 * Shift, which extends the selection to where the click is (Ctrl+click
 * opens links and macros attached to objects). 1 if within. */
int      wf_mouse_ok(uint64_t type, uint64_t x, uint64_t y, uint64_t count, uint64_t buttons, uint64_t mod);

#endif
