/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * uitext_gen.h - the numbers of the texts a browser is shown, the
 * languages they exist in, and the English texts. Made by
 * tools/mk_lang.py from the catalogs in lang/ - change those and run the script; do
 * not edit this file. "make check" compares the two. uitext.c is the
 * code that uses it.
 */
#ifndef WOPI_UITEXT_GEN_H
#define WOPI_UITEXT_GEN_H

/* the fingerprint of the catalog: string 0 of every language DLL */
#define UI_CATALOG "9b56f481"

/* the texts, by their place in lang/en-US.lang */
enum ui_id {
    UI_CATALOG_ID = 0,
    UI_PAGE_BAD_REQUEST_TITLE = 1,
    UI_PAGE_NOT_FOUND_TITLE = 2,
    UI_PAGE_METHOD_TITLE = 3,
    UI_PAGE_METHOD_TEXT = 4,
    UI_PAGE_BUSY_TITLE = 5,
    UI_PAGE_BUSY_TEXT = 6,
    UI_PAGE_NOTHING_TEXT = 7,
    UI_PAGE_REF_HTML = 8,
    UI_PAGE_WAIT_TITLE = 9,
    UI_PAGE_WAIT_TEXT = 10,
    UI_BAR_READONLY = 11,
    UI_BAR_EDIT = 12,
    UI_BAR_EDIT_TIP = 13,
    UI_BAR_CLOSE = 14,
    UI_BAR_PRINT = 15,
    UI_BAR_PRINT_TIP = 16,
    UI_BAR_SAVE = 17,
    UI_BAR_SAVE_TIP = 18,
    UI_BAR_PREPARING = 19,
    UI_BAR_NOEDIT_OFF = 20,
    UI_BAR_NOEDIT_TYPE = 21,
    UI_BAR_NOEDIT_WRITE = 22,
    UI_BAR_NOEDIT_READONLY = 23,
    UI_BAR_NOEDIT_WEB = 24,
    UI_BAR_NOEDIT_LOCKS = 25,
    UI_BAR_NOEDIT_UPDATE = 26,
    UI_BAR_NOEDIT_ONENOTE = 27,
    UI_WOPI_POST_TEXT = 28,
    UI_WOPI_LARGE_TITLE = 29,
    UI_WOPI_LARGE_TEXT = 30,
    UI_WOPI_FORM_TITLE = 31,
    UI_WOPI_FORM_TEXT = 32,
    UI_WOPI_SRC_BAD = 33,
    UI_WOPI_SRC_MISSING = 34,
    UI_WOPI_TOKEN_MISSING = 35,
    UI_WOPI_TOKEN_BAD = 36,
    UI_WOPI_TTL_BAD = 37,
    UI_WOPI_EXPIRED_TITLE = 38,
    UI_WOPI_EXPIRED_TEXT = 39,
    UI_WOPI_SRC_INVALID = 40,
    UI_WOPI_HOST_TITLE = 41,
    UI_WOPI_HOST_TEXT = 42,
    UI_WOPI_DENIED_TITLE = 43,
    UI_WOPI_DENIED_TEXT = 44,
    UI_WOPI_GONE_TEXT = 45,
    UI_WOPI_UNAVAILABLE_TITLE = 46,
    UI_WOPI_UNAVAILABLE_TEXT = 47,
    UI_WOPI_HOST_ERROR_TITLE = 48,
    UI_WOPI_HOST_STATUS_TEXT = 49,
    UI_WOPI_HOST_ANSWER_TEXT = 50,
    UI_WOPI_TYPE_TITLE = 51,
    UI_WOPI_TYPE_TEXT = 52,
    UI_WOPI_RESTRICTED_TITLE = 53,
    UI_WOPI_RESTRICTED_TEXT = 54,
    UI_WOPI_TOO_BIG_TITLE = 55,
    UI_WOPI_TOO_BIG_TEXT = 56,
    UI_ONENOTE_OFF_TITLE = 57,
    UI_ONENOTE_OFF_TEXT = 58,
    UI_START_OFF_HEADING = 59,
    UI_START_OFF_LEAD = 60,
    UI_START_OFF_NOTE = 61,
    UI_START_HEADING = 62,
    UI_START_LEAD = 63,
    UI_START_ADDRESS_LABEL = 64,
    UI_START_CREATE = 65,
    UI_START_RESULT_LINK_HEADING = 66,
    UI_START_RESULT_LINK_LABEL = 67,
    UI_START_RESULT_TEST = 68,
    UI_START_RESULT_CODE_HEADING = 69,
    UI_START_RESULT_CODE_LABEL = 70,
    UI_START_COPY = 71,
    UI_START_MANUAL_HEADING = 72,
    UI_START_MANUAL_INTRO_HTML = 73,
    UI_START_TYPES_HEADING = 74,
    UI_START_NOTE = 75,
    UI_START_FOOTER_RENDERED = 76,
    UI_START_FOOTER_DISCOVERY = 77,
    UI_JS_COPIED = 78,
    UI_JS_INPUT_LOST = 79,
    UI_VIEWER_OFF = 80,
    UI_VIEWER_SCHEME = 81,
    UI_VIEWER_HOST = 82,
    UI_VIEWER_TYPE = 83,
    UI_VIEWER_SYNTAX = 84,
    UI_VIEWER_EMBEDDED = 85,
    UI_VIEWER_UNAVAILABLE_TITLE = 86,
    UI_VIEWER_SRC_BAD = 87,
    UI_VIEWER_SRC_MISSING = 88,
    UI_VIEWER_LOCATION_TITLE = 89,
    UI_DOC_FETCH_LIBRARY = 90,
    UI_DOC_FETCH_NOTFOUND = 91,
    UI_DOC_FETCH_DENIED = 92,
    UI_DOC_FETCH_TOOBIG = 93,
    UI_DOC_FETCH_REDIRECT = 94,
    UI_DOC_FETCH_FAILED = 95,
    UI_ONE_PREPARE = 96,
    UI_ONE_LIST = 97,
    UI_ONE_NONE = 98,
    UI_ONE_EMPTY_EDIT = 99,
    UI_ONE_SECTION_BAD = 100,
    UI_ONE_SECTIONS_MORE = 101,
    UI_ONE_UNTITLED = 102,
    UI_ONE_UNKNOWN = 103,
    UI_ONE_INK = 104,
    UI_ONE_EMPTY = 105,
    UI_ONE_MORE = 106,
    UI_ONE_ADD_SECTION = 107,
    UI_ONE_ADD_PAGE = 108,
    UI_ONE_SEARCH = 109,
    UI_DOC_PREPARE = 110,
    UI_DOC_NOTPDF = 111,
    UI_DOC_MAGIC = 112,
    UI_DOC_TIMEOUT = 113,
    UI_DOC_FAILED = 114,
    UI_DOC_ENDED_TITLE = 115,
    UI_DOC_ENDED_TEXT = 116,
    UI_JS_UNSAVED = 117,
    UI_JS_SAVED_ALL = 118,
    UI_JS_AGO_SECONDS = 119,
    UI_JS_AGO_MINUTES = 120,
    UI_JS_READ_EXPIRED = 121,
    UI_JS_SESSION_ENDED = 122,
    UI_JS_MAYBE_UNSAVED = 123,
    UI_JS_CLOSE_REOPEN = 124,
    UI_JS_STOPPED_HOST = 125,
    UI_JS_STOPPED_FAILED = 126,
    UI_JS_LOST_ALL = 127,
    UI_JS_LOST_SINCE = 128,
    UI_JS_SAVED = 129,
    UI_JS_NOT_SAVED = 130,
    UI_JS_NOT_SAVED_WHY = 131,
    UI_JS_UNSAVED_WRITE = 132,
    UI_JS_UNSAVED_CONFLICT = 133,
    UI_JS_UNSAVED_SIZE = 134,
    UI_JS_UNSAVED_DENIED = 135,
    UI_JS_UNSAVED_HOST = 136,
    UI_JS_UNSAVED_SERVER = 137,
    UI_JS_SAVING = 138,
    UI_JS_PASTE_CUT = 139,
    UI_JS_PRESS_CUT = 140,
    UI_JS_PRESS_CUT_AGAIN = 141,
    UI_JS_PRESS_COPY = 142,
    UI_JS_PRESS_COPY_AGAIN = 143,
    UI_JS_PRESS_PASTE = 144,
    UI_JS_PEOPLE_ONE = 145,
    UI_JS_PEOPLE_MANY = 146,
    UI_JS_PEOPLE_TITLE = 147,
    UI_JS_PEOPLE_YOU = 148,
    UI_JS_PEOPLE_GUEST = 149,
    UI_JS_NO_HIGHLIGHT = 150,
    UI_JS_NO_FILL = 151,
    UI_JS_AUTOMATIC = 152,
    UI_JS_COLOR = 153,
    UI_JS_FX_TOO_LONG = 154,
    UI_JS_FX_CELL_ONLY = 155,
    UI_JS_NAME_BOX = 156,
    UI_JS_MERGE_CONTENT = 157,
    UI_JS_SHEET_NOT_ADDED = 158,
    UI_JS_SHEET_NAME = 159,
    UI_JS_SHEET_NAME_RULE = 160,
    UI_JS_SHEET_DELETE_ASK = 161,
    UI_JS_DELETE = 162,
    UI_JS_CANCEL = 163,
    UI_JS_SHEET_INSERT = 164,
    UI_JS_RENAME = 165,
    UI_JS_PAGE_OF = 166,
    UI_JS_OPEN_LOCKED = 167,
    UI_JS_OPEN_HERE = 168,
    UI_JS_OPEN_REFUSED = 169,
    UI_JS_OPEN_FULL = 170,
    UI_JS_OPEN_FARM = 171,
    UI_JS_OPEN_SHEETS = 172,
    UI_JS_OPEN_KIND = 173,
    UI_JS_OPEN_DRAW = 174,
    UI_JS_OPEN_FAILED = 175,
    UI_JS_SHOW_ENDED = 176,
    UI_JS_SHOW_EXPIRED = 177,
    UI_JS_FOLLOWING = 178,
    UI_JS_PRESENTATION = 179,
    UI_JS_SLIDE_N = 180,
    UI_JS_SLIDE_OF = 181,
    UI_JS_SLIDE_HIDDEN = 182,
    UI_JS_OPEN_SLIDES = 183,
    UI_JS_LAYOUTS = 184,
    UI_JS_SHAPES = 185,
    UI_JS_TRANSITIONS = 186,
    UI_JS_TRANS_VARIANTS = 187,
    UI_JS_TRANSITION = 188,
    UI_JS_ENTRANCE = 189,
    UI_JS_EMPHASIS = 190,
    UI_JS_EXIT = 191,
    UI_JS_ANIM_ENTRANCE = 192,
    UI_JS_ANIM_EMPHASIS = 193,
    UI_JS_ANIM_EXIT = 194,
    UI_JS_SIZE_WIDE = 195,
    UI_JS_SIZE_STANDARD = 196,
    UI_JS_TABLE_SIZE = 197,
    UI_JS_PICTURE_KIND = 198,
    UI_JS_PICTURE_SIZE = 199,
    UI_JS_PICTURE_FAILED = 200,
    UI_JS_ONE_SAVING = 201,
    UI_JS_ONE_SAVED = 202,
    UI_JS_ONE_ALLSAVED = 203,
    UI_JS_ONE_FINDOF = 204,
    UI_JS_ONE_FINDNONE = 205,
    UI_JS_ONE_CONFLICT = 206,
    UI_JS_ONE_REFUSED = 207,
    UI_JS_ONE_LOCKED = 208,
    UI_JS_ONE_DENIED = 209,
    UI_JS_ONE_FAILED = 210,
    UI_JS_ONE_BAD = 211,
    UI_JS_ONE_SESSION = 212,
    UI_JS_ONE_UNREACHABLE = 213,
    UI_JS_ONE_NOTOURS = 214,
    UI_JS_ONE_SCRIPTERR = 215,
    UI_JS_ONE_NEWSECTION = 216,
    UI_JS_ONE_CREATING = 217,
    UI_JS_ONE_CREATED = 218,
    UI_JS_ONE_NEWNAME = 219,
    UI_JS_ONE_NEWEXISTS = 220,
    UI_JS_ONE_NEWDENIED = 221,
    UI_JS_ONE_NEWUNSUPPORTED = 222,
    UI_JS_ONE_NEWFAILED = 223,
    UI_JS_ONE_NEWPAGE = 224,
    UI_JS_ONE_PAGECREATING = 225,
    UI_JS_ONE_PAGECREATED = 226,
    UI_JS_ONE_PAGENAME = 227,
    UI_JS_ONE_PAGEDENIED = 228,
    UI_JS_ONE_PAGEUNSUPPORTED = 229,
    UI_JS_ONE_PAGECONFLICT = 230,
    UI_JS_ONE_PAGEFAILED = 231,
    UI_JS_ONE_PMENU = 232,
    UI_JS_ONE_PMENU_NEW = 233,
    UI_JS_ONE_PMENU_DELETE = 234,
    UI_JS_ONE_PMENU_ASK = 235,
    UI_JS_ONE_PMENU_ASKSUB = 236,
    UI_JS_ONE_PMENU_YES = 237,
    UI_JS_ONE_PMENU_UNSAVED = 238,
    UI_JS_ONE_PAGEDELETED = 239,
    UI_JS_ONE_PMENU_VERSIONS = 240,
    UI_JS_ONE_PMENU_NOVERSIONS = 241,
    UI_JS_ONE_PMENU_MOVE = 242,
    UI_JS_ONE_PMENU_INDENT = 243,
    UI_JS_ONE_PMENU_OUTDENT = 244,
    UI_JS_ONE_PMENU_INDENTED = 245,
    UI_JS_ONE_PMENU_OUTDENTED = 246,
    UI_JS_ONE_MOVE_TITLE = 247,
    UI_JS_ONE_MOVE_ASK = 248,
    UI_JS_ONE_MOVE_VERSIONS = 249,
    UI_JS_ONE_MOVE_SUBS = 250,
    UI_JS_ONE_MOVE_SECTIONS = 251,
    UI_JS_ONE_MOVE_MOVE = 252,
    UI_JS_ONE_MOVE_COPY = 253,
    UI_JS_ONE_MOVE_UNSAVED = 254,
    UI_JS_ONE_MOVE_COPYING = 255,
    UI_JS_ONE_MOVE_MOVING = 256,
    UI_JS_ONE_MOVE_COPIED = 257,
    UI_JS_ONE_MOVE_COPIEDTO = 258,
    UI_JS_ONE_MOVE_MOVEDTO = 259,
    UI_JS_ONE_MOVE_HALF = 260,
    UI_JS_ONE_MOVE_CHANGED = 261,
    UI_JS_ONE_MOVE_DENIED = 262,
    UI_JS_ONE_MOVE_UNSUPPORTED = 263,
    UI_JS_ONE_MOVE_CONFLICT = 264,
    UI_JS_ONE_MOVE_FAILED = 265,
    UI_JS_ONE_VER_NAME = 266,
    UI_JS_ONE_VER_NOTE = 267,
    UI_JS_ONE_VER_READING = 268,
    UI_JS_ONE_VER_GONE = 269,
    UI_JS_ONE_VER_DELETE = 270,
    UI_JS_ONE_VER_ASK = 271,
    UI_JS_ONE_VER_DELETED = 272,
    UI_JS_ONE_VER_FAILED = 273,
    UI_JS_ONE_CHGCONFLICT = 274,
    UI_JS_ONE_CHGUNSUPPORTED = 275,
    UI_JS_ONE_CHGBIG = 276,
    UI_JS_ONE_PASTEBLOCKED = 277,
    UI_JS_ONE_COPYBLOCKED = 278,
    UI_JS_ONE_CUTBLOCKED = 279,
    UI_JS_ONE_CTRL = 280,
    UI_JS_ONE_MOVE = 281,
    UI_JS_ONE_LOST_ONE = 282,
    UI_JS_ONE_LOST_MANY = 283,
    UI_JS_ONE_REPAIR = 284,
    UI_JS_ONE_NOTEXT = 285,
    UI_JS_ONE_LINK_TIP = 286,
    UI_JS_ONE_LINK_TEXT = 287,
    UI_JS_ONE_LINK_ADDR = 288,
    UI_JS_ONE_LINK_REMOVE = 289,
    UI_JS_ONE_LINK_BAD = 290,
    UI_JS_ONE_PICADDING = 291,
    UI_JS_ONE_PICBIG = 292,
    UI_JS_ONE_PICKIND = 293,
    UI_JS_ONE_PICREAD = 294,
    UI_JS_ONE_RIB_FILE = 295,
    UI_JS_ONE_RIB_HOME = 296,
    UI_JS_ONE_RIB_INSERT = 297,
    UI_JS_ONE_RIB_DRAW = 298,
    UI_JS_ONE_RIB_VIEW = 299,
    UI_JS_ONE_RIB_PRINT = 300,
    UI_JS_ONE_RIB_SAVE = 301,
    UI_JS_ONE_RIB_SAVETIP = 302,
    UI_JS_ONE_RIB_COLLAPSE = 303,
    UI_JS_ONE_RIB_GUNDO = 304,
    UI_JS_ONE_RIB_UNDO = 305,
    UI_JS_ONE_RIB_REDO = 306,
    UI_JS_ONE_RIB_GCLIP = 307,
    UI_JS_ONE_RIB_PASTE = 308,
    UI_JS_ONE_RIB_CUT = 309,
    UI_JS_ONE_RIB_COPY = 310,
    UI_JS_ONE_RIB_PASTETIP = 311,
    UI_JS_ONE_RIB_CUTTIP = 312,
    UI_JS_ONE_RIB_COPYTIP = 313,
    UI_JS_ONE_RIB_PAINTER = 314,
    UI_JS_ONE_RIB_GTEXT = 315,
    UI_JS_ONE_RIB_FONT = 316,
    UI_JS_ONE_RIB_SIZE = 317,
    UI_JS_ONE_RIB_BULLETS = 318,
    UI_JS_ONE_RIB_NUMBERING = 319,
    UI_JS_ONE_RIB_CLEAR = 320,
    UI_JS_ONE_RIB_BOLD = 321,
    UI_JS_ONE_RIB_ITALIC = 322,
    UI_JS_ONE_RIB_UNDERLINE = 323,
    UI_JS_ONE_RIB_STRIKE = 324,
    UI_JS_ONE_RIB_SUB = 325,
    UI_JS_ONE_RIB_SUPER = 326,
    UI_JS_ONE_RIB_HIGHLIGHT = 327,
    UI_JS_ONE_RIB_COLOUR = 328,
    UI_JS_ONE_RIB_OUTDENT = 329,
    UI_JS_ONE_RIB_INDENT = 330,
    UI_JS_ONE_RIB_ALIGN = 331,
    UI_JS_ONE_RIB_ALIGNLEFT = 332,
    UI_JS_ONE_RIB_ALIGNCENTRE = 333,
    UI_JS_ONE_RIB_ALIGNRIGHT = 334,
    UI_JS_ONE_RIB_GSTYLES = 335,
    UI_JS_ONE_RIB_MORESTYLES = 336,
    UI_JS_ONE_RIB_GTAGS = 337,
    UI_JS_ONE_RIB_TAG = 338,
    UI_JS_ONE_RIB_TAGTIP = 339,
    UI_JS_ONE_TAG_TODO = 340,
    UI_JS_ONE_TAG_IMPORTANT = 341,
    UI_JS_ONE_TAG_QUESTION = 342,
    UI_JS_ONE_TAG_LATER = 343,
    UI_JS_ONE_TAG_DEFINITION = 344,
    UI_JS_ONE_TAG_HIGHLIGHT = 345,
    UI_JS_ONE_TAG_CONTACT = 346,
    UI_JS_ONE_TAG_ADDRESS = 347,
    UI_JS_ONE_TAG_PHONE = 348,
    UI_JS_ONE_TAG_WEB = 349,
    UI_JS_ONE_TAG_IDEA = 350,
    UI_JS_ONE_TAG_PASSWORD = 351,
    UI_JS_ONE_TAG_CRITICAL = 352,
    UI_JS_ONE_TAG_PROJECTA = 353,
    UI_JS_ONE_TAG_PROJECTB = 354,
    UI_JS_ONE_TAG_MOVIE = 355,
    UI_JS_ONE_TAG_BOOK = 356,
    UI_JS_ONE_TAG_MUSIC = 357,
    UI_JS_ONE_TAG_SOURCE = 358,
    UI_JS_ONE_TAG_BLOG = 359,
    UI_JS_ONE_TAG_PERSONA = 360,
    UI_JS_ONE_TAG_PERSONB = 361,
    UI_JS_ONE_TAG_MANAGER = 362,
    UI_JS_ONE_TAG_EMAIL = 363,
    UI_JS_ONE_TAG_MEETING = 364,
    UI_JS_ONE_TAG_CALLBACK = 365,
    UI_JS_ONE_TAG_PRIO1 = 366,
    UI_JS_ONE_TAG_PRIO2 = 367,
    UI_JS_ONE_TAG_CLIENT = 368,
    UI_JS_ONE_TAG_OTHERS = 369,
    UI_JS_ONE_TAG_REMOVE = 370,
    UI_JS_ONE_TAG_FULL = 371,
    UI_JS_ONE_RIB_GSPELL = 372,
    UI_JS_ONE_RIB_SPELLING = 373,
    UI_JS_ONE_RIB_GTABLES = 374,
    UI_JS_ONE_RIB_GIMAGES = 375,
    UI_JS_ONE_RIB_INSTABLE = 376,
    UI_JS_ONE_RIB_TABLE = 377,
    UI_JS_ONE_RIB_PICTURE = 378,
    UI_JS_ONE_RIB_GLINKS = 379,
    UI_JS_ONE_RIB_LINK = 380,
    UI_JS_ONE_RIB_GDRAW = 381,
    UI_JS_ONE_RIB_TYPE = 382,
    UI_JS_ONE_RIB_LASSO = 383,
    UI_JS_ONE_RIB_HAND = 384,
    UI_JS_ONE_RIB_ERASER = 385,
    UI_JS_ONE_RIB_ERASERS = 386,
    UI_JS_ONE_RIB_ERASESMALL = 387,
    UI_JS_ONE_RIB_ERASEMEDIUM = 388,
    UI_JS_ONE_RIB_ERASELARGE = 389,
    UI_JS_ONE_RIB_ERASESTROKE = 390,
    UI_JS_ONE_RIB_MOREPENS = 391,
    UI_JS_ONE_RIB_FAVPENS = 392,
    UI_JS_ONE_RIB_BUILTINPENS = 393,
    UI_JS_ONE_RIB_COLOURWIDTH = 394,
    UI_JS_ONE_RIB_GSHAPES = 395,
    UI_JS_ONE_RIB_MORESHAPES = 396,
    UI_JS_ONE_RIB_SHLOCK = 397,
    UI_JS_ONE_RIB_SHSNAP = 398,
    UI_JS_ONE_RIB_GEDIT = 399,
    UI_JS_ONE_RIB_INSPACE = 400,
    UI_JS_ONE_RIB_DELETE = 401,
    UI_JS_ONE_RIB_ARRANGE = 402,
    UI_JS_ONE_RIB_ROTATE = 403,
    UI_JS_ONE_RIB_BRINGFWD = 404,
    UI_JS_ONE_RIB_BRINGFRONT = 405,
    UI_JS_ONE_RIB_SENDBWD = 406,
    UI_JS_ONE_RIB_SENDBACK = 407,
    UI_JS_ONE_RIB_ROTRIGHT = 408,
    UI_JS_ONE_RIB_ROTLEFT = 409,
    UI_JS_ONE_RIB_FLIPH = 410,
    UI_JS_ONE_RIB_FLIPV = 411,
    UI_JS_ONE_INK_SHLINES = 412,
    UI_JS_ONE_INK_SHBASIC = 413,
    UI_JS_ONE_INK_SHGRAPHS = 414,
    UI_JS_ONE_INK_SH_LINE = 415,
    UI_JS_ONE_INK_SH_ARROW = 416,
    UI_JS_ONE_INK_SH_ARROW2 = 417,
    UI_JS_ONE_INK_SH_RECT = 418,
    UI_JS_ONE_INK_SH_ELLIPSE = 419,
    UI_JS_ONE_INK_SH_PARA = 420,
    UI_JS_ONE_INK_SH_TRI = 421,
    UI_JS_ONE_INK_SH_DIAMOND = 422,
    UI_JS_ONE_INK_SH_AXES = 423,
    UI_JS_ONE_INK_SH_AXES2 = 424,
    UI_JS_ONE_INK_SH_AXES4 = 425,
    UI_JS_ONE_INK_PENNAME = 426,
    UI_JS_ONE_INK_HLNAME = 427,
    UI_JS_ONE_INK_PEN = 428,
    UI_JS_ONE_INK_HL = 429,
    UI_JS_ONE_INK_THICK = 430,
    UI_JS_ONE_INK_COLOUR = 431,
    UI_JS_ONE_INK_OK = 432,
    UI_JS_ONE_INK_CANCEL = 433,
    UI_JS_ONE_RIB_GAUTHORS = 434,
    UI_JS_ONE_RIB_AUTHORS = 435,
    UI_JS_ONE_RIB_AUTHORSTIP = 436,
    UI_JS_ONE_ST_P = 437,
    UI_JS_ONE_ST_H1 = 438,
    UI_JS_ONE_ST_H2 = 439,
    UI_JS_ONE_ST_H3 = 440,
    UI_JS_ONE_ST_H4 = 441,
    UI_JS_ONE_ST_H5 = 442,
    UI_JS_ONE_ST_H6 = 443,
    UI_JS_ONE_ST_TITLE = 444,
    UI_JS_ONE_ST_CITE = 445,
    UI_JS_ONE_ST_QUOTE = 446,
    UI_JS_ONE_ST_CODE = 447,
    UI_ED_COMMANDS = 448,
    UI_ED_SAVE_CTRL_S = 449,
    UI_ED_UNDO = 450,
    UI_ED_UNDO_CTRL_Z = 451,
    UI_ED_REDO_CTRL_Y = 452,
    UI_ED_REDO = 453,
    UI_ED_CLIPBOARD = 454,
    UI_ED_PASTE_CTRL_V = 455,
    UI_ED_PASTE = 456,
    UI_ED_CUT_CTRL_X = 457,
    UI_ED_CUT = 458,
    UI_ED_COPY_CTRL_C = 459,
    UI_ED_COPY = 460,
    UI_ED_FONT = 461,
    UI_ED_FONT_SIZE = 462,
    UI_ED_BOLD_CTRL_B = 463,
    UI_ED_BOLD = 464,
    UI_ED_ITALIC_CTRL_I = 465,
    UI_ED_ITALIC = 466,
    UI_ED_UNDERLINE_CTRL_U = 467,
    UI_ED_UNDERLINE = 468,
    UI_ED_STRIKETHROUGH = 469,
    UI_ED_SUBSCRIPT = 470,
    UI_ED_SUPERSCRIPT = 471,
    UI_ED_FONT_COLOR = 472,
    UI_ED_MORE_FONT_COLORS = 473,
    UI_ED_HIGHLIGHT = 474,
    UI_ED_MORE_HIGHLIGHT_COLORS = 475,
    UI_ED_CLEAR_FORMATTING = 476,
    UI_ED_PARAGRAPH = 477,
    UI_ED_BULLETS = 478,
    UI_ED_NUMBERING = 479,
    UI_ED_DECREASE_INDENT = 480,
    UI_ED_INCREASE_INDENT = 481,
    UI_ED_ALIGN_LEFT = 482,
    UI_ED_CENTER = 483,
    UI_ED_ALIGN_RIGHT = 484,
    UI_ED_JUSTIFY = 485,
    UI_ED_STYLES = 486,
    UI_ED_PARAGRAPH_STYLE = 487,
    UI_ED_SHOW_ALL_COMMANDS = 488,
    UI_ED_ZOOM = 489,
    UI_ED_ZOOM_OUT = 490,
    UI_ED_ZOOM_IN = 491,
    UI_ED_ZOOM_100_DOC = 492,
    UI_ED_PAGE_WIDTH_TIP = 493,
    UI_ED_DOCUMENT_TEXT = 494,
    UI_ED_ZOOM_TOGGLE_TIP = 495,
    UI_ED_FILE = 496,
    UI_ED_HOME = 497,
    UI_ED_VIEW = 498,
    UI_ED_SAVE = 499,
    UI_ED_PAGE_WIDTH = 500,
    UI_ED_OPENING_THE_DOCUMENT = 501,
    UI_ED_FILL_COLOR = 502,
    UI_ED_MORE_FILL_COLORS = 503,
    UI_ED_ALIGNMENT = 504,
    UI_ED_TOP_ALIGN = 505,
    UI_ED_MIDDLE_ALIGN = 506,
    UI_ED_BOTTOM_ALIGN = 507,
    UI_ED_WRAP_TEXT = 508,
    UI_ED_MERGE_AND_CENTER = 509,
    UI_ED_NUMBER = 510,
    UI_ED_GENERAL_NUMBER_FORMAT = 511,
    UI_ED_CURRENCY = 512,
    UI_ED_PERCENTAGE = 513,
    UI_ED_DATE = 514,
    UI_ED_INCREASE_DECIMALS = 515,
    UI_ED_DECREASE_DECIMALS = 516,
    UI_ED_CELLS = 517,
    UI_ED_INSERT_ROWS_ABOVE = 518,
    UI_ED_INSERT_COLUMNS_TO_THE_LEFT = 519,
    UI_ED_DELETE_ROWS = 520,
    UI_ED_DELETE_COLUMNS = 521,
    UI_ED_EDITING = 522,
    UI_ED_AUTOSUM = 523,
    UI_ED_SORT_A_TO_Z = 524,
    UI_ED_SORT_Z_TO_A = 525,
    UI_ED_ZOOM_100_SHEET = 526,
    UI_ED_NAME_BOX = 527,
    UI_ED_NAME_BOX_TIP = 528,
    UI_ED_FORMULA_BAR = 529,
    UI_ED_FORMULA_BAR_TIP = 530,
    UI_ED_SELECT_ALL_CELLS = 531,
    UI_ED_CELL_CONTENT = 532,
    UI_ED_SHEETS = 533,
    UI_ED_NEW_SHEET = 534,
    UI_ED_OPENING_THE_WORKBOOK = 535,
    UI_ED_PRINT_DOC_TIP = 536,
    UI_ED_COPY_TEXT_TIP = 537,
    UI_ED_SELECT_ALL_TEXT_TIP = 538,
    UI_ED_PRINT = 539,
    UI_ED_DOCUMENT = 540,
    UI_ED_SELECT_ALL = 541,
    UI_ED_PRINT_BOOK_TIP = 542,
    UI_ED_COPY_CELLS_TIP = 543,
    UI_ED_SELECT_ALL_CELLS_TIP = 544,
    UI_ED_CELL_CONTENT_READ = 545,
    UI_ED_SHEET = 546,
    UI_ED_SLIDES = 547,
    UI_ED_SLIDE = 548,
    UI_ED_PREVIOUS_SLIDE_TIP = 549,
    UI_ED_PREVIOUS_SLIDE = 550,
    UI_ED_NEXT_SLIDE_TIP = 551,
    UI_ED_NEXT_SLIDE = 552,
    UI_ED_SLIDE_SHOW_TIP = 553,
    UI_ED_OPENING_THE_PRESENTATION = 554,
    UI_ED_SLIDE_SHOW = 555,
    UI_ED_NEW_SLIDE = 556,
    UI_ED_DUPLICATE_SLIDE = 557,
    UI_ED_DELETE_SLIDE = 558,
    UI_ED_GROW_FONT = 559,
    UI_ED_SHRINK_FONT = 560,
    UI_ED_FIT_SLIDE = 561,
    UI_ED_FIT_SLIDE_TIP = 562,
    UI_ED_ZOOM_100_SLIDE = 563,
    UI_ED_ZOOM_TOGGLE_SLIDE_TIP = 564,
    UI_ED_INSERT = 565,
    UI_ED_DESIGN = 566,
    UI_ED_TRANSITIONS = 567,
    UI_ED_ANIMATIONS = 568,
    UI_ED_LAYOUT = 569,
    UI_ED_LAYOUT_TIP = 570,
    UI_ED_PICTURE = 571,
    UI_ED_PICTURE_TIP = 572,
    UI_ED_DROP_PICTURE = 573,
    UI_ED_TEXT_BOX = 574,
    UI_ED_TEXT_BOX_TIP = 575,
    UI_ED_SHAPES = 576,
    UI_ED_SHAPES_TIP = 577,
    UI_ED_TABLE = 578,
    UI_ED_TABLE_TIP = 579,
    UI_ED_CUSTOMIZE = 580,
    UI_ED_SLIDE_SIZE = 581,
    UI_ED_SLIDE_SIZE_TIP = 582,
    UI_ED_BACKGROUND = 583,
    UI_ED_BACKGROUND_TIP = 584,
    UI_ED_TRANSITION = 585,
    UI_ED_TRANSITION_TIP = 586,
    UI_ED_EFFECT_OPTIONS = 587,
    UI_ED_EFFECT_OPTIONS_TIP = 588,
    UI_ED_TIMING = 589,
    UI_ED_DURATION = 590,
    UI_ED_DURATION_TIP = 591,
    UI_ED_APPLY_TO_ALL = 592,
    UI_ED_APPLY_TO_ALL_TIP = 593,
    UI_ED_ON_MOUSE_CLICK = 594,
    UI_ED_AFTER = 595,
    UI_ED_AFTER_TIP = 596,
    UI_ED_ANIMATION = 597,
    UI_ED_ADD_ANIMATION = 598,
    UI_ED_ADD_ANIMATION_TIP = 599,
    UI_ED_ANIMATION_PANE = 600,
    UI_ED_ANIMATION_PANE_TIP = 601,
    UI_ED_NO_ANIMATIONS = 602,
    UI_ED_START = 603,
    UI_ED_START_TIP = 604,
    UI_ED_ON_CLICK = 605,
    UI_ED_WITH_PREVIOUS = 606,
    UI_ED_AFTER_PREVIOUS = 607,
    UI_ED_DELAY = 608,
    UI_ED_DELAY_TIP = 609,
    UI_ED_MOVE_EARLIER = 610,
    UI_ED_MOVE_LATER = 611,
    UI_ED_REMOVE_ANIMATION = 612,
    UI_ED_FROM_BEGINNING = 613,
    UI_ED_FROM_BEGINNING_TIP = 614,
    UI_ED_FROM_CURRENT = 615,
    UI_ED_FROM_CURRENT_TIP = 616,
    UI_ED_HIDE_SLIDE = 617,
    UI_ED_HIDE_SLIDE_TIP = 618,
    UI_ED_END_OF_SHOW = 619,
    UI_ED_VIEWS = 620,
    UI_ED_NORMAL = 621,
    UI_ED_NORMAL_TIP = 622,
    UI_ED_SLIDE_SORTER = 623,
    UI_ED_SLIDE_SORTER_TIP = 624,
    UI_ED_NOTES_PAGE = 625,
    UI_ED_NOTES_PAGE_TIP = 626,
    UI_COUNT = 627
};

