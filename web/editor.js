/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * editor.js - the page of an editor
 *
 * The document is edited by LibreOffice on the server. This script shows
 * it and sends what its user does:
 *
 *   - LibreOffice paints the document in square pictures ("tiles"); the
 *     script fetches the ones the window shows and paints them on a
 *     canvas, with the cursor and the selection over them;
 *   - keys, the mouse, a finger and the commands of the ribbon go to the
 *     server as lines of text, in the order they happened, one request at
 *     a time; the answer says which areas changed, where the cursor is
 *     now, and which commands are on (bold, the font, ...);
 *   - a poll every second and a half brings what others changed, and what
 *     LibreOffice reports late.
 *
 * It talks to /oo/s/<session>/... on its own origin and to nothing else.
 * The page has no inline script and no style attributes (its
 * Content-Security-Policy allows none), and every text that comes from
 * the server or the document is put into the page with textContent.
 *
 * The addresses below the session:
 *   POST load                 the document is opened: {ok,w,h} in twips
 *   GET  tile?...&z=<numbers> a tile: the bands of it the page does not have
 *   POST input?vs=<n>         lines of input; see sendInput
 *   POST paste?vs=<n>         text for the place of the cursor
 *   GET  events?vs=<n>[&pg=<n>] the poll (pg: the list of who is editing
 *                             the page has, people_json in app.c)
 *   GET  seltext              the selected text
 *   GET  lists                the fonts and the paragraph styles
 *   POST save, POST close
 * 410 from any of them: editing has ended for everyone. 404 or 401: this
 * session is gone. 503: the server has enough to do for this document for
 * now, ask again.
 *
 * Lengths in the document are twips (1/1440 inch, 15 to a CSS pixel at
 * 100 %), as LibreOffice counts them.
 *
 * A workbook has a page of its own below the bar (web/sheet.html, body
 * data-kind="sheet"), and this script then works as a spreadsheet's
 * (SHEET): the cell cursor and the selected cells are drawn over the
 * tiles, the headers of the columns and rows beside them, the formula
 * bar shows the cell's content and can change it, and the grid goes on
 * beyond the cells that have something in them. What the server is asked
 * in addition:
 *   POST client?tpx&ttw&x&y&w&h  the zoom and the area in the window; the
 *                              answer is the headers of that area
 *
 * A text that is viewed and not edited - the reading view, from 0.30.600 -
 * has this script too, with a ribbon and a bar of its own (web/reader.html,
 * body data-mode="read"; READ). The document is shown as the editor shows
 * it, and the script sends nothing that could change it: no keys, no
 * mouse, no commands - the server has no address for them in a reading
 * view - with one exception from 0.30.620: what selects text, so that it
 * can be copied (wframe.h, "The reading view"):
 *   POST input?vs=<n>         t=s&a=<0 start|1 end|2 reset>&b=<x>&c=<y>,
 *                             keys that move the cursor with Shift, and
 *                             the commands that select all, a word, a
 *                             sentence
 *   GET  seltext              the selected text, for the clipboard
 * What it asks in addition:
 *   GET  pages                where the pages are: "Page 2 of 7"
 *   GET  view.pdf             the document as a PDF: Print, in a tab of
 *                             its own
 *   GET  pdfview              the PDF view of the earlier versions: where
 *                             the document could not be opened, the page
 *                             turns into it
 *
 * A workbook that is viewed - from 0.30.650 - is both: the spreadsheet's
 * page with a ribbon of its own (web/sheetread.html; SHEET and READ). It
 * selects cells and copies them, goes from sheet to sheet, and changes
 * nothing. It clicks no cell: it goes to the cell under the mouse by its
 * name, which the headers give (cellAt), and selects a range by the names
 * of its corners:
 *   POST input?vs=<n>         t=a&a=8&b=<B7 or A1:C4>, t=a&a=9&b=<sheet>,
 *                             the keys that move the cell cursor (with
 *                             and without Shift and Ctrl), Return and Tab,
 *                             and the commands that select all, a column,
 *                             a row
 *   POST client?...           the headers, as for the editor
 *
 * A presentation that is edited - from 0.53.0 - has a page of its own below
 * the bar too (web/deck.html, body data-kind="deck"; DECK). It shows one
 * slide at a time, fitted into the window, the slides as small pictures
 * beside it, and the frame of the shape that is selected. The slide is the
 * view's own on the server: the answers say which one it is (part) and
 * what slides there are (slides), and the page goes to another one by its
 * place and its name:
 *   GET  tile?part=<slide>&...  a piece of the slide - or all of a slide,
 *                             small: the picture beside it
 *   POST input?vs=<n>         t=a&a=13&b=<place>:<name> (wframe.h,
 *                             WF_ARG_SLIDE), besides what the editor of a
 *                             text sends; the mouse drags shapes
 */