/* the languages there are catalogs of, English first: X(index, tag,
 * written right to left) */
#define UI_NLANG 43
#define UI_LANGS(X) \
    X(0, "en-US", 0) \
    X(1, "ar-SA", 1) \
    X(2, "bg-BG", 0) \
    X(3, "ca-ES", 0) \
    X(4, "cs-CZ", 0) \
    X(5, "da-DK", 0) \
    X(6, "de-DE", 0) \
    X(7, "el-GR", 0) \
    X(8, "en-GB", 0) \
    X(9, "es-ES", 0) \
    X(10, "es-MX", 0) \
    X(11, "et-EE", 0) \
    X(12, "eu-ES", 0) \
    X(13, "fi-FI", 0) \
    X(14, "fr-CA", 0) \
    X(15, "fr-FR", 0) \
    X(16, "gl-ES", 0) \
    X(17, "he-IL", 1) \
    X(18, "hr-HR", 0) \
    X(19, "hu-HU", 0) \
    X(20, "id-ID", 0) \
    X(21, "it-IT", 0) \
    X(22, "ja-JP", 0) \
    X(23, "ko-KR", 0) \
    X(24, "lt-LT", 0) \
    X(25, "lv-LV", 0) \
    X(26, "nb-NO", 0) \
    X(27, "nl-NL", 0) \
    X(28, "pl-PL", 0) \
    X(29, "pt-BR", 0) \
    X(30, "pt-PT", 0) \
    X(31, "ro-RO", 0) \
    X(32, "ru-RU", 0) \
    X(33, "sk-SK", 0) \
    X(34, "sl-SI", 0) \
    X(35, "sr-Latn-RS", 0) \
    X(36, "sv-SE", 0) \
    X(37, "th-TH", 0) \
    X(38, "tr-TR", 0) \
    X(39, "uk-UA", 0) \
    X(40, "vi-VN", 0) \
    X(41, "zh-CN", 0) \
    X(42, "zh-TW", 0)

/* the key of every text, in the order of the numbers: what a page of
 * web/ names a text by ({{key}}) */
#define UI_KEYS(X) \
    X(UI_CATALOG_ID, "catalog") \
    X(UI_PAGE_BAD_REQUEST_TITLE, "page.bad_request.title") \
    X(UI_PAGE_NOT_FOUND_TITLE, "page.not_found.title") \
    X(UI_PAGE_METHOD_TITLE, "page.method.title") \
    X(UI_PAGE_METHOD_TEXT, "page.method.text") \
    X(UI_PAGE_BUSY_TITLE, "page.busy.title") \
    X(UI_PAGE_BUSY_TEXT, "page.busy.text") \
    X(UI_PAGE_NOTHING_TEXT, "page.nothing.text") \
    X(UI_PAGE_REF_HTML, "page.ref.html") \
    X(UI_PAGE_WAIT_TITLE, "page.wait.title") \
    X(UI_PAGE_WAIT_TEXT, "page.wait.text") \
    X(UI_BAR_READONLY, "bar.readonly") \
    X(UI_BAR_EDIT, "bar.edit") \
    X(UI_BAR_EDIT_TIP, "bar.edit.tip") \
    X(UI_BAR_CLOSE, "bar.close") \
    X(UI_BAR_PRINT, "bar.print") \
    X(UI_BAR_PRINT_TIP, "bar.print.tip") \
    X(UI_BAR_SAVE, "bar.save") \
    X(UI_BAR_SAVE_TIP, "bar.save.tip") \
    X(UI_BAR_PREPARING, "bar.preparing") \
    X(UI_BAR_NOEDIT_OFF, "bar.noedit.off") \
    X(UI_BAR_NOEDIT_TYPE, "bar.noedit.type") \
    X(UI_BAR_NOEDIT_WRITE, "bar.noedit.write") \
    X(UI_BAR_NOEDIT_READONLY, "bar.noedit.readonly") \
    X(UI_BAR_NOEDIT_WEB, "bar.noedit.web") \
    X(UI_BAR_NOEDIT_LOCKS, "bar.noedit.locks") \
    X(UI_BAR_NOEDIT_UPDATE, "bar.noedit.update") \
    X(UI_BAR_NOEDIT_ONENOTE, "bar.noedit.onenote") \
    X(UI_WOPI_POST_TEXT, "wopi.post.text") \
    X(UI_WOPI_LARGE_TITLE, "wopi.large.title") \
    X(UI_WOPI_LARGE_TEXT, "wopi.large.text") \
    X(UI_WOPI_FORM_TITLE, "wopi.form.title") \
    X(UI_WOPI_FORM_TEXT, "wopi.form.text") \
    X(UI_WOPI_SRC_BAD, "wopi.src_bad") \
    X(UI_WOPI_SRC_MISSING, "wopi.src_missing") \
    X(UI_WOPI_TOKEN_MISSING, "wopi.token_missing") \
    X(UI_WOPI_TOKEN_BAD, "wopi.token_bad") \
    X(UI_WOPI_TTL_BAD, "wopi.ttl_bad") \
    X(UI_WOPI_EXPIRED_TITLE, "wopi.expired.title") \
    X(UI_WOPI_EXPIRED_TEXT, "wopi.expired.text") \
    X(UI_WOPI_SRC_INVALID, "wopi.src_invalid") \
    X(UI_WOPI_HOST_TITLE, "wopi.host.title") \
    X(UI_WOPI_HOST_TEXT, "wopi.host.text") \
    X(UI_WOPI_DENIED_TITLE, "wopi.denied.title") \
    X(UI_WOPI_DENIED_TEXT, "wopi.denied.text") \
    X(UI_WOPI_GONE_TEXT, "wopi.gone.text") \
    X(UI_WOPI_UNAVAILABLE_TITLE, "wopi.unavailable.title") \
    X(UI_WOPI_UNAVAILABLE_TEXT, "wopi.unavailable.text") \
    X(UI_WOPI_HOST_ERROR_TITLE, "wopi.host_error.title") \
    X(UI_WOPI_HOST_STATUS_TEXT, "wopi.host_status.text") \
    X(UI_WOPI_HOST_ANSWER_TEXT, "wopi.host_answer.text") \
    X(UI_WOPI_TYPE_TITLE, "wopi.type.title") \
    X(UI_WOPI_TYPE_TEXT, "wopi.type.text") \
    X(UI_WOPI_RESTRICTED_TITLE, "wopi.restricted.title") \
    X(UI_WOPI_RESTRICTED_TEXT, "wopi.restricted.text") \
    X(UI_WOPI_TOO_BIG_TITLE, "wopi.too_big.title") \
    X(UI_WOPI_TOO_BIG_TEXT, "wopi.too_big.text") \
    X(UI_ONENOTE_OFF_TITLE, "onenote.off.title") \
    X(UI_ONENOTE_OFF_TEXT, "onenote.off.text") \
    X(UI_START_OFF_HEADING, "start.off.heading") \
    X(UI_START_OFF_LEAD, "start.off.lead") \
    X(UI_START_OFF_NOTE, "start.off.note") \
    X(UI_START_HEADING, "start.heading") \
    X(UI_START_LEAD, "start.lead") \
    X(UI_START_ADDRESS_LABEL, "start.address.label") \
    X(UI_START_CREATE, "start.create") \
    X(UI_START_RESULT_LINK_HEADING, "start.result.link.heading") \
    X(UI_START_RESULT_LINK_LABEL, "start.result.link.label") \
    X(UI_START_RESULT_TEST, "start.result.test") \
    X(UI_START_RESULT_CODE_HEADING, "start.result.code.heading") \
    X(UI_START_RESULT_CODE_LABEL, "start.result.code.label") \
    X(UI_START_COPY, "start.copy") \
    X(UI_START_MANUAL_HEADING, "start.manual.heading") \
    X(UI_START_MANUAL_INTRO_HTML, "start.manual.intro.html") \
    X(UI_START_TYPES_HEADING, "start.types.heading") \
    X(UI_START_NOTE, "start.note") \
    X(UI_START_FOOTER_RENDERED, "start.footer.rendered") \
    X(UI_START_FOOTER_DISCOVERY, "start.footer.discovery") \
    X(UI_JS_COPIED, "js.copied") \
    X(UI_JS_INPUT_LOST, "js.input_lost") \
    X(UI_VIEWER_OFF, "viewer.off") \
    X(UI_VIEWER_SCHEME, "viewer.scheme") \
    X(UI_VIEWER_HOST, "viewer.host") \
    X(UI_VIEWER_TYPE, "viewer.type") \
    X(UI_VIEWER_SYNTAX, "viewer.syntax") \
    X(UI_VIEWER_EMBEDDED, "viewer.embedded") \
    X(UI_VIEWER_UNAVAILABLE_TITLE, "viewer.unavailable.title") \
    X(UI_VIEWER_SRC_BAD, "viewer.src_bad") \
    X(UI_VIEWER_SRC_MISSING, "viewer.src_missing") \
    X(UI_VIEWER_LOCATION_TITLE, "viewer.location.title") \
    X(UI_DOC_FETCH_LIBRARY, "doc.fetch.library") \
    X(UI_DOC_FETCH_NOTFOUND, "doc.fetch.notfound") \
    X(UI_DOC_FETCH_DENIED, "doc.fetch.denied") \
    X(UI_DOC_FETCH_TOOBIG, "doc.fetch.toobig") \
    X(UI_DOC_FETCH_REDIRECT, "doc.fetch.redirect") \
    X(UI_DOC_FETCH_FAILED, "doc.fetch.failed") \
    X(UI_ONE_PREPARE, "one.prepare") \
    X(UI_ONE_LIST, "one.list") \
    X(UI_ONE_NONE, "one.none") \
    X(UI_ONE_EMPTY_EDIT, "one.empty_edit") \
    X(UI_ONE_SECTION_BAD, "one.section_bad") \
    X(UI_ONE_SECTIONS_MORE, "one.sections_more") \
    X(UI_ONE_UNTITLED, "one.untitled") \
    X(UI_ONE_UNKNOWN, "one.unknown") \
    X(UI_ONE_INK, "one.ink") \
    X(UI_ONE_EMPTY, "one.empty") \
    X(UI_ONE_MORE, "one.more") \
    X(UI_ONE_ADD_SECTION, "one.add_section") \
    X(UI_ONE_ADD_PAGE, "one.add_page") \
    X(UI_ONE_SEARCH, "one.search") \
    X(UI_DOC_PREPARE, "doc.prepare") \
    X(UI_DOC_NOTPDF, "doc.notpdf") \
    X(UI_DOC_MAGIC, "doc.magic") \
    X(UI_DOC_TIMEOUT, "doc.timeout") \
    X(UI_DOC_FAILED, "doc.failed") \
    X(UI_DOC_ENDED_TITLE, "doc.ended.title") \
    X(UI_DOC_ENDED_TEXT, "doc.ended.text") \
    X(UI_JS_UNSAVED, "js.unsaved") \
    X(UI_JS_SAVED_ALL, "js.saved_all") \
    X(UI_JS_AGO_SECONDS, "js.ago_seconds") \
    X(UI_JS_AGO_MINUTES, "js.ago_minutes") \
    X(UI_JS_READ_EXPIRED, "js.read_expired") \
    X(UI_JS_SESSION_ENDED, "js.session_ended") \
    X(UI_JS_MAYBE_UNSAVED, "js.maybe_unsaved") \
    X(UI_JS_CLOSE_REOPEN, "js.close_reopen") \
    X(UI_JS_STOPPED_HOST, "js.stopped_host") \
    X(UI_JS_STOPPED_FAILED, "js.stopped_failed") \
    X(UI_JS_LOST_ALL, "js.lost_all") \
    X(UI_JS_LOST_SINCE, "js.lost_since") \
    X(UI_JS_SAVED, "js.saved") \
    X(UI_JS_NOT_SAVED, "js.not_saved") \
    X(UI_JS_NOT_SAVED_WHY, "js.not_saved_why") \
    X(UI_JS_UNSAVED_WRITE, "js.unsaved_write") \
    X(UI_JS_UNSAVED_CONFLICT, "js.unsaved_conflict") \
    X(UI_JS_UNSAVED_SIZE, "js.unsaved_size") \
    X(UI_JS_UNSAVED_DENIED, "js.unsaved_denied") \
    X(UI_JS_UNSAVED_HOST, "js.unsaved_host") \
    X(UI_JS_UNSAVED_SERVER, "js.unsaved_server") \
    X(UI_JS_SAVING, "js.saving") \
    X(UI_JS_PASTE_CUT, "js.paste_cut") \
    X(UI_JS_PRESS_CUT, "js.press_cut") \
    X(UI_JS_PRESS_CUT_AGAIN, "js.press_cut_again") \
    X(UI_JS_PRESS_COPY, "js.press_copy") \
    X(UI_JS_PRESS_COPY_AGAIN, "js.press_copy_again") \
    X(UI_JS_PRESS_PASTE, "js.press_paste") \
    X(UI_JS_PEOPLE_ONE, "js.people_one") \
    X(UI_JS_PEOPLE_MANY, "js.people_many") \
    X(UI_JS_PEOPLE_TITLE, "js.people_title") \
    X(UI_JS_PEOPLE_YOU, "js.people_you") \
    X(UI_JS_PEOPLE_GUEST, "js.people_guest") \
    X(UI_JS_NO_HIGHLIGHT, "js.no_highlight") \
    X(UI_JS_NO_FILL, "js.no_fill") \
    X(UI_JS_AUTOMATIC, "js.automatic") \
    X(UI_JS_COLOR, "js.color") \
    X(UI_JS_FX_TOO_LONG, "js.fx_too_long") \
    X(UI_JS_FX_CELL_ONLY, "js.fx_cell_only") \
    X(UI_JS_NAME_BOX, "js.name_box") \
    X(UI_JS_MERGE_CONTENT, "js.merge_content") \
    X(UI_JS_SHEET_NOT_ADDED, "js.sheet_not_added") \
    X(UI_JS_SHEET_NAME, "js.sheet_name") \
    X(UI_JS_SHEET_NAME_RULE, "js.sheet_name_rule") \
    X(UI_JS_SHEET_DELETE_ASK, "js.sheet_delete_ask") \
    X(UI_JS_DELETE, "js.delete") \
    X(UI_JS_CANCEL, "js.cancel") \
    X(UI_JS_SHEET_INSERT, "js.sheet_insert") \
    X(UI_JS_RENAME, "js.rename") \
    X(UI_JS_PAGE_OF, "js.page_of") \
    X(UI_JS_OPEN_LOCKED, "js.open_locked") \
    X(UI_JS_OPEN_HERE, "js.open_here") \
    X(UI_JS_OPEN_REFUSED, "js.open_refused") \
    X(UI_JS_OPEN_FULL, "js.open_full") \
    X(UI_JS_OPEN_FARM, "js.open_farm") \
    X(UI_JS_OPEN_SHEETS, "js.open_sheets") \
    X(UI_JS_OPEN_KIND, "js.open_kind") \
    X(UI_JS_OPEN_DRAW, "js.open_draw") \
    X(UI_JS_OPEN_FAILED, "js.open_failed") \
    X(UI_JS_SHOW_ENDED, "js.show_ended") \
    X(UI_JS_SHOW_EXPIRED, "js.show_expired") \
    X(UI_JS_FOLLOWING, "js.following") \
    X(UI_JS_PRESENTATION, "js.presentation") \
    X(UI_JS_SLIDE_N, "js.slide_n") \
    X(UI_JS_SLIDE_OF, "js.slide_of") \
    X(UI_JS_SLIDE_HIDDEN, "js.slide_hidden") \
    X(UI_JS_OPEN_SLIDES, "js.open_slides") \
    X(UI_JS_LAYOUTS, "js.layouts") \
    X(UI_JS_SHAPES, "js.shapes") \
    X(UI_JS_TRANSITIONS, "js.transitions") \
    X(UI_JS_TRANS_VARIANTS, "js.trans_variants") \
    X(UI_JS_TRANSITION, "js.transition") \
    X(UI_JS_ENTRANCE, "js.entrance") \
    X(UI_JS_EMPHASIS, "js.emphasis") \
    X(UI_JS_EXIT, "js.exit") \
    X(UI_JS_ANIM_ENTRANCE, "js.anim_entrance") \
    X(UI_JS_ANIM_EMPHASIS, "js.anim_emphasis") \
    X(UI_JS_ANIM_EXIT, "js.anim_exit") \
    X(UI_JS_SIZE_WIDE, "js.size_wide") \
    X(UI_JS_SIZE_STANDARD, "js.size_standard") \
    X(UI_JS_TABLE_SIZE, "js.table_size") \
    X(UI_JS_PICTURE_KIND, "js.picture_kind") \
    X(UI_JS_PICTURE_SIZE, "js.picture_size") \
    X(UI_JS_PICTURE_FAILED, "js.picture_failed") \
    X(UI_JS_ONE_SAVING, "js.one.saving") \
    X(UI_JS_ONE_SAVED, "js.one.saved") \
    X(UI_JS_ONE_ALLSAVED, "js.one.allsaved") \
    X(UI_JS_ONE_FINDOF, "js.one.findof") \
    X(UI_JS_ONE_FINDNONE, "js.one.findnone") \
    X(UI_JS_ONE_CONFLICT, "js.one.conflict") \
    X(UI_JS_ONE_REFUSED, "js.one.refused") \
    X(UI_JS_ONE_LOCKED, "js.one.locked") \
    X(UI_JS_ONE_DENIED, "js.one.denied") \
    X(UI_JS_ONE_FAILED, "js.one.failed") \
    X(UI_JS_ONE_BAD, "js.one.bad") \
    X(UI_JS_ONE_SESSION, "js.one.session") \
    X(UI_JS_ONE_UNREACHABLE, "js.one.unreachable") \
    X(UI_JS_ONE_NOTOURS, "js.one.notours") \
    X(UI_JS_ONE_SCRIPTERR, "js.one.scripterr") \
    X(UI_JS_ONE_NEWSECTION, "js.one.newsection") \
    X(UI_JS_ONE_CREATING, "js.one.creating") \
    X(UI_JS_ONE_CREATED, "js.one.created") \
    X(UI_JS_ONE_NEWNAME, "js.one.newname") \
    X(UI_JS_ONE_NEWEXISTS, "js.one.newexists") \
    X(UI_JS_ONE_NEWDENIED, "js.one.newdenied") \
    X(UI_JS_ONE_NEWUNSUPPORTED, "js.one.newunsupported") \
    X(UI_JS_ONE_NEWFAILED, "js.one.newfailed") \
    X(UI_JS_ONE_NEWPAGE, "js.one.newpage") \
    X(UI_JS_ONE_PAGECREATING, "js.one.pagecreating") \
    X(UI_JS_ONE_PAGECREATED, "js.one.pagecreated") \
    X(UI_JS_ONE_PAGENAME, "js.one.pagename") \
    X(UI_JS_ONE_PAGEDENIED, "js.one.pagedenied") \
    X(UI_JS_ONE_PAGEUNSUPPORTED, "js.one.pageunsupported") \
    X(UI_JS_ONE_PAGECONFLICT, "js.one.pageconflict") \
    X(UI_JS_ONE_PAGEFAILED, "js.one.pagefailed") \
    X(UI_JS_ONE_PMENU, "js.one.pmenu") \
    X(UI_JS_ONE_PMENU_NEW, "js.one.pmenu.new") \
    X(UI_JS_ONE_PMENU_DELETE, "js.one.pmenu.delete") \
    X(UI_JS_ONE_PMENU_ASK, "js.one.pmenu.ask") \
    X(UI_JS_ONE_PMENU_ASKSUB, "js.one.pmenu.asksub") \
    X(UI_JS_ONE_PMENU_YES, "js.one.pmenu.yes") \
    X(UI_JS_ONE_PMENU_UNSAVED, "js.one.pmenu.unsaved") \
    X(UI_JS_ONE_PAGEDELETED, "js.one.pagedeleted") \
    X(UI_JS_ONE_PMENU_VERSIONS, "js.one.pmenu.versions") \
    X(UI_JS_ONE_PMENU_NOVERSIONS, "js.one.pmenu.noversions") \
    X(UI_JS_ONE_PMENU_MOVE, "js.one.pmenu.move") \
    X(UI_JS_ONE_PMENU_INDENT, "js.one.pmenu.indent") \
    X(UI_JS_ONE_PMENU_OUTDENT, "js.one.pmenu.outdent") \
    X(UI_JS_ONE_PMENU_INDENTED, "js.one.pmenu.indented") \
    X(UI_JS_ONE_PMENU_OUTDENTED, "js.one.pmenu.outdented") \
    X(UI_JS_ONE_MOVE_TITLE, "js.one.move.title") \
    X(UI_JS_ONE_MOVE_ASK, "js.one.move.ask") \
    X(UI_JS_ONE_MOVE_VERSIONS, "js.one.move.versions") \
    X(UI_JS_ONE_MOVE_SUBS, "js.one.move.subs") \
    X(UI_JS_ONE_MOVE_SECTIONS, "js.one.move.sections") \
    X(UI_JS_ONE_MOVE_MOVE, "js.one.move.move") \
    X(UI_JS_ONE_MOVE_COPY, "js.one.move.copy") \
    X(UI_JS_ONE_MOVE_UNSAVED, "js.one.move.unsaved") \
    X(UI_JS_ONE_MOVE_COPYING, "js.one.move.copying") \
    X(UI_JS_ONE_MOVE_MOVING, "js.one.move.moving") \
    X(UI_JS_ONE_MOVE_COPIED, "js.one.move.copied") \
    X(UI_JS_ONE_MOVE_COPIEDTO, "js.one.move.copiedto") \
    X(UI_JS_ONE_MOVE_MOVEDTO, "js.one.move.movedto") \
    X(UI_JS_ONE_MOVE_HALF, "js.one.move.half") \
    X(UI_JS_ONE_MOVE_CHANGED, "js.one.move.changed") \
    X(UI_JS_ONE_MOVE_DENIED, "js.one.move.denied") \
    X(UI_JS_ONE_MOVE_UNSUPPORTED, "js.one.move.unsupported") \
    X(UI_JS_ONE_MOVE_CONFLICT, "js.one.move.conflict") \
    X(UI_JS_ONE_MOVE_FAILED, "js.one.move.failed") \
    X(UI_JS_ONE_VER_NAME, "js.one.ver.name") \
    X(UI_JS_ONE_VER_NOTE, "js.one.ver.note") \
    X(UI_JS_ONE_VER_READING, "js.one.ver.reading") \
    X(UI_JS_ONE_VER_GONE, "js.one.ver.gone") \
    X(UI_JS_ONE_VER_DELETE, "js.one.ver.delete") \
    X(UI_JS_ONE_VER_ASK, "js.one.ver.ask") \
    X(UI_JS_ONE_VER_DELETED, "js.one.ver.deleted") \
    X(UI_JS_ONE_VER_FAILED, "js.one.ver.failed") \
    X(UI_JS_ONE_CHGCONFLICT, "js.one.chgconflict") \
    X(UI_JS_ONE_CHGUNSUPPORTED, "js.one.chgunsupported") \
    X(UI_JS_ONE_CHGBIG, "js.one.chgbig") \
    X(UI_JS_ONE_PASTEBLOCKED, "js.one.pasteblocked") \
    X(UI_JS_ONE_COPYBLOCKED, "js.one.copyblocked") \
    X(UI_JS_ONE_CUTBLOCKED, "js.one.cutblocked") \
    X(UI_JS_ONE_CTRL, "js.one.ctrl") \
    X(UI_JS_ONE_MOVE, "js.one.move") \
    X(UI_JS_ONE_LOST_ONE, "js.one.lost_one") \
    X(UI_JS_ONE_LOST_MANY, "js.one.lost_many") \
    X(UI_JS_ONE_REPAIR, "js.one.repair") \
    X(UI_JS_ONE_NOTEXT, "js.one.notext") \
    X(UI_JS_ONE_LINK_TIP, "js.one.link.tip") \
    X(UI_JS_ONE_LINK_TEXT, "js.one.link.text") \
    X(UI_JS_ONE_LINK_ADDR, "js.one.link.addr") \
    X(UI_JS_ONE_LINK_REMOVE, "js.one.link.remove") \
    X(UI_JS_ONE_LINK_BAD, "js.one.link.bad") \
    X(UI_JS_ONE_PICADDING, "js.one.picadding") \
    X(UI_JS_ONE_PICBIG, "js.one.picbig") \
    X(UI_JS_ONE_PICKIND, "js.one.pickind") \
    X(UI_JS_ONE_PICREAD, "js.one.picread") \
    X(UI_JS_ONE_RIB_FILE, "js.one.rib.file") \
    X(UI_JS_ONE_RIB_HOME, "js.one.rib.home") \
    X(UI_JS_ONE_RIB_INSERT, "js.one.rib.insert") \
    X(UI_JS_ONE_RIB_DRAW, "js.one.rib.draw") \
    X(UI_JS_ONE_RIB_VIEW, "js.one.rib.view") \
    X(UI_JS_ONE_RIB_PRINT, "js.one.rib.print") \
    X(UI_JS_ONE_RIB_SAVE, "js.one.rib.save") \
    X(UI_JS_ONE_RIB_SAVETIP, "js.one.rib.savetip") \
    X(UI_JS_ONE_RIB_COLLAPSE, "js.one.rib.collapse") \
    X(UI_JS_ONE_RIB_GUNDO, "js.one.rib.gundo") \
    X(UI_JS_ONE_RIB_UNDO, "js.one.rib.undo") \
    X(UI_JS_ONE_RIB_REDO, "js.one.rib.redo") \
    X(UI_JS_ONE_RIB_GCLIP, "js.one.rib.gclip") \
    X(UI_JS_ONE_RIB_PASTE, "js.one.rib.paste") \
    X(UI_JS_ONE_RIB_CUT, "js.one.rib.cut") \
    X(UI_JS_ONE_RIB_COPY, "js.one.rib.copy") \
    X(UI_JS_ONE_RIB_PASTETIP, "js.one.rib.pastetip") \
    X(UI_JS_ONE_RIB_CUTTIP, "js.one.rib.cuttip") \
    X(UI_JS_ONE_RIB_COPYTIP, "js.one.rib.copytip") \
    X(UI_JS_ONE_RIB_PAINTER, "js.one.rib.painter") \
    X(UI_JS_ONE_RIB_GTEXT, "js.one.rib.gtext") \
    X(UI_JS_ONE_RIB_FONT, "js.one.rib.font") \
    X(UI_JS_ONE_RIB_SIZE, "js.one.rib.size") \
    X(UI_JS_ONE_RIB_BULLETS, "js.one.rib.bullets") \
    X(UI_JS_ONE_RIB_NUMBERING, "js.one.rib.numbering") \
    X(UI_JS_ONE_RIB_CLEAR, "js.one.rib.clear") \
    X(UI_JS_ONE_RIB_BOLD, "js.one.rib.bold") \
    X(UI_JS_ONE_RIB_ITALIC, "js.one.rib.italic") \
    X(UI_JS_ONE_RIB_UNDERLINE, "js.one.rib.underline") \
    X(UI_JS_ONE_RIB_STRIKE, "js.one.rib.strike") \
    X(UI_JS_ONE_RIB_SUB, "js.one.rib.sub") \
    X(UI_JS_ONE_RIB_SUPER, "js.one.rib.super") \
    X(UI_JS_ONE_RIB_HIGHLIGHT, "js.one.rib.highlight") \
    X(UI_JS_ONE_RIB_COLOUR, "js.one.rib.colour") \
    X(UI_JS_ONE_RIB_OUTDENT, "js.one.rib.outdent") \
    X(UI_JS_ONE_RIB_INDENT, "js.one.rib.indent") \
    X(UI_JS_ONE_RIB_ALIGN, "js.one.rib.align") \
    X(UI_JS_ONE_RIB_ALIGNLEFT, "js.one.rib.alignleft") \
    X(UI_JS_ONE_RIB_ALIGNCENTRE, "js.one.rib.aligncentre") \
    X(UI_JS_ONE_RIB_ALIGNRIGHT, "js.one.rib.alignright") \
    X(UI_JS_ONE_RIB_GSTYLES, "js.one.rib.gstyles") \
    X(UI_JS_ONE_RIB_MORESTYLES, "js.one.rib.morestyles") \
    X(UI_JS_ONE_RIB_GTAGS, "js.one.rib.gtags") \
    X(UI_JS_ONE_RIB_TAG, "js.one.rib.tag") \
    X(UI_JS_ONE_RIB_TAGTIP, "js.one.rib.tagtip") \
    X(UI_JS_ONE_TAG_TODO, "js.one.tag.todo") \
    X(UI_JS_ONE_TAG_IMPORTANT, "js.one.tag.important") \
    X(UI_JS_ONE_TAG_QUESTION, "js.one.tag.question") \
    X(UI_JS_ONE_TAG_LATER, "js.one.tag.later") \
    X(UI_JS_ONE_TAG_DEFINITION, "js.one.tag.definition") \
    X(UI_JS_ONE_TAG_HIGHLIGHT, "js.one.tag.highlight") \
    X(UI_JS_ONE_TAG_CONTACT, "js.one.tag.contact") \
    X(UI_JS_ONE_TAG_ADDRESS, "js.one.tag.address") \
    X(UI_JS_ONE_TAG_PHONE, "js.one.tag.phone") \
    X(UI_JS_ONE_TAG_WEB, "js.one.tag.web") \
    X(UI_JS_ONE_TAG_IDEA, "js.one.tag.idea") \
    X(UI_JS_ONE_TAG_PASSWORD, "js.one.tag.password") \
    X(UI_JS_ONE_TAG_CRITICAL, "js.one.tag.critical") \
    X(UI_JS_ONE_TAG_PROJECTA, "js.one.tag.projecta") \
    X(UI_JS_ONE_TAG_PROJECTB, "js.one.tag.projectb") \
    X(UI_JS_ONE_TAG_MOVIE, "js.one.tag.movie") \
    X(UI_JS_ONE_TAG_BOOK, "js.one.tag.book") \
    X(UI_JS_ONE_TAG_MUSIC, "js.one.tag.music") \
    X(UI_JS_ONE_TAG_SOURCE, "js.one.tag.source") \
    X(UI_JS_ONE_TAG_BLOG, "js.one.tag.blog") \
    X(UI_JS_ONE_TAG_PERSONA, "js.one.tag.persona") \
    X(UI_JS_ONE_TAG_PERSONB, "js.one.tag.personb") \
    X(UI_JS_ONE_TAG_MANAGER, "js.one.tag.manager") \
    X(UI_JS_ONE_TAG_EMAIL, "js.one.tag.email") \
    X(UI_JS_ONE_TAG_MEETING, "js.one.tag.meeting") \
    X(UI_JS_ONE_TAG_CALLBACK, "js.one.tag.callback") \
    X(UI_JS_ONE_TAG_PRIO1, "js.one.tag.prio1") \
    X(UI_JS_ONE_TAG_PRIO2, "js.one.tag.prio2") \
    X(UI_JS_ONE_TAG_CLIENT, "js.one.tag.client") \
    X(UI_JS_ONE_TAG_OTHERS, "js.one.tag.others") \
    X(UI_JS_ONE_TAG_REMOVE, "js.one.tag.remove") \
    X(UI_JS_ONE_TAG_FULL, "js.one.tag.full") \
    X(UI_JS_ONE_RIB_GSPELL, "js.one.rib.gspell") \
    X(UI_JS_ONE_RIB_SPELLING, "js.one.rib.spelling") \
    X(UI_JS_ONE_RIB_GTABLES, "js.one.rib.gtables") \
    X(UI_JS_ONE_RIB_GIMAGES, "js.one.rib.gimages") \
    X(UI_JS_ONE_RIB_INSTABLE, "js.one.rib.instable") \
    X(UI_JS_ONE_RIB_TABLE, "js.one.rib.table") \
    X(UI_JS_ONE_RIB_PICTURE, "js.one.rib.picture") \
    X(UI_JS_ONE_RIB_GLINKS, "js.one.rib.glinks") \
    X(UI_JS_ONE_RIB_LINK, "js.one.rib.link") \
    X(UI_JS_ONE_RIB_GDRAW, "js.one.rib.gdraw") \
    X(UI_JS_ONE_RIB_TYPE, "js.one.rib.type") \
    X(UI_JS_ONE_RIB_LASSO, "js.one.rib.lasso") \
    X(UI_JS_ONE_RIB_HAND, "js.one.rib.hand") \
    X(UI_JS_ONE_RIB_ERASER, "js.one.rib.eraser") \
    X(UI_JS_ONE_RIB_ERASERS, "js.one.rib.erasers") \
    X(UI_JS_ONE_RIB_ERASESMALL, "js.one.rib.erasesmall") \
    X(UI_JS_ONE_RIB_ERASEMEDIUM, "js.one.rib.erasemedium") \
    X(UI_JS_ONE_RIB_ERASELARGE, "js.one.rib.eraselarge") \
    X(UI_JS_ONE_RIB_ERASESTROKE, "js.one.rib.erasestroke") \
    X(UI_JS_ONE_RIB_MOREPENS, "js.one.rib.morepens") \
    X(UI_JS_ONE_RIB_FAVPENS, "js.one.rib.favpens") \
    X(UI_JS_ONE_RIB_BUILTINPENS, "js.one.rib.builtinpens") \
    X(UI_JS_ONE_RIB_COLOURWIDTH, "js.one.rib.colourwidth") \
    X(UI_JS_ONE_RIB_GSHAPES, "js.one.rib.gshapes") \
    X(UI_JS_ONE_RIB_MORESHAPES, "js.one.rib.moreshapes") \
    X(UI_JS_ONE_RIB_SHLOCK, "js.one.rib.shlock") \
    X(UI_JS_ONE_RIB_SHSNAP, "js.one.rib.shsnap") \
    X(UI_JS_ONE_RIB_GEDIT, "js.one.rib.gedit") \
    X(UI_JS_ONE_RIB_INSPACE, "js.one.rib.inspace") \
    X(UI_JS_ONE_RIB_DELETE, "js.one.rib.delete") \
    X(UI_JS_ONE_RIB_ARRANGE, "js.one.rib.arrange") \
    X(UI_JS_ONE_RIB_ROTATE, "js.one.rib.rotate") \
    X(UI_JS_ONE_RIB_BRINGFWD, "js.one.rib.bringfwd") \
    X(UI_JS_ONE_RIB_BRINGFRONT, "js.one.rib.bringfront") \
    X(UI_JS_ONE_RIB_SENDBWD, "js.one.rib.sendbwd") \
    X(UI_JS_ONE_RIB_SENDBACK, "js.one.rib.sendback") \
    X(UI_JS_ONE_RIB_ROTRIGHT, "js.one.rib.rotright") \
    X(UI_JS_ONE_RIB_ROTLEFT, "js.one.rib.rotleft") \
    X(UI_JS_ONE_RIB_FLIPH, "js.one.rib.fliph") \
    X(UI_JS_ONE_RIB_FLIPV, "js.one.rib.flipv") \
    X(UI_JS_ONE_INK_SHLINES, "js.one.ink.shlines") \
    X(UI_JS_ONE_INK_SHBASIC, "js.one.ink.shbasic") \
    X(UI_JS_ONE_INK_SHGRAPHS, "js.one.ink.shgraphs") \
    X(UI_JS_ONE_INK_SH_LINE, "js.one.ink.sh.line") \
    X(UI_JS_ONE_INK_SH_ARROW, "js.one.ink.sh.arrow") \
    X(UI_JS_ONE_INK_SH_ARROW2, "js.one.ink.sh.arrow2") \
    X(UI_JS_ONE_INK_SH_RECT, "js.one.ink.sh.rect") \
    X(UI_JS_ONE_INK_SH_ELLIPSE, "js.one.ink.sh.ellipse") \
    X(UI_JS_ONE_INK_SH_PARA, "js.one.ink.sh.para") \
    X(UI_JS_ONE_INK_SH_TRI, "js.one.ink.sh.tri") \
    X(UI_JS_ONE_INK_SH_DIAMOND, "js.one.ink.sh.diamond") \
    X(UI_JS_ONE_INK_SH_AXES, "js.one.ink.sh.axes") \
    X(UI_JS_ONE_INK_SH_AXES2, "js.one.ink.sh.axes2") \
    X(UI_JS_ONE_INK_SH_AXES4, "js.one.ink.sh.axes4") \
    X(UI_JS_ONE_INK_PENNAME, "js.one.ink.penname") \
    X(UI_JS_ONE_INK_HLNAME, "js.one.ink.hlname") \
    X(UI_JS_ONE_INK_PEN, "js.one.ink.pen") \
    X(UI_JS_ONE_INK_HL, "js.one.ink.hl") \
    X(UI_JS_ONE_INK_THICK, "js.one.ink.thick") \
    X(UI_JS_ONE_INK_COLOUR, "js.one.ink.colour") \
    X(UI_JS_ONE_INK_OK, "js.one.ink.ok") \
    X(UI_JS_ONE_INK_CANCEL, "js.one.ink.cancel") \
    X(UI_JS_ONE_RIB_GAUTHORS, "js.one.rib.gauthors") \
    X(UI_JS_ONE_RIB_AUTHORS, "js.one.rib.authors") \
    X(UI_JS_ONE_RIB_AUTHORSTIP, "js.one.rib.authorstip") \
    X(UI_JS_ONE_ST_P, "js.one.st.p") \
    X(UI_JS_ONE_ST_H1, "js.one.st.h1") \
    X(UI_JS_ONE_ST_H2, "js.one.st.h2") \
    X(UI_JS_ONE_ST_H3, "js.one.st.h3") \
    X(UI_JS_ONE_ST_H4, "js.one.st.h4") \
    X(UI_JS_ONE_ST_H5, "js.one.st.h5") \
    X(UI_JS_ONE_ST_H6, "js.one.st.h6") \
    X(UI_JS_ONE_ST_TITLE, "js.one.st.title") \
    X(UI_JS_ONE_ST_CITE, "js.one.st.cite") \
    X(UI_JS_ONE_ST_QUOTE, "js.one.st.quote") \
    X(UI_JS_ONE_ST_CODE, "js.one.st.code") \
    X(UI_ED_COMMANDS, "ed.commands") \
    X(UI_ED_SAVE_CTRL_S, "ed.save_ctrl_s") \
    X(UI_ED_UNDO, "ed.undo") \
    X(UI_ED_UNDO_CTRL_Z, "ed.undo_ctrl_z") \
    X(UI_ED_REDO_CTRL_Y, "ed.redo_ctrl_y") \
    X(UI_ED_REDO, "ed.redo") \
    X(UI_ED_CLIPBOARD, "ed.clipboard") \
    X(UI_ED_PASTE_CTRL_V, "ed.paste_ctrl_v") \
    X(UI_ED_PASTE, "ed.paste") \
    X(UI_ED_CUT_CTRL_X, "ed.cut_ctrl_x") \
    X(UI_ED_CUT, "ed.cut") \
    X(UI_ED_COPY_CTRL_C, "ed.copy_ctrl_c") \
    X(UI_ED_COPY, "ed.copy") \
    X(UI_ED_FONT, "ed.font") \
    X(UI_ED_FONT_SIZE, "ed.font_size") \
    X(UI_ED_BOLD_CTRL_B, "ed.bold_ctrl_b") \
    X(UI_ED_BOLD, "ed.bold") \
    X(UI_ED_ITALIC_CTRL_I, "ed.italic_ctrl_i") \
    X(UI_ED_ITALIC, "ed.italic") \
    X(UI_ED_UNDERLINE_CTRL_U, "ed.underline_ctrl_u") \
    X(UI_ED_UNDERLINE, "ed.underline") \
    X(UI_ED_STRIKETHROUGH, "ed.strikethrough") \
    X(UI_ED_SUBSCRIPT, "ed.subscript") \
    X(UI_ED_SUPERSCRIPT, "ed.superscript") \
    X(UI_ED_FONT_COLOR, "ed.font_color") \
    X(UI_ED_MORE_FONT_COLORS, "ed.more_font_colors") \
    X(UI_ED_HIGHLIGHT, "ed.highlight") \
    X(UI_ED_MORE_HIGHLIGHT_COLORS, "ed.more_highlight_colors") \
    X(UI_ED_CLEAR_FORMATTING, "ed.clear_formatting") \
    X(UI_ED_PARAGRAPH, "ed.paragraph") \
    X(UI_ED_BULLETS, "ed.bullets") \
    X(UI_ED_NUMBERING, "ed.numbering") \
    X(UI_ED_DECREASE_INDENT, "ed.decrease_indent") \
    X(UI_ED_INCREASE_INDENT, "ed.increase_indent") \
    X(UI_ED_ALIGN_LEFT, "ed.align_left") \
    X(UI_ED_CENTER, "ed.center") \
    X(UI_ED_ALIGN_RIGHT, "ed.align_right") \
    X(UI_ED_JUSTIFY, "ed.justify") \
    X(UI_ED_STYLES, "ed.styles") \
    X(UI_ED_PARAGRAPH_STYLE, "ed.paragraph_style") \
    X(UI_ED_SHOW_ALL_COMMANDS, "ed.show_all_commands") \
    X(UI_ED_ZOOM, "ed.zoom") \
    X(UI_ED_ZOOM_OUT, "ed.zoom_out") \
    X(UI_ED_ZOOM_IN, "ed.zoom_in") \
    X(UI_ED_ZOOM_100_DOC, "ed.zoom_100_doc") \
    X(UI_ED_PAGE_WIDTH_TIP, "ed.page_width_tip") \
    X(UI_ED_DOCUMENT_TEXT, "ed.document_text") \
    X(UI_ED_ZOOM_TOGGLE_TIP, "ed.zoom_toggle_tip") \
    X(UI_ED_FILE, "ed.file") \
    X(UI_ED_HOME, "ed.home") \
    X(UI_ED_VIEW, "ed.view") \
    X(UI_ED_SAVE, "ed.save") \
    X(UI_ED_PAGE_WIDTH, "ed.page_width") \
    X(UI_ED_OPENING_THE_DOCUMENT, "ed.opening_the_document") \
    X(UI_ED_FILL_COLOR, "ed.fill_color") \
    X(UI_ED_MORE_FILL_COLORS, "ed.more_fill_colors") \
    X(UI_ED_ALIGNMENT, "ed.alignment") \
    X(UI_ED_TOP_ALIGN, "ed.top_align") \
    X(UI_ED_MIDDLE_ALIGN, "ed.middle_align") \
    X(UI_ED_BOTTOM_ALIGN, "ed.bottom_align") \
    X(UI_ED_WRAP_TEXT, "ed.wrap_text") \
    X(UI_ED_MERGE_AND_CENTER, "ed.merge_and_center") \
    X(UI_ED_NUMBER, "ed.number") \
    X(UI_ED_GENERAL_NUMBER_FORMAT, "ed.general_number_format") \
    X(UI_ED_CURRENCY, "ed.currency") \
    X(UI_ED_PERCENTAGE, "ed.percentage") \
    X(UI_ED_DATE, "ed.date") \
    X(UI_ED_INCREASE_DECIMALS, "ed.increase_decimals") \
    X(UI_ED_DECREASE_DECIMALS, "ed.decrease_decimals") \
    X(UI_ED_CELLS, "ed.cells") \
    X(UI_ED_INSERT_ROWS_ABOVE, "ed.insert_rows_above") \
    X(UI_ED_INSERT_COLUMNS_TO_THE_LEFT, "ed.insert_columns_to_the_left") \
    X(UI_ED_DELETE_ROWS, "ed.delete_rows") \
    X(UI_ED_DELETE_COLUMNS, "ed.delete_columns") \
    X(UI_ED_EDITING, "ed.editing") \
    X(UI_ED_AUTOSUM, "ed.autosum") \
    X(UI_ED_SORT_A_TO_Z, "ed.sort_a_to_z") \
    X(UI_ED_SORT_Z_TO_A, "ed.sort_z_to_a") \
    X(UI_ED_ZOOM_100_SHEET, "ed.zoom_100_sheet") \
    X(UI_ED_NAME_BOX, "ed.name_box") \
    X(UI_ED_NAME_BOX_TIP, "ed.name_box_tip") \
    X(UI_ED_FORMULA_BAR, "ed.formula_bar") \
    X(UI_ED_FORMULA_BAR_TIP, "ed.formula_bar_tip") \
    X(UI_ED_SELECT_ALL_CELLS, "ed.select_all_cells") \
    X(UI_ED_CELL_CONTENT, "ed.cell_content") \
    X(UI_ED_SHEETS, "ed.sheets") \
    X(UI_ED_NEW_SHEET, "ed.new_sheet") \
    X(UI_ED_OPENING_THE_WORKBOOK, "ed.opening_the_workbook") \
    X(UI_ED_PRINT_DOC_TIP, "ed.print_doc_tip") \
    X(UI_ED_COPY_TEXT_TIP, "ed.copy_text_tip") \
    X(UI_ED_SELECT_ALL_TEXT_TIP, "ed.select_all_text_tip") \
    X(UI_ED_PRINT, "ed.print") \
    X(UI_ED_DOCUMENT, "ed.document") \
    X(UI_ED_SELECT_ALL, "ed.select_all") \
    X(UI_ED_PRINT_BOOK_TIP, "ed.print_book_tip") \
    X(UI_ED_COPY_CELLS_TIP, "ed.copy_cells_tip") \
    X(UI_ED_SELECT_ALL_CELLS_TIP, "ed.select_all_cells_tip") \
    X(UI_ED_CELL_CONTENT_READ, "ed.cell_content_read") \
    X(UI_ED_SHEET, "ed.sheet") \
    X(UI_ED_SLIDES, "ed.slides") \
    X(UI_ED_SLIDE, "ed.slide") \
    X(UI_ED_PREVIOUS_SLIDE_TIP, "ed.previous_slide_tip") \
    X(UI_ED_PREVIOUS_SLIDE, "ed.previous_slide") \
    X(UI_ED_NEXT_SLIDE_TIP, "ed.next_slide_tip") \
    X(UI_ED_NEXT_SLIDE, "ed.next_slide") \
    X(UI_ED_SLIDE_SHOW_TIP, "ed.slide_show_tip") \
    X(UI_ED_OPENING_THE_PRESENTATION, "ed.opening_the_presentation") \
    X(UI_ED_SLIDE_SHOW, "ed.slide_show") \
    X(UI_ED_NEW_SLIDE, "ed.new_slide") \
    X(UI_ED_DUPLICATE_SLIDE, "ed.duplicate_slide") \
    X(UI_ED_DELETE_SLIDE, "ed.delete_slide") \
    X(UI_ED_GROW_FONT, "ed.grow_font") \
    X(UI_ED_SHRINK_FONT, "ed.shrink_font") \
    X(UI_ED_FIT_SLIDE, "ed.fit_slide") \
    X(UI_ED_FIT_SLIDE_TIP, "ed.fit_slide_tip") \
    X(UI_ED_ZOOM_100_SLIDE, "ed.zoom_100_slide") \
    X(UI_ED_ZOOM_TOGGLE_SLIDE_TIP, "ed.zoom_toggle_slide_tip") \
    X(UI_ED_INSERT, "ed.insert") \
    X(UI_ED_DESIGN, "ed.design") \
    X(UI_ED_TRANSITIONS, "ed.transitions") \
    X(UI_ED_ANIMATIONS, "ed.animations") \
    X(UI_ED_LAYOUT, "ed.layout") \
    X(UI_ED_LAYOUT_TIP, "ed.layout_tip") \
    X(UI_ED_PICTURE, "ed.picture") \
    X(UI_ED_PICTURE_TIP, "ed.picture_tip") \
    X(UI_ED_DROP_PICTURE, "ed.drop_picture") \
    X(UI_ED_TEXT_BOX, "ed.text_box") \
    X(UI_ED_TEXT_BOX_TIP, "ed.text_box_tip") \
    X(UI_ED_SHAPES, "ed.shapes") \
    X(UI_ED_SHAPES_TIP, "ed.shapes_tip") \
    X(UI_ED_TABLE, "ed.table") \
    X(UI_ED_TABLE_TIP, "ed.table_tip") \
    X(UI_ED_CUSTOMIZE, "ed.customize") \
    X(UI_ED_SLIDE_SIZE, "ed.slide_size") \
    X(UI_ED_SLIDE_SIZE_TIP, "ed.slide_size_tip") \
    X(UI_ED_BACKGROUND, "ed.background") \
    X(UI_ED_BACKGROUND_TIP, "ed.background_tip") \
    X(UI_ED_TRANSITION, "ed.transition") \
    X(UI_ED_TRANSITION_TIP, "ed.transition_tip") \
    X(UI_ED_EFFECT_OPTIONS, "ed.effect_options") \
    X(UI_ED_EFFECT_OPTIONS_TIP, "ed.effect_options_tip") \
    X(UI_ED_TIMING, "ed.timing") \
    X(UI_ED_DURATION, "ed.duration") \
    X(UI_ED_DURATION_TIP, "ed.duration_tip") \
    X(UI_ED_APPLY_TO_ALL, "ed.apply_to_all") \
    X(UI_ED_APPLY_TO_ALL_TIP, "ed.apply_to_all_tip") \
    X(UI_ED_ON_MOUSE_CLICK, "ed.on_mouse_click") \
    X(UI_ED_AFTER, "ed.after") \
    X(UI_ED_AFTER_TIP, "ed.after_tip") \
    X(UI_ED_ANIMATION, "ed.animation") \
    X(UI_ED_ADD_ANIMATION, "ed.add_animation") \
    X(UI_ED_ADD_ANIMATION_TIP, "ed.add_animation_tip") \
    X(UI_ED_ANIMATION_PANE, "ed.animation_pane") \
    X(UI_ED_ANIMATION_PANE_TIP, "ed.animation_pane_tip") \
    X(UI_ED_NO_ANIMATIONS, "ed.no_animations") \
    X(UI_ED_START, "ed.start") \
    X(UI_ED_START_TIP, "ed.start_tip") \
    X(UI_ED_ON_CLICK, "ed.on_click") \
    X(UI_ED_WITH_PREVIOUS, "ed.with_previous") \
    X(UI_ED_AFTER_PREVIOUS, "ed.after_previous") \
    X(UI_ED_DELAY, "ed.delay") \
    X(UI_ED_DELAY_TIP, "ed.delay_tip") \
    X(UI_ED_MOVE_EARLIER, "ed.move_earlier") \
    X(UI_ED_MOVE_LATER, "ed.move_later") \
    X(UI_ED_REMOVE_ANIMATION, "ed.remove_animation") \
    X(UI_ED_FROM_BEGINNING, "ed.from_beginning") \
    X(UI_ED_FROM_BEGINNING_TIP, "ed.from_beginning_tip") \
    X(UI_ED_FROM_CURRENT, "ed.from_current") \
    X(UI_ED_FROM_CURRENT_TIP, "ed.from_current_tip") \
    X(UI_ED_HIDE_SLIDE, "ed.hide_slide") \
    X(UI_ED_HIDE_SLIDE_TIP, "ed.hide_slide_tip") \
    X(UI_ED_END_OF_SHOW, "ed.end_of_show") \
    X(UI_ED_VIEWS, "ed.views") \
    X(UI_ED_NORMAL, "ed.normal") \
    X(UI_ED_NORMAL_TIP, "ed.normal_tip") \
    X(UI_ED_SLIDE_SORTER, "ed.slide_sorter") \
    X(UI_ED_SLIDE_SORTER_TIP, "ed.slide_sorter_tip") \
    X(UI_ED_NOTES_PAGE, "ed.notes_page") \
    X(UI_ED_NOTES_PAGE_TIP, "ed.notes_page_tip")