(function () {
  'use strict';
  /*
  * Function: $
  *
  * Description: The element of the page with this id, or null where the page has
  *              none: the editor of a text, of a workbook and of a presentation
  *              and the reading views each have parts the others lack
  *              (editor.html, sheet.html, deck.html, reader.html, sheetread.html,
  *              and the bar app.c writes above them).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       id         string    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function $(id) { return document.getElementById(id); }
  /* the session (app.c writes its id into the page), and where its
   * addresses begin */
  var sid = document.body.dataset.sid, base = '/oo/s/' + sid + '/';
  /* The parts of the page every kind of document has: the window onto the
   * document (paper), which scrolls; in it the element that is as large as
   * the document at the zoom shown (sheet), so that the window has
   * something to scroll over; the canvas the document is painted on (cv,
   * with its context ctx), which stays in the window; and the line shown
   * while the document is being opened (wait). */
  var cv = $('cv'), ctx = cv.getContext('2d'), paper = $('paper'), sheet = $('sheet'), wait = $('wait');
  /* The status line of the bar; the field text is typed into, which
   * nobody sees (keys - a reading view has none); the ribbon; and the one
   * element that is every list below a button: a palette of colours, a
   * menu (pal). */
  var statusEl = $('status'), keys = $('keys'), ribbon = $('ribbon'), pal = $('pal');
  /* which keyboard: Cmd where others have Ctrl, Alt for words */
  var MAC = /Mac|iPhone|iPad/.test(navigator.platform || '');
  /* what the page is, as app.c wrote it on the body: a workbook's, a
   * presentation's - a text's if neither - and a reading view or an
   * editor (see the head of the file) */
  var SHEET = document.body.dataset.kind === 'sheet';
  var DECK = document.body.dataset.kind === 'deck';
  var READ = document.body.dataset.mode === 'read';
  /* A spreadsheet's parts (sheet.html): the canvases of the column and
   * the row headers, the grid that holds them beside the window - its
   * first column is as wide as the row numbers need (fitRowHeaders) -, the
   * name box and the formula bar. Null in the other pages. */
  var colhdr = $('colhdr'), rowhdr = $('rowhdr'), grid = $('grid'), nameEl = $('namebox'), fxEl = $('fx');

  /* ---- what the user is told ------------------------------------------ */
  /* The texts this script shows, in the page's language: the server puts
   * them into the page as data (app.c, edit_frame_page: a script element
   * of type application/json, which the page's policy lets stand because
   * it is not run). T('js.key', a, b) is the text with {1}, {2} replaced;
   * the key itself where the page has no such text. */
  var TEXTS = {};
  try {
    TEXTS = JSON.parse(document.getElementById('ui-texts').textContent) || {};
  } catch (e) { TEXTS = {}; }
  /*
  * Function: T
  *
  * Description: The text of the page's language for key (the .lang files in lang,
  *              the keys that begin with js.), with {1}, {2} and so on replaced
  *              by the arguments after key, in their order. The key itself where
  *              the page was given no such text: what is missing then shows by
  *              its name instead of as nothing.
  *
  *              The arguments after key have no names (arguments): any number of
  *              them, each a string or a number.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       key        string    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function T(key) {
    var t = typeof TEXTS[key] === 'string' ? TEXTS[key] : key, i;
    for (i = 1; i < arguments.length; i++) t = t.split('{' + i + '}').join(String(arguments[i]));
    return t;
  }
  /*
  * Function: say
  *
  * Description: Writes t into the status line of the bar, as text; nothing where
  *              the page has no such line.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       t          string    IN
  *
  * Side effects: Changes statusEl.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function say(t) { if (statusEl) statusEl.textContent = t; }
  /* 410 from any request: the server's document editor failed and editing
   * has ended for everyone on this document. Tell the user which changes
   * are lost (saved: seconds since the last save, -1 if none), stop
   * sending input and polling. The text is set with textContent only. */
  var ended = false;
  /* unsaved: the document has changes its library does not have yet. The
   * server says so with every poll, and saves them by itself within a
   * minute; the page shows it, and asks before it is closed with some. */
  var unsaved = false;
  /*
  * Function: setUnsaved
  *
  * Description: Takes note whether the document has changes its library does not
  *              have yet (the server says so with every poll), and says so in the
  *              status line when that has changed. Nothing once editing has
  *              ended: the page then says what was lost, and that stays.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       u          boolean   IN
  *
  * Side effects: Changes unsaved.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function setUnsaved(u) {
    if (u === unsaved || ended) return;
    unsaved = u;
    say(u ? T('js.unsaved') : T('js.saved_all'));
  }
  /* something the user should know for a moment: a way around what the
   * browser refused. The line about saving comes back after it. */
  var hintTimer = 0;
  /*
  * Function: hint
  *
  * Description: Says something the user should know for a moment - a way around
  *              what the browser refused - in the status line, for five seconds.
  *              Then the line about saving comes back (an empty one in a reading
  *              view, which saves nothing), unless something else has been said
  *              meanwhile. Nothing once editing has ended.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       t          string    IN
  *
  * Side effects: Changes hintTimer.
  *               Starts the timer that takes the text away, in place of the one
  *               before.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hint(t) {
    if (ended) return;
    say(t);
    clearTimeout(hintTimer);
    hintTimer = setTimeout(function () {
      /* (a reading view saves nothing, and says nothing about it) */
      if (!ended && statusEl && statusEl.textContent === t) say(READ ? '' : unsaved ? T('js.unsaved') : T('js.saved_all'));
    }, 5000);
  }
  /*
  * Function: ago
  *
  * Description: n seconds in words, for the text about what was lost: seconds
  *              below a minute and a half, minutes from there on.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       n          number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function ago(n) { return n < 90 ? T('js.ago_seconds', n) : T('js.ago_minutes', Math.round(n / 60)); }
  /*
  * Function: end
  *
  * Description: Editing has ended for this page; j says why - the answer of a 410
  *              ({why: 'host' or anything else, saved: seconds since the last
  *              save, -1 or missing if there was none}), {why: 'session'} where
  *              the session is gone, null where the answer could not be read. The
  *              first call counts, a later one does nothing.
  *
  *              Nothing is sent or asked from here on (ended). The colour list is
  *              closed and the circles of the others go: who else edits is no
  *              longer known. A reading view whose document failed on the server
  *              becomes the PDF view, which has a LibreOffice of its own (toPdf).
  *              Any other page says in place of the document what happened and
  *              what is lost: a session that is gone may have unsaved changes; an
  *              editor that failed, or a document changed or locked in its
  *              library, has lost what was done after the last save, and the text
  *              says when that was.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       j          object or null  IN
  *
  * Side effects: Changes ended.
  *               Shows the text of the end (the element ended, textContent only)
  *               and empties the status line. Leaves the page in a reading view
  *               (toPdf).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function end(j) {
    if (ended) return;
    ended = true;
    var n = j && typeof j.saved === 'number' ? j.saved : -1;
    var el = $('ended');
    closePal();
    /* who else is editing is no more known from here: the circles go */
    showPeople([]);
    /* a reading view whose document failed on the server shows the PDF
     * instead, which has a LibreOffice of its own; one whose session is
     * gone can only be opened again */
    if (READ && !(j && j.why === 'session')) { toPdf(); return; }
    if (!el) return;
    if (READ) el.textContent = T('js.read_expired');
    else if (j && j.why === 'session')
      el.textContent = T('js.session_ended') + ' ' +
        (unsaved ? T('js.maybe_unsaved') + ' ' : '') + T('js.close_reopen');
    else
      el.textContent = (j && j.why === 'host' ? T('js.stopped_host') : T('js.stopped_failed')) + ' ' +
        (n < 0 ? T('js.lost_all') : T('js.lost_since', ago(n))) + ' ' + T('js.close_reopen');
    el.hidden = false;
    say('');
  }

  /* ---- requests -------------------------------------------------------- */
  /*
  * Function: checked
  *
  * Description: The answer of a request with what any answer of the server can
  *              say seen to, so that a caller has to test for null and nothing
  *              else. 404 or 401: this session is gone - it expired, or the
  *              server was restarted; 410: editing has ended for everyone, and
  *              the answer says why and what is saved. Both end the page (end)
  *              and give null; every other answer is given as it is. Returns a
  *              promise of the answer or of null.
  *
  *              The page used to take 404 and 401 for "nothing happened" and let
  *              its user type on into a document that no longer listened.
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       p          Promise of Response  IN
  *
  * Side effects: Ends the page on 401, 404 and 410 (end).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function checked(p) {
    return p.then(function (r) {
      if (r.status === 404 || r.status === 401) { end({why: 'session'}); return null; }
      if (r.status !== 410) return r;
      return r.json().then(end, function () { end(null); }).then(function () { return null; });
    });
  }
  /*
  * Function: get
  *
  * Description: GET of an address below the session (path), never from the
  *              browser's cache. Returns the promise of checked: the answer, or
  *              null where the page has ended.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       path       string    IN
  *
  * Side effects: Sends the request (fetch).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function get(path) { return checked(fetch(base + path, {cache: 'no-store'})); }
  /*
  * Function: post
  *
  * Description: POST to an address below the session (path) with body - an empty
  *              one where none is given - of the content type type, a form's
  *              (application/x-www-form-urlencoded) where none is given. Returns
  *              the promise of checked: the answer, or null where the page has
  *              ended.
  *
  * Parameters:
  *
  *       Parameter  Datatype                       Input/Output/Both
  *       path       string                         IN
  *       body       string or Blob or ArrayBuffer  IN
  *       type       string                         IN
  *
  * Side effects: Sends the request (fetch).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function post(path, body, type) {
    return checked(fetch(base + path, {method: 'POST', body: body || '',
                                       headers: {'Content-Type': type || 'application/x-www-form-urlencoded'}}));
  }
  /*
  * Function: toPdf
  *
  * Description: The PDF view in place of this page: what a reading view turns
  *              into where its document cannot be shown here (READ). The address
  *              replaces this page's in the browser's history: Back would only
  *              come to a page that turns into the PDF view again.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Leaves the page (location.replace).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function toPdf() { location.replace(base + 'pdfview'); }

  /* ---- the view: zoom, sizes, where the window is over the document ---- */
  /* The canvas has S of its own pixels to a CSS pixel - as many as the
   * screen has, so that text is as sharp as the screen can show it, but
   * no more than two: a phone with three would have the server paint and
   * send more than twice the pixels for a difference nobody sees.
   *
   * A tile is TILE canvas pixels a side and tileTw twips of the document.
   * tileTw is a whole number, so that every tile begins exactly where its
   * neighbour ends; the zoom that is really shown is the nearest one for
   * which that works out, which is closer to the wanted one than anyone
   * can tell (a few ten-thousandths at most). */
  var TILE = 512;
  var S = Math.min(2, Math.max(1, window.devicePixelRatio || 1));
  var docW = 0, docH = 0;              /* the document, twips                */
  var tileTw = 7680, ppt = TILE / 7680; /* twips of a tile; canvas pixels to a twip */
  var zoom = 1, zoomMode = 'auto';     /* auto: 100 % or less if the window is narrower;
                                          fit: the width of the window; set: as chosen */
  var pxW = 0, pxH = 0;                /* the document in canvas pixels      */
  var ox = 0, oy = 0;                  /* which of them is at the canvas's corner */
  var ZOOMS = [0.3, 0.4, 0.5, 0.6, 0.7, 0.8, 0.9, 1, 1.1, 1.25, 1.5, 1.75, 2, 2.5, 3];
  /*
  * Function: fitWidth
  *
  * Description: The zoom at which the document is as wide as the window (15 twips
  *              are a CSS pixel at 100 %); 1 before the document's size is known.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fitWidth() { return docW ? paper.clientWidth / (docW / 15) : 1; }
  /* A presentation's slide is shown whole, as PowerPoint shows it: as large
   * as the window lets it be with a margin around it, and no larger than
   * the largest zoom. */
  var MARGIN = 16;
  /*
  * Function: fitSlide
  *
  * Description: The zoom at which a presentation's slide is whole in the window
  *              with a margin of MARGIN pixels around it, as PowerPoint shows it;
  *              never below 5 %, and 1 before the slide's size is known.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fitSlide() {
    if (!docW || !docH) return 1;
    return Math.max(0.05, Math.min((paper.clientWidth - 2 * MARGIN) / (docW / 15),
                                   (paper.clientHeight - 2 * MARGIN) / (docH / 15)));
  }
  /*
  * Function: fitZoom
  *
  * Description: What "fit" is for this document: the width of the window, and for
  *              a presentation the whole slide.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fitZoom() { return DECK ? fitSlide() : fitWidth(); }
  /*
  * Function: applyZoom
  *
  * Description: Shows the document at the zoom z, within what the page offers
  *              (ZOOMS; a slide may be smaller, down to 5 %, so that it is whole
  *              on a phone). What is at the top of the window, and in the middle
  *              of its width, is there afterwards too.
  *
  *              The zoom really shown is the nearest one at which a tile is a
  *              whole number of twips (tileTw), so that every tile begins exactly
  *              where its neighbour ends. fit says that z is the width of the
  *              window: the document then must not come out a pixel wider than
  *              the window through that rounding - it would scroll sideways by
  *              that pixel - so the twips of a tile are rounded up to what makes
  *              it fit.
  *
  *              Another zoom is another grid of tiles, and those there are are
  *              dropped; the same zoom again - the window changed its height, a
  *              phone showed its keyboard - keeps them. A spreadsheet's view on
  *              the server is told the zoom, which is what its cursors are
  *              reported at, and its headers are asked for again (client).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       z          number    IN
  *       fit        boolean   IN
  *
  * Side effects: Changes paper, ppt, tileTw and zoom.
  *               Lays the page out anew and scrolls it (layout). Writes the zoom
  *               into the status bar. Sends requests (client, and the tiles
  *               through needDraw).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function applyZoom(z, fit) {
    /* a sheet opens at its top left corner, a page in the middle of its width */
    var cx = SHEET ? 0 : 0.5, cy = 0, lim, tw;
    /* what is at the top of the window stays there, and what is in the
     * middle of its width */
    if (pxH) { cy = (paper.scrollTop * S) / pxH; cx = (paper.scrollLeft * S + cv.width / 2) / pxW; }
    /* a slide is made as small as the window is (a phone): below the
     * smallest zoom of the steps */
    lim = Math.max(DECK ? 0.05 : ZOOMS[0], Math.min(ZOOMS[ZOOMS.length - 1], z));
    tw = Math.max(1, Math.round(TILE * 15 / (lim * S)));
    if (fit && lim === z) tw = Math.max(tw, Math.ceil(TILE * docW / Math.max(1, Math.floor(paper.clientWidth * S))));
    /* another zoom is another grid of tiles; the same zoom again - the
     * window changed its height, a phone showed its keyboard - keeps
     * the ones there are */
    if (tw !== tileTw || !pxH) {
      tileTw = tw;
      ppt = TILE / tileTw;
      zoom = ppt * 15 / S;
      forgetTiles();
    }
    layout();
    paper.scrollTop = cy * pxH / S;
    paper.scrollLeft = Math.max(0, cx * pxW / S - paper.clientWidth / 2);
    if ($('z-val')) $('z-val').textContent = Math.round(zoom * 100) + ' %';
    placeKeys();
    needDraw();
    if (READ) showPage();
    /* a spreadsheet's view is told its zoom, which is what its cursors
     * are reported at, and its headers are asked for again */
    if (SHEET) { grow(); client(); }
  }
  /*
  * Function: autoZoom
  *
  * Description: The zoom that follows from the window, applied when the
  *              document's size or the window's has changed: a workbook keeps its
  *              zoom; a slide is fitted into the window until a zoom has been
  *              chosen; a text is as wide as the window where fit is chosen or
  *              where the window is narrower than the page at 100 %, and at 100 %
  *              otherwise - unless a zoom has been chosen, which stays. Nothing
  *              before the document's size is known.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function autoZoom() {
    var f = fitWidth();
    if (!docW) return;
    if (SHEET) { applyZoom(zoom, false); return; }
    /* a slide is fitted to the window, until a zoom is chosen */
    if (DECK) { if (zoomMode !== 'set') applyZoom(fitSlide(), false); return; }
    if (zoomMode === 'fit' || (zoomMode === 'auto' && f < 1)) applyZoom(f, true);
    else if (zoomMode === 'auto') applyZoom(1, false);
  }
  /*
  * Function: stepZoom
  *
  * Description: One step of ZOOMS up (up) or down from the zoom shown - which
  *              need not be one of the steps, so the next one is looked for a
  *              hundredth beyond it - and no further than the last. The zoom is
  *              the user's choice from then on (zoomMode set): the window no
  *              longer changes it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       up         boolean   IN
  *
  * Side effects: Changes zoomMode.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function stepZoom(up) {
    var i, z = zoom;
    if (up) { for (i = 0; i < ZOOMS.length && ZOOMS[i] <= zoom * 1.01; i++) {} z = ZOOMS[Math.min(i, ZOOMS.length - 1)]; }
    else { for (i = ZOOMS.length - 1; i >= 0 && ZOOMS[i] >= zoom * 0.99; i--) {} z = ZOOMS[Math.max(i, 0)]; }
    zoomMode = 'set';
    applyZoom(z, false);
  }
  /* What is laid out: the document - and of a spreadsheet more than that.
   * LibreOffice names a sheet's size as far as its cells have content and
   * a little further, and makes it larger as the cell cursor goes on; a
   * grid that ended there could not be scrolled into, as Excel's can. So
   * the page lays out at least two windows' worth beyond what is in sight
   * (grow), up to a size a browser still lays out - LibreOffice paints
   * empty cells wherever it is asked to. */
  var growW = 0, growH = 0;
  /*
  * Function: shownW
  *
  * Description: The width that is laid out, in twips: the document's, and of a
  *              workbook the grid beyond it that grow has added.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function shownW() { return SHEET ? Math.max(docW, growW) : docW; }
  /*
  * Function: shownH
  *
  * Description: The height that is laid out, in twips: the document's, and of a
  *              workbook the grid beyond it that grow has added.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function shownH() { return SHEET ? Math.max(docH, growH) : docH; }
  /*
  * Function: grow
  *
  * Description: Makes a workbook's grid reach at least two windows beyond what is
  *              in sight, and to the place xTw, yTw (twips) where one is given -
  *              the cell cursor, which may be further out. LibreOffice names a
  *              sheet's size as far as its cells have content and a little
  *              further; a grid that ended there could not be scrolled into, as
  *              Excel's can.
  *
  *              It grows in steps of a window, so that a scroll does not lay the
  *              page out at every pixel, and up to eight million CSS pixels,
  *              which every browser still lays out. Nothing for a text or a
  *              presentation.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       xTw        number    IN
  *       yTw        number    IN
  *
  * Side effects: Changes growH and growW.
  *               Lays the page out anew where the grid has grown (layout).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function grow(xTw, yTw) {
    var capW, capH, wantW, wantH;
    if (!SHEET || !docW) return;
    /* eight million CSS pixels: below what every browser lays out */
    capW = 8e6 * S / ppt;
    capH = 8e6 * S / ppt;
    wantW = Math.max(xTw || 0, (paper.scrollLeft + 2 * paper.clientWidth) * S / ppt);
    wantH = Math.max(yTw || 0, (paper.scrollTop + 2 * paper.clientHeight) * S / ppt);
    if (wantW <= growW && wantH <= growH) return;
    /* in steps of a window, so that a scroll does not lay out at every pixel */
    if (wantW > growW) growW = Math.min(capW, wantW + paper.clientWidth * S / ppt);
    if (wantH > growH) growH = Math.min(capH, wantH + paper.clientHeight * S / ppt);
    layout();
  }
  /* the size of the window when the canvas was last sized for it
   * (sizeCanvas): draw asks whether it is still that */
  var seenW = 0, seenH = 0;
  /*
  * Function: layout
  *
  * Description: The sizes that follow from the document's size and the zoom: the
  *              document in canvas pixels (pxW, pxH), the size of the element
  *              that stands for it on the page - which is what the window scrolls
  *              over - and the canvas (sizeCanvas).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes pxH, pxW and sheet.
  *               Paints the document anew (sizeCanvas, draw).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function layout() {
    pxW = Math.ceil(shownW() * ppt);
    pxH = Math.ceil(shownH() * ppt);
    sheet.style.width = (pxW / S) + 'px';
    sheet.style.height = (pxH / S) + 'px';
    sizeCanvas();
  }
  /*
  * Function: centre
  *
  * Description: Places the document in the window: a text narrower than the
  *              window stands in the middle of it, a slide in the middle of its
  *              height as well, a grid at the left, beside its row headers.
  *
  *              On a whole pixel of the screen: a canvas that begins between two
  *              pixels is painted across both, and every letter on it is blurred.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes sheet.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function centre() {
    /* a grid begins at the left, beside its row headers */
    sheet.style.marginLeft = SHEET ? '0px' : (Math.max(0, Math.floor((paper.clientWidth * S - pxW) / 2)) / S) + 'px';
    /* a slide stands in the middle of the height too */
    if (DECK) sheet.style.marginTop = (Math.max(0, Math.floor((paper.clientHeight * S - pxH) / 2)) / S) + 'px';
  }
  /*
  * Function: sizeCanvas
  *
  * Description: Makes the canvas as large as the window onto the document, or as
  *              the document where that is smaller, and paints it. Its size in
  *              pixels is a whole number, and its size on the page is that number
  *              divided by S: one canvas pixel is then one pixel of the screen,
  *              and nothing is scaled. The window's size is noted (seenW, seenH)
  *              for resized, which asks whether it has changed.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes cv, seenH and seenW.
  *               Places the document (centre) and paints it (draw). Setting the
  *               canvas' size empties it.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sizeCanvas() {
    var w, h;
    seenW = paper.clientWidth;
    seenH = paper.clientHeight;
    centre();
    w = Math.max(1, Math.round(Math.min(seenW * S, pxW)));
    h = Math.max(1, Math.round(Math.min(seenH * S, pxH)));
    if (cv.width !== w || cv.height !== h) {
      cv.width = w;
      cv.height = h;
      cv.style.width = (w / S) + 'px';
      cv.style.height = (h / S) + 'px';
    }
    draw();
  }

  /* ---- tiles ----------------------------------------------------------- */
  /* A tile: {tx, ty} its place in the grid, cv a canvas with its pixels
   * once it has some, bands the numbers the server gave for the bands of
   * them, want how often it was told to be out of date and got the same
   * count when the pixels it has were asked for. want !== got: to be
   * fetched.
   *
   * LibreOffice says which areas a change touched - and for a text
   * document says "all of it" after every key (seen with 24.2). So every
   * tile in sight is asked for again after every change, with the numbers
   * of the bands the page has; the server paints the tile and sends the
   * bands that have another number now - none at all for most tiles.
   * What travels is the line the letter was typed in.
   *
   * Tiles are fetched two at a time, the ones nearest to the cursor
   * first: each request waits for the document's editor on a thread of
   * the server, which paints one tile at a time anyway, and the server
   * takes four requests for a document at once where it has few threads -
   * the other two are for what is typed meanwhile and for the poll. */
  var tiles = new Map();  /* the tiles the page has, by "column,row" of their grid    */
  var tilesOut = 0;       /* how many are asked for and not answered                 */
  var epoch = 0;          /* changes with the grid: the zoom, the sheet, the slide   */
  var tileTimer = 0;      /* the timer for a tile that waits after a failure; 0: none */
  var TRIES = 40;         /* a tile that failed more often is left alone (pumpTiles) */
  var LITTLE = new Uint8Array(new Uint32Array([1]).buffer)[0] === 1;
  /*
  * Function: forgetTiles
  *
  * Description: Drops every tile the page has: they are of a zoom, or of a sheet
  *              or slide, that is no longer shown. epoch changes with it, by
  *              which an answer that is still underway is known to be for a grid
  *              that is gone.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes epoch and tiles.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function forgetTiles() { tiles = new Map(); epoch++; }
  /*
  * Function: range
  *
  * Description: The tiles under the canvas and m more on every side, within the
  *              document: {x0, y0, x1, y1}, the first and the last column and row
  *              of the grid of tiles.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       m          number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function range(m) {
    var r = {x0: Math.floor(ox / TILE) - m, y0: Math.floor(oy / TILE) - m,
             x1: Math.floor((ox + cv.width - 1) / TILE) + m, y1: Math.floor((oy + cv.height - 1) / TILE) + m};
    r.x0 = Math.max(0, r.x0);
    r.y0 = Math.max(0, r.y0);
    r.x1 = Math.min(r.x1, Math.ceil(pxW / TILE) - 1);
    r.y1 = Math.min(r.y1, Math.ceil(pxH / TILE) - 1);
    return r;
  }
  /*
  * Function: unpack
  *
  * Description: The packed pixels of a band (tile.h, tile_pack) from src[at] up
  *              to src[end], unpacked: npx pixels of four bytes, as a
  *              Uint8ClampedArray. A row of pieces, each led by a byte: "this
  *              pixel n times", "n white pixels", "n pixels as they are", "n
  *              greys, a byte each".
  *
  *              Null if the pieces do not end exactly where the band's pixels and
  *              the data do: such a tile is not shown. Every piece is held
  *              against what is left of the data and of the band before it is
  *              taken - the answer comes over the network.
  *
  *              Pixels are written a whole one at a time (a 32-bit view of the
  *              same memory), which is what makes unpacking quick; LITTLE says
  *              which byte of such a number is the red one on this machine.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       src        Uint8Array  IN
  *       at         number      IN
  *       end        number      IN
  *       npx        number      IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function unpack(src, at, end, npx) {
    var out = new Uint8ClampedArray(npx * 4), out32 = new Uint32Array(out.buffer);
    var o = 0, c, k, i, g;
    while (at < end && o < npx) {
      c = src[at++];
      if (c < 0x40) {
        k = c + 1;
        if (at + 4 > end || o + k > npx) return null;
        out32.fill((LITTLE ? (src[at] | src[at + 1] << 8 | src[at + 2] << 16 | src[at + 3] << 24)
                           : (src[at] << 24 | src[at + 1] << 16 | src[at + 2] << 8 | src[at + 3])) >>> 0, o, o + k);
        at += 4;
      } else if (c < 0x80) {
        k = c - 0x3F;
        if (o + k > npx) return null;
        out32.fill(0xFFFFFFFF, o, o + k);
      } else if (c < 0xC0) {
        k = c - 0x7F;
        if (at + k * 4 > end || o + k > npx) return null;
        out.set(src.subarray(at, at + k * 4), o * 4);
        at += k * 4;
      } else {
        k = c - 0xBF;
        if (at + k > end || o + k > npx) return null;
        for (i = 0; i < k; i++) {
          g = src[at + i];
          out32[o + i] = (LITTLE ? (0xFF000000 | g << 16 | g << 8 | g) : (g << 24 | g << 16 | g << 8 | 0xFF)) >>> 0;
        }
        at += k;
      }
      o += k;
    }
    return o === npx && at === end ? out : null;
  }
  /*
  * Function: hex8
  *
  * Description: The eight bytes from b[at] as sixteen hexadecimal digits: the
  *              number of a band as the server gave it, in the form the page
  *              gives it back (z= of a tile's address).
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       b          Uint8Array  IN
  *       at         number      IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hex8(b, at) {
    var i, s = '';
    for (i = 0; i < 8; i++) s += (b[at + i] < 16 ? '0' : '') + b[at + i].toString(16);
    return s;
  }
  /* The answer for a tile: its bands of BAND rows, each with the number
   * of its pixels and - unless it is the number the page named - the
   * pixels. All of it is read before any of it is painted: an answer
   * that is not what it should be changes nothing. Returns whether it
   * was taken. A tile is w pixels wide and h high: TILE both, or the
   * size of a slide's picture (DECK), whose last band is as high as what
   * is left of it (tile.h). */
  var BAND = 32;
  /*
  * Function: takeTile
  *
  * Description: Takes the answer for a tile (buf; tile.h, tile_bands) into the
  *              tile t, which is w pixels wide and h high: TILE both, or the size
  *              of a slide's small picture, whose last band is as high as what is
  *              left of it. The answer has the bands of BAND rows, each with the
  *              number of its pixels and - unless that is the number the page
  *              named - the pixels. True if it was taken.
  *
  *              All of it is read before any of it is painted: an answer that is
  *              not what it should be - not this tile's number of bands, a band
  *              said to be as the page has it which the page does not have,
  *              pixels that do not unpack, bytes behind the last band - changes
  *              nothing, and false is returned.
  *
  * Parameters:
  *
  *       Parameter  Datatype       Input/Output/Both
  *       t          object (tile)  IN/OUT
  *       buf        ArrayBuffer    IN
  *       w          number         IN
  *       h          number         IN
  *
  * Side effects: Makes the tile's canvas where it has none (not part of the
  *               page).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function takeTile(t, buf, w, h) {
    var b = new Uint8Array(buf), at = 1, i, len, px, numbers = [], parts = [], c2, n = Math.ceil(h / BAND), rows;
    if (b.length < 1 || b[0] !== n) return false;
    for (i = 0; i < n; i++) {
      rows = Math.min(BAND, h - i * BAND);
      if (at + 9 > b.length) return false;
      numbers.push(hex8(b, at));
      at += 9;
      if (b[at - 1] === 0) {
        /* "as you have it": then the page has to have it */
        if (!t.cv || !t.bands || t.bands[i] !== numbers[i]) return false;
        parts.push(null);
        continue;
      }
      if (b[at - 1] !== 1 || at + 4 > b.length) return false;
      len = (b[at] << 24 | b[at + 1] << 16 | b[at + 2] << 8 | b[at + 3]) >>> 0;
      at += 4;
      if (at + len > b.length) return false;
      px = unpack(b, at, at + len, w * rows);
      if (!px) return false;
      parts.push(px);
      at += len;
    }
    if (at !== b.length) return false;
    if (!t.cv) {
      t.cv = document.createElement('canvas');
      t.cv.width = w;
      t.cv.height = h;
    }
    c2 = t.cv.getContext('2d');
    for (i = 0; i < n; i++)
      if (parts[i]) c2.putImageData(new ImageData(parts[i], w, Math.min(BAND, h - i * BAND)), 0, i * BAND);
    t.bands = numbers;
    return true;
  }
  /*
  * Function: fetchTile
  *
  * Description: Asks the server for the tile t - with the numbers of the bands
  *              the page has, so that only the others come - and takes the answer
  *              (takeTile). A presentation's tile is of the slide this view
  *              shows, or of its notes page.
  *
  *              An answer that cannot be used (503: the server is busy; one
  *              takeTile refuses) leaves the tile to be asked for again, all of
  *              it, after a wait that grows with every try (300 ms each, at most
  *              3 s). An answer for a grid that is gone - the zoom or the slide
  *              changed meanwhile (epoch) - is dropped.
  *
  * Parameters:
  *
  *       Parameter  Datatype       Input/Output/Both
  *       t          object (tile)  IN/OUT
  *
  * Side effects: Changes tilesOut.
  *               Sends the request. When it has ended: paints (needDraw), asks
  *               for the next tiles (pumpTiles) and, in a presentation, for the
  *               small pictures (pumpThumbs).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fetchTile(t) {
    var sent = t.want, ep = epoch;
    t.busy = true;
    tilesOut++;
    /* a presentation's: the slide this view shows - its notes page,
     * where the view shows that (0.54.0) */
    get('tile?part=' + (DECK ? slide : 0) + '&x=' + t.tx * tileTw + '&y=' + t.ty * tileTw + '&tw=' + tileTw + '&th=' + tileTw +
        '&cw=' + TILE + '&ch=' + TILE + '&z=' + (t.bands ? t.bands.join('') : '0') + (notesOn ? '&notes=1' : ''))
      .then(function (r) { return r && r.ok ? r.arrayBuffer() : null; })
      .then(function (b) {
        if (ep !== epoch) return;              /* the zoom (the slide) changed meanwhile: a tile of another grid */
        if (!b || !takeTile(t, b, TILE, TILE)) {
          /* not an answer the page can use: next time it asks for all of the tile */
          t.bands = null;
          t.tries++;
          return;
        }
        t.got = sent;
        t.tries = 0;
        needDraw();
      })
      .catch(function () { t.tries++; })
      .then(function () {
        t.busy = false;
        tilesOut--;
        /* a tile that failed (503: the server is busy) waits before it is
         * asked for again, longer every time */
        if (t.tries) t.after = Date.now() + Math.min(3000, 300 * t.tries);
        pumpTiles();
        /* the pictures of the slides come when the slide has what it needs */
        if (DECK) pumpThumbs();
      });
  }
  /*
  * Function: pumpTiles
  *
  * Description: Asks for the tiles in sight, and one row of them around, that are
  *              out of date (want is not got): two at a time, the ones nearest to
  *              the cursor first - to the middle of the window where the cursor
  *              is not in sight. Each request waits for the document's editor on
  *              a thread of the server, which paints one tile at a time anyway,
  *              and the server takes four requests for a document at once where
  *              it has few threads: the other two are for what is typed meanwhile
  *              and for the poll.
  *
  *              A tile that waits after a failure sets the timer for the earliest
  *              of them; one that failed more than forty times is left until it
  *              is told to be out of date again (invalidate) or the window is
  *              scrolled (retryTiles). Where the page holds more than sixty
  *              tiles, those further than two rows from the window are let go: a
  *              megabyte each.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes tileTimer and tiles.
  *               Sends requests (fetchTile). Starts the timer that calls it
  *               again.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pumpTiles() {
    var r, tx, ty, t, k, list = [], fx, fy, now = Date.now(), later = 0;
    if (ended || !docW) return;
    r = range(1);
    /* nearest to the cursor first, if it is in sight; else to the middle */
    fx = ox + cv.width / 2;
    fy = oy + cv.height / 2;
    if (cur && cur.on && cur.x * ppt >= ox && cur.x * ppt < ox + cv.width && cur.y * ppt >= oy && cur.y * ppt < oy + cv.height) {
      fx = cur.x * ppt;
      fy = cur.y * ppt;
    }
    for (ty = r.y0; ty <= r.y1; ty++)
      for (tx = r.x0; tx <= r.x1; tx++) {
        k = tx + ',' + ty;
        t = tiles.get(k);
        if (!t) { t = {tx: tx, ty: ty, cv: null, bands: null, want: 1, got: 0, busy: false, tries: 0, after: 0}; tiles.set(k, t); }
        if (t.busy || t.got === t.want || t.tries > TRIES) continue;
        if (t.after > now) { later = later ? Math.min(later, t.after) : t.after; continue; }
        t.d = Math.abs((tx + 0.5) * TILE - fx) + Math.abs((ty + 0.5) * TILE - fy);
        list.push(t);
      }
    list.sort(function (a, b) { return a.d - b.d; });
    while (tilesOut < 2 && list.length) fetchTile(list.shift());
    if (later && !tileTimer) tileTimer = setTimeout(function () { tileTimer = 0; pumpTiles(); }, later - now + 20);
    /* tiles far from the window are let go: a megabyte each */
    if (tiles.size > 60) {
      r = range(2);
      tiles.forEach(function (t, k) {
        if (!t.busy && (t.tx < r.x0 || t.tx > r.x1 || t.ty < r.y0 || t.ty > r.y1)) tiles.delete(k);
      });
    }
  }
  /*
  * Function: retryTiles
  *
  * Description: Takes up again the tiles the page has given up (more than TRIES
  *              failures in a row), when the window is scrolled: the user is
  *              looking, and a hole in the document would otherwise stay until
  *              the document changed or the zoom did. Tiles that are only waiting
  *              their turn after a failure are left to it - a tile is asked for
  *              no more often than before.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New: a tile the page gave up is not given up for good
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function retryTiles() {
    tiles.forEach(function (t) {
      if (t.tries > TRIES) { t.tries = 0; t.after = 0; }
    });
  }
  /*
  * Function: invalidate
  *
  * Description: The tiles that the areas rects touch are out of date. rects: four
  *              numbers an area (x, y, width, height in twips) - or null:
  *              everything, as when somebody else has changed the document. The
  *              ones in sight are fetched now, the others when they come into
  *              sight; one the page had given up is tried again.
  *
  * Parameters:
  *
  *       Parameter  Datatype                 Input/Output/Both
  *       rects      Array of number or null  IN
  *
  * Side effects: Sends requests (pumpTiles).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function invalidate(rects) {
    tiles.forEach(function (t) {
      var x = t.tx * tileTw, y = t.ty * tileTw, i, hit = !rects;
      for (i = 0; !hit && i + 3 < rects.length; i += 4)
        hit = x < rects[i] + rects[i + 2] && x + tileTw > rects[i] && y < rects[i + 1] + rects[i + 3] && y + tileTw > rects[i + 1];
      if (hit) { t.want++; t.tries = 0; t.after = 0; }
    });
    pumpTiles();
  }

  /* ---- painting -------------------------------------------------------- */
  var cur = null;         /* the cursor: {on, x, y, w, h} in twips            */
  var sel = [];           /* the selection: x, y, w, h of every rectangle     */
  var st = {};            /* the states of the commands, by name              */
  /* of a spreadsheet: the cell cursor {on, x, y, w, h} - on is false while
   * the cell is being edited, and the place is the cell's all the same -,
   * the cell's address and content, and whether the formula bar may
   * change the content (fxro: it is longer than it shows, or has a line
   * break) */
  var cell = null, addr = '', fxText = '', fxRO = false;
  /* of a presentation: the frame of the selected shape {x, y, w, h}, or null */
  var gsel = null;
  /*
  * Function: inCell
  *
  * Description: True while a cell of a spreadsheet is being edited: its text
  *              cursor is then the cursor, and the cell cursor is reported as not
  *              shown.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inCell() { return SHEET && cell && !cell.on; }
  /*
  * Function: hasSel
  *
  * Description: True if there is something to copy: a selection - or in a
  *              spreadsheet the cell at the cursor, which LibreOffice does not
  *              call a selection.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hasSel() { return sel.length > 0 || (SHEET && !!cell); }
  var caretOn = true;     /* the text cursor is in the "on" half of its blinking  */
  var focused = false;    /* the field text is typed into has the keyboard        */
  var drawAsked = false;  /* a painting is asked for with the next frame         */
  /*
  * Function: needDraw
  *
  * Description: Asks for the canvas to be painted with the browser's next frame -
  *              once, however often it is called before that frame.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes drawAsked.
  *               Asks the browser for a frame (requestAnimationFrame, draw).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function needDraw() {
    if (drawAsked) return;
    drawAsked = true;
    requestAnimationFrame(draw);
  }
  /*
  * Function: draw
  *
  * Description: Paints the canvas: the tiles under it, then over them the border
  *              of each page of a text, the selection, the cell cursor of a
  *              spreadsheet, the frame of a presentation's selected shape
  *              (drawFrame) and the text cursor - while it blinks on, the page
  *              has the focus and editing has not ended - and beside it a
  *              spreadsheet's headers (drawHeaders).
  *
  *              The canvas stays in the window while the document scrolls under
  *              it; where it is over the document (ox, oy) is taken from the two
  *              elements' places at each painting. A window whose size has
  *              changed since the canvas was sized is sized first (sizeCanvas,
  *              which paints).
  *
  *              The selection's rectangles are filled as one shape, so that where
  *              two of them overlap by a pixel the colour is not laid on twice;
  *              cells are covered lighter - the text in them has to stay readable
  *              - and framed.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes ctx, drawAsked, ox and oy.
  *               Asks for the tiles that are missing (pumpTiles).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function draw() {
    var a, b, r, tx, ty, t, i, x, y, w, h;
    drawAsked = false;
    if (!docW) return;
    if (paper.clientWidth !== seenW || paper.clientHeight !== seenH) { sizeCanvas(); return; }
    /* where the canvas is over the document: it stays in the window
     * (sticky) while the document scrolls under it */
    a = cv.getBoundingClientRect();
    b = sheet.getBoundingClientRect();
    ox = Math.max(0, Math.round((a.left - b.left) * S));
    oy = Math.max(0, Math.round((a.top - b.top) * S));
    ctx.clearRect(0, 0, cv.width, cv.height);
    r = range(0);
    for (ty = r.y0; ty <= r.y1; ty++)
      for (tx = r.x0; tx <= r.x1; tx++) {
        t = tiles.get(tx + ',' + ty);
        if (t && t.cv) ctx.drawImage(t.cv, tx * TILE - ox, ty * TILE - oy);
      }
    /* the border of each page of a text in sight, a pixel wide, just
     * outside it */
    if (!SHEET && pages.length) {
      ctx.strokeStyle = '#c8c6c4';
      ctx.lineWidth = 1;
      for (i = 0; i + 3 < pages.length; i += 4) {
        x = Math.round(pages[i] * ppt) - ox;
        y = Math.round(pages[i + 1] * ppt) - oy;
        w = Math.round(pages[i + 2] * ppt);
        h = Math.round(pages[i + 3] * ppt);
        if (y > cv.height || y + h < 0 || x > cv.width || x + w < 0) continue;
        ctx.strokeRect(x - 0.5, y - 0.5, w + 1, h + 1);
      }
    }
    /* the selection, in the colour of the brand and let through: its
     * rectangles as one shape, so that where two of them overlap by a
     * pixel the colour is not laid on twice. Cells are covered lighter,
     * as the text they hold has to stay readable, and framed. */
    if (sel.length) {
      ctx.fillStyle = SHEET ? 'rgba(0,140,149,0.14)' : 'rgba(0,140,149,0.28)';
      ctx.beginPath();
      for (i = 0; i + 3 < sel.length; i += 4) {
        x = Math.round(sel[i] * ppt) - ox;
        y = Math.round(sel[i + 1] * ppt) - oy;
        w = Math.max(1, Math.round(sel[i + 2] * ppt));
        h = Math.max(1, Math.round(sel[i + 3] * ppt));
        ctx.rect(x, y, w, h);
      }
      ctx.fill();
      if (SHEET) {
        ctx.strokeStyle = 'rgba(0,109,117,0.7)';
        ctx.lineWidth = S;
        ctx.stroke();
      }
    }
    /* the cell cursor: a frame of two pixels around the cell, also while
     * it is being edited */
    if (cell && !ended) {
      ctx.strokeStyle = '#006d75';
      ctx.lineWidth = 2 * S;
      ctx.strokeRect(Math.round(cell.x * ppt) - ox, Math.round(cell.y * ppt) - oy,
                     Math.max(2, Math.round(cell.w * ppt)), Math.max(2, Math.round(cell.h * ppt)));
    }
    /* a presentation's selected shape: its frame, and a handle at each
     * corner and in the middle of each side, where LibreOffice has the
     * ones that make it larger and smaller. The frame is dashed while its
     * text is edited - the cursor is in it -, as PowerPoint draws it. */
    if (DECK && gsel && !ended) drawFrame();
    if (cur && cur.on && caretOn && focused && !ended) {
      ctx.fillStyle = '#000';
      ctx.fillRect(Math.round(cur.x * ppt) - ox, Math.round(cur.y * ppt) - oy,
                   Math.max(1, Math.round(1.4 * S)), Math.max(2, Math.round(cur.h * ppt)));
    }
    if (SHEET) drawHeaders();
    pumpTiles();
  }
  /*
  * Function: drawFrame
  *
  * Description: The frame of a presentation's selected shape (gsel), with a
  *              handle at each corner and in the middle of each side, where
  *              LibreOffice has the ones that make the shape larger and smaller.
  *              The frame is dashed while the shape's text is edited - the cursor
  *              is in it - as PowerPoint draws it.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes ctx.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function drawFrame() {
    var x = Math.round(gsel.x * ppt) - ox, y = Math.round(gsel.y * ppt) - oy, i, hx, hy,
        w = Math.max(1, Math.round(gsel.w * ppt)), h = Math.max(1, Math.round(gsel.h * ppt)), k = Math.round(7 * S);
    ctx.strokeStyle = '#006d75';
    ctx.lineWidth = S;
    if (ctx.setLineDash) ctx.setLineDash(cur && cur.on ? [4 * S, 3 * S] : []);
    ctx.strokeRect(x + 0.5, y + 0.5, w, h);
    if (ctx.setLineDash) ctx.setLineDash([]);
    ctx.fillStyle = '#fff';
    for (i = 0; i < 9; i++) {
      if (i === 4) continue;                  /* the middle is no handle */
      hx = x + Math.round(w * (i % 3) / 2) - (k >> 1);
      hy = y + Math.round(h * Math.floor(i / 3) / 2) - (k >> 1);
      ctx.fillRect(hx, hy, k, k);
      ctx.strokeRect(hx + 0.5, hy + 0.5, k - 1, k - 1);
    }
  }
  setInterval(function () {
    if (!cur || !cur.on || !focused || ended) return;
    caretOn = !caretOn;
    needDraw();
  }, 530);
  paper.addEventListener('scroll', function () {
    retryTiles();
    needDraw();
    if (READ) showPage();
    /* a spreadsheet: more grid where the window comes near its end, and
     * the headers of what is in sight now */
    if (SHEET) { grow(); clientSoon(); }
  }, {passive: true});
  /*
  * Function: resized
  *
  * Description: The window has another size: the zoom that follows from it is
  *              applied (autoZoom) - a zoom the user chose stays, and only the
  *              canvas is sized anew -, a spreadsheet gets more grid and the
  *              headers of what is in sight now, and the ribbon is fitted to its
  *              width (fitRibbon).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function resized() {
    if (docW) {
      if (zoomMode === 'set') sizeCanvas(); else autoZoom();
      /* a larger window shows more of a sheet: more grid, other headers */
      if (SHEET) { grow(); clientSoon(); }
    }
    fitRibbon();
  }
  if (window.ResizeObserver) new ResizeObserver(resized).observe(paper);
  else window.addEventListener('resize', resized);

  /*
  * Function: placeKeys
  *
  * Description: Moves the field that text is typed into to where the cursor is:
  *              what an input method shows next to the field then appears next to
  *              the cursor, and a phone that brings the field into view brings
  *              the cursor into view.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes keys.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function placeKeys() {
    if (!keys || !cur) return;
    keys.style.left = (sheet.offsetLeft + cur.x * ppt / S) + 'px';
    keys.style.top = (sheet.offsetTop + cur.y * ppt / S) + 'px';
  }
  /*
  * Function: follow
  *
  * Description: Brings the cursor into the window, after input of this page:
  *              scrolls as far as is needed and no further, with a little room
  *              around it. In a spreadsheet it is the cell cursor - all of the
  *              cell where it fits - and the grid is grown first where the cell
  *              is beyond it; while a cell is edited it is the text cursor.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes paper.
  *               Scrolls the window. Grows the grid (grow).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function follow() {
    var r = SHEET && cell && cell.on ? cell : cur, x, y, w, h, m = SHEET ? 4 : 20;
    if (!r) return;
    if (SHEET) grow(r.x + r.w, r.y + r.h);
    x = sheet.offsetLeft + r.x * ppt / S;
    y = sheet.offsetTop + r.y * ppt / S;
    w = r === cell ? Math.min(r.w * ppt / S, paper.clientWidth - 2 * m) : 0;
    h = Math.min(r.h * ppt / S, paper.clientHeight - 2 * m);
    if (y < paper.scrollTop + m) paper.scrollTop = y - m;
    else if (y + h > paper.scrollTop + paper.clientHeight - m) paper.scrollTop = y + h - paper.clientHeight + m;
    if (x < paper.scrollLeft + m) paper.scrollLeft = x - m;
    else if (x + w > paper.scrollLeft + paper.clientWidth - m) paper.scrollLeft = x + w - paper.clientWidth + m;
  }

  /* ---- what the server says about the document and this view ----------- */
  /* An answer to input, to a paste or to the poll:
   *   doc    [w, h]: the size of the document
   *   was, gen, inval: the document's count of changes before and after
   *          this request, and the areas the request found changed. A
   *          page whose own count is "was" has seen everything up to
   *          here and repaints these areas; any other missed a change -
   *          somebody else's - and repaints all it shows.
   *   vs     the number of this view's state, and if that is not the
   *          number the page named:
   *   cur    [shown, x, y, w, h], sel [x, y, w, h, ...], st {name: value}
   *   cell   [shown, x, y, w, h], addr, fx, fxro: a spreadsheet's cell
   * own: the answer is to input of this page. */
  var gen = 0, vs = 0;
  /*
  * Function: sync
  *
  * Description: Takes what the server says about the document and this view - an
  *              answer to input, to a paste or to the poll (the fields are listed
  *              above gen and vs). own: the answer is to input of this page.
  *
  *              A new size of the document lays the page out anew. The document's
  *              count of changes (gen) decides what is repainted: a page that had
  *              seen everything up to this request (was is its own count)
  *              repaints the areas the request changed; one that missed a change
  *              - somebody else's - repaints all it shows. An answer overtaken by
  *              a later one says nothing new and is passed over, as is a state of
  *              the view (vs) older than the page's.
  *
  *              A newer state of the view brings the cursor, the selection, the
  *              commands that are on and, by the kind of document, the cell and
  *              its content, the sheets, the selected shape and the slides - each
  *              shown by its own function. After input of this page the cursor is
  *              brought into the window; a reading view follows it only where
  *              keys moved it (readFollow): a selection with the mouse is where
  *              the mouse is, and "select all" would take the window to the end
  *              of the text.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       j          object or null  IN
  *       own        boolean         IN
  *
  * Side effects: Changes caretOn, cell, cur, docH, docW, gen, gsel, readFollow,
  *               sel, slidesKey, st and vs.
  *               Lays out, shows and paints what changed (layout, getPages,
  *               autoZoom, invalidate, clientSoon, setUnsaved, showCell,
  *               showSheets, deckState, showSlides, showStates, selChanged,
  *               placeKeys, follow, needDraw).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sync(j, own) {
    if (!j) return;
    if (j.doc && j.doc.length === 2 && j.doc[0] > 0 && j.doc[1] > 0 && (j.doc[0] !== docW || j.doc[1] !== docH)) {
      docW = j.doc[0];
      docH = j.doc[1];
      layout();
      /* another size is another layout: the pages are asked for again -
       * and a presentation's pictures of the slides are made anew */
      if (!SHEET) getPages();
      /* a presentation's slide - or its notes page (0.54.0) - is fitted
       * to the window again; the pictures of the slides are made anew
       * where the slides changed their size */
      if (DECK) {
        if (!notesOn) slidesKey = '';
        autoZoom();
      }
    }
    /* an answer that was overtaken by a later one says nothing new */
    if (typeof j.gen === 'number' && j.gen >= gen) {
      if (typeof j.was === 'number' && j.was === gen) {
        if (j.inval && j.inval.length) invalidate(j.inval);
      } else if (j.gen !== gen) {
        invalidate(null);
      }
      /* a change of a sheet can move its rows and columns: a row grows
       * with wrapped text, one is inserted - the headers are asked again */
      if (SHEET && j.gen !== gen) clientSoon();
      gen = j.gen;
    }
    /* whether the document has changes its library does not have, the
     * server says: with every answer to input, as with every poll */
    if (own) setUnsaved(j.unsaved === true);
    if (typeof j.vs === 'number' && j.vs >= vs) {
      vs = j.vs;
      if (j.cur && j.cur.length === 5) {
        cur = {on: j.cur[0] === 1, x: j.cur[1], y: j.cur[2], w: j.cur[3], h: j.cur[4]};
        sel = j.sel || [];
        st = j.st || {};
        if (SHEET && j.cell && j.cell.length === 5) {
          cell = {on: j.cell[0] === 1, x: j.cell[1], y: j.cell[2], w: j.cell[3], h: j.cell[4]};
          showCell(typeof j.addr === 'string' ? j.addr : '', typeof j.fx === 'string' ? j.fx : '', j.fxro === true);
        }
        if (SHEET && Array.isArray(j.sheets) && typeof j.part === 'number') showSheets(j.part, j.sheets);
        if (DECK) {
          gsel = Array.isArray(j.gsel) && j.gsel.length === 4 ? {x: j.gsel[0], y: j.gsel[1], w: j.gsel[2], h: j.gsel[3]} : null;
          deckState(j);
          if (Array.isArray(j.slides) && typeof j.part === 'number') showSlides(j.part, j.slides);
        }
        showStates();
        selChanged();
        placeKeys();
        /* a reading view follows the cursor only where keys moved it: a
         * selection with the mouse is where the mouse is, and "select
         * all" would take the window to the end of the text */
        if (own && (!READ || readFollow)) { caretOn = true; follow(); }
        if (own) readFollow = false;
      }
    }
    needDraw();
  }

  /* ---- input ----------------------------------------------------------- */
  /* Input reaches the server in the order it happened. One input request
   * is in flight at a time; what happens meanwhile waits and goes together
   * in the next one, an event to a line, and the server applies the lines
   * in order. (Every key used to be a request of its own, and requests on
   * six connections overtake each other: fast typing came out scrambled.)
   *
   * A line is one of
   *   t=k&a=<0 pressed|1 released>&b=<character>&c=<key code>
   *   t=m&a=<0 down|1 up|2 move>&b=<x>&c=<y>&d=<clicks>&e=<buttons>&f=<modifiers>
   *   t=u&a=<command>              a command without a value (.uno:Bold)
   *   t=a&a=<what>&b=<value>       one with: 1 font, 2 size, 3 colour,
   *                                4 highlight, 5 paragraph style
   * Two other things take their turn in the same queue: a save, and text
   * to be pasted. */
  var queue = [];         /* what waits to be sent: lines (strings), SAVE,
                           * {paste: text}, {picture: bytes}                  */
  var sending = false;    /* a request of the queue is underway              */
  var SAVE = {};          /* the entry of the queue that is a save           */
  var WHY_UNSAVED = {
    write: 'js.unsaved_write',
    conflict: 'js.unsaved_conflict',
    size: 'js.unsaved_size',
    denied: 'js.unsaved_denied',
    host: 'js.unsaved_host'
  };
  /*
  * Function: pump
  *
  * Description: Sends the head of the queue, one request at a time - input
  *              reaches the server in the order it happened, and what happens
  *              while a request is underway goes together in the next one. The
  *              head is a save (SAVE), a picture ({picture}), text to paste
  *              ({paste}) or lines of input, of which up to 48 go together.
  *              (Every key used to be a request of its own, and requests on six
  *              connections overtake each other: fast typing came out scrambled.)
  *
  *              A reading view's queue is emptied of everything but lines first:
  *              the page has no control that would put a save or a paste there,
  *              and the server no address that would take one - a third lock on
  *              the same door.
  *
  *              Nothing while a request is underway, after the end, or with an
  *              empty queue.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes queue, sending and unsaved.
  *               Sends the request (post, sendPicture). Says in the status line
  *               how a save went.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pump() {
    var batch = [], again = false, item;
    /* no save and no paste from a reading view: the page has no control
     * that would put one here, and the server has no address that would
     * take it - this is a third lock on the same door */
    if (READ) queue = queue.filter(function (q) { return typeof q === 'string'; });
    if (sending || ended || !queue.length) return;
    sending = true;
    /*
    * Function: busy
    *
    * Description: True if the answer r is a 503: the server has enough requests for
    *              this document for now. What was sent (items) then goes back to
    *              the head of the queue, and the next round waits a moment (again).
    *
    * Parameters:
    *
    *       Parameter  Datatype          Input/Output/Both
    *       r          Response or null  IN
    *       items      Array             IN
    *
    * Side effects: Changes again and queue.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function busy(r, items) {
      if (!r || r.status !== 503) return false;
      queue = items.concat(queue);
      again = true;
      return true;
    }
    /*
    * Function: next
    *
    * Description: The request has ended: the queue's next head is sent - after 400
    *              ms where the server was busy, at once otherwise.
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes sending.
    *               Sends the next request (pump), or starts the timer for it.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function next() { sending = false; if (again) setTimeout(pump, 400); else pump(); }
    /*
    * Function: answered
    *
    * Description: Takes the answer to what was typed or pasted (j, null for none).
    *              An answer is the state of the document and the view (sync), and
    *              the poll is hurried, for what LibreOffice reports late.
    *
    *              No answer - no connection, or an error of the server's - is said,
    *              and stays said: the page shows what the document has, and only
    *              who typed knows what is missing. The input is not sent again: the
    *              server may have had it before the connection broke, and the text
    *              would be in the document twice. (Not said where the server was
    *              busy - that input is sent again -, after the end, or in a reading
    *              view.)
    *
    * Parameters:
    *
    *       Parameter  Datatype        Input/Output/Both
    *       j          object or null  IN
    *
    * Side effects: Writes into the status line (say).
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function answered(j) {
      if (j) {
        sync(j, true);
        hurry();
      } else if (!again && !ended && !READ) {
        say(T('js.input_lost'));
      }
    }
    /*
    * Function: unanswered
    *
    * Description: The request failed before an answer came (the promise was
    *              rejected): the same as no answer.
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: None.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function unanswered() { answered(null); }
    if (queue[0] === SAVE) {
      /* a save takes its turn in the queue: it comes after everything
       * typed before it, and before what is typed after */
      queue.shift();
      post('save').then(function (r) { return busy(r, [SAVE]) ? 'again' : r && r.ok ? r.json() : null; })
        .then(function (j) {
          if (ended || j === 'again') return;
          if (j && j.ok) unsaved = false;
          say(j && j.ok ? T('js.saved') : j && WHY_UNSAVED[j.why] ? T('js.not_saved_why', T(WHY_UNSAVED[j.why]))
                                                                 : T('js.not_saved'));
        })
        .catch(function () { if (!ended) say(T('js.not_saved_why', T('js.unsaved_server'))); })
        .then(next);
      return;
    }
    if (typeof queue[0] !== 'string' && queue[0].picture) {
      /* a picture, in parts (0.54.0): after what was typed before it */
      item = queue.shift();
      sendPicture(item.picture, 0, function (j) { if (j) answered(j); next(); });
      return;
    }
    if (typeof queue[0] !== 'string') {
      item = queue.shift();
      post('paste?vs=' + vs, item.paste, 'text/plain; charset=utf-8')
        .then(function (r) { return busy(r, [item]) ? null : r && r.ok ? r.json() : null; })
        .then(answered, unanswered)
        .then(next);
      return;
    }
    while (queue.length && typeof queue[0] === 'string' && batch.length < 48) batch.push(queue.shift());
    post('input?vs=' + vs, batch.join('\n'))
      .then(function (r) { return busy(r, batch) ? null : r && r.ok ? r.json() : null; })
      .then(answered, unanswered)
      .then(next);
  }
  /*
  * Function: sendInput
  *
  * Description: Puts a line of input into the queue and sends what can be sent
  *              (pump). The forms of a line are listed above the queue.
  *
  *              A reading view sends what selects and nothing else - the server
  *              refuses the rest, and the page does not send it: of a text the
  *              selection at a point (s), keys and commands; of a workbook keys,
  *              commands and where to go - a cell or a range (8), a sheet (9).
  *              Nothing after the end.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       line       string    IN
  *
  * Side effects: Changes queue.
  *               Sends a request (pump).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sendInput(line) {
    if (ended) return;
    /* a reading view sends what selects and nothing else (above); the
     * server refuses the rest, and the page does not send it. A
     * workbook's: keys, commands that select, and where to go - a cell or
     * a range (8), a sheet (9) - and no selection at a point, which is a
     * text's (wframe.h) */
    if (READ && !(SHEET ? /^t=[ku]&|^t=a&a=[89]&/ : /^t=[sku]&/).test(line)) return;
    queue.push(line);
    pump();
  }
  /* KeyboardEvent.key -> LibreOffice key code (com.sun.star.awt.Key). The
   * values do not follow the order one would guess - DOWN is 1024 and UP
   * is 1025 - so the end-to-end test sends each of them to LibreOffice
   * and checks where the cursor went. */
  var KEY = {Enter: 1280, Escape: 1281, Tab: 1282, Backspace: 1283, Delete: 1286,
             ArrowLeft: 1026, ArrowRight: 1027, ArrowUp: 1025, ArrowDown: 1024,
             Home: 1028, End: 1029, PageUp: 1030, PageDown: 1031};
  var SHIFT = 0x1000, CTRL = 0x2000;       /* with the keys that move the cursor */
  var F2 = 769;                            /* edit the cell, the shape's text    */
  /* Ctrl (Cmd) with one of these does what the buttons do */
  var SHORTCUT = {b: '.uno:Bold', i: '.uno:Italic', u: '.uno:Underline', z: '.uno:Undo', y: '.uno:Redo',
                  a: '.uno:SelectAll', s: 'save'};
  /*
  * Function: key
  *
  * Description: A key that is no character, pressed: code is LibreOffice's key
  *              code (KEY, F2), with SHIFT and CTRL added where they were held.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       code       number    IN
  *
  * Side effects: Sends a line of input (sendInput).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function key(code) { sendInput('t=k&a=0&b=0&c=' + code); }
  /*
  * Function: uno
  *
  * Description: A command without a value, by its name in LibreOffice
  *              (.uno:Bold).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cmd        string    IN
  *
  * Side effects: Sends a line of input (sendInput).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function uno(cmd) { sendInput('t=u&a=' + encodeURIComponent(cmd)); }
  /*
  * Function: textSel
  *
  * Description: The reading view's selection at the place p (twips): what 0
  *              begins it there, 1 ends it there, 2 puts the cursor there and
  *              selects nothing (wframe.h, WF_TEXTSEL).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       what       number           IN
  *       p          object ({x, y})  IN
  *
  * Side effects: Sends a line of input (sendInput).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function textSel(what, p) { sendInput('t=s&a=' + what + '&b=' + p.x + '&c=' + p.y); }
  /*
  * Function: arg
  *
  * Description: A command with a value: what is the number of the command
  *              (wframe.h, WF_ARG_: 1 font, 2 size, 3 colour, ... 8 a cell or a
  *              range to go to, 9 a sheet, 13 a slide), value what it is given.
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       what       number            IN
  *       value      string or number  IN
  *
  * Side effects: Sends a line of input (sendInput).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function arg(what, value) { sendInput('t=a&a=' + what + '&b=' + encodeURIComponent(value)); }
  /*
  * Function: save
  *
  * Description: Saves the document into its library, in its turn: the save goes
  *              into the queue, behind everything typed before it and before what
  *              is typed after. Nothing after the end.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes queue.
  *               Says that it is saving (say). Sends a request (pump).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function save() {
    if (ended) return;
    say(T('js.saving'));
    queue.push(SAVE);
    pump();
  }
  /* Text for the place of the cursor, in one piece: what was copied
   * somewhere, and text that keys cannot carry. The server takes 65535
   * bytes of it; more is cut off, between two characters. */
  var PASTE_MAX = 65535;
  /*
  * Function: pasteText
  *
  * Description: Text for the place of the cursor, in one piece, in its turn in
  *              the queue: what was copied somewhere, and text that keys cannot
  *              carry (typed).
  *
  *              Lines end as LibreOffice ends them. Of the other control
  *              characters a tab stays, and each of the rest - a clipboard has
  *              them from programs of all kinds - becomes a blank: the server
  *              takes none. The server takes PASTE_MAX bytes of UTF-8; a longer
  *              text is cut there, between two characters, and the user is told.
  *              Nothing after the end or for an empty text.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       text       string    IN
  *
  * Side effects: Changes queue.
  *               Sends a request (pump). Says where the text was cut (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pasteText(text) {
    var i, n = 0, c, len;
    if (ended || !text) return;
    /* lines end as LibreOffice ends them; of the other control
     * characters a tab stays, and each of the rest - a clipboard has them
     * from programs of all kinds - becomes a blank: the server takes none */
    text = text.replace(/\r\n?/g, '\n').replace(/[\u0000-\u0008\u000b-\u001f\u007f]/g, ' ');
    for (i = 0; i < text.length; i += len) {
      c = text.codePointAt(i);
      len = c > 0xFFFF ? 2 : 1;
      n += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
      if (n > PASTE_MAX) { text = text.substring(0, i); hint(T('js.paste_cut')); break; }
    }
    if (!text) return;
    queue.push({paste: text});
    pump();
  }
  /*
  * Function: typed
  *
  * Description: Typed text, sent as keys, a character to a key pressed and
  *              released - LibreOffice then does with it what it does with typing
  *              (it completes a quotation mark, it capitalises a sentence). A
  *              line feed is Return, a tab is Tab, any other control character is
  *              dropped.
  *
  *              A key carries one unit of UTF-16: text with a character beyond
  *              that, and text longer than anyone types between two looks of this
  *              script (64 units), is pasted instead (pasteText).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       text       string    IN
  *
  * Side effects: Sends lines of input (sendInput), or a paste.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function typed(text) {
    var i, c, plain = text.length <= 64;
    for (i = 0; plain && i < text.length; i++) {
      c = text.charCodeAt(i);
      if (c >= 0xD800 && c <= 0xDFFF) plain = false;
    }
    if (!plain) { pasteText(text); return; }
    for (i = 0; i < text.length; i++) {
      c = text.charCodeAt(i);
      if (c === 10) { key(KEY.Enter); continue; }
      if (c === 9) { key(KEY.Tab); continue; }
      if (c < 32 || c === 127) continue;
      sendInput('t=k&a=0&b=' + c + '&c=0');
      sendInput('t=k&a=1&b=' + c + '&c=0');
    }
  }

  /* ---- the keyboard ---------------------------------------------------- */
  /* Text is typed into a text field nobody sees, and what arrives there
   * is sent on. That is the one way a page gets all text: a key event
   * names a key, and the character comes from the keyboard layout, a dead
   * key and the letter after it (^ then e), an input method, or the
   * keyboard a phone shows.
   *
   * The field is never empty: it holds one blank, with the cursor behind
   * it. A phone's keyboard sends no key for "delete backwards", it
   * deletes - and tells a page so only if there was something to delete.
   * The blank is that something. */
  var HOLD = ' ';
  var comp = '';          /* of a composition: what is in the document already */
  /*
  * Function: holdKeys
  *
  * Description: Puts the field text is typed into back to what it holds between
  *              two keys: one blank, with the cursor behind it. The field is
  *              never empty, because a phone's keyboard sends no key for "delete
  *              backwards": it deletes, and tells the page so only if there was
  *              something to delete. The blank is that something.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes keys.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function holdKeys() {
    keys.value = HOLD;
    try { keys.setSelectionRange(HOLD.length, HOLD.length); } catch (e) { /* not focused yet */ }
  }
  /*
  * Function: takeText
  *
  * Description: Takes what has arrived in the field text is typed into, and sends
  *              it on: text behind the blank is typed (typed); a field shorter
  *              than the blank had something deleted, which is "delete backwards"
  *              (backspace). The field is put back first (holdKeys). After the
  *              end the text is dropped.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function takeText() {
    var t = keys.value;
    if (t === HOLD) return;
    holdKeys();
    if (ended) return;
    if (t.length < HOLD.length) { backspace(); return; }
    typed(t.substring(0, HOLD.length) === HOLD ? t.substring(HOLD.length) : t);
  }
  /*
  * Function: backspace
  *
  * Description: "Delete backwards". On a cell that is not being edited it is what
  *              Excel makes of it - the content goes and the cell is edited,
  *              empty - and not what LibreOffice makes of it: a dialog that asks
  *              which of the cell's contents to delete, which nobody could answer
  *              (wframe.c).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sends keys (key).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function backspace() {
    if (SHEET && cell && cell.on) { key(KEY.Delete); key(F2); return; }
    key(KEY.Backspace);
  }
  /*
  * Function: compose
  *
  * Description: The draft of an input method as it stands now. While one composes
  *              - the letters of a word a phone's keyboard may still correct, the
  *              sounds that become a Chinese character - the document is given
  *              the draft, and what of it changes is taken back with "delete
  *              backwards" and typed again: only from the first character that
  *              differs from what the document has already (comp).
  *
  *              The user sees what is typed while it is typed; waiting for the
  *              end of the composition would show a word when it is finished.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       now        string    IN
  *
  * Side effects: Changes comp.
  *               Sends keys (key, typed).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function compose(now) {
    var i = 0, k;
    now = now || '';
    while (i < comp.length && i < now.length && comp.charCodeAt(i) === now.charCodeAt(i)) i++;
    for (k = comp.length; k > i; k--) key(KEY.Backspace);
    if (now.length > i) typed(now.substring(i));
    comp = now;
  }
  if (keys) {
    holdKeys();
    keys.addEventListener('keydown', function (e) {
      var c, code, ctrl = (e.ctrlKey && !e.altKey) || e.metaKey;
      if (ended || e.isComposing || e.keyCode === 229) return;
      if (e.key === 'Escape' && pal && !pal.hidden) { closePal(); e.preventDefault(); return; }
      /* A spreadsheet's keys: F2 edits the cell; Return and Tab go to the
       * next cell - with Shift to the one above and the one to the left,
       * which is also why Shift+Tab does not leave the grid here as it
       * leaves a text; Backspace, see backspace(). */
      /* A presentation's F2 edits the text of the selected shape, as in
       * PowerPoint (wframe.c, wf_key_ok) */
      if (DECK && !ctrl && !e.altKey && !e.shiftKey && e.key === 'F2') { e.preventDefault(); key(F2); return; }
      if (SHEET && !ctrl && !e.altKey) {
        if (e.key === 'F2' && !e.shiftKey) { e.preventDefault(); key(F2); return; }
        if (e.key === 'Enter' || e.key === 'Tab') { e.preventDefault(); key(KEY[e.key] | (e.shiftKey ? SHIFT : 0)); return; }
        if (e.key === 'Backspace' && !e.shiftKey) { e.preventDefault(); backspace(); return; }
      }
      if (KEY.hasOwnProperty(e.key)) {
        code = KEY[e.key];
        if (code >= 1024 && code <= 1031) {
          /* the keys that move the cursor: with Shift they select, with
           * Ctrl they move by a word or to an end of the document. On a
           * Mac that is Alt for words, and Cmd goes to the ends of the
           * line and of the document. */
          if (MAC && e.metaKey) {
            if (code === 1026) code = 1028;
            else if (code === 1027) code = 1029;
            else if (code === 1025) code = 1028 | CTRL;
            else if (code === 1024) code = 1029 | CTRL;
          } else if (MAC ? e.altKey : ctrl) code |= CTRL;
          if (e.shiftKey) code |= SHIFT;
        } else if (ctrl || e.altKey || (e.key === 'Tab' && e.shiftKey)) {
          return;       /* the browser's: Shift+Tab is the way out of the document by keyboard */
        }
        e.preventDefault();
        key(code);
        return;
      }
      /* Ctrl or Cmd, without Alt, is a shortcut and never text: Ctrl+B is
       * not a "b". Ctrl together with Alt is AltGr on many keyboards -
       * how @, #, { and } are typed on a Swiss one - and stays text. */
      if (ctrl) {
        c = SHORTCUT[e.key.toLowerCase()];
        if (c === '.uno:Undo' && e.shiftKey) c = '.uno:Redo';
        if (c) { e.preventDefault(); if (c === 'save') save(); else uno(c); }
        /* any other is the browser's: copy, cut and paste come back as
         * events of their own (below) */
      }
    });
    keys.addEventListener('compositionstart', function () { comp = ''; });
    keys.addEventListener('compositionupdate', function (e) { if (!ended) compose(e.data); });
    keys.addEventListener('compositionend', function (e) {
      if (!ended) compose(e.data);
      comp = '';
      holdKeys();
    });
    keys.addEventListener('input', function (e) { if (!e.isComposing) takeText(); });
    keys.addEventListener('focus', function () { focused = true; caretOn = true; holdKeys(); needDraw(); });
    keys.addEventListener('blur', function () { focused = false; needDraw(); });
  }
  /*
  * Function: back
  *
  * Description: Gives the keyboard back to the document: whoever clicks Bold goes
  *              on typing. The focus goes to the field text is typed into; in a
  *              reading view, which has none, to the document itself, whose keys
  *              are the page's; while a slide show is on, to the show. Without
  *              scrolling: the field is where the cursor is, which may be out of
  *              sight. Nothing after the end.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes keys, paper and showEl.
  *               Moves the focus.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function back() {
    if (ended) return;
    /* the slide show keeps the keyboard while it is on (0.54.0) */
    if (showOn) { showEl.focus(); return; }
    if (keys) keys.focus({preventScroll: true});
    else if (READ) paper.focus({preventScroll: true});      /* a reading view's keys are the document's */
  }

  /* ---- the clipboard --------------------------------------------------- */
  /* Text only, in both directions. Copying puts the selected text, which
   * the server has, on the browser's clipboard; pasting sends the text of
   * the clipboard to the server. A browser lets a page do that when its
   * user presses the keys for it or uses its own menu - that is the copy,
   * cut and paste event, which hands the clipboard over for the moment -
   * and may refuse a button of the page.
   *
   * The copy event wants the text at once, and asking the server takes a
   * moment: so the text of a selection is fetched when the selection has
   * come to rest, and is there when the keys are pressed. */
  var selText = null;     /* {k, t}: the text t of the selection with the key
                           * k (selKey); null: none fetched yet              */
  var selTimer = 0;       /* the timer that fetches it once it rests         */
  /*
  * Function: selKey
  *
  * Description: What the selected text is the text of: the document's count of
  *              changes, the cell's address and the selection's rectangles, as
  *              one string. The text fetched for one such key (selText) is the
  *              selection's text as long as the key is the same.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function selKey() { return gen + ':' + addr + ':' + sel.join(','); }
  /*
  * Function: selFetch
  *
  * Description: Fetches the selected text from the server (GET seltext) and keeps
  *              it with the key of the selection it was asked for (selText).
  *              Returns a promise of the text, or of null where it could not be
  *              had.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes selText.
  *               Sends the request.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function selFetch() {
    var k = selKey();
    return get('seltext').then(function (r) { return r && r.ok ? r.text() : null; }).then(function (t) {
      if (t !== null) selText = {k: k, t: t};
      return t;
    });
  }
  /*
  * Function: selChanged
  *
  * Description: The selection may have changed: its text is fetched once it has
  *              come to rest (150 ms without another change), unless the page has
  *              it already. The copy event wants the text at once, and asking the
  *              server takes a moment - so the text is there when the keys are
  *              pressed.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes selTimer.
  *               Starts the timer, in place of the one before.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function selChanged() {
    clearTimeout(selTimer);
    if (!hasSel() || (selText && selText.k === selKey())) return;
    selTimer = setTimeout(function () { if (!ended && hasSel()) selFetch().catch(function () {}); }, 150);
  }
  /* By a button, or by the keys before the text had arrived (again). The
   * browser may refuse: then the page says which keys do it - by the
   * time they are pressed the text is here. */
  var MODKEY = MAC ? 'Cmd' : 'Ctrl';
  /*
  * Function: copyLater
  *
  * Description: Copies the selected text to the clipboard after fetching it: the
  *              way of the Copy and Cut buttons, and of the keys where the text
  *              had not arrived when they were pressed (again). With cut the
  *              selection is deleted once the text is on the clipboard - not
  *              before.
  *
  *              A browser may refuse a page that writes the clipboard on its own;
  *              the page then says which keys do it (to press them again, where
  *              it was the keys) - by the time they are pressed the text is here.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cut        boolean   IN
  *       again      boolean   IN
  *
  * Side effects: Sends the request (selFetch). Writes the clipboard. Deletes the
  *               selection (key) or says which keys to press (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function copyLater(cut, again) {
    if (!hasSel()) return;
    selFetch().then(function (t) {
      if (t === null || !navigator.clipboard || !navigator.clipboard.writeText) throw new Error('no clipboard');
      return navigator.clipboard.writeText(t);
    }).then(function () { if (cut) key(KEY.Delete); },
            function () {
              var combo = MODKEY + (cut ? '+X' : '+C');
              hint(T(cut ? (again ? 'js.press_cut_again' : 'js.press_cut') : (again ? 'js.press_copy_again' : 'js.press_copy'), combo));
            });
  }
  /*
  * Function: copyEvent
  *
  * Description: The browser's copy or cut event (cut): the clipboard is the
  *              page's for the length of the event, and is given the selected
  *              text if the page has it for this very selection; with cut the
  *              selection is then deleted. Where the text has not arrived yet it
  *              is fetched and copied afterwards, if the browser allows
  *              (copyLater). The browser's own copying - of the field's blank -
  *              is prevented in any case.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       e          ClipboardEvent  IN/OUT
  *       cut        boolean         IN
  *
  * Side effects: Writes the clipboard. Deletes the selection (key).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function copyEvent(e, cut) {
    if (ended) return;
    e.preventDefault();
    if (!hasSel()) return;
    if (selText && selText.k === selKey() && e.clipboardData) {
      e.clipboardData.setData('text/plain', selText.t);
      if (cut) key(KEY.Delete);
    } else {
      copyLater(cut, true);
    }
  }
  /*
  * Function: pasteButton
  *
  * Description: The Paste button: the text of the clipboard goes to the place of
  *              the cursor (pasteText). A browser that does not let a page read
  *              the clipboard - none does without asking its user, some not at
  *              all - leaves the page to say which keys paste.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Reads the clipboard. Says which keys to press (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pasteButton() {
    if (!navigator.clipboard || !navigator.clipboard.readText) { hint(T('js.press_paste', MODKEY + '+V')); return; }
    navigator.clipboard.readText().then(pasteText, function () { hint(T('js.press_paste', MODKEY + '+V')); });
  }
  if (keys) {
    keys.addEventListener('copy', function (e) { copyEvent(e, false); });
    keys.addEventListener('cut', function (e) { copyEvent(e, true); });
    keys.addEventListener('paste', function (e) {
      e.preventDefault();
      if (e.clipboardData) pasteText(e.clipboardData.getData('text/plain'));
    });
  }

  /* ---- the mouse, a finger --------------------------------------------- */
  /*
  * Function: place
  *
  * Description: The place of e in the window as twips of the document, {x, y},
  *              within what is laid out.
  *
  * Parameters:
  *
  *       Parameter  Datatype                             Input/Output/Both
  *       e          MouseEvent or PointerEvent or Touch  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function place(e) {
    var b = sheet.getBoundingClientRect();
    return {x: Math.max(0, Math.min(shownW() - 1, Math.round((e.clientX - b.left) * S / ppt))),
            y: Math.max(0, Math.min(shownH() - 1, Math.round((e.clientY - b.top) * S / ppt)))};
  }
  /*
  * Function: sheetPress
  *
  * Description: What a press in a spreadsheet must not start; returns where to
  *              press instead of p (twips).
  *
  *              LibreOffice moves the selected cells where they are dragged to,
  *              and fills the cells the corner of the cell cursor is dragged
  *              over: changes made by the mouse, which the server does not count
  *              as changes - they would be saved only with the next one
  *              (wframe.h). Excel moves cells by their frame and nothing else,
  *              and a drag inside a selection starts a new one.
  *
  *              So here: a press inside a selection of several cells first clicks
  *              there - the selection becomes that cell - and then presses; and a
  *              press on the corner of the selection or of the cell cursor, where
  *              LibreOffice has its handle for filling (75 twips square at 100 %,
  *              about 2.5 pixels from the corner each way), is moved off it by a
  *              few pixels, away from the corner.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       p          object ({x, y})  IN
  *
  * Side effects: Sends the click that ends the selection (mouse).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sheetPress(p) {
    var r = selBox() || cell, i, hx, hy, H, inside = false;
    if (!r) return p;
    H = Math.ceil(4 / ppt);
    hx = r.x + r.w;
    hy = r.y + r.h;
    if (Math.abs(p.x - hx) <= H && Math.abs(p.y - hy) <= H)
      p = {x: p.x < hx ? Math.max(0, hx - H - 1) : hx + H + 1, y: p.y < hy ? Math.max(0, hy - H - 1) : hy + H + 1};
    for (i = 0; i + 3 < sel.length && !inside; i += 4)
      inside = p.x >= sel[i] && p.x < sel[i] + sel[i + 2] && p.y >= sel[i + 1] && p.y < sel[i + 1] + sel[i + 3];
    if (inside) { mouse(0, p, 1, 1, false); mouse(1, p, 1, 1, false); }
    return p;
  }
  /*
  * Function: selBox
  *
  * Description: The rectangle around all of the selection, {x, y, w, h} in twips;
  *              null where nothing is selected.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function selBox() {
    var i, x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
    if (!sel.length) return null;
    for (i = 0; i + 3 < sel.length; i += 4) {
      x0 = Math.min(x0, sel[i]); y0 = Math.min(y0, sel[i + 1]);
      x1 = Math.max(x1, sel[i] + sel[i + 2]); y1 = Math.max(y1, sel[i + 1] + sel[i + 3]);
    }
    return {x: x0, y: y0, w: x1 - x0, h: y1 - y0};
  }
  /*
  * Function: mouse
  *
  * Description: An event of the mouse at the place p (twips): kind 0 the button
  *              pressed, 1 released, 2 moved; clicks 1 to 3 - a double click
  *              selects a word, a triple one a sentence -, buttons the ones held
  *              (1 the left), and shift, with which a press extends the
  *              selection.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       kind       number           IN
  *       p          object ({x, y})  IN
  *       clicks     number           IN
  *       buttons    number           IN
  *       shift      boolean          IN
  *
  * Side effects: Sends a line of input (sendInput).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function mouse(kind, p, clicks, buttons, shift) {
    sendInput('t=m&a=' + kind + '&b=' + p.x + '&c=' + p.y + '&d=' + clicks + '&e=' + buttons + '&f=' + (shift ? SHIFT : 0));
  }
  /*
  * Function: sendLatest
  *
  * Description: A line of input of which only the newest counts - a move of the
  *              mouse while it drags: head says what kind of line it is (it is
  *              how the line begins), rest is the place. Where the last line that
  *              waits in the queue is of the same kind it is replaced; otherwise
  *              the line is sent like any other (sendInput). So the moves go to
  *              the server one at a time, and the server is not sent the way the
  *              mouse took while it was answering.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       head       string    IN
  *       rest       string    IN
  *
  * Side effects: Changes queue.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New: what the three kinds of drag each did for themselves
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sendLatest(head, rest) {
    var last = queue.length ? queue[queue.length - 1] : null;
    if (typeof last === 'string' && last.substring(0, head.length) === head) queue[queue.length - 1] = head + rest;
    else sendInput(head + rest);
  }
  /* The mouse: pressed, moved with the button down, released - which is a
   * click, a double click that selects a word, a triple one that selects
   * a sentence, and a selection drawn across the text. While the button
   * is down the moves go to the server one at a time: the one that waits
   * is replaced by a newer one. The moves and the release are listened
   * for on the window, so that a selection can be drawn beyond the edge
   * of the document.
   *
   * Mouse events and not pointer events: only they say how many clicks
   * this is. The pointer event before them says whether it is a mouse at
   * all - a finger's tap arrives as mouse events too, afterwards. */
  var dragging = false;   /* the button is down in the document (an editor's) */
  var touched = false;    /* the last press was a finger's or a pen's         */
  var clicks = 1;         /* of the press that began the drag: 1 to 3          */
  paper.addEventListener('pointerdown', function (e) { touched = e.pointerType !== 'mouse'; });
  /* A reading view's document is not clicked into - LibreOffice is told
   * of no click (wframe.h, "The reading view"). The mouse selects: a press
   * puts the cursor there, a drag ends the selection where the mouse is, a
   * double press selects the word, a triple one the sentence, and a press
   * with Shift ends the selection there. */
  var rdrag = false;      /* a drag that moves the end of the selection      */
  var readFollow = false; /* the next answer's cursor is one the keys moved:
                           * the window follows it (sync)                    */
  /*
  * Function: readPress
  *
  * Description: The mouse is pressed in a text's reading view, whose document is
  *              not clicked into (wframe.h, "The reading view"): the press puts
  *              the cursor there, twice selects the word and three times the
  *              sentence, and with Shift it ends the selection there. A single
  *              press, or one with Shift, begins a drag (rdrag): the end of the
  *              selection then follows the mouse. The document takes the focus,
  *              for the keys that select.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       e          MouseEvent  IN/OUT
  *
  * Side effects: Changes paper and rdrag.
  *               Sends lines of input (textSel, uno). Moves the focus.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function readPress(e) {
    var p = place(e), n = e.detail || 1;
    e.preventDefault();
    paper.focus({preventScroll: true});
    if (e.shiftKey) { textSel(1, p); rdrag = true; return; }
    textSel(2, p);
    if (n === 2) uno('.uno:SelectWord');
    else if (n >= 3) uno('.uno:SelectSentence');
    rdrag = n === 1;
  }
  /* A workbook's reading view (0.30.650) clicks no cell either: a press
   * goes to the cell under the mouse, by its name (WF_ARG_GOTO, "B7"),
   * which the grid's headers give (hdr); with Shift the cells from the
   * one the selection began at to this one are selected ("A1:C4"); a
   * drag selects the cells it passes. LibreOffice moves a selection that
   * is dragged with the mouse, fills what the corner of the cell cursor
   * is dragged over, edits a cell that is clicked twice, opens the list
   * of an AutoFilter - none of which a reader may do (wframe.h). */
  var anchor = null;      /* {c, r}: the cell the selection began at        */
  var sdrag = false;      /* a drag that selects cells                       */
  var sdragTo = null;     /* {c, r}: the cell the drag was last told to reach */
  /*
  * Function: cellAt
  *
  * Description: The cell at the place p (twips) by the names of its column and
  *              row, {c, r}, which the grid's headers give; null where the
  *              headers are not known yet or do not reach there.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       p          object ({x, y})  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function cellAt(p) {
    var c, r;
    if (!hdr) return null;
    c = hdrAt(hdr.c.list, p.x);
    r = hdrAt(hdr.r.list, p.y);
    return c && r ? {c: c.label, r: r.label} : null;
  }
  /*
  * Function: cellName
  *
  * Description: The cell's name as LibreOffice takes it: column and row together,
  *              "B7".
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       a          object ({c, r})  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function cellName(a) { return a.c + a.r; }
  /*
  * Function: goCells
  *
  * Description: Goes to the cell a - or, where b is another cell, selects the
  *              cells from a to b - by their names (WF_ARG_GOTO: "B7", "A1:C4").
  *              It is how a workbook's reading view selects without a click.
  *
  * Parameters:
  *
  *       Parameter  Datatype                 Input/Output/Both
  *       a          object ({c, r})          IN
  *       b          object ({c, r}) or null  IN
  *
  * Side effects: Sends a line of input (arg).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function goCells(a, b) {
    arg(8, cellName(a) + (b && cellName(b) !== cellName(a) ? ':' + cellName(b) : ''));
  }
  /*
  * Function: anchorNow
  *
  * Description: Where a selection begins that is extended with Shift: the cell
  *              last gone to by the mouse (anchor) - or, after the keys moved the
  *              cursor, the cell the name box names, which is then the newer.
  *              Null where neither is known.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function anchorNow() {
    var m = /^([A-Z]{1,3})([0-9]{1,7})/.exec(addr || '');
    if (anchor && addr && addr.split(':')[0] === cellName(anchor)) return anchor;
    return m ? {c: m[1], r: m[2]} : anchor;
  }
  /*
  * Function: sheetReadPress
  *
  * Description: The mouse is pressed in a workbook's reading view, which clicks
  *              no cell: LibreOffice moves a selection that is dragged, fills
  *              what the corner of the cell cursor is dragged over, edits a cell
  *              clicked twice and opens the list of an AutoFilter - none of which
  *              a reader may do (wframe.h). The press goes to the cell under the
  *              mouse by its name; with Shift the cells from where the selection
  *              began to this one are selected. A drag from here selects the
  *              cells it passes (sdrag). Nothing where no cell is there.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       e          MouseEvent  IN/OUT
  *
  * Side effects: Changes anchor, paper, sdrag and sdragTo.
  *               Sends a line of input (goCells). Moves the focus to the
  *               document.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sheetReadPress(e) {
    var at = cellAt(place(e)), from;
    e.preventDefault();
    paper.focus({preventScroll: true});
    if (!at) return;
    from = e.shiftKey ? anchorNow() : null;
    if (from) {
      goCells(from, at);
      anchor = from;
    } else {
      anchor = at;
      goCells(at, null);
    }
    sdrag = true;
    sdragTo = at;
  }
  paper.addEventListener('mousedown', function (e) {
    if (READ) {
      if (ended || !docW || touched || e.button !== 0) return;
      if (e.target === paper && (e.offsetX >= paper.clientWidth || e.offsetY >= paper.clientHeight)) return;
      if (SHEET) sheetReadPress(e); else readPress(e);
      return;
    }
    if (ended || !docW || touched || e.button !== 0) return;
    /* not on the scroll bars */
    if (e.target === paper && (e.offsetX >= paper.clientWidth || e.offsetY >= paper.clientHeight)) return;
    e.preventDefault();
    closePal();
    flushFx();
    dragging = true;
    clicks = Math.max(1, Math.min(3, e.detail || 1));
    mouse(0, SHEET && !e.shiftKey && clicks === 1 ? sheetPress(place(e)) : place(e), clicks, 1, e.shiftKey);
    back();
  });
  window.addEventListener('mousemove', function (e) {
    var p, b, at;
    if (sdrag && !ended) {
      /* the cells the drag has passed, from where it began: one request
       * at a time, the one that waits replaced by a newer one (as below) */
      b = paper.getBoundingClientRect();
      if (e.clientY < b.top) paper.scrollTop -= 24;
      else if (e.clientY > b.bottom) paper.scrollTop += 24;
      if (e.clientX < b.left) paper.scrollLeft -= 24;
      else if (e.clientX > b.right) paper.scrollLeft += 24;
      at = cellAt(place(e));
      if (!at || !anchor || (sdragTo && cellName(at) === cellName(sdragTo))) return;
      sdragTo = at;
      sendLatest('t=a&a=8&', 'b=' + encodeURIComponent(cellName(anchor) +
                                                         (cellName(at) !== cellName(anchor) ? ':' + cellName(at) : '')));
      return;
    }
    if (rdrag && !ended) {
      /* the reading view's drag: the end of the selection follows the
       * mouse, one move at a time (as below) */
      b = paper.getBoundingClientRect();
      if (e.clientY < b.top) paper.scrollTop -= 24;
      else if (e.clientY > b.bottom) paper.scrollTop += 24;
      p = place(e);
      sendLatest('t=s&a=1&', 'b=' + p.x + '&c=' + p.y);
      return;
    }
    if (!dragging || ended) return;
    /* beyond the top or the bottom of the window: the document follows */
    b = paper.getBoundingClientRect();
    if (e.clientY < b.top) paper.scrollTop -= 24;
    else if (e.clientY > b.bottom) paper.scrollTop += 24;
    p = place(e);
    sendLatest('t=m&a=2&', 'b=' + p.x + '&c=' + p.y + '&d=1&e=1&f=0');
  });
  window.addEventListener('mouseup', function (e) {
    rdrag = false;
    sdrag = false;
    if (!dragging) return;
    dragging = false;
    if (!ended) mouse(1, place(e), clicks, 1, false);
  });
  /* the menu a browser has for a picture - "save image as" - has nothing
   * to offer for a document that is painted piece by piece */
  paper.addEventListener('contextmenu', function (e) { e.preventDefault(); });
  /* A finger scrolls the document, as it does any page; a tap is a click
   * where it was, two taps select a word. The tap is also what gives the
   * text field the keyboard of the phone. */
  paper.addEventListener('click', function (e) {
    var p, n, at;
    /* a tap in a workbook's reading view goes to the cell */
    if (READ && SHEET && touched && !ended && docW) {
      at = cellAt(place(e));
      if (at) { anchor = at; goCells(at, null); }
      return;
    }
    if (READ || ended || !docW || !touched) return;
    closePal();
    flushFx();
    p = place(e);
    n = Math.max(1, Math.min(2, e.detail || 1));
    mouse(0, p, n, 1, false);
    mouse(1, p, n, 1, false);
    back();
  });

  /* ---- the ribbon ------------------------------------------------------ */
  /* What a control does is written on it (web/editor.html):
   *   data-uno    the command it sends
   *   data-do     what else it does: save, paste, zoom ...
   *   data-pal    the palette it opens
   *   data-state  the command whose state says whether it is on
   *   data-able   the command whose state says whether it can be used  */
  var SIZES = ['8', '9', '10', '10.5', '11', '12', '14', '16', '18', '20', '22', '24', '26', '28', '36', '48', '72'];
  /* the colours of the palettes, generic ones: greys, then two rows of hues */
  var COLORS = ['000000', '434343', '666666', '999999', 'b7b7b7', 'd9d9d9', 'efefef', 'ffffff',
                'c00000', 'e53935', 'f57c00', 'fbc02d', '43a047', '00897b', '1e88e5', '5e35b1',
                '7f0000', 'ad1457', 'bf5b17', '827717', '1b5e20', '006d75', '0d47a1', '311b92'];
  var MARKS = ['ffff00', '00ff00', '00ffff', 'ff00ff', 'ffc000', 'ff9999', 'c6e0b4', 'bdd7ee',
               'd9d9d9', 'ffe699', 'f8cbad', 'e2c4f0'];
  /* the colour each of the three colour buttons applies when it is
   * clicked itself: the one last chosen from its palette */
  var lastColor = 'c00000', lastMark = 'ffff00', lastFill = 'ffff00';
  /*
  * Function: option
  *
  * Description: Adds the choice text to the list sel, and returns it (the option
  *              element).
  *
  * Parameters:
  *
  *       Parameter  Datatype           Input/Output/Both
  *       sel        HTMLSelectElement  IN/OUT
  *       text       string             IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function option(sel, text) {
    var o = document.createElement('option');
    o.value = text;
    o.textContent = text;
    sel.appendChild(o);
    return o;
  }
  /*
  * Function: choose
  *
  * Description: Makes the list sel show value, the value of the place the cursor
  *              is at. One that is not among its choices - a size of 13, a font
  *              the server does not have - is added to them; none at all (a
  *              selection of several, said as an empty value or 0) shows as an
  *              empty field. Nothing while the list has the focus - its user is
  *              choosing -, where the page has no such list, or where the server
  *              said nothing about the value (undefined).
  *
  * Parameters:
  *
  *       Parameter  Datatype                   Input/Output/Both
  *       sel        HTMLSelectElement or null  IN/OUT
  *       value      string or undefined        IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function choose(sel, value) {
    var i;
    if (!sel || document.activeElement === sel) return;
    if (value === undefined) return;
    if (!value || value === '0') { sel.selectedIndex = -1; return; }
    for (i = 0; i < sel.options.length; i++)
      if (sel.options[i].value === value) { sel.selectedIndex = i; return; }
    option(sel, value).selected = true;
  }
  /*
  * Function: showStates
  *
  * Description: Shows what the server said about the commands (st) on the ribbon
  *              and in the status bar: which buttons are on (data-state) and
  *              which can be used (data-able) - Cut and Copy by whether there is
  *              a selection, which the page knows at once -, the font, the size
  *              and the style at the cursor, the page of the cursor and the words
  *              of a text, and of a spreadsheet how many rows and columns are
  *              selected and, as Excel has it, the average and the sum of the
  *              numbers among them. A state the server did not name stays as it
  *              is shown.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sets the controls of the ribbon and the texts of the status bar.
  *               Looks after a merge that was asked for (checkMerge).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showStates() {
    var els = ribbon.querySelectorAll('[data-state],[data-able]'), i, el, n;
    for (i = 0; i < els.length; i++) {
      el = els[i];
      n = el.getAttribute('data-state');
      if (n && st[n] !== undefined) el.setAttribute('aria-pressed', st[n] === 'true' ? 'true' : 'false');
      /* to cut and to copy there has to be a selection, which the page
       * knows at once; whether a change can be undone, LibreOffice says */
      n = el.getAttribute('data-able');
      if (n === 'Cut' || n === 'Copy') el.disabled = !hasSel();
      else if (n && st[n] !== undefined) el.disabled = st[n] === 'disabled';
    }
    choose($('f-name'), st.CharFontName);
    choose($('f-size'), st.FontHeight);
    choose($('f-style'), st.StyleApply);
    /* the page of the cursor - a reading view has none that moves, and
     * shows the page in the window (showPage) */
    if (!READ && !DECK && $('s-page') && st.StatePageNumber !== undefined) $('s-page').textContent = st.StatePageNumber;
    if ($('s-words') && st.StateWordCount !== undefined) $('s-words').textContent = st.StateWordCount;
    /* a spreadsheet's status bar: how many rows and columns are selected
     * and, as Excel has it, the average and the sum of the numbers among
     * them - when there are several cells and numbers in them.
     * LibreOffice says "Average: 28; Sum: 84", and "Average: ; Sum: 0"
     * where there are none. */
    if ($('s-count')) $('s-count').textContent = sel.length && st.RowColSelCount ? st.RowColSelCount : '';
    if ($('s-sum')) $('s-sum').textContent = sel.length && /^Average: [^;]/.test(st.StateTableCell || '')
      ? st.StateTableCell.replace(/; /g, '\u2003') : '';
    checkMerge();
  }
  /*
  * Function: paint
  *
  * Description: Gives el the colour rgb (six hexadecimal digits) as its
  *              background: the bar below a colour button that shows the colour
  *              it applies. Nothing where the page has no such element.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       el         Element or null  IN/OUT
  *       rgb        string           IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function paint(el, rgb) { if (el) el.style.backgroundColor = '#' + rgb; }
  /*
  * Function: closePal
  *
  * Description: Closes the list that is open below a button - a palette or a
  *              menu, they share one element (pal) - and marks its button as
  *              closed. Nothing where none is open.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes pal.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function closePal() {
    var b;
    if (!pal || pal.hidden) return;
    pal.hidden = true;
    b = ribbon.querySelector('.drop[aria-expanded=true]');
    if (b) b.setAttribute('aria-expanded', 'false');
  }
  /*
  * Function: openPal
  *
  * Description: Opens the palette which below its button btn: 'color' the colours
  *              for letters, 'mark' those for highlighting, 'fill' and 'back'
  *              both for cells and for a slide's background. Each colour is a
  *              button that names it; before them stands the choice of none
  *              ("Automatic", "No highlight", "No fill") - not for a slide's
  *              background, which is always a colour. The palette is placed below
  *              the button, within the window.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       btn        Element   IN/OUT
  *       which      string    IN
  *
  * Side effects: Changes pal.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function openPal(btn, which) {
    var list = which === 'mark' ? MARKS : which === 'fill' || which === 'back' ? MARKS.concat(COLORS) : COLORS, i, b, r, none;
    pal.className = 'pal';
    while (pal.firstChild) pal.removeChild(pal.firstChild);
    /* a slide's background is always a colour (0.54.0): no "none" */
    if (which !== 'back') {
      none = document.createElement('button');
      none.type = 'button';
      none.className = 'none';
      none.textContent = which === 'mark' ? T('js.no_highlight') : which === 'fill' ? T('js.no_fill') : T('js.automatic');
      none.setAttribute('data-rgb', '-1');
      pal.appendChild(none);
    }
    for (i = 0; i < list.length; i++) {
      b = document.createElement('button');
      b.type = 'button';
      b.title = '#' + list[i];
      b.setAttribute('aria-label', T('js.color', '#' + list[i]));
      b.setAttribute('data-rgb', list[i]);
      b.style.backgroundColor = '#' + list[i];
      pal.appendChild(b);
    }
    pal.setAttribute('data-for', which);
    pal.hidden = false;
    r = btn.getBoundingClientRect();
    pal.style.top = (r.bottom + 2) + 'px';
    pal.style.left = Math.max(4, Math.min(r.left - 40, window.innerWidth - pal.offsetWidth - 4)) + 'px';
    btn.setAttribute('aria-expanded', 'true');
  }
  /*
  * Function: setColor
  *
  * Description: Applies the colour rgb (six hexadecimal digits, or -1 for none)
  *              as which says: 'color' to the letters, 'mark' behind them, 'fill'
  *              to the cells, 'back' to the slide. A colour goes to the server as
  *              the number LibreOffice counts it by. It becomes the colour its
  *              button applies from then on, and the button shows it - none does
  *              not, and a slide's background has no such button.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       which      string    IN
  *       rgb        string    IN
  *
  * Side effects: Changes lastColor, lastFill and lastMark.
  *               Sends a line of input (arg).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function setColor(which, rgb) {
    /* a colour goes as the number LibreOffice counts it by; -1: none. The
     * cells of a spreadsheet are filled (6), the letters of a text
     * highlighted (4). */
    if (which === 'back') { arg(18, String(parseInt(rgb, 16))); return; }
    arg(which === 'mark' ? 4 : which === 'fill' ? 6 : 3, rgb === '-1' ? '-1' : String(parseInt(rgb, 16)));
    if (rgb !== '-1') {
      if (which === 'mark') { lastMark = rgb; paint($('c-mark'), rgb); }
      else if (which === 'fill') { lastFill = rgb; paint($('c-fill'), rgb); }
      else { lastColor = rgb; paint($('c-color'), rgb); }
    }
  }
  if (pal) pal.addEventListener('click', function (e) {
    var rgb = e.target.getAttribute && e.target.getAttribute('data-rgb');
    /* a presentation's menu (deckMenu) */
    if (e.target.getAttribute && e.target.getAttribute('data-pick')) {
      if (!e.target.disabled) deckPick(e.target.getAttribute('data-pick'));
      closePal();
      back();
      return;
    }
    /* a menu's entry (sheetMenu) */
    if (e.target.getAttribute && e.target.getAttribute('data-act')) {
      if (!e.target.disabled) menuAct(e.target.getAttribute('data-act'));
      return;
    }
    if (!rgb) return;
    setColor(pal.getAttribute('data-for'), rgb);
    closePal();
    back();
  });
  /*
  * Function: fitRibbon
  *
  * Description: Shows the button at the end of the row of commands where there is
  *              something for it to open. The row is one line that scrolls
  *              sideways where the window is narrower than it; the button opens
  *              it into as many lines as it needs, and stays while the row is
  *              open, to close it.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Shows or hides the button.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fitRibbon() {
    var row = $('p-home'), more = $('b-more'), wrapped;
    if (!row || !more || row.hidden) return;
    wrapped = row.classList.contains('wrap');
    more.hidden = true;
    if (wrapped || row.scrollWidth > row.clientWidth + 1) more.hidden = false;
  }
  /*
  * Function: act
  *
  * Description: Does what a control's data-do names (what) - what is no command
  *              of LibreOffice's but the page's own: save, the clipboard, a
  *              colour applied again, Print, the zoom, a presentation's own
  *              (deckAct), and the opening of the row of commands (el is that
  *              button). An unknown name does nothing.
  *
  *              The number in the status bar (zoomflip) goes between 100 % and
  *              the width of the window - for a slide between 100 % and the slide
  *              fitted to the window, which is what it is to begin with.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       what       string    IN
  *       el         Element   IN/OUT
  *
  * Side effects: Changes zoomMode.
  *               As the action: sends requests, applies a zoom, opens the row of
  *               commands.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function act(what, el) {
    var row;
    if (what === 'save') save();
    else if (what === 'paste') pasteButton();
    else if (what === 'copy') { if (READ) copyButton(); else copyLater(false, false); }
    else if (what === 'selectall') uno('.uno:SelectAll');
    else if (what === 'cut') copyLater(true, false);
    else if (what === 'color') setColor('color', lastColor);
    else if (what === 'mark') setColor('mark', lastMark);
    else if (what === 'fill') setColor('fill', lastFill);
    else if (what === 'print') printPdf();
    else if (what === 'zoomin') stepZoom(true);
    else if (what === 'zoomout') stepZoom(false);
    else if (what === 'zoom100') { zoomMode = 'set'; applyZoom(1, false); }
    else if (what === 'fit') { zoomMode = 'fit'; applyZoom(fitZoom(), !DECK); }
    else if (what === 'zoomflip') {
      /* the number in the status bar: between the width of the window and
       * 100 % - a slide fitted to the window (which it is to begin with,
       * "auto") and 100 % */
      if (DECK ? zoomMode !== 'set' : zoomMode === 'fit') { zoomMode = 'set'; applyZoom(1, false); }
      else { zoomMode = 'fit'; applyZoom(fitZoom(), !DECK); }
    }
    else if (DECK && deckAct(what)) { /* a presentation's own command: deckAct has done it */ }
    else if (what === 'more') {
      row = $('p-home');
      el.setAttribute('aria-expanded', row.classList.toggle('wrap') ? 'true' : 'false');
      fitRibbon();
    }
  }
  /*
  * Function: control
  *
  * Description: A click in the ribbon or the bar: finds the button it was on and
  *              does what is written on it (editor.html) - data-pal and data-menu
  *              open the list below it, or close it where it is open; data-ins,
  *              data-anim and data-uno send their command; data-do goes to act; a
  *              tab shows its row of commands. The formula bar's text is taken
  *              first (flushFx), so that a command applies to what was typed, and
  *              the keyboard goes back to the document.
  *
  *              The sheets' tabs and "+" stand in the status bar too and have
  *              their own listeners: they are passed over. A merge of cells that
  *              is asked for is noted (mergeAsked) for checkMerge. Nothing after
  *              the end, except that the tabs of the ribbon still work.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       e          MouseEvent  IN
  *
  * Side effects: Changes mergeAsked.
  *               Sends lines of input. Opens and closes lists. Moves the focus
  *               (back).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function control(e) {
    var el = e.target.closest ? e.target.closest('button') : null, what;
    if (!el || el.disabled) return;
    /* the sheets' tabs and "+" are in the status bar too, and have their
     * own (a workbook's sheets, below): a tab of the ribbon is the ribbon's */
    if (el.id === 'b-addsheet' || (tabsEl && tabsEl.contains(el))) return;
    if (el.getAttribute('role') === 'tab') { if (ribbon.contains(el)) showTab(el); return; }
    if (ended) return;
    what = el.getAttribute('data-pal');
    if (what) {
      if (!pal.hidden && pal.getAttribute('data-for') === what) closePal(); else { closePal(); openPal(el, what); }
      return;
    }
    what = el.getAttribute('data-menu');
    if (what) {
      if (!pal.hidden && pal.getAttribute('data-for') === what) closePal(); else { closePal(); deckMenu(el, what); }
      return;
    }
    closePal();
    flushFx();
    what = el.getAttribute('data-ins');
    if (what) arg(14, what);
    what = el.getAttribute('data-anim');
    if (what) arg(31, what);
    what = el.getAttribute('data-uno');
    if (what) uno(what);
    if (what === '.uno:ToggleMergeCells' && st.ToggleMergeCells === 'false') mergeAsked = Date.now();
    what = el.getAttribute('data-do');
    if (what) act(what, el);
    back();
  }
  /*
  * Function: showTab
  *
  * Description: Shows the row of commands of the ribbon's tab tab and hides the
  *              others; closes a list that is open.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       tab        Element   IN
  *
  * Side effects: Marks the tabs and shows their rows. Fits the ribbon
  *               (fitRibbon).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showTab(tab) {
    var tabs = ribbon.querySelectorAll('[role=tab]'), i, p;
    closePal();
    for (i = 0; i < tabs.length; i++) {
      p = $(tabs[i].getAttribute('aria-controls'));
      tabs[i].setAttribute('aria-selected', tabs[i] === tab ? 'true' : 'false');
      if (p) p.hidden = tabs[i] !== tab;
    }
    fitRibbon();
  }
  ribbon.addEventListener('click', control);
  if ($('bar')) $('bar').addEventListener('click', control);
  if ($('b-save')) $('b-save').addEventListener('click', function () { save(); back(); });
  /*
  * Function: keepFocus
  *
  * Description: A press on a button must not take the keyboard away from the
  *              text: the browser's own answer to the press, which moves the
  *              focus, is prevented. The click still comes.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       e          MouseEvent  IN/OUT
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function keepFocus(e) { if (e.target.closest && e.target.closest('button')) e.preventDefault(); }
  ribbon.addEventListener('mousedown', keepFocus);
  if ($('bar')) $('bar').addEventListener('mousedown', keepFocus);
  if (pal) pal.addEventListener('mousedown', keepFocus);
  document.addEventListener('mousedown', function (e) {
    if (pal && !pal.hidden && !pal.contains(e.target) && !(e.target.closest && e.target.closest('.drop'))) closePal();
  });
  /* a menu or a palette is left with Escape where the keyboard is in it */
  if (pal) pal.addEventListener('keydown', function (e) { if (e.key === 'Escape') { e.preventDefault(); closePal(); back(); } });
  /*
  * Function: listen
  *
  * Description: Makes the list with the id id send its choice as the command what
  *              (1 font, 2 size, 5 paragraph style), and give the keyboard back
  *              to the document. Nothing where the page has no such list.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       id         string    IN
  *       what       number    IN
  *
  * Side effects: Adds a listener to the list.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function listen(id, what) {
    var el = $(id);
    if (el) el.addEventListener('change', function () {
      if (el.value && !ended) arg(what, el.value);
      back();
    });
  }
  listen('f-name', 1);
  listen('f-size', 2);
  listen('f-style', 5);
  (function () {
    var i, el = $('f-size');
    for (i = 0; el && i < SIZES.length; i++) option(el, SIZES[i]);
    if (el) el.selectedIndex = -1;
    paint($('c-color'), lastColor);
    paint($('c-mark'), lastMark);
    paint($('c-fill'), lastFill);
    if ($('about')) $('about').textContent = document.body.dataset.product || '';
  })();
  /*
  * Function: lists
  *
  * Description: Fetches the fonts the server has and the paragraph styles of the
  *              document (GET lists) and fills the two lists of the ribbon with
  *              them; then shows the states again, so that the lists show the
  *              font and the style at the cursor. A page without the lists, and
  *              an answer that does not come, change nothing.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sends the request.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function lists() {
    get('lists').then(function (r) { return r && r.ok ? r.json() : null; }).then(function (j) {
      var i, el;
      if (!j) return;
      el = $('f-name');
      for (i = 0; el && j.fonts && i < j.fonts.length; i++) option(el, j.fonts[i]);
      if (el) el.selectedIndex = -1;
      el = $('f-style');
      for (i = 0; el && j.styles && i < j.styles.length; i++) option(el, j.styles[i]);
      if (el) el.selectedIndex = -1;
      showStates();
    }).catch(function () {});
  }

  /* ---- a spreadsheet: headers, formula bar, name box ------------------ */
  /* The headers of the columns and the rows are drawn by the page, beside
   * the tiles, from what LibreOffice says about the area in the window:
   * which columns and rows are there, their labels and where each ends
   * (client(); wframe.h, WF_CLIENT). The answer is in pixels of the tiles
   * at the zoom it was asked for, and is kept in twips, so that it can be
   * drawn at another zoom until the next answer has come. The same request
   * tells LibreOffice the zoom of this page's tiles - what it reports this
   * view's cursors at - and the area in the window, by which Page Up and
   * Page Down move. It is made when the window shows another part of the
   * sheet, after a zoom, and after a change, a moment after the last of
   * these: never more than one at a time. */
  var hdr = null;         /* {c, r}: the columns and rows in the window, each
                           * {first, list: [{label, from, to}]} in twips;
                           * null: not known (yet, or for this sheet)        */
  var clientTimer = 0;    /* the timer of the next request (clientSoon)      */
  var clientBusy = false; /* a request is underway                           */
  var clientAgain = false; /* another one is wanted when it has ended        */
  /*
  * Function: clientSoon
  *
  * Description: Asks for a spreadsheet's headers a moment (80 ms) after the last
  *              call: the window shows another part of the sheet while it
  *              scrolls, and one request for where it comes to rest is enough.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes clientTimer.
  *               Starts the timer of client, in place of the one before.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function clientSoon() {
    if (!SHEET || ended) return;
    clearTimeout(clientTimer);
    clientTimer = setTimeout(client, 80);
  }
  /*
  * Function: hdrList
  *
  * Description: A header list as the server sends it - [first, start, label, end,
  *              label, end, ...], the places in pixels of tiles of tw twips - as
  *              {first, list: [{label, from, to}]} with the places in twips, so
  *              that it can be drawn at another zoom until the next answer has
  *              come. Null where a is no such list.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       a          Array     IN
  *       tw         number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hdrList(a, tw) {
    var out = [], i, from, f = tw / TILE;
    if (!a || a.length < 2) return null;
    from = a[1] * f;
    for (i = 2; i + 1 < a.length; i += 2) {
      out.push({label: String(a[i]), from: from, to: a[i + 1] * f});
      from = a[i + 1] * f;
    }
    return {first: a[0], list: out};
  }
  /*
  * Function: client
  *
  * Description: Tells LibreOffice the zoom of this page's tiles - what it reports
  *              this view's cursors at - and the area in the window, by which
  *              Page Up and Page Down move (POST client; wframe.h, WF_CLIENT),
  *              and takes the answer: the columns and rows of that area, their
  *              labels and where each ends, from which the page draws the
  *              headers.
  *
  *              Never more than one request at a time: a call while one is
  *              underway is remembered and made when the answer is in. The answer
  *              is for the zoom it was asked at (tw), whatever the zoom is by
  *              then.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes clientAgain, clientBusy, clientTimer and hdr.
  *               Sends the request. With the answer: fits the row headers and
  *               paints (fitRowHeaders, needDraw).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function client() {
    var tw = tileTw;
    clientTimer = 0;
    if (!SHEET || !docW || ended) return;
    if (clientBusy) { clientAgain = true; return; }
    clientBusy = true;
    post('client?tpx=' + TILE + '&ttw=' + tw +
         '&x=' + Math.max(0, Math.floor(paper.scrollLeft * S / ppt)) + '&y=' + Math.max(0, Math.floor(paper.scrollTop * S / ppt)) +
         '&w=' + Math.max(1, Math.ceil(paper.clientWidth * S / ppt)) + '&h=' + Math.max(1, Math.ceil(paper.clientHeight * S / ppt)))
      .then(function (r) { return r && r.ok ? r.json() : null; })
      .then(function (j) {
        var c, r;
        if (!j) return;
        c = hdrList(j.c, tw);
        r = hdrList(j.r, tw);
        if (c && r) { hdr = {c: c, r: r}; fitRowHeaders(); needDraw(); }
      })
      .catch(function () {})
      .then(function () {
        clientBusy = false;
        if (clientAgain) { clientAgain = false; client(); }
      });
  }
  /* the row headers as wide as the longest row number in sight needs */
  var rowHdrW = 0;
  /*
  * Function: fitRowHeaders
  *
  * Description: Makes the row headers as wide as the longest row number in sight
  *              needs - 32 pixels at least - by the grid's columns; nothing where
  *              the width is the one it has.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes grid and rowHdrW.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fitRowHeaders() {
    var i, n = 1, w;
    if (!hdr || !grid) return;
    for (i = 0; i < hdr.r.list.length; i++) n = Math.max(n, hdr.r.list[i].label.length);
    w = Math.max(32, 10 + 8 * n);
    if (w !== rowHdrW) { rowHdrW = w; grid.style.gridTemplateColumns = w + 'px 1fr'; }
  }
  /*
  * Function: hdrMarked
  *
  * Description: Which headers are to be drawn as selected: the stretch of the
  *              columns (cols) or of the rows that the selection - or the cell
  *              cursor - covers, as [from, to) in twips; null where there is
  *              neither.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cols       boolean   IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hdrMarked(cols) {
    var r = selBox() || cell;
    if (!r) return null;
    return cols ? [r.x, r.x + r.w] : [r.y, r.y + r.h];
  }
  /*
  * Function: paintHeader
  *
  * Description: Paints the header of the columns (cols) or of the rows onto its
  *              canvas c, from what the server said about the area in the window
  *              (hdr): each label in the middle of its column or row, a line
  *              where it ends, and the ones the selection covers in the colour of
  *              the brand. The places are the sheet's twips at the zoom shown,
  *              moved by the window's scroll, so the header stays beside its
  *              cells between two answers. A column or row that is hidden is
  *              passed over; a label is left out where it has no room.
  *
  *              The canvas has a pixel for every pixel of the screen, as the
  *              document's has. Nothing where the page has no such canvas; an
  *              empty header where the headers are not known yet.
  *
  * Parameters:
  *
  *       Parameter  Datatype                   Input/Output/Both
  *       c          HTMLCanvasElement or null  IN/OUT
  *       cols       boolean                    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function paintHeader(c, cols) {
    var g, w, h, list, mark, i, e, a, b, off, x, mid;
    if (!c) return;
    w = Math.max(1, Math.round(c.clientWidth * S));
    h = Math.max(1, Math.round(c.clientHeight * S));
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
    g = c.getContext('2d');
    g.fillStyle = '#f3f2f1';
    g.fillRect(0, 0, w, h);
    g.fillStyle = '#c8c6c4';
    if (cols) g.fillRect(0, h - S, w, S); else g.fillRect(w - S, 0, S, h);
    if (!hdr) return;
    list = (cols ? hdr.c : hdr.r).list;
    mark = hdrMarked(cols);
    /* where the sheet's twips are on this canvas: the window's scroll */
    off = (cols ? paper.scrollLeft : paper.scrollTop) * S;
    g.font = (11 * S) + 'px "Segoe UI", system-ui, sans-serif';
    g.textAlign = 'center';
    g.textBaseline = 'middle';
    for (i = 0; i < list.length; i++) {
      e = list[i];
      if (e.to <= e.from) continue;                 /* hidden */
      a = Math.round(e.from * ppt) - off;
      b = Math.round(e.to * ppt) - off;
      if (b < 0 || a > (cols ? w : h)) continue;
      if (mark && e.from < mark[1] && e.to > mark[0]) {
        g.fillStyle = '#cce8ea';
        if (cols) g.fillRect(a, 0, b - a, h - S); else g.fillRect(0, a, w - S, b - a);
        g.fillStyle = '#006d75';
        if (cols) g.fillRect(a, h - 2 * S, b - a, 2 * S); else g.fillRect(w - 2 * S, a, 2 * S, b - a);
      }
      g.fillStyle = '#d2d0ce';
      if (cols) g.fillRect(b - S, 0, S, h); else g.fillRect(0, b - S, w, S);
      x = cols ? (a + b) / 2 : w / 2;
      mid = cols ? h / 2 : (a + b) / 2;
      g.fillStyle = mark && e.from < mark[1] && e.to > mark[0] ? '#006d75' : '#323130';
      if (b - a > 6 * S) g.fillText(e.label, x, mid);
    }
  }
  /*
  * Function: drawHeaders
  *
  * Description: Paints both headers of a spreadsheet, the columns' and the rows'
  *              (paintHeader).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes colhdr and rowhdr.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function drawHeaders() {
    paintHeader(colhdr, true);
    paintHeader(rowhdr, false);
  }
  /*
  * Function: hdrAt
  *
  * Description: The entry of a header list at the place t (twips): the column or
  *              the row there, null where the list does not reach or is not
  *              known.
  *
  * Parameters:
  *
  *       Parameter  Datatype                                     Input/Output/Both
  *       list       Array of object ({label, from, to}) or null  IN
  *       t          number                                       IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hdrAt(list, t) {
    var i;
    for (i = 0; list && i < list.length; i++)
      if (t >= list[i].from && t < list[i].to) return list[i];
    return null;
  }
  /*
  * Function: headerPress
  *
  * Description: A press on a header selects its column (cols) or row. LibreOffice
  *              has no click for headers it does not draw, so the cell of that
  *              column in the cursor's row (of that row in the cursor's column)
  *              is clicked, and then the column or row is selected by its
  *              command. (The corner between the headers selects all; that is a
  *              listener of its own.)
  *
  *              A reading view clicks nothing: it goes to that cell by its name
  *              (goCells) and selects from there. The formula bar's text is taken
  *              first (flushFx). Nothing after the end, before the headers are
  *              known, for another button than the left, or where no header is
  *              under the mouse.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       e          MouseEvent  IN/OUT
  *       cols       boolean     IN
  *
  * Side effects: Changes anchor.
  *               Sends lines of input (mouse or goCells, uno). Moves the focus
  *               (back).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function headerPress(e, cols) {
    var b, t, hit, p;
    if (ended || !hdr || e.button !== 0) return;
    e.preventDefault();
    flushFx();
    b = (cols ? colhdr : rowhdr).getBoundingClientRect();
    t = cols ? (e.clientX - b.left + paper.scrollLeft) * S / ppt : (e.clientY - b.top + paper.scrollTop) * S / ppt;
    hit = hdrAt(cols ? hdr.c.list : hdr.r.list, t);
    if (!hit) return;
    p = cols ? {x: Math.round(hit.from + 1), y: cell ? cell.y + 1 : Math.round(paper.scrollTop * S / ppt) + 1}
             : {x: cell ? cell.x + 1 : Math.round(paper.scrollLeft * S / ppt) + 1, y: Math.round(hit.from + 1)};
    if (READ) {
      /* a reading view clicks nothing: it goes to that cell by its name */
      p = cellAt(p);
      if (p) { anchor = p; goCells(p, null); }
      else return;
    } else {
      mouse(0, p, 1, 1, false);
      mouse(1, p, 1, 1, false);
    }
    uno(cols ? '.uno:SelectColumn' : '.uno:SelectRow');
    back();
  }
  if (SHEET) {
    if (colhdr) colhdr.addEventListener('mousedown', function (e) { headerPress(e, true); });
    if (rowhdr) rowhdr.addEventListener('mousedown', function (e) { headerPress(e, false); });
    if ($('corner')) $('corner').addEventListener('mousedown', function (e) {
      if (ended || e.button !== 0) return;
      e.preventDefault();
      flushFx();
      uno('.uno:SelectAll');
      back();
    });
  }

  /* The name box shows where the cell cursor is ("B7", "A1:C4") and takes
   * a cell or a range to go to. The formula bar shows the cell's content -
   * the formula, not what it comes to - and changes it: what is typed into
   * it goes to the cell when Return or Tab is pressed, or when the bar is
   * left otherwise (another cell clicked, a command of the ribbon); Escape
   * leaves the cell as it was. While it is being typed into, what the
   * server says about the cell does not overwrite it.
   *
   * A cell that is being edited in the grid is taken over: the bar starts
   * from the content as it stands, and the editing in the grid is
   * cancelled when the bar's text goes to the cell. Content the bar cannot
   * give back as it is (fxro: longer than shown, or with line breaks) is
   * shown and not changed there. */
  var FX_MAX = 8192;      /* bytes of UTF-8 the server takes for a cell      */
  var fxEditing = false;  /* the bar is being typed into                     */
  var fxOrig = '';        /* what it held when it was entered                */
  var fxWasInCell = false; /* the cell was being edited in the grid then     */
  var ADDR = /^[A-Za-z]{1,3}[1-9][0-9]{0,6}(:[A-Za-z]{1,3}[1-9][0-9]{0,6})?$/;
  /*
  * Function: showCell
  *
  * Description: Takes what the server says about the cell at the cursor - its
  *              address a ("B7", "A1:C4"), its content f (the formula, not what
  *              it comes to) and whether the formula bar may change it (ro: the
  *              content is longer than shown, or has a line break) - and shows it
  *              in the name box and the formula bar. A field that is being typed
  *              into is not overwritten: the name box while it has the focus, the
  *              bar while it is edited. A reading view's bar takes nothing.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       a          string    IN
  *       f          string    IN
  *       ro         boolean   IN
  *
  * Side effects: Changes addr, fxEl, fxRO, fxText and nameEl.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showCell(a, f, ro) {
    addr = a;
    fxText = f;
    fxRO = ro;
    if (nameEl && document.activeElement !== nameEl) nameEl.value = a;
    if (fxEl && !fxEditing) { fxEl.value = f; fxEl.readOnly = READ || ro; }
  }
  /*
  * Function: commitFx
  *
  * Description: What was typed into the formula bar goes to the cell; move is the
  *              key that goes on afterwards (Return or Tab, with Shift where it
  *              was held), or 0. Nothing where the bar is not being edited.
  *
  *              The text goes only if it changed, or if the cell was being edited
  *              in the grid when the bar was entered - that editing is cancelled
  *              first, and the bar's text takes its place. An empty text deletes
  *              the content. Control characters become blanks; a text longer than
  *              FX_MAX bytes of UTF-8 is not sent, and the user is told. Content
  *              the bar cannot give back as it is (fxRO) is never sent.
  *              Afterwards the bar shows what the server last said the cell
  *              holds, until the answer brings the new content.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       move       number    IN
  *
  * Side effects: Changes fxEditing and fxEl.
  *               Sends lines of input (key, arg). Says that the text is too long
  *               (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function commitFx(move) {
    var t;
    if (!fxEditing) return;
    fxEditing = false;
    t = fxEl.value.replace(/[\u0000-\u001f\u007f]/g, ' ');
    if (!fxRO && !ended && (t !== fxOrig || fxWasInCell)) {
      if (new TextEncoder().encode(t).length > FX_MAX) {
        hint(T('js.fx_too_long'));
      } else {
        if (fxWasInCell) key(KEY.Escape);
        if (t) arg(7, t); else key(KEY.Delete);
      }
    }
    if (move && !ended) key(move);
    fxEl.value = fxText;
  }
  /*
  * Function: flushFx
  *
  * Description: The formula bar is left without Return - another cell is clicked,
  *              a command of the ribbon is used: what was typed goes to the cell
  *              all the same, as in Excel, before whatever left the bar reaches
  *              the document.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function flushFx() { if (fxEditing) commitFx(0); }
  /* a reading view's formula bar shows the content and takes nothing:
   * it can be selected and copied from, and Return or Escape go back to
   * the sheet */
  if (fxEl && READ) {
    fxEl.addEventListener('keydown', function (e) {
      if (e.key === 'Enter' || e.key === 'Escape') { e.preventDefault(); back(); }
    });
  }
  if (fxEl && !READ) {
    fxEl.addEventListener('focus', function () {
      if (ended) return;
      fxEditing = true;
      fxOrig = fxEl.value;
      fxWasInCell = inCell();
      if (fxRO) hint(T('js.fx_cell_only'));
    });
    fxEl.addEventListener('keydown', function (e) {
      if (e.key === 'Enter' || e.key === 'Tab') {
        e.preventDefault();
        commitFx(KEY[e.key] | (e.shiftKey ? SHIFT : 0));
        back();
      } else if (e.key === 'Escape') {
        e.preventDefault();
        fxEditing = false;
        fxEl.value = fxText;
        back();
      }
    });
    fxEl.addEventListener('blur', flushFx);
  }
  if (nameEl) {
    nameEl.addEventListener('focus', function () { nameEl.select(); });
    nameEl.addEventListener('keydown', function (e) {
      var a = nameEl.value.trim();
      if (e.key === 'Enter') {
        e.preventDefault();
        /* (a reading view's window goes there too: readFollow) */
        if (ADDR.test(a)) { flushFx(); readFollow = READ; arg(8, a.toUpperCase()); back(); }
        else hint(T('js.name_box'));
      } else if (e.key === 'Escape') {
        e.preventDefault();
        nameEl.value = addr;
        back();
      }
    });
    nameEl.addEventListener('blur', function () { nameEl.value = addr; });
  }
  /* "Merge and centre" merges nothing where a cell but the first has
   * content: LibreOffice would ask whether to keep it, and the question
   * is never shown (wframe.c). The user is told when the cells are still
   * not merged a moment later. */
  var mergeAsked = 0;
  /*
  * Function: checkMerge
  *
  * Description: Tells the user when "Merge and centre" has merged nothing: where
  *              a cell but the first has content LibreOffice would ask whether to
  *              keep it, and that question is never shown (wframe.c). A merge
  *              that was asked for (mergeAsked) and is still not in effect a
  *              second and a half later is said; one that is in effect is
  *              forgotten. Called with every state of the view and twice a
  *              second.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes mergeAsked.
  *               Says so in the status line (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function checkMerge() {
    if (!mergeAsked) return;
    if (st.ToggleMergeCells === 'true') { mergeAsked = 0; return; }
    if (Date.now() - mergeAsked > 1500) {
      mergeAsked = 0;
      hint(T('js.merge_content'));
    }
  }
  if (SHEET) setInterval(checkMerge, 500);

  /* ---- a workbook's sheets -------------------------------------------- */
  /* The tabs of the sheets that are not hidden, in the status bar, as the
   * server says with the state of the view (sync: part, sheets). A click
   * goes to a sheet; a double click renames it, in the tab; its menu (the
   * right button, or a long press on a touch screen) adds a sheet after
   * it, renames it, deletes it - after a question, and not the last one
   * shown; "+" adds a sheet after the one shown. A sheet is named to the
   * server by its place and its name together (wframe.h): with others
   * editing, a place alone may be another sheet's by the time it arrives.
   * Ctrl+Page Down and Page Up go to the next and the previous sheet, as
   * LibreOffice does with them.
   *
   * Another sheet is another picture: the tiles and the headers are the
   * old one's, and the size of the grid is. They are let go, and the
   * window goes where it was on that sheet when it was last shown here -
   * LibreOffice keeps the cell cursor of every sheet, the page the
   * scrolling. */
  var part = -1;          /* the sheet this view shows; -1: not told yet     */
  var sheets = [];        /* the workbook's sheets: [name, hidden] each      */
  var sheetsKey = '';     /* part and sheets as last drawn, to know a change */
  var scrolls = {};       /* where the window was on a sheet, by its name:
                           * {l, t}                                          */
  var tabsEl = $('s-sheets'); /* the tabs' place in the status bar           */
  var renaming = -1;      /* the sheet whose tab is a field now; -1: none    */
  /*
  * Function: sheetRef
  *
  * Description: Sheet i as it is named to the server: its place and its name
  *              together (wframe.h). With others editing, a place alone may be
  *              another sheet's by the time it arrives.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       i          number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sheetRef(i) { return i + ':' + sheets[i][0]; }
  /*
  * Function: shownSheets
  *
  * Description: How many sheets of the workbook are not hidden.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function shownSheets() {
    var n = 0, i;
    for (i = 0; i < sheets.length; i++) if (!sheets[i][1]) n++;
    return n;
  }
  /*
  * Function: showSheets
  *
  * Description: Takes the workbook's sheets as the server says them with the
  *              state of the view: list, an entry [name, hidden] a sheet, and p,
  *              the place of the one this view shows. Draws the tabs, and where
  *              the sheet shown is another one lets go of what belongs to the old
  *              one (otherSheet). Nothing where both are what the page has.
  *
  *              Is the sheet shown another one? Not if it has the name it had -
  *              its place may have moved, as a sheet before it was added or
  *              deleted -, nor if it has another name at the same place among as
  *              many sheets: it was renamed, and keeps where its window was. The
  *              first answer after the opening only says which sheet the tiles
  *              already show.
  *
  *              Where the window was on the sheet that is left is kept by the
  *              sheet's name (scrolls): LibreOffice keeps the cell cursor of
  *              every sheet, the page the scrolling.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       p          number          IN
  *       list       Array of Array  IN
  *
  * Side effects: Changes part, scrolls, sheets and sheetsKey.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showSheets(p, list) {
    var key = p + '\n' + JSON.stringify(list), old = part >= 0 && sheets[part] ? sheets[part][0] : null, now, same;
    if (key === sheetsKey || !list[p]) return;
    sheetsKey = key;
    now = list[p][0];
    same = old === null || now === old || (p === part && list.length === sheets.length);
    if (!same) scrolls[old] = {l: paper.scrollLeft, t: paper.scrollTop};
    else if (old !== null && now !== old) scrolls[now] = scrolls[old];
    part = p;
    sheets = list;
    if (!same) otherSheet();
    drawTabs();
  }
  /*
  * Function: otherSheet
  *
  * Description: Another sheet is another picture: the tiles, the headers and the
  *              size of the grid are the old one's and are let go, and the window
  *              goes where it was on this sheet when it was last shown here - to
  *              the top left corner of one not shown before. The grid is grown as
  *              far as that place first, or the window could not go there.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes growH, growW, hdr and paper.
  *               Lays out, scrolls and paints (forgetTiles, layout, grow,
  *               needDraw). Sends the request for the headers (client).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function otherSheet() {
    var s = sheets[part] ? scrolls[sheets[part][0]] : null;
    forgetTiles();
    growW = growH = 0;
    hdr = null;
    layout();
    grow((s ? s.l : 0) * S / ppt + paper.clientWidth * S / ppt, (s ? s.t : 0) * S / ppt + paper.clientHeight * S / ppt);
    paper.scrollLeft = s ? s.l : 0;
    paper.scrollTop = s ? s.t : 0;
    client();
    needDraw();
  }
  /*
  * Function: drawTabs
  *
  * Description: Draws the tabs of the sheets that are not hidden into the status
  *              bar, the one shown marked and brought into sight. Nothing while a
  *              tab is being renamed - the field with the name stands in the
  *              tab's place - or where the page has no tabs.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes tabsEl.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function drawTabs() {
    var i, b, cur = null;
    if (!tabsEl || renaming >= 0) return;
    while (tabsEl.firstChild) tabsEl.removeChild(tabsEl.firstChild);
    for (i = 0; i < sheets.length; i++) {
      if (sheets[i][1]) continue;                        /* hidden */
      b = document.createElement('button');
      b.type = 'button';
      b.setAttribute('role', 'tab');
      b.setAttribute('aria-selected', i === part ? 'true' : 'false');
      b.setAttribute('data-i', String(i));
      b.title = sheets[i][0];
      b.textContent = sheets[i][0];
      tabsEl.appendChild(b);
      if (i === part) cur = b;
    }
    if (cur && cur.scrollIntoView) cur.scrollIntoView({block: 'nearest', inline: 'nearest'});
  }
  /*
  * Function: tabOf
  *
  * Description: The number of the sheet whose tab the event e happened on; -1
  *              where it was on none.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       e          Event     IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function tabOf(e) {
    var b = e.target.closest ? e.target.closest('button[data-i]') : null;
    return b ? parseInt(b.getAttribute('data-i'), 10) : -1;
  }
  /*
  * Function: goSheet
  *
  * Description: Goes to sheet i (WF_ARG_SHEET). The formula bar's text is taken
  *              first, for the sheet it was typed on. Nothing after the end, for
  *              a sheet there is not, or for the one shown.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       i          number    IN
  *
  * Side effects: Sends a line of input (arg).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function goSheet(i) {
    if (ended || i < 0 || !sheets[i] || i === part) return;
    flushFx();
    arg(9, sheetRef(i));
  }
  /* A sheet that does not come is said (from 0.30.650): on the first
   * Windows server "+" added none, and nobody was told. The worker tries
   * three ways, a moment each (lokworker.c, sheets_grew); the page waits
   * for that, and then looks. */
  var addWatch = 0;
  /*
  * Function: addSheet
  *
  * Description: Adds a sheet after sheet after (WF_ARG_SHEET_NEW); LibreOffice
  *              names it. A sheet that has not come seven seconds later is said
  *              (from 0.30.650): on the first Windows server "+" added none, and
  *              nobody was told. The worker tries three ways, a moment each
  *              (lokworker.c, sheets_grew); the page waits for that, and then
  *              looks.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       after      number    IN
  *
  * Side effects: Changes addWatch.
  *               Sends a line of input (arg). Starts the timer of the look, in
  *               place of the one before.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function addSheet(after) {
    var had = sheets.length;
    if (ended || after < 0 || !sheets[after]) return;
    flushFx();
    arg(10, sheetRef(after));
    clearTimeout(addWatch);
    addWatch = setTimeout(function () {
      if (!ended && sheets.length <= had) hint(T('js.sheet_not_added'));
    }, 7000);
  }
  /*
  * Function: nameOk
  *
  * Description: True if n can be a sheet's name by Excel's rules, which the
  *              server checks again: 1 to 31 characters, none of [ ] : * ? / \
  *              nor a control character, and no apostrophe at either end.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       n          string    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function nameOk(n) {
    return n.length > 0 && Array.from(n).length <= 31 && !/[\[\]:*?\/\\\u0000-\u001f\u007f]/.test(n) &&
           n.charAt(0) !== "'" && n.charAt(n.length - 1) !== "'";
  }
  /*
  * Function: renameTab
  *
  * Description: Renames sheet i in its tab: the tab gives way to a field with the
  *              name; Return or leaving the field renames the sheet, Escape does
  *              not. The page goes to the sheet first - the server renames the
  *              view's sheet (WF_ARG_SHEET_NAME). Nothing after the end or where
  *              the sheet has no tab.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       i          number    IN
  *
  * Side effects: Changes renaming and tabsEl.
  *               Replaces the tab by the field and gives it the focus. Adds the
  *               field's listeners.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function renameTab(i) {
    var b = tabsEl && tabsEl.querySelector('button[data-i="' + i + '"]'), f, done = false, was;
    if (ended || !b || !sheets[i]) return;
    goSheet(i);
    renaming = i;
    was = sheets[i][0];
    f = document.createElement('input');
    f.type = 'text';
    f.value = was;
    f.maxLength = 31;
    f.setAttribute('aria-label', T('js.sheet_name'));
    tabsEl.replaceChild(f, b);
    f.focus();
    f.select();
    /*
    * Function: finish
    *
    * Description: Ends the renaming, once: with keep and another name than before
    *              the sheet is renamed - or the user is told the rules where the
    *              name breaks them (nameOk). The tabs are drawn again, which puts
    *              the tab back in the field's place, and the keyboard goes back to
    *              the document. Leaving the field ends it too, and the field is
    *              left by being taken away: hence once.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       keep       boolean   IN
    *
    * Side effects: Changes done, renaming and sheetsKey.
    *               Sends a line of input (arg) or says the rules (hint). Draws the
    *               tabs (drawTabs) and moves the focus (back).
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function finish(keep) {
      var n = f.value.trim();
      if (done) return;
      done = true;
      renaming = -1;
      if (keep && n !== was) {
        if (nameOk(n)) arg(11, n);
        else hint(T('js.sheet_name_rule'));
      }
      sheetsKey = '';
      drawTabs();
      back();
    }
    f.addEventListener('keydown', function (e) {
      e.stopPropagation();
      if (e.key === 'Enter') { e.preventDefault(); finish(true); }
      else if (e.key === 'Escape') { e.preventDefault(); finish(false); }
    });
    f.addEventListener('blur', function () { finish(true); });
  }
  /* the menu of a tab, in the palette's place (closePal closes it) */
  var menuFor = -1;
  /*
  * Function: menuItem
  *
  * Description: Adds an entry to the menu that is being built in the palette's
  *              place: act is what it does (data-act, taken by menuAct), text
  *              what it says, off whether it cannot be chosen now, cls a class
  *              for it (a line above it).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       act        string    IN
  *       text       string    IN
  *       off        boolean   IN
  *       cls        string    IN
  *
  * Side effects: Changes pal.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function menuItem(act, text, off, cls) {
    var b = document.createElement('button');
    b.type = 'button';
    b.setAttribute('role', 'menuitem');
    b.setAttribute('data-act', act);
    b.textContent = text;
    if (off) b.disabled = true;
    if (cls) b.className = cls;
    pal.appendChild(b);
  }
  /*
  * Function: openMenu
  *
  * Description: Opens the menu of sheet i's tab above anchor (the tab), in the
  *              palette's place: a sheet inserted after it, renamed, deleted -
  *              which cannot be chosen for the last sheet shown. With ask it is
  *              the question before a sheet is deleted instead: its name, Delete
  *              and Cancel. The first entry gets the keyboard. Nothing after the
  *              end, where the page has no palette, or for a sheet there is not.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       anchor     Element   IN
  *       i          number    IN
  *       ask        boolean   IN
  *
  * Side effects: Changes menuFor and pal.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function openMenu(anchor, i, ask) {
    var r, p;
    if (ended || !pal || !sheets[i]) return;
    closePal();
    menuFor = i;
    pal.classList.add('menu');
    while (pal.firstChild) pal.removeChild(pal.firstChild);
    if (ask) {
      p = document.createElement('p');
      p.textContent = T('js.sheet_delete_ask', sheets[i][0]);
      pal.appendChild(p);
      menuItem('del', T('js.delete'), false, 'danger');
      menuItem('no', T('js.cancel'), false);
    } else {
      menuItem('new', T('js.sheet_insert'), false);
      menuItem('ren', T('js.rename'), false);
      menuItem('ask', T('js.delete'), shownSheets() < 2, 'danger');
    }
    pal.hidden = false;
    r = anchor.getBoundingClientRect();
    pal.style.left = Math.max(4, Math.min(r.left, window.innerWidth - pal.offsetWidth - 4)) + 'px';
    pal.style.top = Math.max(4, r.top - pal.offsetHeight - 4) + 'px';
    if (pal.querySelector('button')) pal.querySelector('button').focus();
  }
  /*
  * Function: menuAct
  *
  * Description: Does what was chosen in a tab's menu, for the sheet the menu was
  *              opened for (menuFor): 'new' adds a sheet after it, 'ren' renames
  *              it in its tab, 'ask' puts the question in the menu's place, 'del'
  *              - the answer to it - deletes the sheet (WF_ARG_SHEET_DEL), unless
  *              it is the last one shown by now; 'no' only closes. The keyboard
  *              goes back to the document, except into the field of a renaming.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       act        string    IN
  *
  * Side effects: Closes the menu. Sends a line of input.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function menuAct(act) {
    var i = menuFor, b;
    if (act === 'ask') {
      b = tabsEl && tabsEl.querySelector('button[data-i="' + i + '"]');
      openMenu(b || tabsEl, i, true);
      return;
    }
    closePal();
    if (act === 'new') addSheet(i);
    else if (act === 'ren') renameTab(i);
    else if (act === 'del' && sheets[i] && shownSheets() > 1) { flushFx(); arg(12, sheetRef(i)); }
    if (act !== 'ren') back();
  }
  if (tabsEl) {
    tabsEl.addEventListener('mousedown', function (e) { if (tabOf(e) >= 0 && renaming < 0) e.preventDefault(); });
    tabsEl.addEventListener('click', function (e) { var i = tabOf(e); if (i >= 0 && renaming < 0) { goSheet(i); back(); } });
    /* a reading view's tabs show a sheet, and that is all */
    tabsEl.addEventListener('dblclick', function (e) { var i = tabOf(e); if (i >= 0 && renaming < 0 && !READ) renameTab(i); });
    tabsEl.addEventListener('contextmenu', function (e) {
      var i = tabOf(e);
      e.preventDefault();
      if (i >= 0 && renaming < 0 && !READ) openMenu(e.target.closest('button'), i, false);
    });
  }
  if ($('b-addsheet')) {
    $('b-addsheet').addEventListener('mousedown', function (e) { e.preventDefault(); });
    $('b-addsheet').addEventListener('click', function () { addSheet(part); back(); });
  }

  /* ---- a presentation's slides --------------------------------------- */
  /* The slides beside the slide, as small pictures of them (web/deck.html,
   * #thumbs), as the server says with the state of the view (sync: part,
   * slides). A click on one goes to it - by its place and its name, as a
   * sheet is gone to: with others editing, a place alone may be another
   * slide's by the time it arrives (wframe.h, WF_ARG_SLIDE). The arrows of
   * the status bar go to the slide before and after it, as Page Up and
   * Page Down do (LibreOffice's keys); "New slide", "Duplicate slide" and
   * "Delete slide" of the ribbon are LibreOffice's commands, and the view
   * goes to the new slide, or to the one after the deleted one.
   *
   * A picture is all of its slide in one small tile, fetched as a tile is,
   * with the numbers of its bands: what has not changed does not travel.
   * It is fetched again when the server's count of changes for the slide
   * has moved (another editor's, or this page's own, typing on it), a
   * moment after the last move - typing moves it with every key - and when
   * the slides are others than they were (one was added, deleted, hidden):
   * then all of them, as their places have moved. One at a time, and only
   * while the slide in the window has all its tiles: the pictures wait
   * for what is worked on. */
  var slide = 0;          /* the slide this view shows, from 0              */
  var slides = [];        /* the slides: [name, hidden, count of changes]    */
  var slidesKey = '';     /* names and hidden marks the pictures were made
                           * for; '': to be made anew                        */
  var thumbs = [];        /* the pictures' records, by slide (buildThumbs)   */
  var thumbsEl = $('thumbs'); /* their place beside the slide                */
  var thumbOut = 0;       /* how many are asked for and not answered: 0 or 1 */
  var thumbTimer = 0;     /* the timer for one that waits; 0: none           */
  var THUMB_WAIT = 600;                   /* ms after a change of a slide     */
  /*
  * Function: thumbSize
  *
  * Description: The size of a slide's small picture: {w, h} in CSS pixels - 150
  *              wide, or 150 high for a slide higher than wide - and {cw, ch} in
  *              pixels of the screen. By the slides' own size, which is not the
  *              view's while the view shows a notes page.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function thumbSize() {
    var sw = slideW || docW, sh = slideH || docH, w = 150, h = Math.round(w * sh / sw);
    if (h > 150) { h = 150; w = Math.round(h * sw / sh); }
    return {w: w, h: h, cw: Math.max(1, Math.round(w * S)), ch: Math.max(1, Math.round(h * S))};
  }
  /*
  * Function: slideName
  *
  * Description: What slide i (from 0) is called to its user: "Slide 3", and for a
  *              hidden one that it is hidden.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       i          number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function slideName(i) { return T(slides[i][1] ? 'js.slide_hidden' : 'js.slide_n', i + 1); }
  /*
  * Function: showSlides
  *
  * Description: Takes the slides as the server says they are now: list, an entry
  *              [name, hidden, count of changes] a slide, and p, the one of this
  *              view. Nothing for a p that is no slide.
  *
  *              Other slides than before - one was added, deleted, hidden,
  *              renamed - make all the small pictures anew, as their places have
  *              moved (buildThumbs). The same slides with another count of
  *              changes for one of them have that picture fetched again, a moment
  *              (THUMB_WAIT) after the last change: typing moves the count with
  *              every key. Another slide in this view lets go of the tiles
  *              (otherSlide).
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       p          number          IN
  *       list       Array of Array  IN
  *
  * Side effects: Changes slide, slides, slidesKey and thumbs.
  *               Marks the pictures and the status bar (markThumbs). Sends
  *               requests (pumpThumbs).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A changed slide's picture is fetched again also after it was given up
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showSlides(p, list) {
    var key = JSON.stringify(list.map(function (x) { return [x[0], x[1]]; })), i, t, now = Date.now();
    if (!list[p]) return;
    slides = list;
    if (key !== slidesKey || thumbs.length !== list.length) {
      slidesKey = key;
      buildThumbs();
    } else {
      for (i = 0; i < thumbs.length; i++) {
        t = thumbs[i];
        if (t.chg !== list[i][2]) {
          /* (a picture the page had given up is tried again: the slide
           * is another one now, and so may the answer be) */
          t.chg = list[i][2];
          t.want++;
          t.tries = 0;
          t.after = now + THUMB_WAIT;
        }
      }
    }
    if (p !== slide) {
      slide = p;
      otherSlide();
    }
    markThumbs();
    pumpThumbs();
  }
  /*
  * Function: otherSlide
  *
  * Description: Another slide is in the window: the tiles are the old slide's and
  *              are let go, and the window is at the slide's top. The cursor, the
  *              selection and the frame are the view's, and come with the same
  *              answer.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes paper.
  *               Lays out and paints (forgetTiles, layout, needDraw).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function otherSlide() {
    forgetTiles();
    layout();
    paper.scrollTop = 0;
    needDraw();
  }
  /*
  * Function: buildThumbs
  *
  * Description: Makes the small pictures of all slides anew, empty: a button each
  *              with the slide's number and a canvas of thumbSize, which can be
  *              dragged to another place (the listeners are the list's), and for
  *              each the record its picture is fetched by - a tile of its own
  *              size, with the slide's count of changes (chg). Nothing but an
  *              empty list where the page has no place for them or the slides'
  *              size is not known.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes thumbs and thumbsEl.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function buildThumbs() {
    var i, z, b, n, c, t;
    thumbs = [];
    if (!thumbsEl) return;
    while (thumbsEl.firstChild) thumbsEl.removeChild(thumbsEl.firstChild);
    if (!docW || !docH) return;
    z = thumbSize();
    for (i = 0; i < slides.length; i++) {
      b = document.createElement('button');
      b.type = 'button';
      b.className = 'thumb';
      b.draggable = true;
      b.setAttribute('data-i', String(i));
      n = document.createElement('span');
      n.className = 'n';
      n.textContent = String(i + 1);
      c = document.createElement('canvas');
      c.width = z.cw;
      c.height = z.ch;
      c.style.width = z.w + 'px';
      c.style.height = z.h + 'px';
      b.appendChild(n);
      b.appendChild(c);
      thumbsEl.appendChild(b);
      t = {i: i, btn: b, cv: c, bands: null, want: 1, got: 0, busy: false, tries: 0, after: 0,
           chg: slides[i][2], cw: z.cw, ch: z.ch};
      thumbs.push(t);
    }
  }
  /*
  * Function: markThumbs
  *
  * Description: Shows which picture is the slide's in the window and which slides
  *              are hidden, names each for its user, brings the slide's picture
  *              into sight, and sets what depends on the slide: the status bar's
  *              "Slide 2 of 7", whether a slide can be deleted (not the last),
  *              whether the slide is hidden, and whether there is a slide before
  *              and after it to go to.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes thumbs.
  *               Sets the status bar's text and the buttons of the ribbon.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function markThumbs() {
    var i, b, on = null;
    for (i = 0; i < thumbs.length; i++) {
      b = thumbs[i].btn;
      b.classList.toggle('on', i === slide);
      b.classList.toggle('hid', !!slides[i][1]);
      b.title = slideName(i);
      b.setAttribute('aria-label', slideName(i));
      if (i === slide) { b.setAttribute('aria-current', 'true'); on = b; } else b.removeAttribute('aria-current');
    }
    if (on && on.scrollIntoView) on.scrollIntoView({block: 'nearest', inline: 'nearest'});
    if ($('s-page')) $('s-page').textContent = T('js.slide_of', slide + 1, slides.length);
    if ($('b-delslide')) $('b-delslide').disabled = ended || slides.length < 2;
    if ($('b-hide')) $('b-hide').setAttribute('aria-pressed', slides[slide] && slides[slide][1] ? 'true' : 'false');
    if ($('b-prev')) $('b-prev').disabled = ended || slide <= 0;
    if ($('b-next')) $('b-next').disabled = ended || slide >= slides.length - 1;
  }
  /*
  * Function: goSlide
  *
  * Description: Goes to slide i (from 0) by its place and its name, as a sheet is
  *              gone to (WF_ARG_SLIDE): with others editing, a place alone may be
  *              another slide's by the time it arrives. Nothing after the end,
  *              for a slide there is not, or for the one shown.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       i          number    IN
  *
  * Side effects: Sends a line of input (arg).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function goSlide(i) {
    if (ended || !slides[i] || i === slide) return;
    arg(13, i + ':' + slides[i][0]);
  }
  /*
  * Function: pumpThumbs
  *
  * Description: Asks for the next small picture that is out of date: the slide's
  *              own first, then the nearest to it. One at a time, and only while
  *              no tile of the slide in the window is underway - the pictures
  *              wait for what is worked on. A picture that waits after a change
  *              or a failure sets the timer for the earliest of them; one that
  *              failed more than twenty times is left until its slide changes.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes thumbTimer and thumbs.
  *               Sends a request (fetchThumb). Starts the timer that calls it
  *               again.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pumpThumbs() {
    var i, t, best = null, now = Date.now(), later = 0;
    if (!DECK || ended || !docW || thumbOut || tilesOut) return;
    for (i = 0; i < thumbs.length; i++) {
      t = thumbs[i];
      if (t.busy || t.got === t.want || t.tries > 20) continue;
      if (t.after > now) { later = later ? Math.min(later, t.after) : t.after; continue; }
      if (!best || Math.abs(i - slide) < Math.abs(best.i - slide)) best = t;
    }
    if (!best && later && !thumbTimer)
      thumbTimer = setTimeout(function () { thumbTimer = 0; pumpThumbs(); }, later - now + 20);
    if (best) fetchThumb(best);
  }
  /*
  * Function: fetchThumb
  *
  * Description: Asks the server for the small picture t - all of its slide as one
  *              tile, with the numbers of the bands the page has, so that what
  *              has not changed does not travel - and takes the answer
  *              (takeTile). An answer that cannot be used leaves the picture to
  *              be asked for again, after a wait that grows with every try; one
  *              for a list of pictures that has been made anew meanwhile is
  *              dropped.
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       t          object (picture)  IN/OUT
  *
  * Side effects: Changes thumbOut.
  *               Sends the request. Asks for the next picture when it has ended
  *               (pumpThumbs).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fetchThumb(t) {
    var sent = t.want, list = thumbs;
    t.busy = true;
    thumbOut++;
    get('tile?part=' + t.i + '&x=0&y=0&tw=' + (slideW || docW) + '&th=' + (slideH || docH) + '&cw=' + t.cw + '&ch=' + t.ch +
        '&z=' + (t.bands ? t.bands.join('') : '0'))
      .then(function (r) { return r && r.ok ? r.arrayBuffer() : null; })
      .then(function (b) {
        if (list !== thumbs) return;          /* the slides changed meanwhile: another list */
        if (!b || !takeTile(t, b, t.cw, t.ch)) { t.bands = null; t.tries++; return; }
        t.got = sent;
        t.tries = 0;
      })
      .catch(function () { t.tries++; })
      .then(function () {
        t.busy = false;
        thumbOut--;
        if (t.tries) t.after = Date.now() + Math.min(3000, 300 * t.tries);
        pumpThumbs();
      });
  }
  if (thumbsEl) {
    /* the keyboard stays with the slide: a click on a picture is not a
     * place to type (back, after the click - the press itself is left to
     * the browser, which starts a picture's drag with it, 0.54.0) */
    thumbsEl.addEventListener('click', function (e) {
      var b = e.target.closest ? e.target.closest('.thumb') : null;
      if (!b) return;
      goSlide(parseInt(b.getAttribute('data-i'), 10));
      back();
    });
  }
  if ($('b-prev')) $('b-prev').addEventListener('click', function () { goSlide(slide - 1); back(); });
  if ($('b-next')) $('b-next').addEventListener('click', function () { goSlide(slide + 1); back(); });

  /* ---- a presentation's ribbon (0.54.0) ---------------------------------- */
  /* Insert, Design, Transitions, Animations, Slide Show and View. What is
   * sent is a number and a value of the server's lists (wframe.h, WF_ARG):
   * the page names a shape, a layout, a transition or an effect by its
   * place in those lists, and the server builds what LibreOffice is told.
   * The names the page shows are the page's texts, a list to a text with
   * "|" between the entries (lang/en-US.lang), in the order of the lists
   * below - which are the server's (wframe.c). */
  var SHAPES = ['rectangle', 'round-rectangle', 'ellipse', 'isosceles-triangle', 'diamond', 'pentagon', 'hexagon',
                'circle-pie', 'right-arrow', 'left-right-arrow', 'star5', 'smiley', 'round-rectangular-callout', 'line',
                'arrow'];
  var LAYOUTS = [20, 0, 1, 3, 19, 32, 12, 14, 15, 16, 18, 34, 27, 28, 29, 30];
  var VARIANTS = [0, 4, 5, 4, 2, 2, 5, 2, 0, 3, 1, 4, 0, 4, 4, 4];
  var EFFECTS = [[1, 2, 22, 19, 15, 18, 14, 46, 28, 30, 32], [8, 6, 9, 35, 11, 33, 27], [1, 2, 21, 18, 15, 17, 45, 26, 28]];
  var EFFECT_NAMES = ['js.anim_entrance', 'js.anim_emphasis', 'js.anim_exit'];
  var EFFECT_HEADS = ['js.entrance', 'js.emphasis', 'js.exit'];
  var PIC_MAX = 16 * 1024 * 1024, PIC_PART = 60000;
  /* the slides' own size (the view's is the notes page's while it shows
   * them), the notes page, the slide sorter, the animation pane and the
   * slide's animations as the server last told them, and the transition
   * last chosen on this page - LibreOffice tells no page which one a
   * slide has */
  var slideW = 0, slideH = 0, notesOn = false, sorterOn = false, paneOn = false, anims = null, transEffect = -1;
  /*
  * Function: names
  *
  * Description: The entries of a text that is a list - the names of the shapes,
  *              layouts, transitions and effects, with | between them, in the
  *              order of the server's lists (wframe.c) - as an array.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       key        string    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function names(key) { return T(key).split('|'); }
  /*
  * Function: hundredths
  *
  * Description: What a field of seconds holds, as hundredths of a second, at most
  *              60 s; -1 if it holds no number from 0 up, or the page has no such
  *              field.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       el         HTMLInputElement or null  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hundredths(el) {
    var v = el ? parseFloat(el.value) : NaN;
    return v >= 0 ? Math.round(Math.min(60, v) * 100) : -1;
  }
  /*
  * Function: deckState
  *
  * Description: Takes what the server tells of the presentation besides its
  *              slides (j, an answer with the state of the view): the slides' own
  *              size, by which the small pictures are made - another size makes
  *              them anew -; whether the view shows the notes page, which is
  *              another picture, so the tiles are let go; and the slide's
  *              animations, for the animation pane.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       j          object    IN
  *
  * Side effects: Changes anims, notesOn, slideH, slideW and slidesKey.
  *               Shows the animations and sets the controls (showAnims,
  *               deckControls). Paints (needDraw).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function deckState(j) {
    var on = j.notes === 1;
    if (Array.isArray(j.slide) && j.slide.length === 2 && j.slide[0] > 0 && (j.slide[0] !== slideW || j.slide[1] !== slideH)) {
      slideW = j.slide[0];
      slideH = j.slide[1];
      slidesKey = '';
    }
    if (on !== notesOn) {
      notesOn = on;
      forgetTiles();
      needDraw();
    }
    if (j.anims && Array.isArray(j.anims.list)) {
      anims = j.anims;
      showAnims();
    }
    deckControls();
  }
  /*
  * Function: deckControls
  *
  * Description: Sets what a presentation's ribbon can do now and shows: an
  *              animation needs a selected shape, its settings a chosen
  *              animation; the variants are the chosen transition's, whose name
  *              the ribbon shows; and which view is on - Normal, Notes, Slide
  *              Sorter - and whether the animation pane is.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sets the controls of the ribbon.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function deckControls() {
    var chosen = !!(anims && anims.list.some(function (a) { return a[1] === 1; })), i, els;
    if ($('b-addanim')) $('b-addanim').disabled = ended || !gsel;
    els = ribbon.querySelectorAll('#p-anim [data-anim], #a-start, #a-dur, #a-delay');
    for (i = 0; i < els.length; i++) els[i].disabled = ended || !chosen;
    if ($('b-variant')) $('b-variant').disabled = ended || !(transEffect > 0 && VARIANTS[transEffect] > 0);
    if ($('t-name')) $('t-name').textContent = transEffect >= 0 ? names('js.transitions')[transEffect] : T('js.transition');
    if ($('b-notes')) $('b-notes').setAttribute('aria-pressed', notesOn ? 'true' : 'false');
    if ($('b-sorter')) $('b-sorter').setAttribute('aria-pressed', sorterOn ? 'true' : 'false');
    if ($('b-normal')) $('b-normal').setAttribute('aria-pressed', !notesOn && !sorterOn ? 'true' : 'false');
    if ($('b-apane')) $('b-apane').setAttribute('aria-pressed', paneOn ? 'true' : 'false');
  }
  /*
  * Function: showAnims
  *
  * Description: Fills the animation pane: the slide's animations in their order,
  *              as LibreOffice names them, the chosen one marked; a line that
  *              says there are none where there are none. (A click on one chooses
  *              it: the list's listener.)
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Fills the pane's list.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showAnims() {
    var list = $('a-list'), i, li, b;
    if (!list) return;
    while (list.firstChild) list.removeChild(list.firstChild);
    for (i = 0; anims && i < anims.list.length; i++) {
      li = document.createElement('li');
      b = document.createElement('button');
      b.type = 'button';
      b.textContent = (i + 1) + '. ' + anims.list[i][0];
      b.setAttribute('data-row', String(i));
      if (anims.list[i][1] === 1) b.setAttribute('aria-current', 'true');
      li.appendChild(b);
      list.appendChild(li);
    }
    if ($('a-none')) $('a-none').hidden = !!(anims && anims.list.length);
  }
  if ($('a-list')) $('a-list').addEventListener('click', function (e) {
    var b = e.target.closest ? e.target.closest('button') : null;
    if (b && !ended) arg(30, b.getAttribute('data-row'));
    back();
  });
  /*
  * Function: menuEntry
  *
  * Description: Adds an entry to a presentation's menu that is being built in the
  *              palette's place: pick is what it chooses (data-pick,
  *              "kind:value", taken by deckPick), text what it says, on whether
  *              it is the choice in effect, off whether it cannot be chosen now.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       pick       string    IN
  *       text       string    IN
  *       on         boolean   IN
  *       off        boolean   IN
  *
  * Side effects: Changes pal.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function menuEntry(pick, text, on, off) {
    var b = document.createElement('button');
    b.type = 'button';
    b.textContent = text;
    b.setAttribute('data-pick', pick);
    b.setAttribute('role', 'menuitem');
    if (on) b.className = 'on';
    b.disabled = !!off;
    pal.appendChild(b);
  }
  /*
  * Function: menuHead
  *
  * Description: Adds a heading to the menu that is being built: the kind of the
  *              effects below it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       text       string    IN
  *
  * Side effects: Changes pal.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function menuHead(text) {
    var p = document.createElement('p');
    p.className = 'head';
    p.textContent = text;
    pal.appendChild(p);
  }
  /*
  * Function: tableGrid
  *
  * Description: Builds the grid that picks a table's size in the palette's place:
  *              8 columns by 6 rows of cells, the ones up to the cell under the
  *              pointer marked, and the size written above them ("3 x 2 Table").
  *              A click on a cell picks that size (data-pick table:columns x
  *              rows).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes pal.
  *               Sets the palette's listener for the pointer (onmouseover), which
  *               deckMenu takes off again.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function tableGrid() {
    var c, r, b, label = document.createElement('p');
    pal.className = 'pal tgrid';
    label.textContent = T('js.table_size', 1, 1);
    pal.appendChild(label);
    for (r = 1; r <= 6; r++) {
      for (c = 1; c <= 8; c++) {
        b = document.createElement('button');
        b.type = 'button';
        b.setAttribute('data-pick', 'table:' + c + 'x' + r);
        b.setAttribute('aria-label', T('js.table_size', c, r));
        pal.appendChild(b);
      }
    }
    pal.onmouseover = function (e) {
      var m = e.target.getAttribute && /^table:(\d+)x(\d+)$/.exec(e.target.getAttribute('data-pick') || ''), k, x;
      if (!m) return;
      label.textContent = T('js.table_size', m[1], m[2]);
      x = pal.querySelectorAll('button');
      for (k = 0; k < x.length; k++) x[k].classList.toggle('on', k % 8 < +m[1] && Math.floor(k / 8) < +m[2]);
    };
  }
  /*
  * Function: deckMenu
  *
  * Description: Opens a menu of a presentation's ribbon below its button btn:
  *              which is 'table' (the grid of sizes), 'layout', 'size' (16:9 or
  *              4:3, the one in effect marked), 'shape', 'trans' (the
  *              transitions, the one last chosen here marked), 'variant' (the
  *              variants of that transition) or 'anim' (the effects by kind; they
  *              cannot be chosen without a selected shape). The entries are the
  *              server's lists (SHAPES, LAYOUTS, VARIANTS, EFFECTS), named by the
  *              page's texts in the same order.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       btn        Element   IN/OUT
  *       which      string    IN
  *
  * Side effects: Changes pal.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function deckMenu(btn, which) {
    var i, list, r, cat;
    while (pal.firstChild) pal.removeChild(pal.firstChild);
    pal.className = 'pal menu';
    pal.onmouseover = null;
    if (which === 'table') tableGrid();
    else if (which === 'layout') {
      list = names('js.layouts');
      for (i = 0; i < LAYOUTS.length; i++) menuEntry('layout:' + LAYOUTS[i], list[i], false, false);
      pal.className = 'pal menu two';
    } else if (which === 'size') {
      menuEntry('size:wide', T('js.size_wide'), slideW > slideH * 1.5, false);
      menuEntry('size:standard', T('js.size_standard'), slideW && slideW <= slideH * 1.5, false);
    } else if (which === 'shape') {
      list = names('js.shapes');
      for (i = 0; i < SHAPES.length; i++) menuEntry('shape:' + SHAPES[i], list[i], false, false);
      pal.className = 'pal menu two';
    } else if (which === 'trans') {
      list = names('js.transitions');
      for (i = 0; i < VARIANTS.length; i++) menuEntry('trans:' + i, list[i], i === transEffect, false);
      pal.className = 'pal menu two';
    } else if (which === 'variant') {
      list = T('js.trans_variants').split('|')[transEffect];
      list = list ? list.split(';') : [];
      for (i = 0; i < VARIANTS[transEffect] && i < list.length; i++) menuEntry('variant:' + i, list[i], false, false);
    } else if (which === 'anim') {
      for (cat = 0; cat < EFFECTS.length; cat++) {
        menuHead(T(EFFECT_HEADS[cat]));
        list = names(EFFECT_NAMES[cat]);
        for (i = 0; i < EFFECTS[cat].length; i++) menuEntry('anim:' + cat + ':' + EFFECTS[cat][i], list[i], false, !gsel);
      }
      pal.className = 'pal menu two';
    }
    pal.setAttribute('data-for', which);
    pal.hidden = false;
    r = btn.getBoundingClientRect();
    pal.style.top = (r.bottom + 2) + 'px';
    pal.style.left = Math.max(4, Math.min(r.left, window.innerWidth - pal.offsetWidth - 4)) + 'px';
    btn.setAttribute('aria-expanded', 'true');
  }
  /*
  * Function: deckPick
  *
  * Description: Does what was chosen in a menu of a presentation's ribbon: pick
  *              is "kind:value" (menuEntry, tableGrid) - a layout, the slides'
  *              size, a shape, a table of columns x rows, a transition
  *              (remembered as the one last chosen here: LibreOffice tells no
  *              page which one a slide has), a variant of that transition, an
  *              animation for the selected shape. Each goes to the server as its
  *              number and the value of the server's list (wframe.h, WF_ARG_).
  *              Nothing after the end.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       pick       string    IN
  *
  * Side effects: Changes transEffect.
  *               Sends a line of input (arg). Sets the controls (deckControls).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function deckPick(pick) {
    var at = pick.indexOf(':'), which = pick.slice(0, at), value = pick.slice(at + 1);
    if (ended) return;
    if (which === 'layout') arg(16, value);
    else if (which === 'size') arg(17, value);
    else if (which === 'shape') arg(14, value);
    else if (which === 'table') arg(15, value);
    else if (which === 'trans') { transEffect = parseInt(value, 10); arg(22, value + ':0'); }
    else if (which === 'variant') arg(22, transEffect + ':' + value);
    else if (which === 'anim') arg(26, value);
    deckControls();
  }
  /*
  * Function: deckAct
  *
  * Description: Does what a button of a presentation's tabs names (what) and
  *              returns true; false for a name that is not one of them, which is
  *              then act's. 'picture' opens the browser's choice of a file;
  *              'transall' gives every slide the slide's transition; 'apane'
  *              shows or hides the animation pane - shown, the worker is told,
  *              and from then on tells the slide's animations with every answer;
  *              'showfirst' and 'showhere' start the slide show; 'hide' hides the
  *              slide or shows it again; 'notes', 'normal' and 'sorter' choose
  *              the view.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       what       string    IN
  *
  * Side effects: Changes paneOn.
  *               As the action: sends lines of input, opens the file chooser,
  *               starts the slide show, lays the page out anew. Sets the controls
  *               (deckControls).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       One return; true and false in place of 1 and 0
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function deckAct(what) {
    var known = true;
    if (what === 'picture') { if ($('f-pic')) { $('f-pic').value = ''; $('f-pic').click(); } }
    else if (what === 'transall') arg(25, '1');
    else if (what === 'apane') {
      paneOn = !paneOn;
      if ($('apane')) $('apane').hidden = !paneOn;
      /* the worker opens the view's deck of animations: from then on the
       * slide's animations are told with every answer */
      if (paneOn) arg(32, '1');
      resized();
    }
    else if (what === 'showfirst') startShow(0);
    else if (what === 'showhere') startShow(slide);
    else if (what === 'hide') { if (slides[slide]) uno(slides[slide][1] ? '.uno:ShowSlide' : '.uno:HideSlide'); }
    else if (what === 'notes') { arg(21, notesOn ? '0' : '1'); setSorter(false); }
    else if (what === 'normal') { if (notesOn) arg(21, '0'); setSorter(false); }
    else if (what === 'sorter') setSorter(!sorterOn);
    else known = false;
    if (known) deckControls();
    return known;
  }
  /*
  * Function: setSorter
  *
  * Description: Turns the slide sorter on or off: the small pictures in place of
  *              the slide, in rows, which is a class of the body (sorter) and a
  *              matter of the style sheet. Back from it the window is laid out
  *              again - the slide has its room back. Nothing where it is as
  *              asked.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       on         boolean   IN
  *
  * Side effects: Changes document and sorterOn.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function setSorter(on) {
    if (on === sorterOn) return;
    sorterOn = on;
    document.body.classList.toggle('sorter', on);
    if (!on) resized();
  }
  /*
  * Function: onChange
  *
  * Description: Makes the field with the id id call fn(field) when its value has
  *              been changed - the fields of the timing: a transition's duration,
  *              how the next slide comes, an animation's start, duration and
  *              delay - and give the keyboard back to the document. fn is not
  *              called after the end. Nothing where the page has no such field.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       id         string    IN
  *       fn         function  IN
  *
  * Side effects: Adds a listener to the field.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function onChange(id, fn) {
    var el = $(id);
    if (el) el.addEventListener('change', function () { if (!ended) fn(el); back(); });
  }
  onChange('t-dur', function (el) { var h = hundredths(el); if (h >= 1) arg(23, String(h)); });
  /*
  * Function: advance
  *
  * Description: Tells the server how the next slide comes (WF_ARG_ADVANCE): after
  *              the time in the field, in hundredths of a second, where "after"
  *              is ticked and the field holds a time - on a click otherwise.
  *              LibreOffice has one of the two.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sends a line of input (arg).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function advance() {
    var h = hundredths($('t-afterv'));
    arg(24, $('t-after') && $('t-after').checked && h >= 0 ? String(h) : 'click');
  }
  /* LibreOffice has one of the two: on a click, or after a time */
  onChange('t-click', function (el) { if ($('t-after')) $('t-after').checked = !el.checked; advance(); });
  onChange('t-after', function (el) { if ($('t-click')) $('t-click').checked = !el.checked; advance(); });
  onChange('t-afterv', function () { if ($('t-after') && $('t-after').checked) advance(); });
  onChange('a-start', function (el) { arg(27, el.value); });
  onChange('a-dur', function (el) { var h = hundredths(el); if (h >= 1) arg(28, String(h)); });
  onChange('a-delay', function (el) { var h = hundredths(el); if (h >= 0) arg(29, String(h)); });

  /* ---- pictures: the button, a file dropped on the slide --------------- */
  /*
  * Function: addPicture
  *
  * Description: Puts a picture on the slide: a PNG, JPEG, GIF or BMP file of up
  *              to 16 MB (PIC_MAX), read here and sent in its turn in the queue
  *              of input (pump, sendPicture); the server looks at it again and
  *              puts it in the middle of the slide (app.c, h_edit_picture).
  *              Another kind of file, one too large and one that cannot be read
  *              are said and not sent. Nothing after the end.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       file       File      IN
  *
  * Side effects: Changes queue.
  *               Reads the file. Sends requests (pump). Says what is wrong with
  *               the file (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A file that cannot be read is said
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function addPicture(file) {
    var rd;
    if (!file || ended) return;
    if (!/^image\/(png|jpeg|gif|bmp)$/.test(file.type || '')) { hint(T('js.picture_kind')); return; }
    if (file.size > PIC_MAX) { hint(T('js.picture_size')); return; }
    rd = new FileReader();
    rd.onload = function () { queue.push({picture: rd.result}); pump(); };
    /* a file that cannot be read - it was moved or deleted after it was
     * chosen - is said like one the server did not take */
    rd.onerror = function () { hint(T('js.picture_failed')); };
    rd.readAsArrayBuffer(file);
  }
  /*
  * Function: sendPicture
  *
  * Description: Sends part n of a picture's bytes (buf; PIC_PART bytes a part,
  *              the last marked done), and the next part when this one was taken.
  *              done(answer) is called at the end, once: with the answer to the
  *              last part - the state of the document and the view, as after any
  *              input - or with null where a part was not taken, which is said.
  *              503 (the server is busy): the same part again 400 ms later.
  *
  * Parameters:
  *
  *       Parameter  Datatype     Input/Output/Both
  *       buf        ArrayBuffer  IN
  *       n          number       IN
  *       done       function     IN
  *
  * Side effects: Sends the request. Starts the timer of a repeat. Says a failure
  *               (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sendPicture(buf, n, done) {
    var at = n * PIC_PART, last = at + PIC_PART >= buf.byteLength;
    post('picture?n=' + n + (last ? '&done=1' : ''), buf.slice(at, Math.min(buf.byteLength, at + PIC_PART)),
         'application/octet-stream')
      .then(function (r) {
        if (r && r.status === 503) { setTimeout(function () { sendPicture(buf, n, done); }, 400); return 'again'; }
        return r && r.ok ? r.json() : null;
      })
      .then(function (j) {
        if (j === 'again') return;
        if (!j) { hint(T('js.picture_failed')); done(null); }
        else if (last) done(j);
        else sendPicture(buf, n + 1, done);
      })
      .catch(function () { hint(T('js.picture_failed')); done(null); });
  }
  if ($('f-pic')) $('f-pic').addEventListener('change', function () {
    if (this.files && this.files[0]) addPicture(this.files[0]);
    back();
  });
  /*
  * Function: hasFiles
  *
  * Description: True if what is dragged over the page is files, from the user's
  *              machine - and not a slide's small picture or a piece of text.
  *
  * Parameters:
  *
  *       Parameter  Datatype   Input/Output/Both
  *       e          DragEvent  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hasFiles(e) {
    var t = e.dataTransfer && e.dataTransfer.types;
    return !!t && Array.prototype.indexOf.call(t, 'Files') >= 0;
  }
  if (DECK) {
    paper.addEventListener('dragover', function (e) {
      if (!hasFiles(e) || ended) return;
      e.preventDefault();
      e.dataTransfer.dropEffect = 'copy';
      paper.classList.add('dropping');
      if ($('drophint')) $('drophint').hidden = false;
    });
    paper.addEventListener('dragleave', function (e) {
      if (e.target !== paper && paper.contains(e.relatedTarget)) return;
      paper.classList.remove('dropping');
      if ($('drophint')) $('drophint').hidden = true;
    });
    paper.addEventListener('drop', function (e) {
      var i, f;
      paper.classList.remove('dropping');
      if ($('drophint')) $('drophint').hidden = true;
      if (!hasFiles(e)) return;
      e.preventDefault();
      f = e.dataTransfer.files;
      for (i = 0; f && i < f.length && i < 5; i++) addPicture(f[i]);
      back();
    });
  }

  /* ---- slides dragged to another place --------------------------------- */
  /* A picture of a slide is dragged before or after another one - above
   * or below it beside the slide, left or right of it in the slide sorter;
   * the server moves the slide named by its place and its name (wframe.h,
   * WF_ARG_SLIDE_MOVE). */
  var dragFrom = -1;      /* the slide whose picture is dragged; -1: none    */
  /*
  * Function: dropPlace
  *
  * Description: Where a dragged slide would go if it were dropped on the small
  *              picture b now: {i, after} - b's slide, and whether behind it: in
  *              the lower half of the picture beside the slide, in the right half
  *              in the slide sorter.
  *
  * Parameters:
  *
  *       Parameter  Datatype   Input/Output/Both
  *       e          DragEvent  IN
  *       b          Element    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function dropPlace(e, b) {
    var r = b.getBoundingClientRect(), i = parseInt(b.getAttribute('data-i'), 10);
    var after = sorterOn ? e.clientX > r.left + r.width / 2 : e.clientY > r.top + r.height / 2;
    return {i: i, after: after};
  }
  /*
  * Function: clearDrop
  *
  * Description: Takes the mark of the place a dragged slide would go to off every
  *              small picture.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sets the classes of the small pictures.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function clearDrop() {
    var x = thumbsEl ? thumbsEl.querySelectorAll('.before, .after') : [], k;
    for (k = 0; k < x.length; k++) x[k].classList.remove('before', 'after');
  }
  if (thumbsEl) {
    thumbsEl.addEventListener('dragstart', function (e) {
      var b = e.target.closest ? e.target.closest('.thumb') : null;
      if (!b || ended) { e.preventDefault(); return; }
      dragFrom = parseInt(b.getAttribute('data-i'), 10);
      e.dataTransfer.effectAllowed = 'move';
      e.dataTransfer.setData('text/plain', String(dragFrom + 1));
    });
    thumbsEl.addEventListener('dragover', function (e) {
      var b = e.target.closest ? e.target.closest('.thumb') : null, p;
      if (dragFrom < 0 || !b) return;
      e.preventDefault();
      p = dropPlace(e, b);
      clearDrop();
      b.classList.add(p.after ? 'after' : 'before');
    });
    thumbsEl.addEventListener('dragend', function () { dragFrom = -1; clearDrop(); });
    thumbsEl.addEventListener('drop', function (e) {
      var b = e.target.closest ? e.target.closest('.thumb') : null, p, to;
      clearDrop();
      if (dragFrom < 0 || !b || !slides[dragFrom]) { dragFrom = -1; return; }
      e.preventDefault();
      p = dropPlace(e, b);
      /* the place the slide takes once it is out of its own */
      to = p.i + (p.after ? 1 : 0);
      if (to > dragFrom) to--;
      if (to !== dragFrom) arg(20, to + ':' + dragFrom + ':' + slides[dragFrom][0]);
      dragFrom = -1;
      back();
    });
    /* in the slide sorter a double click goes back to the slide */
    thumbsEl.addEventListener('dblclick', function (e) {
      if (sorterOn && e.target.closest && e.target.closest('.thumb')) { setSorter(false); deckControls(); }
    });
  }

  /* ---- the slide show -------------------------------------------------- */
  /* On the whole screen, from a slide; the hidden slides are passed over,
   * as in PowerPoint. Each slide is painted by the server at the size of
   * the screen, in tiles of at most 512 pixels, and shown when all are
   * there, the slide before fading out. The transitions and animations
   * of the slides are not played here: they are LibreOffice's to play, in
   * the presentation PowerPoint or LibreOffice shows (README). Keys as
   * PowerPoint's: on with Space, Enter, the arrows right and down, Page
   * Down and N, or a click; back with Backspace, the arrows left and up,
   * Page Up and P; Esc ends it. */
  var showEl = $('show'); /* the show: over the page, or the whole screen    */
  var showCv = $('show-cv'); /* the canvas with the slide in it              */
  var showAt = -1;        /* the slide shown; the number of slides: the end  */
  var showJob = 0;        /* the number of the newest painting (showPaint)   */
  var showOn = false;     /* the show is on                                  */
  var SHOW_TILE = 512;    /* the largest edge of a tile of it, in pixels     */
  /*
  * Function: startShow
  *
  * Description: Starts the slide show at slide from (from 0), or at the next
  *              slide after it that is not hidden: the show's element over the
  *              page, on the whole screen where the browser lets a page do that -
  *              in the window where it does not -, with the keyboard. Nothing
  *              after the end, without slides, or where the page has no show.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       from       number    IN
  *
  * Side effects: Changes showEl and showOn.
  *               Asks the browser for the whole screen. Moves the focus. Sends
  *               requests (showGo).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function startShow(from) {
    var req;
    if (!showEl || ended || !slides.length) return;
    showOn = true;
    showEl.hidden = false;
    req = showEl.requestFullscreen || showEl.webkitRequestFullscreen;
    if (req) {
      try { req.call(showEl); } catch (e) { /* the window then */ }
    }
    showEl.focus();
    showGo(from, 1);
  }
  /*
  * Function: endShow
  *
  * Description: Ends the slide show: what is still being fetched for it is
  *              dropped (showJob), the whole screen is given back where the page
  *              has it, and the keyboard goes back to the document. Nothing where
  *              no show is on.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes showEl, showJob and showOn.
  *               Leaves the browser's full screen. Moves the focus (back).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function endShow() {
    var exit = document.exitFullscreen || document.webkitExitFullscreen;
    if (!showOn) return;
    showOn = false;
    showJob++;
    showEl.hidden = true;
    if ((document.fullscreenElement || document.webkitFullscreenElement) && exit) {
      try { exit.call(document); } catch (e) { /* left as it is */ }
    }
    back();
  }
  /*
  * Function: showGo
  *
  * Description: Shows slide i in the slide show, or - where it is hidden - the
  *              next one in the direction dir (1 on, -1 back) that is not: hidden
  *              slides are passed over, as in PowerPoint. Past the last slide the
  *              end of the show is said, on black; a step more ends the show.
  *              Before the first there is nothing to go to.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       i          number    IN
  *       dir        number    IN
  *
  * Side effects: Changes showAt, showCv and showJob.
  *               Sends requests (showPaint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showGo(i, dir) {
    while (i >= 0 && i < slides.length && slides[i][1]) i += dir;
    if (i < 0) return;
    if (i >= slides.length) {
      if (showAt >= slides.length) { endShow(); return; }
      showAt = slides.length;
      showJob++;
      showCv.classList.add('fade');
      $('show-end').hidden = false;
      return;
    }
    $('show-end').hidden = true;
    showAt = i;
    showPaint(i);
  }
  /*
  * Function: showPaint
  *
  * Description: Paints slide i for the slide show at the size of the screen - as
  *              large as the show's element lets it be at the slide's
  *              proportions, a pixel for every pixel of the screen (up to 2) -
  *              tile by tile, two at a time, into a canvas of its own, which
  *              replaces the one shown when it is complete: the slide before
  *              fades out meanwhile, and no slide is seen in pieces.
  *
  *              Every call is a job with a number (showJob): answers of a job
  *              that is no longer the newest - the user went on, the show ended -
  *              are dropped. A tile that is not answered is asked for again, ten
  *              times; a slide that stays incomplete is not shown, and a step on
  *              or back asks anew.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       i          number    IN
  *
  * Side effects: Changes showCv and showJob.
  *               Sends requests (one). Fades the slide shown.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A count that nothing read is gone
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showPaint(i) {
    var job = ++showJob, sw = slideW || docW, sh = slideH || docH, s = Math.min(2, window.devicePixelRatio || 1);
    var W = Math.round(showEl.clientWidth * s), H = Math.round(showEl.clientHeight * s), pw, ph, todo = [], left;
    var off = document.createElement('canvas'), oc = off.getContext('2d'), x, y;
    if (!sw || !sh || !W || !H) return;
    pw = Math.min(W, Math.round(H * sw / sh));
    ph = Math.round(pw * sh / sw);
    off.width = pw;
    off.height = ph;
    for (y = 0; y < ph; y += SHOW_TILE) {
      for (x = 0; x < pw; x += SHOW_TILE) {
        todo.push({x: x, y: y, w: Math.min(SHOW_TILE, pw - x), h: Math.min(SHOW_TILE, ph - y), tries: 0});
      }
    }
    left = todo.length;
    /*
    * Function: one
    *
    * Description: Asks for the next tile of the job's slide (todo) and paints the
    *              answer into the job's canvas; with the last tile the canvas is
    *              copied onto the show's, at the size it was painted for. Then the
    *              next tile: two such chains run side by side. The twips of a tile
    *              end where those of the next begin - rounded once, from the pixel
    *              where they meet. Nothing where the tiles are all asked for or the
    *              job is no longer the newest.
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes left, oc, showCv and todo.
    *               Sends the request.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function one() {
      var t = todo.shift(), tx, ty;
      if (!t || job !== showJob) return;
      /* the twips of a tile end where those of the next begin */
      tx = Math.round(t.x * sw / pw);
      ty = Math.round(t.y * sh / ph);
      get('tile?part=' + i + '&x=' + tx + '&y=' + ty + '&tw=' + (Math.round((t.x + t.w) * sw / pw) - tx) +
          '&th=' + (Math.round((t.y + t.h) * sh / ph) - ty) + '&cw=' + t.w + '&ch=' + t.h + '&z=0')
        .then(function (r) { return r && r.ok ? r.arrayBuffer() : null; })
        .then(function (b) {
          var p = {cv: null, bands: null};
          if (job !== showJob) return;
          if (b && takeTile(p, b, t.w, t.h)) {
            oc.drawImage(p.cv, t.x, t.y);
            left--;
          } else if (++t.tries < 10) {
            todo.push(t);
          }
          if (!left) {
            showCv.width = pw;
            showCv.height = ph;
            showCv.style.width = Math.round(pw / s) + 'px';
            showCv.style.height = Math.round(ph / s) + 'px';
            showCv.getContext('2d').drawImage(off, 0, 0);
            showCv.classList.remove('fade');
          }
          one();
        })
        .catch(function () { if (++t.tries < 10) todo.push(t); one(); });
    }
    showCv.classList.add('fade');
    one();
    one();
  }
  if (showEl) {
    showEl.addEventListener('keydown', function (e) {
      var k = e.key;
      e.stopPropagation();
      if (k === 'Escape') endShow();
      else if (k === ' ' || k === 'Enter' || k === 'ArrowRight' || k === 'ArrowDown' || k === 'PageDown' || k === 'n' || k === 'N')
        showGo(showAt + 1, 1);
      else if (k === 'Backspace' || k === 'ArrowLeft' || k === 'ArrowUp' || k === 'PageUp' || k === 'p' || k === 'P')
        showGo(Math.min(showAt, slides.length) - 1, -1);
      else if (k === 'Home') showGo(0, 1);
      else return;
      e.preventDefault();
    });
    showEl.addEventListener('click', function () { if (showOn) showGo(showAt + 1, 1); });
    document.addEventListener('fullscreenchange', function () { if (showOn && !document.fullscreenElement) endShow(); });
    document.addEventListener('webkitfullscreenchange', function () {
      if (showOn && !document.webkitFullscreenElement) endShow();
    });
  }
  /* F5 starts the slide show at the beginning, Shift+F5 at this slide */
  if (DECK) document.addEventListener('keydown', function (e) {
    if (e.key !== 'F5' || e.ctrlKey || e.metaKey || e.altKey || showOn || ended) return;
    e.preventDefault();
    startShow(e.shiftKey ? slide : 0);
  });

  /* ---- a text's pages; a reading view: the page in the window, Print -- */
  /* Where the pages of a text are, the server says (pages), in twips; it
   * is asked again when the document's size changes, which is when
   * LibreOffice has laid the text out anew - a picture that came late,
   * a page that was added. The page draws a border around each (draw):
   * what is not a page is transparent in the tiles (lokworker.c,
   * outside_clear), LibreOffice's shadow of the pages with it. And a
   * reading view says which page is in the window: the one at its
   * middle, or the last when the end of the document is in sight -
   * "Page 2 of 7", as Word's status bar has it. */
  var pages = [];         /* x, y, width, height of every page, in twips    */
  var pagesFor = '';      /* the document's size they were asked for        */
  /*
  * Function: getPages
  *
  * Description: Asks the server where the pages of a text are (GET pages: four
  *              numbers a page, in twips), for the border the page draws around
  *              each and for a reading view's "Page 2 of 7". Asked once for each
  *              size of the document: a new size is when LibreOffice has laid the
  *              text out anew - a picture that came late, a page that was added.
  *              A presentation's one page is the slide, and is known without
  *              asking; a workbook has none.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes pages and pagesFor.
  *               Sends the request. With the answer: shows the page and paints
  *               (showPage, needDraw).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function getPages() {
    var k = docW + 'x' + docH;
    /* a presentation's one page is the slide, at 0,0: it has its border too */
    if (DECK) { pages = docW ? [0, 0, docW, docH] : []; return; }
    if (SHEET || !docW || k === pagesFor) return;
    pagesFor = k;
    get('pages').then(function (r) { return r && r.ok ? r.json() : null; }).then(function (j) {
      if (j && Array.isArray(j.p)) { pages = j.p; showPage(); needDraw(); }
    }).catch(function () {});
  }
  /*
  * Function: showPage
  *
  * Description: Says in a reading view's status bar which page is in the window,
  *              "Page 2 of 7" as Word's status bar has it: the page at the middle
  *              of the window - the last one when the end of the document is in
  *              sight. Nothing in an editor, whose status bar shows the page of
  *              the cursor, or before the pages are known.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showPage() {
    var el = $('s-page'), n = Math.floor(pages.length / 4), i, k = 0, y;
    if (!READ || !el || !n) return;
    if (paper.scrollTop + paper.clientHeight >= paper.scrollHeight - 2) {
      k = n - 1;
    } else {
      /* the middle of the window, in twips of the document */
      y = (paper.scrollTop + paper.clientHeight / 2 - sheet.offsetTop) * S / ppt;
      for (i = 1; i < n && pages[4 * i + 1] <= y; i++) k = i;
    }
    el.textContent = T('js.page_of', k + 1, n);
  }
  /*
  * Function: printPdf
  *
  * Description: Print: the document as a PDF the server makes from the file in
  *              the library (view.pdf), in a tab of its own, where the browser's
  *              viewer prints it or saves it. What the canvas shows is pictures
  *              of the pieces of the document in the window; the PDF is the
  *              document. So Ctrl+P - Cmd+P on a Mac - is that too, and not the
  *              browser's printing of this window.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Opens a tab.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function printPdf() { window.open(base + 'view.pdf', '_blank', 'noopener'); }

  /* Copying in a reading view. The selected text is fetched when the
   * selection has come to rest (selChanged), as in the editor; then:
   *   - Ctrl+C (Cmd+C): the text is put into a field nobody sees and
   *     selected there just before the browser copies - the browser's own
   *     copying then takes it, in every browser and in every frame, also
   *     where the library's frame does not let a page use the clipboard
   *     itself; and where the browser fires a copy event, that hands over
   *     the text as well (copyEvent);
   *   - Copy in the ribbon: the same field and the browser's copy command,
   *     which a click may give; failing that the clipboard of the page,
   *     and failing that the bar says which keys to press.
   * Paste has no place here: nothing is changed in a reading view. */
  var clip = $('clip');
  /*
  * Function: clipSelect
  *
  * Description: Puts the selected text into the field nobody sees (clip) and
  *              selects it there, so that the browser's own copying takes it -
  *              which works in every browser and in every frame, also where the
  *              library's frame does not let a page use the clipboard itself.
  *              True if that was done; false where the page has no such field or
  *              does not have the text of this very selection yet. The focus goes
  *              back to the document at once, with the next turn of the browser:
  *              the keys and the mouse belong to it.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes clip and paper.
  *               Moves the focus to the field, and back by a timer.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function clipSelect() {
    if (!clip || !selText || selText.k !== selKey()) return false;
    clip.value = selText.t;
    clip.focus({preventScroll: true});
    clip.select();
    /* the keys and the mouse belong to the document again at once */
    setTimeout(function () { paper.focus({preventScroll: true}); }, 0);
    return true;
  }
  /*
  * Function: copyButton
  *
  * Description: Copy in a reading view's ribbon: the field of clipSelect and the
  *              browser's copy command, which a click may give; failing that the
  *              clipboard of the page, and failing that the bar says which keys
  *              to press (copyLater). Says "Copied" where it was. Nothing without
  *              a selection.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Writes the clipboard. Says the outcome (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function copyButton() {
    var done = false;
    if (!hasSel()) return;
    if (clipSelect()) {
      try { done = document.execCommand('copy'); } catch (x) { done = false; }
    }
    if (!done) copyLater(false, false);
    else hint(T('js.copied'));
  }
  if (READ) document.addEventListener('copy', function (e) {
    /* the field's own copy is the browser's; any other is the document's */
    if (e.target !== clip) copyEvent(e, false);
  });
  if (READ) document.addEventListener('keydown', function (e) {
    var ctrl = e.ctrlKey || e.metaKey, code;
    if (e.target && e.target.closest && e.target.closest('button, select, input')) return;
    if (ctrl && !e.altKey && !e.shiftKey && (e.key === 'p' || e.key === 'P')) {
      e.preventDefault();
      printPdf();
      return;
    }
    if (ctrl && !e.altKey && (e.key === 'a' || e.key === 'A')) {
      e.preventDefault();
      uno('.uno:SelectAll');
      return;
    }
    /* Ctrl+C: the default action is left to the browser, which copies
     * what is selected in the field by then; a text that has not arrived
     * yet is copied by the page's clipboard when it does, or the bar says
     * to press the keys again */
    if (ctrl && !e.altKey && (e.key === 'c' || e.key === 'C')) {
      if (!hasSel()) return;
      if (!clipSelect()) { e.preventDefault(); copyLater(false, true); }
      return;
    }
    /* A workbook's: the keys move the cell cursor - with Shift they
     * select, with Ctrl they go to the end of the data, and Ctrl+Page Up
     * and Down to the sheet before and after - and Return and Tab move it
     * on (wframe.h, wf_read_key_ok). The window follows the cursor. */
    if (SHEET && !e.altKey && KEY.hasOwnProperty(e.key) &&
        ((KEY[e.key] >= 1024 && KEY[e.key] <= 1031) || (!ctrl && (e.key === 'Enter' || e.key === 'Tab')))) {
      code = KEY[e.key] | (e.shiftKey ? SHIFT : 0) | (ctrl && KEY[e.key] <= 1031 ? CTRL : 0);
      e.preventDefault();
      readFollow = true;
      key(code);
      return;
    }
    /* Shift with a key that moves the cursor selects - by words and to
     * the ends with Ctrl (Alt on a Mac for words, as in the editor);
     * without Shift the keys scroll the window, as on any page */
    if (!SHEET && e.shiftKey && KEY.hasOwnProperty(e.key) && KEY[e.key] >= 1024 && KEY[e.key] <= 1031) {
      code = KEY[e.key] | SHIFT;
      if (MAC ? e.altKey : (e.ctrlKey && !e.altKey)) code |= CTRL;
      e.preventDefault();
      readFollow = true;
      key(code);
    }
  });

  /* ---- leaving --------------------------------------------------------- */
  /* Leaving with changes the library does not have: the browser asks.
   * Leaving all the same sends "close", and the server saves what the
   * last editor of a document leaves behind. */
  window.addEventListener('beforeunload', function (e) {
    if (unsaved && !ended) { e.preventDefault(); e.returnValue = ''; }
  });
  window.addEventListener('pagehide', function () {
    if (navigator.sendBeacon) navigator.sendBeacon(base + 'close');
  });

  /* ---- who is editing ------------------------------------------------- */
  /* As Office Online shows who else has a document open: a circle in the
   * bar for each of the others, in the colour the server gave them, with
   * their initials - after the third, one "+n" for the rest - and a click
   * on them opens the list of everybody, this page's user marked "you".
   * Alone with the document, the bar shows nothing. The server keeps the
   * list (app.c, people_join) and gives it with a poll whenever it changed:
   * the page names the list it has by its number (pg). A name is text from
   * the host: it is set as text, never as markup. */
  var peopleEl = $('people'); /* the place of the circles in the bar        */
  var pg = -1;            /* the number of the list the page has; -1: none   */
  var peopleOpen = false; /* the list of everybody is open                   */
  var peopleLast = null;  /* the list last shown, to draw it again           */
  /* how many circles the bar shows before "+n": three, as Office does -
   * and one in the window of a phone, where three, the status, Save and
   * Close do not fit beside each other (editor.css lets the document's
   * name give way, but the name cannot give way to nothing). The page
   * draws the list again when the window changes across that width, as
   * when a phone is turned. */
  var PEOPLE_SHOWN = 3, PEOPLE_SHOWN_NARROW = 1;
  var peopleNarrow = window.matchMedia ? window.matchMedia('(max-width:480px)') : null;
  /*
  * Function: peopleShown
  *
  * Description: How many circles the bar shows before "+n": three, as Office does
  *              - and one in the window of a phone, where three, the status, Save
  *              and Close do not fit beside each other.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function peopleShown() {
    return peopleNarrow && peopleNarrow.matches ? PEOPLE_SHOWN_NARROW : PEOPLE_SHOWN;
  }
  if (peopleNarrow && peopleNarrow.addEventListener) {
    peopleNarrow.addEventListener('change', function () { if (peopleLast) showPeople(peopleLast); });
  }
  /*
  * Function: firstChar
  *
  * Description: The first character of the word w - a pair of surrogates as one.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       w          string    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function firstChar(w) {
    var c = w.charCodeAt(0);
    return c >= 0xD800 && c <= 0xDBFF && w.length > 1 ? w.substr(0, 2) : w.charAt(0);
  }
  /*
  * Function: initials
  *
  * Description: A name's initials as Office writes them: the first characters of
  *              the first and the last word ("Anna Muster" AM, "Muster, Anna"
  *              MA), one for a single word, in capitals; a question mark for a
  *              name without a word.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       name       string    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function initials(name) {
    var w = name.replace(/[,;()]/g, ' ').split(/\s+/).filter(function (x) { return x.length > 0; });
    if (!w.length) return '?';
    return (firstChar(w[0]) + (w.length > 1 ? firstChar(w[w.length - 1]) : '')).toUpperCase();
  }
  /*
  * Function: personName
  *
  * Description: The name of an entry of the list of who is editing: its n,
  *              without blanks around it - or the page's word for a guest where
  *              the host gave none.
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       p          object ({n, c, me})  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function personName(p) {
    return typeof p.n === 'string' && p.n.trim() ? p.n.trim() : T('js.people_guest');
  }
  /*
  * Function: circle
  *
  * Description: A circle for one who is editing: a span with the initials, in the
  *              colour the server gave (c, one of ten classes). The name is text
  *              from the host and is set as text, never as markup.
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       p          object ({n, c, me})  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function circle(p) {
    var c = document.createElement('span');
    c.className = 'av p' + (typeof p.c === 'number' ? p.c % 10 : 0);
    c.textContent = initials(personName(p));
    return c;
  }
  /*
  * Function: closePeople
  *
  * Description: Closes the list of who is editing, and marks its button as
  *              closed.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes peopleEl and peopleOpen.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function closePeople() {
    var b = peopleEl && peopleEl.querySelector('.pp'), l = peopleEl && peopleEl.querySelector('.plist');
    peopleOpen = false;
    if (b) b.setAttribute('aria-expanded', 'false');
    if (l) l.hidden = true;
  }
  /*
  * Function: showPeople
  *
  * Description: Shows who is editing, as Office Online does: a circle in the bar
  *              for each of the others (me is not true) - after the first
  *              peopleShown of them one "+n" for the rest - which together are a
  *              button that opens the list of everybody, in the order they came,
  *              this page's user marked as "you". Alone with the document the bar
  *              shows nothing. Built anew with every list the server sends; a
  *              list that is open stays open.
  *
  *              The list is kept (peopleLast) to be drawn again when the window
  *              changes across the width of a phone.
  *
  * Parameters:
  *
  *       Parameter  Datatype                      Input/Output/Both
  *       list       Array of object ({n, c, me})  IN
  *
  * Side effects: Changes peopleEl, peopleLast and peopleOpen.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showPeople(list) {
    var others = list.filter(function (p) { return p.me !== true; }), names, btn, box, ul, i, more;
    var most = peopleShown();
    if (!peopleEl) return;
    peopleLast = list;
    while (peopleEl.firstChild) peopleEl.removeChild(peopleEl.firstChild);
    peopleEl.hidden = others.length === 0;
    if (!others.length) { peopleOpen = false; return; }
    names = others.map(personName);
    btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'pp';
    btn.setAttribute('aria-haspopup', 'true');
    btn.setAttribute('aria-expanded', peopleOpen ? 'true' : 'false');
    btn.title = others.length === 1 ? T('js.people_one', names[0]) :
      T('js.people_many', others.length) + ': ' + names.join(', ');
    btn.setAttribute('aria-label', btn.title);
    for (i = 0; i < others.length && i < most; i++) btn.appendChild(circle(others[i]));
    if (others.length > most) {
      more = document.createElement('span');
      more.className = 'av more';
      more.textContent = '+' + (others.length - most);
      btn.appendChild(more);
    }
    /* the list: everybody, in the order they came */
    box = document.createElement('div');
    box.className = 'plist';
    box.setAttribute('role', 'dialog');
    box.setAttribute('aria-label', T('js.people_title'));
    box.hidden = !peopleOpen;
    box.appendChild(document.createElement('p')).textContent = T('js.people_title');
    ul = box.appendChild(document.createElement('ul'));
    list.forEach(function (p) {
      var li = ul.appendChild(document.createElement('li')), nm = document.createElement('span');
      li.appendChild(circle(p));
      nm.className = 'nm';
      nm.textContent = p.me === true ? T('js.people_you', personName(p)) : personName(p);
      nm.title = nm.textContent;
      li.appendChild(nm);
    });
    btn.addEventListener('click', function () {
      peopleOpen = !peopleOpen;
      btn.setAttribute('aria-expanded', peopleOpen ? 'true' : 'false');
      box.hidden = !peopleOpen;
    });
    peopleEl.appendChild(btn);
    peopleEl.appendChild(box);
  }
  /* the list closes as a menu does: Escape, or a click or a touch
   * elsewhere (pointerdown: the first event of every press, a mouse's, a
   * pen's or a finger's - a finger that scrolls the document makes no
   * mousedown at all, only a tap does) */
  document.addEventListener('pointerdown', function (e) {
    if (peopleOpen && peopleEl && !peopleEl.contains(e.target)) closePeople();
  });
  document.addEventListener('keydown', function (e) {
    if (peopleOpen && e.key === 'Escape') closePeople();
  });

  /* ---- the poll -------------------------------------------------------- */
  /* Every second and a half the page asks what is new: what others
   * changed, whether the document has unsaved changes, and what
   * LibreOffice has to say about this view since the last answer. The
   * next poll is scheduled when this one has finished, never on a fixed
   * timer: a poll waits while a save is uploading, and a fixed timer
   * would pile up waiting requests, each holding a server thread.
   *
   * After input of this page it asks sooner, three times: LibreOffice
   * reports the states of the commands - is the text at the cursor bold,
   * can the change be undone - from a timer of its own, a third of a
   * second to more than a second after the input, and the ribbon should
   * not show for that long what was true before. */
  var SOON = [350, 450, 700]; /* ms to the next three polls after input      */
  var soon = SOON.length; /* how many of them have been made since           */
  var polling = false;    /* a poll is underway                              */
  var pollTimer = 0;      /* the timer of the next one                       */
  /*
  * Function: pollIn
  *
  * Description: Sets the next poll to come in ms milliseconds, in place of the
  *              one that was set.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       ms         number    IN
  *
  * Side effects: Changes pollTimer.
  *               Starts the timer of watch.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pollIn(ms) {
    clearTimeout(pollTimer);
    pollTimer = setTimeout(watch, ms);
  }
  /*
  * Function: hurry
  *
  * Description: After input of this page the poll comes sooner, three times
  *              (SOON): LibreOffice reports the states of the commands - is the
  *              text at the cursor bold, can the change be undone - from a timer
  *              of its own, a third of a second to more than a second after the
  *              input, and the ribbon should not show for that long what was true
  *              before. While a poll is underway only the count is set back; the
  *              poll sets the next one itself.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes soon.
  *               Starts the timer (pollIn).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function hurry() {
    soon = 0;
    if (!polling && !ended) pollIn(SOON[soon++]);
  }
  /*
  * Function: watch
  *
  * Description: The poll (GET events): what others changed and what LibreOffice
  *              has to say about this view since the last answer (sync), whether
  *              the document has unsaved changes, and - where the list changed,
  *              which the page names by its number (pg) - who is editing.
  *
  *              The next poll is set when this one has ended, never on a fixed
  *              timer: a poll waits while a save is uploading, and a fixed timer
  *              would pile up waiting requests, each holding a thread of the
  *              server. Every second and a half; sooner after input (hurry).
  *              Never two at a time, and none after the end.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes pg, pollTimer, polling and soon.
  *               Sends the request. Shows what came (sync, setUnsaved,
  *               showPeople). Starts the timer of the next poll.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function watch() {
    pollTimer = 0;
    if (ended || polling) return;
    polling = true;
    get('events?vs=' + vs + (pg >= 0 ? '&pg=' + pg : '')).then(function (r) {
      return r && r.ok ? r.json() : null;
    }).then(function (j) {
      if (!j) return;
      sync(j, false);
      setUnsaved(j.unsaved === true);
      /* who is editing, where the list changed */
      if (typeof j.pg === 'number' && Array.isArray(j.people)) {
        pg = j.pg;
        showPeople(j.people);
      }
    }).catch(function () {}).then(function () {
      polling = false;
      if (!ended) pollIn(soon < SOON.length ? SOON[soon++] : 1500);
    });
  }

  /* ---- opening --------------------------------------------------------- */
  /* "again": the document's last edit session is still being closed on
   * the server - a reload of this page runs into that. It takes a moment;
   * the page asks again instead of showing a failure. */
  var opens = 0;
  var WHY_NOT = {
    locked: 'js.open_locked',
    here: 'js.open_here',
    refused: 'js.open_refused',
    full: 'js.open_full',
    farm: 'js.open_farm',
    sheets: 'js.open_sheets',
    kind: 'js.open_kind',
    /* the LibreOffice of the server draws no workbook (LibreOffice 25.8
     * and later on Windows): the log says what the administrator can do */
    draw: 'js.open_draw',
    /* a presentation of more slides than are edited (256) */
    slides: 'js.open_slides'
  };
  /*
  * Function: openDoc
  *
  * Description: Opens the document (POST load) and starts the page with the
  *              answer: the document's size in twips, the zoom that follows from
  *              the window - twice, as a scroll bar may have come with the
  *              document and taken some of the width -, the keyboard, the fonts
  *              and styles of an editor, the pages of a text, and the first poll.
  *
  *              An answer that asks to come again - the document's last edit
  *              session is still being closed on the server, which a reload of
  *              the page runs into - is followed after 700 ms, twelve times at
  *              most. A document that cannot be opened is said, with the server's
  *              reason where it gave one (WHY_NOT); so is one that could not even
  *              be asked for. A reading view shows the PDF instead (toPdf).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes docH, docW, keys, opens, paper, wait and zoomMode.
  *               Sends the request. Starts the timer of a repeat. Moves the
  *               focus.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A request that fails is said to have failed
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function openDoc() {
    /* (no answer at all - the connection failed, or what came is not
     * JSON - is an answer that says no: the page says that the document
     * could not be opened instead of going on saying that it is being
     * opened) */
    post('load')
      .then(function (r) { return r && r.ok ? r.json() : null; })
      .catch(function () { return null; })
      .then(function (j) {
        if (ended) return;
        if (j && j.again && opens++ < 12) { setTimeout(openDoc, 700); return; }
        if (!j || !j.ok) {
          /* a reading view shows the PDF where it cannot show the document
           * itself - too many are open in reading views, the file is not
           * what its name says; the log of the server says which */
          if (READ) { toPdf(); return; }
          if (wait) wait.textContent = T((j && WHY_NOT[j.why]) || 'js.open_failed');
          return;
        }
        docW = j.w;
        docH = j.h;
        if (wait) wait.hidden = true;
        /* a sheet is shown at the zoom chosen - 100 % to begin with - and
         * not fitted to the window as a page is; its tabs come with the
         * first answer about the view (showSheets) */
        if (SHEET) zoomMode = 'set';
        autoZoom();
        /* a scroll bar may have come with the document and taken some of
         * the width */
        autoZoom();
        fitRibbon();
        if (keys) keys.focus({preventScroll: true});
        /* a reading view: the keys that scroll scroll the document, and the
         * status bar says which page is in the window; it has no fonts and
         * styles to choose */
        if (READ) paper.focus({preventScroll: true}); else lists();
        /* a text's pages: their borders, and in a reading view the page in
         * the window */
        if (!SHEET) getPages();
        hurry();
      });
  }
  fitRibbon();
  openDoc();
})();