/* the English texts, in the order of the numbers */
#define UI_ENGLISH(X) \
    X(UI_CATALOG_ID, UI_CATALOG) \
    X(UI_PAGE_BAD_REQUEST_TITLE, "Bad request") \
    X(UI_PAGE_NOT_FOUND_TITLE, "Not found") \
    X(UI_PAGE_METHOD_TITLE, "Method not allowed") \
    X(UI_PAGE_METHOD_TEXT, "This method is not supported.") \
    X(UI_PAGE_BUSY_TITLE, "Server busy") \
    X(UI_PAGE_BUSY_TEXT, "Too many documents are open. Please try again later.") \
    X(UI_PAGE_NOTHING_TEXT, "There is nothing at this address.") \
    X(UI_PAGE_REF_HTML, "Reference for the administrator: <code>{1}</code>") \
    X(UI_PAGE_WAIT_TITLE, "One moment") \
    X(UI_PAGE_WAIT_TEXT, "The server is preparing other documents at the moment. This page tries again by itself in a few seconds.") \
    X(UI_BAR_READONLY, "Read-only: {1}") \
    X(UI_BAR_EDIT, "Edit in browser") \
    X(UI_BAR_EDIT_TIP, "Open this document for editing") \
    X(UI_BAR_CLOSE, "Close") \
    X(UI_BAR_PRINT, "Print") \
    X(UI_BAR_PRINT_TIP, "Open the document as a PDF file, to print it or to save it") \
    X(UI_BAR_SAVE, "Save") \
    X(UI_BAR_SAVE_TIP, "Save (Ctrl+S)") \
    X(UI_BAR_PREPARING, "Preparing the document\342\200\246") \
    X(UI_BAR_NOEDIT_OFF, "editing is not enabled on this server") \
    X(UI_BAR_NOEDIT_TYPE, "this server does not edit this file type") \
    X(UI_BAR_NOEDIT_WRITE, "the document library does not let you change this file") \
    X(UI_BAR_NOEDIT_READONLY, "the document library says the file is read-only") \
    X(UI_BAR_NOEDIT_WEB, "the document library does not allow editing it in the browser") \
    X(UI_BAR_NOEDIT_LOCKS, "the document library does not offer locks for it") \
    X(UI_BAR_NOEDIT_UPDATE, "the document library does not accept saving it") \
    X(UI_BAR_NOEDIT_ONENOTE, "this server shows notebooks but does not edit them yet") \
    X(UI_WOPI_POST_TEXT, "This address is opened by a WOPI host with a form POST that carries the access token.") \
    X(UI_WOPI_LARGE_TITLE, "Request too large") \
    X(UI_WOPI_LARGE_TEXT, "The request body is too large.") \
    X(UI_WOPI_FORM_TITLE, "Unsupported request") \
    X(UI_WOPI_FORM_TEXT, "The request must be an HTML form post.") \
    X(UI_WOPI_SRC_BAD, "WOPISrc is malformed or given twice.") \
    X(UI_WOPI_SRC_MISSING, "WOPISrc is missing.") \
    X(UI_WOPI_TOKEN_MISSING, "The access token is missing.") \
    X(UI_WOPI_TOKEN_BAD, "The access token contains characters that an access token cannot contain.") \
    X(UI_WOPI_TTL_BAD, "access_token_ttl is malformed.") \
    X(UI_WOPI_EXPIRED_TITLE, "Access expired") \
    X(UI_WOPI_EXPIRED_TEXT, "The access token has expired. Reload the page in your document library.") \
    X(UI_WOPI_SRC_INVALID, "WOPISrc is not a valid address.") \
    X(UI_WOPI_HOST_TITLE, "Host not allowed") \
    X(UI_WOPI_HOST_TEXT, "This server does not serve documents for this host.") \
    X(UI_WOPI_DENIED_TITLE, "Access denied") \
    X(UI_WOPI_DENIED_TEXT, "The document library refused access to this document.") \
    X(UI_WOPI_GONE_TEXT, "The document no longer exists.") \
    X(UI_WOPI_UNAVAILABLE_TITLE, "Document library unavailable") \
    X(UI_WOPI_UNAVAILABLE_TEXT, "The document library could not be reached.") \
    X(UI_WOPI_HOST_ERROR_TITLE, "Document library error") \
    X(UI_WOPI_HOST_STATUS_TEXT, "The document library answered with an error (HTTP {1}).") \
    X(UI_WOPI_HOST_ANSWER_TEXT, "The document library sent an answer that this server cannot use.") \
    X(UI_WOPI_TYPE_TITLE, "Unsupported file type") \
    X(UI_WOPI_TYPE_TEXT, "This file type cannot be displayed.") \
    X(UI_WOPI_RESTRICTED_TITLE, "Restricted document") \
    X(UI_WOPI_RESTRICTED_TEXT, "The document library does not allow printing, copying or downloading this document; this viewer cannot enforce that.") \
    X(UI_WOPI_TOO_BIG_TITLE, "Document too large") \
    X(UI_WOPI_TOO_BIG_TEXT, "The document is larger than this server accepts.") \
    X(UI_ONENOTE_OFF_TITLE, "OneNote not enabled") \
    X(UI_ONENOTE_OFF_TEXT, "This server does not show OneNote notebooks (EnableOneNote is 0).") \
    X(UI_START_OFF_HEADING, "Office documents in the web browser") \
    X(UI_START_OFF_LEAD, "This server shows Word, Excel and PowerPoint documents for SharePoint Server, Exchange Server and Skype for Business Server.") \
    X(UI_START_OFF_NOTE, "Opening documents by their address is turned off on this server.") \
    X(UI_START_HEADING, "Open documents in a web browser") \
    X(UI_START_LEAD, "Create a link that shows a Word, Excel or PowerPoint document in any web browser. Nothing needs to be installed to read it.") \
    X(UI_START_ADDRESS_LABEL, "Address of the document (http, https or \134\134server\134share\134file)") \
    X(UI_START_CREATE, "Create link") \
    X(UI_START_RESULT_LINK_HEADING, "Open the document in a browser") \
    X(UI_START_RESULT_LINK_LABEL, "Link") \
    X(UI_START_RESULT_TEST, "Test this link") \
    X(UI_START_RESULT_CODE_HEADING, "Embed the document in a web page") \
    X(UI_START_RESULT_CODE_LABEL, "Embedding code") \
    X(UI_START_COPY, "Copy to clipboard") \
    X(UI_START_MANUAL_HEADING, "Writing links yourself") \
    X(UI_START_MANUAL_INTRO_HTML, "Put the address of the document, URL-encoded, into the <code>src</code> parameter. For a document at <code>{1}</code>:") \
    X(UI_START_TYPES_HEADING, "File types") \
    X(UI_START_NOTE, "A document must be readable without signing in, from a location this server's administrator has allowed.") \
    X(UI_START_FOOTER_RENDERED, "documents are rendered with LibreOffice") \
    X(UI_START_FOOTER_DISCOVERY, "WOPI discovery") \
    X(UI_JS_COPIED, "Copied") \
    X(UI_JS_INPUT_LOST, "This server did not answer: what was typed last may be missing.") \
    X(UI_VIEWER_OFF, "Opening documents by their address is turned off on this server.") \
    X(UI_VIEWER_SCHEME, "This server opens documents only from https addresses.") \
    X(UI_VIEWER_HOST, "This server does not open documents from this location.") \
    X(UI_VIEWER_TYPE, "This type of file cannot be displayed. Word, Excel, PowerPoint, OpenDocument and PDF files can.") \
    X(UI_VIEWER_SYNTAX, "This is not a usable address. Enter an http or https address of a document, or a file share path such as \134\134server\134share\134folder\134report.docx.") \
    X(UI_VIEWER_EMBEDDED, "This is an embedded document, shown by {1}.") \
    X(UI_VIEWER_UNAVAILABLE_TITLE, "Not available") \
    X(UI_VIEWER_SRC_BAD, "The address (src) is malformed or given twice.") \
    X(UI_VIEWER_SRC_MISSING, "The address of the document (src) is missing.") \
    X(UI_VIEWER_LOCATION_TITLE, "Location not allowed") \
    X(UI_DOC_FETCH_LIBRARY, "The document could not be loaded from the document library.") \
    X(UI_DOC_FETCH_NOTFOUND, "The document was not found at its address.") \
    X(UI_DOC_FETCH_DENIED, "This server may not read the document. Documents opened by their address must be readable without signing in.") \
    X(UI_DOC_FETCH_TOOBIG, "The document is larger than this server accepts.") \
    X(UI_DOC_FETCH_REDIRECT, "The address forwards to another location. Use the final address of the document.") \
    X(UI_DOC_FETCH_FAILED, "The document could not be loaded from its address.") \
    X(UI_ONE_PREPARE, "The notebook could not be prepared.") \
    X(UI_ONE_LIST, "The notebook's sections could not be listed by the document library.") \
    X(UI_ONE_NONE, "This notebook has no sections that can be shown.") \
    X(UI_ONE_EMPTY_EDIT, "This notebook has no sections yet. Add the first one with + Section above the list.") \
    X(UI_ONE_SECTION_BAD, "This section could not be shown.") \
    X(UI_ONE_SECTIONS_MORE, "Sections not shown: {1} (a notebook shows at most {2}).") \
    X(UI_ONE_UNTITLED, "Untitled page") \
    X(UI_ONE_UNKNOWN, "Unknown") \
    X(UI_ONE_INK, "This page has ink, which is not shown here.") \
    X(UI_ONE_EMPTY, "This section has no pages.") \
    X(UI_ONE_MORE, "Pages not shown: {1} (a section shows at most 2000).") \
    X(UI_ONE_ADD_SECTION, "Section") \
    X(UI_ONE_ADD_PAGE, "Page") \
    X(UI_ONE_SEARCH, "Search this page") \
    X(UI_DOC_PREPARE, "The document could not be prepared.") \
    X(UI_DOC_NOTPDF, "The file is not a PDF document.") \
    X(UI_DOC_MAGIC, "The file content does not match its type.") \
    X(UI_DOC_TIMEOUT, "The document took too long to prepare.") \
    X(UI_DOC_FAILED, "The document could not be displayed. It may be damaged or protected by a password.") \
    X(UI_DOC_ENDED_TITLE, "Session ended") \
    X(UI_DOC_ENDED_TEXT, "This view has expired. Reload the page in your document library.") \
    X(UI_JS_UNSAVED, "Unsaved changes") \
    X(UI_JS_SAVED_ALL, "All changes saved") \
    X(UI_JS_AGO_SECONDS, "{1} s ago") \
    X(UI_JS_AGO_MINUTES, "{1} min ago") \
    X(UI_JS_READ_EXPIRED, "This view has expired. Reload the page in your document library to read the document.") \
    X(UI_JS_SESSION_ENDED, "This editing session has ended: it expired or was closed.") \
    X(UI_JS_MAYBE_UNSAVED, "The last changes may not have been saved.") \
    X(UI_JS_CLOSE_REOPEN, "Close this window and open the document again to continue.") \
    X(UI_JS_STOPPED_HOST, "Editing has stopped: the document was changed or locked by someone else in its library.") \
    X(UI_JS_STOPPED_FAILED, "Editing has stopped because the document editor on the server failed.") \
    X(UI_JS_LOST_ALL, "Changes made since the document was opened were not saved.") \
    X(UI_JS_LOST_SINCE, "Changes made after the last save ({1}) were lost.") \
    X(UI_JS_SAVED, "Saved") \
    X(UI_JS_NOT_SAVED, "Not saved") \
    X(UI_JS_NOT_SAVED_WHY, "Not saved: {1}") \
    X(UI_JS_UNSAVED_WRITE, "the document could not be written in its format") \
    X(UI_JS_UNSAVED_CONFLICT, "someone else has locked the document in its library") \
    X(UI_JS_UNSAVED_SIZE, "the document is too large for its library") \
    X(UI_JS_UNSAVED_DENIED, "the library no longer accepts changes from you - your sign-in may have expired") \
    X(UI_JS_UNSAVED_HOST, "the document library did not answer") \
    X(UI_JS_UNSAVED_SERVER, "this server did not answer") \
    X(UI_JS_SAVING, "Saving\342\200\246") \
    X(UI_JS_PASTE_CUT, "The text was too long: its beginning was pasted") \
    X(UI_JS_PRESS_CUT, "Press {1} to cut") \
    X(UI_JS_PRESS_CUT_AGAIN, "Press {1} again to cut") \
    X(UI_JS_PRESS_COPY, "Press {1} to copy") \
    X(UI_JS_PRESS_COPY_AGAIN, "Press {1} again to copy") \
    X(UI_JS_PRESS_PASTE, "Press {1} to paste") \
    X(UI_JS_PEOPLE_ONE, "{1} is also editing") \
    X(UI_JS_PEOPLE_MANY, "{1} others are also editing") \
    X(UI_JS_PEOPLE_TITLE, "Editing now") \
    X(UI_JS_PEOPLE_YOU, "{1} (you)") \
    X(UI_JS_PEOPLE_GUEST, "Guest") \
    X(UI_JS_NO_HIGHLIGHT, "No highlight") \
    X(UI_JS_NO_FILL, "No fill") \
    X(UI_JS_AUTOMATIC, "Automatic") \
    X(UI_JS_COLOR, "Color {1}") \
    X(UI_JS_FX_TOO_LONG, "The content is too long for the formula bar") \
    X(UI_JS_FX_CELL_ONLY, "This content can only be changed in the cell") \
    X(UI_JS_NAME_BOX, "Type a cell such as B7, or a range such as A1:C4") \
    X(UI_JS_MERGE_CONTENT, "Cells are merged only when no cell but the first has content") \
    X(UI_JS_SHEET_NOT_ADDED, "No sheet could be added - is the workbook protected\077") \
    X(UI_JS_SHEET_NAME, "Name of the sheet") \
    X(UI_JS_SHEET_NAME_RULE, "A sheet's name has 1 to 31 characters, none of [ ] : * \077 / \134, and no apostrophe at its ends") \
    X(UI_JS_SHEET_DELETE_ASK, "Delete the sheet \042{1}\042 and all that is on it\077 Undo brings it back.") \
    X(UI_JS_DELETE, "Delete") \
    X(UI_JS_CANCEL, "Cancel") \
    X(UI_JS_SHEET_INSERT, "Insert a sheet") \
    X(UI_JS_RENAME, "Rename") \
    X(UI_JS_PAGE_OF, "Page {1} of {2}") \
    X(UI_JS_OPEN_LOCKED, "The document is being edited by someone else, in another application. It can be edited here when they have closed it.") \
    X(UI_JS_OPEN_HERE, "The document is already being edited in the browser, opened from another place: through another address of its library, or on another server. Open it the way the others did to work on it together.") \
    X(UI_JS_OPEN_REFUSED, "The document library did not allow the document to be locked for editing.") \
    X(UI_JS_OPEN_FULL, "Too many documents are open for editing on the server at the moment. Please try again later.") \
    X(UI_JS_OPEN_FARM, "The document is open for editing on another server of the farm.") \
    X(UI_JS_OPEN_SHEETS, "This workbook has more sheets than can be edited in the browser (256). Close this window to view it, or edit it in Excel.") \
    X(UI_JS_OPEN_KIND, "The file is not what its name says, and cannot be edited in the browser.") \
    X(UI_JS_OPEN_DRAW, "This server cannot show workbooks in the browser editor at the moment. Close this window to view the workbook. The server's log tells the administrator why.") \
    X(UI_JS_OPEN_FAILED, "The document could not be opened for editing.") \
    X(UI_JS_SHOW_ENDED, "The presentation is no longer shown here: this view expired or was closed. Open it again from the meeting.") \
    X(UI_JS_SHOW_EXPIRED, "This view has expired. Reload the page in your document library to see the presentation.") \
    X(UI_JS_FOLLOWING, "Following the presenter") \
    X(UI_JS_PRESENTATION, "Presentation") \
    X(UI_JS_SLIDE_N, "Slide {1}") \
    X(UI_JS_SLIDE_OF, "Slide {1} of {2}") \
    X(UI_JS_SLIDE_HIDDEN, "Slide {1} (hidden)") \
    X(UI_JS_OPEN_SLIDES, "This presentation has more slides than can be edited in the browser (256). Close this window to view it, or edit it in PowerPoint.") \
    X(UI_JS_LAYOUTS, "Blank|Title Slide|Title, Content|Title and 2 Content|Title Only|Centered Text|Title, 2 Content and Content|Title, Content and 2 Content|Title, 2 Content over Content|Title, Content over Content|Title, 4 Content|Title, 6 Content|Vertical Title, Text, Chart|Vertical Title, Vertical Text|Title, Vertical Text|Title, 2 Vertical Text, Clipart") \
    X(UI_JS_SHAPES, "Rectangle|Rounded Rectangle|Oval|Triangle|Diamond|Pentagon|Hexagon|Pie|Right Arrow|Left-Right Arrow|Star|Smiley Face|Speech Bubble|Line|Arrow") \
    X(UI_JS_TRANSITIONS, "None|Wipe|Wheel|Uncover|Bars|Checkers|Shape|Box|Wedge|Fade|Cut|Cover|Dissolve|Push|Split|Diagonal") \
    X(UI_JS_TRANS_VARIANTS, "|From Bottom;From Left;From Right;From Top|1 Spoke;2 Spokes;3 Spokes;4 Spokes;8 Spokes|From Top;From Right;From Left;From Bottom|Vertical;Horizontal|Down;Across|Plus;Diamond;Circle;Oval Horizontal;Oval Vertical|Out;In||Through Black;Through White;Smoothly|Through Black|From Top;From Right;From Left;From Bottom||From Top;From Right;From Left;From Bottom|Horizontal In;Horizontal Out;Vertical In;Vertical Out|From Top Right;From Bottom Right;From Top Left;From Bottom Left") \
    X(UI_JS_TRANSITION, "Transition") \
    X(UI_JS_ENTRANCE, "Entrance") \
    X(UI_JS_EMPHASIS, "Emphasis") \
    X(UI_JS_EXIT, "Exit") \
    X(UI_JS_ANIM_ENTRANCE, "Appear|Fly In|Fade In|Wipe|Split|Wheel|Random Bars|Zoom|Swivel|Bounce|Float") \
    X(UI_JS_ANIM_EMPHASIS, "Spin|Grow and Shrink|Transparency|Teeter|Bold Flash|Flicker|Wave") \
    X(UI_JS_ANIM_EXIT, "Disappear|Fly Out|Fade Out|Wipe|Split|Wheel|Zoom|Swivel|Bounce") \
    X(UI_JS_SIZE_WIDE, "Widescreen (16:9)") \
    X(UI_JS_SIZE_STANDARD, "Standard (4:3)") \
    X(UI_JS_TABLE_SIZE, "{1} \303\227 {2} table") \
    X(UI_JS_PICTURE_KIND, "Only PNG, JPEG, GIF and BMP pictures can be inserted") \
    X(UI_JS_PICTURE_SIZE, "The picture is larger than 16 MB") \
    X(UI_JS_PICTURE_FAILED, "The picture could not be inserted") \
    X(UI_JS_ONE_SAVING, "Saving\342\200\246") \
    X(UI_JS_ONE_SAVED, "Saved") \
    X(UI_JS_ONE_ALLSAVED, "All changes are saved") \
    X(UI_JS_ONE_FINDOF, "{1} of {2}") \
    X(UI_JS_ONE_FINDNONE, "No results") \
    X(UI_JS_ONE_CONFLICT, "Not saved: the section was changed elsewhere meanwhile. Open it again.") \
    X(UI_JS_ONE_REFUSED, "Not saved: this paragraph cannot take this change yet.") \
    X(UI_JS_ONE_LOCKED, "Not saved: someone else has the section locked.") \
    X(UI_JS_ONE_DENIED, "Not saved: you may not change this section.") \
    X(UI_JS_ONE_FAILED, "Not saved: the server could not save the change.") \
    X(UI_JS_ONE_BAD, "Not saved: the server refused the request as not of the editing page's form. The server's log says why.") \
    X(UI_JS_ONE_SESSION, "Not saved: this server no longer has the notebook's editing session - it ended, or another server of the farm has it. Open the notebook again.") \
    X(UI_JS_ONE_UNREACHABLE, "Not saved: the server could not be reached.") \
    X(UI_JS_ONE_NOTOURS, "Not saved: the answer (HTTP {1}) is not this server's - a proxy or a firewall between the browser and the server may have refused the request.") \
    X(UI_JS_ONE_SCRIPTERR, "Not saved: the page's script failed ({1}). Reload the page.") \
    X(UI_JS_ONE_NEWSECTION, "New Section") \
    X(UI_JS_ONE_CREATING, "Creating the section\342\200\246") \
    X(UI_JS_ONE_CREATED, "Section created. Open the notebook again to see it.") \
    X(UI_JS_ONE_NEWNAME, "A section's name cannot contain \042 * : < > \077 / \134 | # % and cannot begin or end with a blank or a point.") \
    X(UI_JS_ONE_NEWEXISTS, "Not created: the notebook has a section of that name already.") \
    X(UI_JS_ONE_NEWDENIED, "Not created: you may not add sections to this notebook.") \
    X(UI_JS_ONE_NEWUNSUPPORTED, "Not created: this document library cannot add sections through this server.") \
    X(UI_JS_ONE_NEWFAILED, "Not created: the server could not create the section.") \
    X(UI_JS_ONE_NEWPAGE, "Untitled Page") \
    X(UI_JS_ONE_PAGECREATING, "Adding the page\342\200\246") \
    X(UI_JS_ONE_PAGECREATED, "Page added.") \
    X(UI_JS_ONE_PAGENAME, "A page's title can have at most 255 characters and no line breaks.") \
    X(UI_JS_ONE_PAGEDENIED, "Not added: you may not change this section.") \
    X(UI_JS_ONE_PAGEUNSUPPORTED, "Not added: this document library cannot add pages through this server.") \
    X(UI_JS_ONE_PAGECONFLICT, "Not added: the section kept changing meanwhile. Try again.") \
    X(UI_JS_ONE_PAGEFAILED, "Not added: the server could not add the page.") \
    X(UI_JS_ONE_PMENU, "Page") \
    X(UI_JS_ONE_PMENU_NEW, "New Page") \
    X(UI_JS_ONE_PMENU_DELETE, "Delete\342\200\246") \
    X(UI_JS_ONE_PMENU_ASK, "Delete this page\077 It does not go to the notebook's recycle bin, and it cannot be restored here.") \
    X(UI_JS_ONE_PMENU_ASKSUB, "Its subpages stay: they become subpages of the page before it.") \
    X(UI_JS_ONE_PMENU_YES, "Delete") \
    X(UI_JS_ONE_PMENU_UNSAVED, "Not deleted: some changes are not saved yet. Save them, then delete the page again.") \
    X(UI_JS_ONE_PAGEDELETED, "Page deleted.") \
    X(UI_JS_ONE_PMENU_VERSIONS, "Show Versions") \
    X(UI_JS_ONE_PMENU_NOVERSIONS, "Hide Versions") \
    X(UI_JS_ONE_PMENU_MOVE, "Move/Copy\342\200\246") \
    X(UI_JS_ONE_PMENU_INDENT, "Increase Indent") \
    X(UI_JS_ONE_PMENU_OUTDENT, "Decrease Indent") \
    X(UI_JS_ONE_PMENU_INDENTED, "Indent increased.") \
    X(UI_JS_ONE_PMENU_OUTDENTED, "Indent decreased.") \
    X(UI_JS_ONE_MOVE_TITLE, "Move or Copy Page") \
    X(UI_JS_ONE_MOVE_ASK, "Choose the section \342\200\234{1}\342\200\235 goes to. The page is added there as the last one.") \
    X(UI_JS_ONE_MOVE_VERSIONS, "The page\342\200\231s earlier versions are not copied: they stay in this section.") \
    X(UI_JS_ONE_MOVE_SUBS, "If the page is moved, its subpages stay here, as subpages of the page before it.") \
    X(UI_JS_ONE_MOVE_SECTIONS, "Sections") \
    X(UI_JS_ONE_MOVE_MOVE, "Move") \
    X(UI_JS_ONE_MOVE_COPY, "Copy") \
    X(UI_JS_ONE_MOVE_UNSAVED, "Not moved or copied: some changes are not saved yet. Save them, then try again.") \
    X(UI_JS_ONE_MOVE_COPYING, "Copying the page\342\200\246") \
    X(UI_JS_ONE_MOVE_MOVING, "Moving the page\342\200\246") \
    X(UI_JS_ONE_MOVE_COPIED, "Page copied.") \
    X(UI_JS_ONE_MOVE_COPIEDTO, "Page copied to \342\200\234{1}\342\200\235.") \
    X(UI_JS_ONE_MOVE_MOVEDTO, "Page moved to \342\200\234{1}\342\200\235.") \
    X(UI_JS_ONE_MOVE_HALF, "The page was copied to \342\200\234{1}\342\200\235, but it could not be taken out of this section: it is in both now. Delete one of the two.") \
    X(UI_JS_ONE_MOVE_CHANGED, "The page was copied to \342\200\234{1}\342\200\235, but it was changed here meanwhile, so it was not taken out of this section: it is in both now.") \
    X(UI_JS_ONE_MOVE_DENIED, "Not moved or copied: you may not change the section.") \
    X(UI_JS_ONE_MOVE_UNSUPPORTED, "Not moved or copied: this document library cannot change pages through this server.") \
    X(UI_JS_ONE_MOVE_CONFLICT, "Not moved or copied: the page or the section changed meanwhile. Reload the page and try again.") \
    X(UI_JS_ONE_MOVE_FAILED, "Not moved or copied: the server could not copy the page.") \
    X(UI_JS_ONE_VER_NAME, "Version") \
    X(UI_JS_ONE_VER_NOTE, "(read-only): an earlier state of this page, as the section keeps it.") \
    X(UI_JS_ONE_VER_READING, "Reading the version\342\200\246") \
    X(UI_JS_ONE_VER_GONE, "This version is not in the section any more. Reload the page.") \
    X(UI_JS_ONE_VER_DELETE, "Delete\342\200\246") \
    X(UI_JS_ONE_VER_ASK, "Delete this version of the page\077 It cannot be restored here.") \
    X(UI_JS_ONE_VER_DELETED, "Version deleted.") \
    X(UI_JS_ONE_VER_FAILED, "The version could not be read.") \
    X(UI_JS_ONE_CHGCONFLICT, "Not saved: someone changed this page meanwhile. Reload the page and make the change again.") \
    X(UI_JS_ONE_CHGUNSUPPORTED, "Not saved: this document library cannot change pages through this server.") \
    X(UI_JS_ONE_CHGBIG, "Not saved: too much text changed at once. Save smaller changes one after another.") \
    X(UI_JS_ONE_PASTEBLOCKED, "The browser does not let the page read the clipboard: paste with {1}.") \
    X(UI_JS_ONE_COPYBLOCKED, "The browser does not let the page write to the clipboard: copy with {1}.") \
    X(UI_JS_ONE_CUTBLOCKED, "The browser does not let the page write to the clipboard: cut with {1}.") \
    X(UI_JS_ONE_CTRL, "Ctrl") \
    X(UI_JS_ONE_MOVE, "Move: drag to another place on the page") \
    X(UI_JS_ONE_LOST_ONE, "OneNote for Windows cannot show a picture on this page: an earlier version of this server stored its file in a form the app does not find.") \
    X(UI_JS_ONE_LOST_MANY, "OneNote for Windows cannot show {1} pictures on this page: an earlier version of this server stored their files in a form the app does not find.") \
    X(UI_JS_ONE_REPAIR, "Repair") \
    X(UI_JS_ONE_NOTEXT, "Click into the text of a paragraph first. In a box that also holds an attached file, only the text itself can be changed here.") \
    X(UI_JS_ONE_LINK_TIP, "Link to a web page, a file or another place ({1})") \
    X(UI_JS_ONE_LINK_TEXT, "Text to display") \
    X(UI_JS_ONE_LINK_ADDR, "Address") \
    X(UI_JS_ONE_LINK_REMOVE, "Remove Link") \
    X(UI_JS_ONE_LINK_BAD, "Enter an address such as www.example.com, name@example.com or \134\134server\134share\134file.") \
    X(UI_JS_ONE_PICADDING, "Adding the picture\342\200\246") \
    X(UI_JS_ONE_PICBIG, "The picture is too large: at most 60 MB.") \
    X(UI_JS_ONE_PICKIND, "Only PNG and JPEG pictures can be added.") \
    X(UI_JS_ONE_PICREAD, "The picture's file could not be read.") \
    X(UI_JS_ONE_RIB_FILE, "File") \
    X(UI_JS_ONE_RIB_HOME, "Home") \
    X(UI_JS_ONE_RIB_INSERT, "Insert") \
    X(UI_JS_ONE_RIB_DRAW, "Draw") \
    X(UI_JS_ONE_RIB_VIEW, "View") \
    X(UI_JS_ONE_RIB_PRINT, "Print") \
    X(UI_JS_ONE_RIB_SAVE, "Save") \
    X(UI_JS_ONE_RIB_SAVETIP, "Save now what is not saved yet (Ctrl+S). Changes are also saved by themselves.") \
    X(UI_JS_ONE_RIB_COLLAPSE, "Collapse or expand the ribbon") \
    X(UI_JS_ONE_RIB_GUNDO, "Undo") \
    X(UI_JS_ONE_RIB_UNDO, "Undo") \
    X(UI_JS_ONE_RIB_REDO, "Redo") \
    X(UI_JS_ONE_RIB_GCLIP, "Clipboard") \
    X(UI_JS_ONE_RIB_PASTE, "Paste") \
    X(UI_JS_ONE_RIB_CUT, "Cut") \
    X(UI_JS_ONE_RIB_COPY, "Copy") \
    X(UI_JS_ONE_RIB_PASTETIP, "Paste ({1})") \
    X(UI_JS_ONE_RIB_CUTTIP, "Cut ({1})") \
    X(UI_JS_ONE_RIB_COPYTIP, "Copy ({1})") \
    X(UI_JS_ONE_RIB_PAINTER, "Format Painter") \
    X(UI_JS_ONE_RIB_GTEXT, "Basic Text") \
    X(UI_JS_ONE_RIB_FONT, "Font") \
    X(UI_JS_ONE_RIB_SIZE, "Font Size") \
    X(UI_JS_ONE_RIB_BULLETS, "Bullets") \
    X(UI_JS_ONE_RIB_NUMBERING, "Numbering") \
    X(UI_JS_ONE_RIB_CLEAR, "Clear All Formatting") \
    X(UI_JS_ONE_RIB_BOLD, "Bold") \
    X(UI_JS_ONE_RIB_ITALIC, "Italic") \
    X(UI_JS_ONE_RIB_UNDERLINE, "Underline") \
    X(UI_JS_ONE_RIB_STRIKE, "Strikethrough") \
    X(UI_JS_ONE_RIB_SUB, "Subscript") \
    X(UI_JS_ONE_RIB_SUPER, "Superscript") \
    X(UI_JS_ONE_RIB_HIGHLIGHT, "Text Highlight Color") \
    X(UI_JS_ONE_RIB_COLOUR, "Font Color") \
    X(UI_JS_ONE_RIB_OUTDENT, "Decrease Indent") \
    X(UI_JS_ONE_RIB_INDENT, "Increase Indent") \
    X(UI_JS_ONE_RIB_ALIGN, "Paragraph Alignment") \
    X(UI_JS_ONE_RIB_ALIGNLEFT, "Align Left") \
    X(UI_JS_ONE_RIB_ALIGNCENTRE, "Center") \
    X(UI_JS_ONE_RIB_ALIGNRIGHT, "Align Right") \
    X(UI_JS_ONE_RIB_GSTYLES, "Styles") \
    X(UI_JS_ONE_RIB_MORESTYLES, "More Styles") \
    X(UI_JS_ONE_RIB_GTAGS, "Tags") \
    X(UI_JS_ONE_RIB_TAG, "Tag") \
    X(UI_JS_ONE_RIB_TAGTIP, "Mark the paragraph with a tag, such as a To Do box ({1}) or a star") \
    X(UI_JS_ONE_TAG_TODO, "To Do") \
    X(UI_JS_ONE_TAG_IMPORTANT, "Important") \
    X(UI_JS_ONE_TAG_QUESTION, "Question") \
    X(UI_JS_ONE_TAG_LATER, "Remember for later") \
    X(UI_JS_ONE_TAG_DEFINITION, "Definition") \
    X(UI_JS_ONE_TAG_HIGHLIGHT, "Highlight") \
    X(UI_JS_ONE_TAG_CONTACT, "Contact") \
    X(UI_JS_ONE_TAG_ADDRESS, "Address") \
    X(UI_JS_ONE_TAG_PHONE, "Phone number") \
    X(UI_JS_ONE_TAG_WEB, "Web site to visit") \
    X(UI_JS_ONE_TAG_IDEA, "Idea") \
    X(UI_JS_ONE_TAG_PASSWORD, "Password") \
    X(UI_JS_ONE_TAG_CRITICAL, "Critical") \
    X(UI_JS_ONE_TAG_PROJECTA, "Project A") \
    X(UI_JS_ONE_TAG_PROJECTB, "Project B") \
    X(UI_JS_ONE_TAG_MOVIE, "Movie to see") \
    X(UI_JS_ONE_TAG_BOOK, "Book to read") \
    X(UI_JS_ONE_TAG_MUSIC, "Music to listen to") \
    X(UI_JS_ONE_TAG_SOURCE, "Source for article") \
    X(UI_JS_ONE_TAG_BLOG, "Remember for blog") \
    X(UI_JS_ONE_TAG_PERSONA, "Discuss with Person A") \
    X(UI_JS_ONE_TAG_PERSONB, "Discuss with Person B") \
    X(UI_JS_ONE_TAG_MANAGER, "Discuss with manager") \
    X(UI_JS_ONE_TAG_EMAIL, "Send in email") \
    X(UI_JS_ONE_TAG_MEETING, "Schedule meeting") \
    X(UI_JS_ONE_TAG_CALLBACK, "Call back") \
    X(UI_JS_ONE_TAG_PRIO1, "To Do priority 1") \
    X(UI_JS_ONE_TAG_PRIO2, "To Do priority 2") \
    X(UI_JS_ONE_TAG_CLIENT, "Client request") \
    X(UI_JS_ONE_TAG_OTHERS, "On this page") \
    X(UI_JS_ONE_TAG_REMOVE, "Remove Tag") \
    X(UI_JS_ONE_TAG_FULL, "A paragraph can have nine tags at most.") \
    X(UI_JS_ONE_RIB_GSPELL, "Spelling") \
    X(UI_JS_ONE_RIB_SPELLING, "Spelling") \
    X(UI_JS_ONE_RIB_GTABLES, "Tables") \
    X(UI_JS_ONE_RIB_GIMAGES, "Images") \
    X(UI_JS_ONE_RIB_INSTABLE, "Insert Table") \
    X(UI_JS_ONE_RIB_TABLE, "Table") \
    X(UI_JS_ONE_RIB_PICTURE, "Pictures") \
    X(UI_JS_ONE_RIB_GLINKS, "Links") \
    X(UI_JS_ONE_RIB_LINK, "Link") \
    X(UI_JS_ONE_RIB_GDRAW, "Tools") \
    X(UI_JS_ONE_RIB_TYPE, "Type") \
    X(UI_JS_ONE_RIB_LASSO, "Lasso Select") \
    X(UI_JS_ONE_RIB_HAND, "Panning Hand") \
    X(UI_JS_ONE_RIB_ERASER, "Eraser") \
    X(UI_JS_ONE_RIB_ERASERS, "Erasers") \
    X(UI_JS_ONE_RIB_ERASESMALL, "Small Eraser") \
    X(UI_JS_ONE_RIB_ERASEMEDIUM, "Medium Eraser") \
    X(UI_JS_ONE_RIB_ERASELARGE, "Large Eraser") \
    X(UI_JS_ONE_RIB_ERASESTROKE, "Stroke Eraser") \
    X(UI_JS_ONE_RIB_MOREPENS, "More Pens") \
    X(UI_JS_ONE_RIB_FAVPENS, "Favorite Pens") \
    X(UI_JS_ONE_RIB_BUILTINPENS, "Built-In Pens") \
    X(UI_JS_ONE_RIB_COLOURWIDTH, "Color & Thickness") \
    X(UI_JS_ONE_RIB_GSHAPES, "Shapes") \
    X(UI_JS_ONE_RIB_MORESHAPES, "More Shapes") \
    X(UI_JS_ONE_RIB_SHLOCK, "Lock Drawing Mode") \
    X(UI_JS_ONE_RIB_SHSNAP, "Snap to Grid") \
    X(UI_JS_ONE_RIB_GEDIT, "Edit") \
    X(UI_JS_ONE_RIB_INSPACE, "Insert Space") \
    X(UI_JS_ONE_RIB_DELETE, "Delete") \
    X(UI_JS_ONE_RIB_ARRANGE, "Arrange") \
    X(UI_JS_ONE_RIB_ROTATE, "Rotate") \
    X(UI_JS_ONE_RIB_BRINGFWD, "Bring Forward") \
    X(UI_JS_ONE_RIB_BRINGFRONT, "Bring to Front") \
    X(UI_JS_ONE_RIB_SENDBWD, "Send Backward") \
    X(UI_JS_ONE_RIB_SENDBACK, "Send to Back") \
    X(UI_JS_ONE_RIB_ROTRIGHT, "Rotate Right 90\302\260") \
    X(UI_JS_ONE_RIB_ROTLEFT, "Rotate Left 90\302\260") \
    X(UI_JS_ONE_RIB_FLIPH, "Flip Horizontal") \
    X(UI_JS_ONE_RIB_FLIPV, "Flip Vertical") \
    X(UI_JS_ONE_INK_SHLINES, "Lines") \
    X(UI_JS_ONE_INK_SHBASIC, "Basic Shapes") \
    X(UI_JS_ONE_INK_SHGRAPHS, "Graphs") \
    X(UI_JS_ONE_INK_SH_LINE, "Line") \
    X(UI_JS_ONE_INK_SH_ARROW, "Arrow") \
    X(UI_JS_ONE_INK_SH_ARROW2, "Double Arrow") \
    X(UI_JS_ONE_INK_SH_RECT, "Rectangle") \
    X(UI_JS_ONE_INK_SH_ELLIPSE, "Ellipse") \
    X(UI_JS_ONE_INK_SH_PARA, "Parallelogram") \
    X(UI_JS_ONE_INK_SH_TRI, "Triangle") \
    X(UI_JS_ONE_INK_SH_DIAMOND, "Diamond") \
    X(UI_JS_ONE_INK_SH_AXES, "Axes (First Quadrant)") \
    X(UI_JS_ONE_INK_SH_AXES2, "Axes (Two Quadrants)") \
    X(UI_JS_ONE_INK_SH_AXES4, "Axes (Four Quadrants)") \
    X(UI_JS_ONE_INK_PENNAME, "Pen ({1} mm)") \
    X(UI_JS_ONE_INK_HLNAME, "Highlighter ({1} mm)") \
    X(UI_JS_ONE_INK_PEN, "Pen") \
    X(UI_JS_ONE_INK_HL, "Highlighter") \
    X(UI_JS_ONE_INK_THICK, "Thickness") \
    X(UI_JS_ONE_INK_COLOUR, "Color") \
    X(UI_JS_ONE_INK_OK, "OK") \
    X(UI_JS_ONE_INK_CANCEL, "Cancel") \
    X(UI_JS_ONE_RIB_GAUTHORS, "Authors") \
    X(UI_JS_ONE_RIB_AUTHORS, "Hide Authors") \
    X(UI_JS_ONE_RIB_AUTHORSTIP, "Hide or show who changed each paragraph last, beside the paragraph") \
    X(UI_JS_ONE_ST_P, "Normal") \
    X(UI_JS_ONE_ST_H1, "Heading 1") \
    X(UI_JS_ONE_ST_H2, "Heading 2") \
    X(UI_JS_ONE_ST_H3, "Heading 3") \
    X(UI_JS_ONE_ST_H4, "Heading 4") \
    X(UI_JS_ONE_ST_H5, "Heading 5") \
    X(UI_JS_ONE_ST_H6, "Heading 6") \
    X(UI_JS_ONE_ST_TITLE, "Page Title") \
    X(UI_JS_ONE_ST_CITE, "Citation") \
    X(UI_JS_ONE_ST_QUOTE, "Quote") \
    X(UI_JS_ONE_ST_CODE, "Code") \
    X(UI_ED_COMMANDS, "Commands") \
    X(UI_ED_SAVE_CTRL_S, "Save (Ctrl+S)") \
    X(UI_ED_UNDO, "Undo") \
    X(UI_ED_UNDO_CTRL_Z, "Undo (Ctrl+Z)") \
    X(UI_ED_REDO_CTRL_Y, "Redo (Ctrl+Y)") \
    X(UI_ED_REDO, "Redo") \
    X(UI_ED_CLIPBOARD, "Clipboard") \
    X(UI_ED_PASTE_CTRL_V, "Paste (Ctrl+V)") \
    X(UI_ED_PASTE, "Paste") \
    X(UI_ED_CUT_CTRL_X, "Cut (Ctrl+X)") \
    X(UI_ED_CUT, "Cut") \
    X(UI_ED_COPY_CTRL_C, "Copy (Ctrl+C)") \
    X(UI_ED_COPY, "Copy") \
    X(UI_ED_FONT, "Font") \
    X(UI_ED_FONT_SIZE, "Font size") \
    X(UI_ED_BOLD_CTRL_B, "Bold (Ctrl+B)") \
    X(UI_ED_BOLD, "Bold") \
    X(UI_ED_ITALIC_CTRL_I, "Italic (Ctrl+I)") \
    X(UI_ED_ITALIC, "Italic") \
    X(UI_ED_UNDERLINE_CTRL_U, "Underline (Ctrl+U)") \
    X(UI_ED_UNDERLINE, "Underline") \
    X(UI_ED_STRIKETHROUGH, "Strikethrough") \
    X(UI_ED_SUBSCRIPT, "Subscript") \
    X(UI_ED_SUPERSCRIPT, "Superscript") \
    X(UI_ED_FONT_COLOR, "Font color") \
    X(UI_ED_MORE_FONT_COLORS, "More font colors") \
    X(UI_ED_HIGHLIGHT, "Highlight") \
    X(UI_ED_MORE_HIGHLIGHT_COLORS, "More highlight colors") \
    X(UI_ED_CLEAR_FORMATTING, "Clear formatting") \
    X(UI_ED_PARAGRAPH, "Paragraph") \
    X(UI_ED_BULLETS, "Bullets") \
    X(UI_ED_NUMBERING, "Numbering") \
    X(UI_ED_DECREASE_INDENT, "Decrease indent") \
    X(UI_ED_INCREASE_INDENT, "Increase indent") \
    X(UI_ED_ALIGN_LEFT, "Align left") \
    X(UI_ED_CENTER, "Center") \
    X(UI_ED_ALIGN_RIGHT, "Align right") \
    X(UI_ED_JUSTIFY, "Justify") \
    X(UI_ED_STYLES, "Styles") \
    X(UI_ED_PARAGRAPH_STYLE, "Paragraph style") \
    X(UI_ED_SHOW_ALL_COMMANDS, "Show all commands") \
    X(UI_ED_ZOOM, "Zoom") \
    X(UI_ED_ZOOM_OUT, "Zoom out") \
    X(UI_ED_ZOOM_IN, "Zoom in") \
    X(UI_ED_ZOOM_100_DOC, "Show the document at 100 %") \
    X(UI_ED_PAGE_WIDTH_TIP, "Fit the width of the page to the window") \
    X(UI_ED_DOCUMENT_TEXT, "Document text") \
    X(UI_ED_ZOOM_TOGGLE_TIP, "Switch between the width of the window and 100 %") \
    X(UI_ED_FILE, "File") \
    X(UI_ED_HOME, "Home") \
    X(UI_ED_VIEW, "View") \
    X(UI_ED_SAVE, "Save") \
    X(UI_ED_PAGE_WIDTH, "Page width") \
    X(UI_ED_OPENING_THE_DOCUMENT, "Opening the document\342\200\246") \
    X(UI_ED_FILL_COLOR, "Fill color") \
    X(UI_ED_MORE_FILL_COLORS, "More fill colors") \
    X(UI_ED_ALIGNMENT, "Alignment") \
    X(UI_ED_TOP_ALIGN, "Top align") \
    X(UI_ED_MIDDLE_ALIGN, "Middle align") \
    X(UI_ED_BOTTOM_ALIGN, "Bottom align") \
    X(UI_ED_WRAP_TEXT, "Wrap text") \
    X(UI_ED_MERGE_AND_CENTER, "Merge and center") \
    X(UI_ED_NUMBER, "Number") \
    X(UI_ED_GENERAL_NUMBER_FORMAT, "General number format") \
    X(UI_ED_CURRENCY, "Currency") \
    X(UI_ED_PERCENTAGE, "Percentage") \
    X(UI_ED_DATE, "Date") \
    X(UI_ED_INCREASE_DECIMALS, "Increase decimals") \
    X(UI_ED_DECREASE_DECIMALS, "Decrease decimals") \
    X(UI_ED_CELLS, "Cells") \
    X(UI_ED_INSERT_ROWS_ABOVE, "Insert rows above") \
    X(UI_ED_INSERT_COLUMNS_TO_THE_LEFT, "Insert columns to the left") \
    X(UI_ED_DELETE_ROWS, "Delete rows") \
    X(UI_ED_DELETE_COLUMNS, "Delete columns") \
    X(UI_ED_EDITING, "Editing") \
    X(UI_ED_AUTOSUM, "AutoSum") \
    X(UI_ED_SORT_A_TO_Z, "Sort A to Z") \
    X(UI_ED_SORT_Z_TO_A, "Sort Z to A") \
    X(UI_ED_ZOOM_100_SHEET, "Show the sheet at 100 %") \
    X(UI_ED_NAME_BOX, "Name box: the cell, or a cell to go to") \
    X(UI_ED_NAME_BOX_TIP, "The cell - type one, such as B7, and press Enter to go there") \
    X(UI_ED_FORMULA_BAR, "Formula bar: the content of the cell") \
    X(UI_ED_FORMULA_BAR_TIP, "The content of the cell - change it and press Enter") \
    X(UI_ED_SELECT_ALL_CELLS, "Select all cells") \
    X(UI_ED_CELL_CONTENT, "Cell content") \
    X(UI_ED_SHEETS, "Sheets") \
    X(UI_ED_NEW_SHEET, "New sheet") \
    X(UI_ED_OPENING_THE_WORKBOOK, "Opening the workbook\342\200\246") \
    X(UI_ED_PRINT_DOC_TIP, "Open the document as a PDF file, to print it or to save it (Ctrl+P)") \
    X(UI_ED_COPY_TEXT_TIP, "Copy the selected text (Ctrl+C)") \
    X(UI_ED_SELECT_ALL_TEXT_TIP, "Select all of the text (Ctrl+A)") \
    X(UI_ED_PRINT, "Print") \
    X(UI_ED_DOCUMENT, "Document") \
    X(UI_ED_SELECT_ALL, "Select all") \
    X(UI_ED_PRINT_BOOK_TIP, "Open the workbook as a PDF file, to print it or to save it (Ctrl+P)") \
    X(UI_ED_COPY_CELLS_TIP, "Copy the selected cells (Ctrl+C)") \
    X(UI_ED_SELECT_ALL_CELLS_TIP, "Select all cells (Ctrl+A)") \
    X(UI_ED_CELL_CONTENT_READ, "The content of the cell") \
    X(UI_ED_SHEET, "Sheet") \
    X(UI_ED_SLIDES, "Slides") \
    X(UI_ED_SLIDE, "Slide") \
    X(UI_ED_PREVIOUS_SLIDE_TIP, "Previous slide (Left arrow, Page Up)") \
    X(UI_ED_PREVIOUS_SLIDE, "Previous slide") \
    X(UI_ED_NEXT_SLIDE_TIP, "Next slide (Right arrow, Page Down, Space)") \
    X(UI_ED_NEXT_SLIDE, "Next slide") \
    X(UI_ED_SLIDE_SHOW_TIP, "Show the slides on the whole screen, from this one (Shift+F5). Esc ends the slide show.") \
    X(UI_ED_OPENING_THE_PRESENTATION, "Opening the presentation\342\200\246") \
    X(UI_ED_SLIDE_SHOW, "Slide show") \
    X(UI_ED_NEW_SLIDE, "New slide") \
    X(UI_ED_DUPLICATE_SLIDE, "Duplicate slide") \
    X(UI_ED_DELETE_SLIDE, "Delete slide") \
    X(UI_ED_GROW_FONT, "Increase font size") \
    X(UI_ED_SHRINK_FONT, "Decrease font size") \
    X(UI_ED_FIT_SLIDE, "Fit slide") \
    X(UI_ED_FIT_SLIDE_TIP, "Fit the slide to the window") \
    X(UI_ED_ZOOM_100_SLIDE, "Show the slide at 100 %") \
    X(UI_ED_ZOOM_TOGGLE_SLIDE_TIP, "Switch between the slide fitted to the window and 100 %") \
    X(UI_ED_INSERT, "Insert") \
    X(UI_ED_DESIGN, "Design") \
    X(UI_ED_TRANSITIONS, "Transitions") \
    X(UI_ED_ANIMATIONS, "Animations") \
    X(UI_ED_LAYOUT, "Layout") \
    X(UI_ED_LAYOUT_TIP, "Change the layout of the slide") \
    X(UI_ED_PICTURE, "Picture") \
    X(UI_ED_PICTURE_TIP, "Insert a picture from this device - or drop one onto the slide") \
    X(UI_ED_DROP_PICTURE, "Drop the picture to insert it") \
    X(UI_ED_TEXT_BOX, "Text box") \
    X(UI_ED_TEXT_BOX_TIP, "Insert a text box and type into it") \
    X(UI_ED_SHAPES, "Shapes") \
    X(UI_ED_SHAPES_TIP, "Insert a shape") \
    X(UI_ED_TABLE, "Table") \
    X(UI_ED_TABLE_TIP, "Insert a table") \
    X(UI_ED_CUSTOMIZE, "Customize") \
    X(UI_ED_SLIDE_SIZE, "Slide size") \
    X(UI_ED_SLIDE_SIZE_TIP, "The size of all slides: widescreen or standard") \
    X(UI_ED_BACKGROUND, "Background") \
    X(UI_ED_BACKGROUND_TIP, "The background colour of the slide") \
    X(UI_ED_TRANSITION, "Transition") \
    X(UI_ED_TRANSITION_TIP, "The transition to this slide") \
    X(UI_ED_EFFECT_OPTIONS, "Effect options") \
    X(UI_ED_EFFECT_OPTIONS_TIP, "The variant of the transition") \
    X(UI_ED_TIMING, "Timing") \
    X(UI_ED_DURATION, "Duration") \
    X(UI_ED_DURATION_TIP, "Seconds") \
    X(UI_ED_APPLY_TO_ALL, "Apply to all") \
    X(UI_ED_APPLY_TO_ALL_TIP, "The transition of this slide for all slides") \
    X(UI_ED_ON_MOUSE_CLICK, "On mouse click") \
    X(UI_ED_AFTER, "After") \
    X(UI_ED_AFTER_TIP, "The next slide comes after so many seconds") \
    X(UI_ED_ANIMATION, "Animation") \
    X(UI_ED_ADD_ANIMATION, "Add animation") \
    X(UI_ED_ADD_ANIMATION_TIP, "Add an animation to the selected shape") \
    X(UI_ED_ANIMATION_PANE, "Animation pane") \
    X(UI_ED_ANIMATION_PANE_TIP, "Show the animations of the slide, and choose one") \
    X(UI_ED_NO_ANIMATIONS, "The slide has no animations. Select a shape and add one.") \
    X(UI_ED_START, "Start") \
    X(UI_ED_START_TIP, "When the chosen animation starts") \
    X(UI_ED_ON_CLICK, "On click") \
    X(UI_ED_WITH_PREVIOUS, "With previous") \
    X(UI_ED_AFTER_PREVIOUS, "After previous") \
    X(UI_ED_DELAY, "Delay") \
    X(UI_ED_DELAY_TIP, "Seconds before the chosen animation starts") \
    X(UI_ED_MOVE_EARLIER, "Move earlier") \
    X(UI_ED_MOVE_LATER, "Move later") \
    X(UI_ED_REMOVE_ANIMATION, "Remove the animation") \
    X(UI_ED_FROM_BEGINNING, "From beginning") \
    X(UI_ED_FROM_BEGINNING_TIP, "Start the slide show at the first slide (F5). Esc ends it.") \
    X(UI_ED_FROM_CURRENT, "From current slide") \
    X(UI_ED_FROM_CURRENT_TIP, "Start the slide show at this slide (Shift+F5). Esc ends it.") \
    X(UI_ED_HIDE_SLIDE, "Hide slide") \
    X(UI_ED_HIDE_SLIDE_TIP, "Hide this slide in the slide show, or show it again") \
    X(UI_ED_END_OF_SHOW, "End of slide show - click or press a key to exit") \
    X(UI_ED_VIEWS, "Views") \
    X(UI_ED_NORMAL, "Normal") \
    X(UI_ED_NORMAL_TIP, "The slide, with the slides beside it") \
    X(UI_ED_SLIDE_SORTER, "Slide sorter") \
    X(UI_ED_SLIDE_SORTER_TIP, "All slides side by side: drag one to move it, double-click one to edit it") \
    X(UI_ED_NOTES_PAGE, "Notes page") \
    X(UI_ED_NOTES_PAGE_TIP, "The notes of the slide, to read and type into")

#endif
