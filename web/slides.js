/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * slides.js - a presentation, a slide at a time (from 0.30.640)
 *
 * The page of a presentation in the reading view, and the page Skype for
 * Business shows in a meeting where a presentation is shared (the WOPI
 * actions present and attend). LibreOffice on the server paints the
 * slides (lokworker.c, LO_TILE); this script fetches them and paints them
 * on a canvas, fitted to the window:
 *
 *   - read       the reading view: the slides as small pictures beside
 *                the one shown, the arrows, a slide show on the whole
 *                screen, Print (the PDF);
 *   - presenter  the same in a meeting; the slide the presenter shows is
 *                told to the server (POST slide?n=), for the attendees;
 *   - attendee   the slide the presenter shows, and nothing to click: the
 *                page asks every second and a half which one it is (GET
 *                state).
 *
 * Written for the browser built into the Skype for Business client as
 * well, which is Internet Explorer's engine: ECMAScript 5 and nothing
 * younger - no let, const or arrow functions, no fetch and no Promise, no
 * Map, no new ImageData, no TypedArray fill - XMLHttpRequest for the
 * requests, and a canvas, which Internet Explorer has from version 9 on
 * (the page asks for its newest mode: X-UA-Compatible, app.c). The
 * Subscription Edition of Skype for Business shares presentations as such
 * a page only (HTML5); up to 0.30.630 it was the PDF in a frame, which
 * that browser does not show.
 *
 * Where the presentation cannot be opened by a LibreOffice of the server
 * (as many documents are open in the reading view as allowed, or
 * LibreOffice draws black, lokworker.c, sheet_drawn), the reading view
 * turns into the PDF view, and the meeting's page shows the PDF in a
 * frame, as before 0.30.640 - for the browsers that show it.
 *
 * It talks to /oo/s/<session>/... on its own origin and to nothing else,
 * and every text from the server or the document goes into the page with
 * textContent. The addresses below the session:
 *   POST load               the presentation is opened: {ok, w, h (the size
 *                           of a slide in twips), kind:"slides", parts}
 *   GET  tile?part=<slide>&x&y&tw&th&cw&ch&z=0
 *                           a piece of a slide, in bands (tile.h)
 *   GET  events             the poll: whether the presentation is still open
 *   POST close              the page is left
 *   POST slide?n=<1..>      the presenter shows slide n
 *   GET  state              {slide, gen, presenter}: the slide shown
 *   GET  view.pdf           the PDF (Print; the fallback of a meeting)
 *   GET  pdfview            the PDF view (the fallback of the reading view)
 */
(function () {
  'use strict';

  /*
  * Function: $
  *
  * Description: The element of the page with this id (slides.html, and the bar
  *              app.c writes above it), or null where the page has none.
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
  /* the page's body: its data attributes say which page this is (app.c:
   * the session, the role, whether a meeting shows the PDF), its classes
   * what it shows - attendee, and show while the slide show is on */
  var body = document.body;
  /* the texts of the page's language: data of the page (app.c,
   * edit_frame_page), as in editor.js; the key where one is missing */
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
  var sid = body.getAttribute('data-sid') || '';
  /* read, presenter or attendee (app.c says which) */
  var role = body.getAttribute('data-role') || 'read';
  var PRES = role === 'presenter', ATT = role === 'attendee', BCAST = PRES || ATT;
  var base = '/oo/s/' + sid + '/';
  /* The parts of the page. slides.html: the stage with the canvas of the
   * slide (cv), the list of the small pictures beside it, the line shown
   * while the presentation is being opened and the one shown when the
   * page has ended; below them the count and the buttons - back, on and
   * the slide show. The bar above them is app.c's, and its status line is
   * the place of the attendee's note. */
  var stage = $('stage'), cv = $('slide'), thumbs = $('thumbs'), waitEl = $('wait'), endedEl = $('ended'),
      countEl = $('s-slide'), statusEl = $('status'),
      bPrev = $('b-prev'), bNext = $('b-next'), bShow = $('b-show');

  var docW = 0, docH = 0;      /* the size of a slide, in twips          */
  var parts = 0;               /* how many slides; 0 until loaded          */
  var cur = 0;                 /* the slide shown, from 0                  */
  var ended = false;           /* nothing more is asked of the server      */
  var pdfMode = false;         /* a meeting's page shows the PDF instead   */
  var nonce = 0;               /* see request                              */
  var closed = false;          /* the page has said it is left             */

  if (ATT) body.className += ' attendee';
  if (ATT && thumbs) thumbs.hidden = true;

  /* ---- requests ------------------------------------------------------- */
  /*
  * Function: request
  *
  * Description: A request to the session: method (GET or POST) and the address
  *              below the session (path). done(answer, status) is called when it
  *              has ended: answer is the text - or with binary the bytes, an
  *              ArrayBuffer - if the status is 200, else null; the status is 0
  *              where no answer came.
  *
  *              404 and 401: the session is gone (it expired, or the server was
  *              restarted); 410: the presentation was closed on the server, its
  *              LibreOffice failed (app.c, edit_ended). Both are said to the page
  *              (end) before done is called.
  *
  *              The questions that are asked again and again (state, events) are
  *              given a number that changes by their callers (again): Internet
  *              Explorer answers a GET it has answered before from its cache even
  *              where the answer says no-store, and an attendee would never see
  *              the presenter move on.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       method     string    IN
  *       path       string    IN
  *       binary     boolean   IN
  *       done       function  IN
  *
  * Side effects: Sends the request (XMLHttpRequest). Ends what the page does on
  *               401, 404 and 410 (end).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function request(method, path, binary, done) {
    var x = new XMLHttpRequest(), called = false;
    /*
    * Function: finish
    *
    * Description: Hands the answer and the status to done, the first time it is
    *              called, and does nothing after that. A request that cannot be
    *              sent may say so twice - send throws, and the request reports its
    *              end as well - and the callers count what they have underway (out,
    *              telling): they must hear of a request's end once.
    *
    * Parameters:
    *
    *       Parameter  Datatype                       Input/Output/Both
    *       answer     string or ArrayBuffer or null  IN
    *       st         number                         IN
    *
    * Side effects: Changes called.
    *               Calls done.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function finish(answer, st) {
      if (called) return;
      called = true;
      done(answer, st);
    }
    x.open(method, base + path, true);
    if (binary) x.responseType = 'arraybuffer';
    x.onreadystatechange = function () {
      var st;
      if (x.readyState !== 4) return;
      st = x.status;
      if (st === 404 || st === 401) { end('session'); finish(null, st); return; }
      if (st === 410) { end('ended'); finish(null, st); return; }
      finish(st === 200 ? (binary ? x.response : x.responseText) : null, st);
    };
    try {
      x.send(method === 'POST' ? '' : null);
    } catch (e) {
      finish(null, 0);
    }
  }
  /*
  * Function: again
  *
  * Description: path with a parameter r added that no request of this page had
  *              before; see request for why.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       path       string    IN
  *
  * Side effects: Changes nonce.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function again(path) { return path + (path.indexOf('?') < 0 ? '?' : '&') + 'r=' + (++nonce); }
  /*
  * Function: parse
  *
  * Description: What the JSON text t stands for; null where t is empty or is not
  *              JSON. The callers take null as no answer: whatever came instead
  *              of the answer asked for (a page of a proxy, nothing) is none.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       t          string or null  IN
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
  function parse(t) {
    if (!t) return null;
    try { return JSON.parse(t); } catch (e) { return null; }
  }

  /* ---- the end -------------------------------------------------------- */
  /*
  * Function: end
  *
  * Description: The page cannot go on as it is, and why.
  *
  *              'session': the session is gone. Nothing more is asked of the
  *              server (ended), and the page says so in place of the slide: a
  *              meeting's page that the presentation is no longer shown here, the
  *              reading view that it has expired and is opened again from the
  *              document library.
  *
  *              'ended': the presentation's LibreOffice is gone. The page goes on
  *              with the PDF, which a LibreOffice of its own makes (toPdf); a
  *              meeting's page that shows the PDF already stays as it is.
  *
  *              Called again after the session is gone it does nothing.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       why        string    IN
  *
  * Side effects: Changes ended, endedEl and waitEl.
  *               Shows the text of the end and hides the line that says the
  *               presentation is being opened.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function end(why) {
    if (ended) return;
    if (why === 'ended') {
      if (!pdfMode) toPdf();
      return;
    }
    ended = true;
    if (waitEl) waitEl.hidden = true;
    if (!endedEl) return;
    endedEl.textContent = BCAST
      ? T('js.show_ended')
      : T('js.show_expired');
    endedEl.hidden = false;
  }
  /*
  * Function: toPdf
  *
  * Description: The PDF in place of the slides, where they cannot be had (load
  *              answered that this is no presentation LibreOffice can show, or
  *              its LibreOffice is gone).
  *
  *              The reading view becomes the PDF view: its address replaces this
  *              page's in the browser's history, so that Back does not come back
  *              to a page that can only turn into the PDF view again.
  *
  *              A meeting's page stays - an attendee has to go on following the
  *              presenter - and shows the PDF in a frame, at the slide shown
  *              (pdfShow). The canvas, the small pictures and the button of the
  *              slide show are hidden: they are of the slides. Called again it
  *              does nothing.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes bShow, cv, ended, pdfMode, stage, thumbs and waitEl.
  *               Leaves the page (location.replace) in the reading view. In a
  *               meeting adds the frame with the id pdf to the stage.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function toPdf() {
    var frame;
    if (!BCAST) { ended = true; location.replace(base + 'pdfview'); return; }
    if (pdfMode) return;
    pdfMode = true;
    if (cv) cv.hidden = true;
    if (thumbs) thumbs.hidden = true;
    if (waitEl) waitEl.hidden = true;
    if (bShow) bShow.hidden = true;
    frame = document.createElement('iframe');
    frame.id = 'pdf';
    frame.title = T('js.presentation');
    stage.appendChild(frame);
    pdfShow();
  }
  /*
  * Function: pdfShow
  *
  * Description: A meeting's PDF at the slide shown - the page of that number
  *              (#page=, which the PDF viewers of the browsers follow) - and the
  *              count below it.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sets the address of the frame with the id pdf, which loads it.
  *               Writes the count (count).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pdfShow() {
    var frame = $('pdf');
    if (frame) frame.src = base + 'view.pdf#page=' + (cur + 1);
    count();
  }

  /* ---- the pieces of a slide ------------------------------------------ */
  /* A slide is fetched in pieces of at most TILE by TILE pixels (a tile;
   * the server takes up to 1024, wframe.h), each the twips of the slide
   * that fall on its pixels. The answer is in bands of BAND rows, packed
   * (tile.h, TILE_BAND_ROWS); z=0 says the page has none of them, so all
   * come. */
  var TILE = 512, BAND = 32;
  /*
  * Function: unpack
  *
  * Description: The answer for a tile (buf; tile.h, tile_bands) into the pixels
  *              of img, which is cw by ch pixels. True if the answer was exactly
  *              that tile: as many bands as ch has (BAND rows each, the last what
  *              is left), every band with its pixels (the byte 1 - a band without
  *              them is answered only to a page that said it has it, and this one
  *              says z=0), and every band's packed pixels ending exactly where
  *              the band's rows do, with nothing behind the last. False
  *              otherwise, and img is then not to be used: it may be filled in
  *              part.
  *
  *              Every length is held against what came and against the band's
  *              room before a byte is read or written by it: the answer comes
  *              over the network and is not trusted to be what the server sent.
  *
  *              Written byte by byte - Internet Explorer has neither fill for a
  *              typed array nor a constructor for an ImageData.
  *
  * Parameters:
  *
  *       Parameter  Datatype     Input/Output/Both
  *       buf        ArrayBuffer  IN
  *       cw         number       IN
  *       ch         number       IN
  *       img        ImageData    IN/OUT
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
  function unpack(buf, cw, ch, img) {
    var b = new Uint8Array(buf), d = img.data, n, i, at = 1, len, end, o, oend, c, k, j, r, g, bl, a;
    if (b.length < 1) return false;
    n = b[0];
    if (n !== Math.ceil(ch / BAND)) return false;
    for (i = 0; i < n; i++) {
      /* the band's number (8 bytes), and 1: its pixels follow */
      if (at + 13 > b.length || b[at + 8] !== 1) return false;
      at += 9;
      /* the highest byte multiplied, not shifted: << 24 makes a negative
       * number of a byte of 128 or more, and the length is to be the
       * number the answer has there, whatever it is - it is held against
       * what came (end) before a byte is read by it */
      len = b[at] * 16777216 + (b[at + 1] << 16 | b[at + 2] << 8 | b[at + 3]);
      at += 4;
      end = at + len;
      if (end > b.length) return false;
      o = i * BAND * cw * 4;
      oend = Math.min((i + 1) * BAND, ch) * cw * 4;
      while (at < end && o < oend) {
        c = b[at++];
        if (c < 0x40) {                         /* this pixel, c + 1 times */
          k = c + 1;
          if (at + 4 > end || o + k * 4 > oend) return false;
          r = b[at]; g = b[at + 1]; bl = b[at + 2]; a = b[at + 3];
          at += 4;
          for (j = 0; j < k; j++) { d[o] = r; d[o + 1] = g; d[o + 2] = bl; d[o + 3] = a; o += 4; }
        } else if (c < 0x80) {                  /* c - 0x3F white pixels */
          k = (c - 0x3F) * 4;
          if (o + k > oend) return false;
          for (j = 0; j < k; j++) d[o++] = 255;
        } else if (c < 0xC0) {                  /* c - 0x7F pixels as they are */
          k = (c - 0x7F) * 4;
          if (at + k > end || o + k > oend) return false;
          for (j = 0; j < k; j++) d[o++] = b[at++];
        } else {                                /* c - 0xBF greys, a byte each */
          k = c - 0xBF;
          if (at + k > end || o + k * 4 > oend) return false;
          for (j = 0; j < k; j++) { g = b[at++]; d[o] = g; d[o + 1] = g; d[o + 2] = g; d[o + 3] = 255; o += 4; }
        }
      }
      if (o !== oend || at !== end) return false;
    }
    return at === b.length;
  }

  /*
  * Function: newJob
  *
  * Description: A job: slide n (from 0) to be painted at pw by ph pixels onto
  *              canvas - the big picture's own canvas, or the one of a small
  *              picture beside it - in tiles of at most step by step pixels.
  *              Returns {n, cv, ctx, tiles, left}: each tile with its pixels (x,
  *              y, w, h), its twips of the slide (tx, ty, tw, th), its state (0
  *              to be fetched, 1 asked for, 2 painted), how often it was asked
  *              for in vain (tries) and the time before which it is not asked for
  *              again (after); left is how many tiles are not painted yet.
  *
  * Parameters:
  *
  *       Parameter  Datatype           Input/Output/Both
  *       n          number             IN
  *       canvas     HTMLCanvasElement  IN/OUT
  *       pw         number             IN
  *       ph         number             IN
  *       step       number             IN
  *
  * Side effects: Sets the canvas' size, which empties it.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function newJob(n, canvas, pw, ph, step) {
    var job = {n: n, cv: canvas, ctx: canvas.getContext('2d'), tiles: [], left: 0}, x, y, w, h, tx, ty;
    canvas.width = pw;
    canvas.height = ph;
    for (y = 0; y < ph; y += step) {
      for (x = 0; x < pw; x += step) {
        w = Math.min(step, pw - x);
        h = Math.min(step, ph - y);
        /* the twips of a tile end where those of the next begin - rounded
         * once, from the pixel where they meet - so no line of the slide
         * is painted twice or not at all */
        tx = Math.round(x * docW / pw);
        ty = Math.round(y * docH / ph);
        job.tiles.push({x: x, y: y, w: w, h: h, tx: tx, ty: ty,
                        tw: Math.round((x + w) * docW / pw) - tx, th: Math.round((y + h) * docH / ph) - ty,
                        state: 0, tries: 0, after: 0});
      }
    }
    job.left = job.tiles.length;
    return job;
  }

  /* the size the slides are shown at, and the pictures made at it: a
   * size of the window that changed makes new ones (layout) */
  var size = null;             /* {w, h: CSS pixels; pw, ph: the canvas'}  */
  var epoch = 0;               /* changes with the size                    */
  var cache = {}, order = [];  /* slide -> job at the size; oldest first   */
  var keep = 3;                /* how many slides are kept painted         */
  var out = 0;                 /* tiles asked for and not answered         */
  var wake = 0;                /* when the first tile that waits can be
                                * asked for again (ms); 0: none waits      */

  /*
  * Function: slideJob
  *
  * Description: The job of slide n (from 0) at the size the slide is shown at:
  *              the one kept, which becomes the newest of those kept, or a new
  *              one with a canvas of its own. No more than keep jobs stay - each
  *              is a canvas of megabytes (layout) - and the oldest go first;
  *              never the slide shown and the one after it, which are the two
  *              being fetched.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       n          number    IN
  *
  * Side effects: Changes cache and order.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function slideJob(n) {
    var job = cache[n], i;
    if (job) {
      i = order.indexOf(n);
      if (i >= 0) order.splice(i, 1);
      order.push(n);
      return job;
    }
    job = newJob(n, document.createElement('canvas'), size.pw, size.ph, TILE);
    cache[n] = job;
    order.push(n);
    /* the slides kept are the ones looked at last - never the one shown
     * and the next, which are the ones asked for */
    for (i = 0; order.length > keep && i < order.length; ) {
      if (order[i] === cur || order[i] === cur + 1) { i++; continue; }
      delete cache[order[i]];
      order.splice(i, 1);
    }
    return job;
  }

  /*
  * Function: nextTile
  *
  * Description: The next tile to ask for at the time now (milliseconds), as {job,
  *              tile}; null where there is none now. First the slide shown; once
  *              that is complete the slide after it, so that it is there when the
  *              presenter moves on, and the small pictures in sight.
  *
  *              A tile that was not answered waits (after) - wake is set to the
  *              earliest time one of them can be asked for again, for pump's
  *              timer. One that was asked for more than twenty times in vain is
  *              left alone until somebody comes to its slide anew (go): the
  *              server is spared a page that asks for ever.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       now        number    IN
  *
  * Side effects: Changes wake.
  *               Makes the jobs of the slide shown and the next where they are
  *               not kept (slideJob).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function nextTile(now) {
    var list = [], i, j, job, t;
    if (!size) return null;
    job = slideJob(cur);
    list.push(job);
    if (!job.left && cur + 1 < parts) list.push(slideJob(cur + 1));
    if (!job.left) list = list.concat(thumbsInSight());
    for (i = 0; i < list.length; i++) {
      job = list[i];
      if (!job.left) continue;
      for (j = 0; j < job.tiles.length; j++) {
        t = job.tiles[j];
        if (t.state !== 0 || t.tries > 20) continue;
        if (t.after > now) { wake = wake ? Math.min(wake, t.after) : t.after; continue; }
        return {job: job, tile: t};
      }
    }
    return null;
  }

  /*
  * Function: retry
  *
  * Description: Gives the tiles of job that are not painted yet their tries back,
  *              to be asked for at once. nextTile leaves a tile alone that was
  *              asked for more than twenty times in vain; this is how it is taken
  *              up again (go).
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       job        object (job)  IN/OUT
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
  function retry(job) {
    var i, t;
    for (i = 0; i < job.tiles.length; i++) {
      t = job.tiles[i];
      if (t.state === 0) { t.tries = 0; t.after = 0; }
    }
  }

  var timer = 0;               /* pump's timer for a tile that waits; 0: none */
  /*
  * Function: pump
  *
  * Description: Asks for tiles until two are underway (fetchTile), and sets a
  *              timer for the earliest tile that has to wait. Called whenever
  *              there may be something to ask for: an answer came, the slide or
  *              the size changed, the small pictures were scrolled.
  *
  *              Two at a time, as the editor asks: LibreOffice paints one after
  *              the other anyway, and a page that asked for all at once would
  *              hold up every other reader of the presentation behind its own.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes timer and wake.
  *               Sends requests (fetchTile). Starts a timer that calls pump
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
  function pump() {
    var now, next;
    if (ended || pdfMode || !parts) return;
    now = new Date().getTime();
    wake = 0;
    while (out < 2) {
      next = nextTile(now);
      if (!next) break;
      fetchTile(next.job, next.tile);
    }
    if (wake && !timer) timer = setTimeout(function () { timer = 0; pump(); }, wake - now + 20);
  }

  /*
  * Function: fetchTile
  *
  * Description: Asks the server for the tile t of job, and paints the answer onto
  *              the job's canvas. The big picture is shown anew when the tile is
  *              of the slide shown (show). An answer that is not the tile (503:
  *              the server is busy; unpack refuses it) puts the tile back to be
  *              asked for later, longer every time (300 ms a try, at most 3 s).
  *
  *              An answer for a size that is no longer shown is dropped: the
  *              window changed while the request was underway (epoch), and its
  *              job is no longer kept.
  *
  * Parameters:
  *
  *       Parameter  Datatype       Input/Output/Both
  *       job        object (job)   IN/OUT
  *       t          object (tile)  IN/OUT
  *
  * Side effects: Changes out.
  *               Sends the request. Calls pump when the answer is in.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fetchTile(job, t) {
    var ep = epoch, big = cache[job.n] === job;
    t.state = 1;
    out++;
    request('GET', 'tile?part=' + job.n + '&x=' + t.tx + '&y=' + t.ty + '&tw=' + t.tw + '&th=' + t.th +
            '&cw=' + t.w + '&ch=' + t.h + '&z=0', true, function (buf) {
      var img = null;
      out--;
      if (ended || pdfMode) return;
      /* a tile of a size that is no longer shown goes nowhere */
      if (big && ep !== epoch) { pump(); return; }
      if (buf) {
        img = job.ctx.createImageData(t.w, t.h);
        if (!unpack(buf, t.w, t.h, img)) img = null;
      }
      if (img) {
        job.ctx.putImageData(img, t.x, t.y);
        t.state = 2;
        job.left--;
        if (big && job.n === cur) show(false);
      } else {
        /* not an answer (503: the server is busy): asked again later,
         * longer every time */
        t.state = 0;
        t.tries++;
        t.after = new Date().getTime() + Math.min(3000, 300 * t.tries);
      }
      pump();
    });
  }

  /* ---- the slide shown ------------------------------------------------ */
  var shown = -1;              /* the slide on the canvas                  */
  var movedAt = 0;             /* when the page last went to another slide;
                                * 0: it has not gone to any yet            */
  /*
  * Function: show
  *
  * Description: Paints the slide shown (cur) from its job's canvas onto the
  *              canvas of the page.
  *
  *              Another slide replaces the one on the page when it is complete -
  *              a slide that came in pieces would show its pieces - or 0.6 s
  *              after the page went to it (movedAt), when what there is is better
  *              than the slide before. force paints what there is at once: the
  *              first slide, a new size, the timer of go.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       force      boolean   IN
  *
  * Side effects: Changes cv, shown and waitEl.
  *               Paints on the page's canvas and shows it; hides the line that
  *               says the presentation is being opened.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function show(force) {
    var job = cache[cur], ctx;
    if (!job || !size || pdfMode) return;
    if (job.left && shown !== cur && shown >= 0 && !force && new Date().getTime() - movedAt < 600) return;
    ctx = cv.getContext('2d');
    ctx.clearRect(0, 0, cv.width, cv.height);
    ctx.drawImage(job.cv, 0, 0);
    shown = cur;
    if (cv.hidden) cv.hidden = false;
    if (waitEl) waitEl.hidden = true;
  }

  /*
  * Function: layout
  *
  * Description: The size the slide is shown at: as large as the stage lets it be
  *              at the slide's proportions, in the middle, with a margin of 16
  *              pixels unless it is the slide show.
  *
  *              The canvas has a pixel for every pixel of the screen
  *              (devicePixelRatio, up to 2) within what the server paints: at
  *              least 2.5 twips a pixel (wframe.h allows 15/8; the tiles' twips
  *              are rounded) and at most 1500 - beyond that nothing is laid out.
  *
  *              A size other than the one before makes everything painted so far
  *              worthless: the jobs kept are dropped, answers underway are told
  *              apart by epoch (fetchTile), and the slide shown is fetched anew.
  *              How many slides are kept painted follows from the size: as many
  *              as fit into some 64 MB, three at least and eight at most.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes cache, cv, epoch, keep, order, shown and size.
  *               Places and sizes the page's canvas, which empties it. Sends
  *               requests (pump).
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
    var sw, sh, m, w, h, dpr, pw, ph;
    if (!parts || pdfMode) return;
    sw = stage.clientWidth;
    sh = stage.clientHeight;
    m = showing() ? 0 : 16;
    if (sw - 2 * m < 16 || sh - 2 * m < 16) return;
    w = sw - 2 * m;
    h = Math.round(w * docH / docW);
    if (h > sh - 2 * m) {
      h = sh - 2 * m;
      w = Math.round(h * docW / docH);
    }
    dpr = Math.min(2, Math.max(1, window.devicePixelRatio || 1));
    pw = Math.max(1, Math.round(w * dpr));
    ph = Math.max(1, Math.round(h * dpr));
    if (docW / pw < 2.5 || docH / ph < 2.5) {
      dpr = Math.min(docW / 2.5 / w, docH / 2.5 / h);
      pw = Math.max(1, Math.floor(w * dpr));
      ph = Math.max(1, Math.floor(h * dpr));
    }
    if (docW / pw > 1500 || docH / ph > 1500) return;
    cv.style.width = w + 'px';
    cv.style.height = h + 'px';
    cv.style.left = Math.floor((sw - w) / 2) + 'px';
    cv.style.top = Math.floor((sh - h) / 2) + 'px';
    if (size && size.pw === pw && size.ph === ph) return;
    size = {w: w, h: h, pw: pw, ph: ph};
    /* a megabyte or more each: as many kept as fit into some 64 MB */
    keep = Math.max(3, Math.min(8, Math.floor(64 * 1024 * 1024 / (pw * ph * 4))));
    epoch++;
    cache = {};
    order = [];
    cv.width = pw;
    cv.height = ph;
    shown = -1;
    slideJob(cur);
    show(true);
    pump();
  }

  /* ---- moving ----------------------------------------------------------- */
  /*
  * Function: count
  *
  * Description: The line below the slide: "Slide 2 of 7" in the page's language
  *              ("Slide 2" while the number of slides is not known), for an
  *              attendee the note that the page follows the presenter, and
  *              whether the arrows can be clicked - not by an attendee, not
  *              before the first slide and not after the last.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes bNext, bPrev, countEl and statusEl.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function count() {
    /* "Slide 2 of 7" in the page's language (it was English in every
     * language up to 0.53.0) */
    var t = parts ? T('js.slide_of', cur + 1, parts) : T('js.slide_n', cur + 1);
    if (countEl) countEl.textContent = t;
    if (statusEl && ATT) statusEl.textContent = T('js.following');
    if (bPrev) bPrev.disabled = ATT || cur <= 0;
    if (bNext) bNext.disabled = ATT || (parts > 0 && cur >= parts - 1);
  }

  /*
  * Function: go
  *
  * Description: Goes to slide n (from 0; a number outside the presentation is
  *              brought to its first or last slide): the count, the mark on its
  *              small picture, for the presenter the word to the server (tell),
  *              and the slide itself - at once if it is complete, else when it is
  *              or after 0.6 s what there is of it (show). A meeting's page that
  *              shows the PDF goes to the page of that number instead.
  *
  *              Does nothing before the presentation is loaded, and nothing where
  *              n is the slide already shown.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       n          number    IN
  *
  * Side effects: Changes cur, movedAt and tjobs.
  *               Gives the tiles of the slide and of its small picture that are
  *               not painted their tries back (retry). Sends requests (tell,
  *               pump). Starts the timer that shows an incomplete slide.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       Tiles the page gave up are asked for again at the next visit
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function go(n) {
    if (!parts && !pdfMode) return;
    if (n < 0) n = 0;
    if (parts && n > parts - 1) n = parts - 1;
    if (n === cur && (shown === cur || pdfMode)) return;
    cur = n;
    movedAt = new Date().getTime();
    count();
    mark();
    if (PRES) tell();
    if (pdfMode) { pdfShow(); return; }
    if (size) {
      /* a tile the page stopped asking for (nextTile) is asked for again
       * when somebody comes to its slide anew: the slide would keep a
       * hole, and its small picture stay empty, until the window changed
       * its size otherwise */
      retry(slideJob(cur));
      if (tjobs[cur]) retry(tjobs[cur]);
      show(false);
      /* what there is after 0.6 s, if the slide has not come complete */
      setTimeout(function () { if (cur === n && shown !== n) show(true); }, 620);
      pump();
    }
  }

  /* The presenter's slide, to the server: one request at a time, and the
   * latest slide - a presenter who goes on twice quickly would otherwise
   * have two requests underway, whose answers may come in either order,
   * and the attendees left on the slide before. */
  var telling = false;         /* a slide is being told                    */
  var told = -1;               /* the slide the server was told last       */
  var untold = 0;              /* how often in a row telling it has failed */

  /*
  * Function: tell
  *
  * Description: Tells the server the slide the presenter shows (POST slide?n=,
  *              counted from 1), for the attendees. One request at a time, and
  *              the slide shown when it is sent: a presenter who goes on twice
  *              quickly would otherwise have two requests underway, whose answers
  *              may come in either order, and the attendees left on the slide
  *              before. When the answer is in, a slide gone to meanwhile is told.
  *
  *              A request that was not answered with 200 is repeated - after a
  *              second, then two, ten at most - until one is: the attendees are
  *              on another slide than the presenter for as long as the server
  *              does not know.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes telling, told and untold.
  *               Sends the request. Starts the timer of a repeat.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A slide the server was not told is told again
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function tell() {
    if (telling || told === cur || ended) return;
    telling = true;
    told = cur;
    request('POST', 'slide?n=' + (cur + 1), false, function (answer) {
      telling = false;
      if (answer === null && !ended) {
        /* the server was not told (the answer did not come, or it came
         * from a proxy that was busy): the attendees are still on the
         * slide before. Told again in a moment - the slide shown then -
         * and after a longer moment every time, at most ten seconds. */
        told = -1;
        untold++;
        setTimeout(tell, Math.min(10000, 1000 * untold));
        return;
      }
      untold = 0;
      tell();
    });
  }

  /* An attendee asks which slide the presenter shows; gen changes with
   * every move of the presenter. Asked again when the answer is in, so
   * there is never more than one question underway. */
  var gen = -1;
  /*
  * Function: follow
  *
  * Description: An attendee's question which slide the presenter shows (GET
  *              state), and the move to it. gen changes with every move of the
  *              presenter, also one to the slide before and back, so the page
  *              goes only where it has not been told to go yet. Asked again a
  *              second and a half after the answer is in - there is never more
  *              than one question underway - until the session is gone.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes gen.
  *               Sends the request. Goes to the presenter's slide (go). Starts
  *               the timer of the next question.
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
    if (ended) return;
    request('GET', again('state'), false, function (t) {
      var j = parse(t);
      if (j && typeof j.slide === 'number' && j.gen !== gen) {
        gen = j.gen;
        go(j.slide - 1);
      }
      if (!ended) setTimeout(follow, 1500);
    });
  }

  /*
  * Function: poll
  *
  * Description: The reading view's question whether its presentation is still
  *              open (GET events), every twenty seconds: an answer 410 turns it
  *              into the PDF view (request, end), and the question keeps its
  *              session alive while somebody looks at one slide for long - a
  *              session nobody asks for expires.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sends the request. Starts the timer of the next question.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function poll() {
    if (ended || pdfMode) return;
    request('GET', again('events'), false, function () {
      if (!ended && !pdfMode) setTimeout(poll, 20000);
    });
  }

  /* ---- the small pictures ---------------------------------------------- */
  var tjobs = [];              /* their jobs, by slide; none for an attendee
                                * and where they cannot be painted
                                * (buildThumbs)                            */
  /*
  * Function: thumbJob
  *
  * Description: The small picture of slide i (from 0): a button with the slide's
  *              number and a canvas of w by h CSS pixels, added to the list
  *              beside the slide, which goes to the slide when clicked. Returns
  *              its job (newJob) of cw by ch pixels - one tile, the whole slide
  *              small - with the button as btn.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       i          number    IN
  *       cw         number    IN
  *       ch         number    IN
  *       w          number    IN
  *       h          number    IN
  *
  * Side effects: Changes thumbs.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function thumbJob(i, cw, ch, w, h) {
    var btn = document.createElement('button'), num = document.createElement('span');
    var c = document.createElement('canvas'), job;
    btn.type = 'button';
    btn.className = 'thumb';
    btn.title = T('js.slide_n', i + 1);
    num.className = 'n';
    num.textContent = String(i + 1);
    c.style.width = w + 'px';
    c.style.height = h + 'px';
    btn.appendChild(num);
    btn.appendChild(c);
    btn.addEventListener('click', function () { go(i); });
    thumbs.appendChild(btn);
    /* one tile: the whole slide, small */
    job = newJob(i, c, cw, ch, 1024);
    job.btn = btn;
    return job;
  }
  /*
  * Function: buildThumbs
  *
  * Description: The small pictures of all slides, 150 pixels wide or high at
  *              most, with a pixel for every pixel of the screen
  *              (devicePixelRatio, up to 2). None for an attendee, who has
  *              nothing to click, and none - the list is hidden - where the
  *              server would not paint a slide that small or that fine (wframe.h:
  *              2.5 to 1500 twips a pixel, as in layout). They are fetched as
  *              they come in sight (nextTile, thumbsInSight); scrolling the list
  *              asks for more.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes thumbs and tjobs.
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
    var w = 150, h, dpr, i;
    if (!thumbs || ATT) return;
    h = Math.round(w * docH / docW);
    if (h > 150) { h = 150; w = Math.round(h * docW / docH); }
    dpr = Math.min(2, Math.max(1, window.devicePixelRatio || 1));
    if (docW / (w * dpr) > 1500 || docH / (h * dpr) > 1500 || docW / (w * dpr) < 2.5) {
      thumbs.hidden = true;
      return;
    }
    for (i = 0; i < parts; i++) tjobs.push(thumbJob(i, Math.round(w * dpr), Math.round(h * dpr), w, h));
    thumbs.addEventListener('scroll', function () { pump(); });
  }
  /*
  * Function: thumbsInSight
  *
  * Description: The jobs of the small pictures that are not painted yet and in
  *              sight, or within 200 pixels above or below what is: an array,
  *              empty where there are none or the list is hidden.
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
  function thumbsInSight() {
    var list = [], top, bottom, i, el;
    if (!tjobs.length || thumbs.hidden || !thumbs.clientHeight) return list;
    top = thumbs.scrollTop - 200;
    bottom = thumbs.scrollTop + thumbs.clientHeight + 200;
    for (i = 0; i < tjobs.length; i++) {
      el = tjobs[i].btn;
      if (tjobs[i].left && el.offsetTop + el.offsetHeight >= top && el.offsetTop <= bottom) list.push(tjobs[i]);
    }
    return list;
  }
  /*
  * Function: mark
  *
  * Description: Marks the small picture of the slide shown (the class on and
  *              aria-current) and no other, and scrolls the list so that it is in
  *              sight.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes thumbs and tjobs.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function mark() {
    var i, el;
    for (i = 0; i < tjobs.length; i++) {
      el = tjobs[i].btn;
      if (i === cur) {
        if (el.className.indexOf(' on') < 0) el.className += ' on';
        el.setAttribute('aria-current', 'true');
        /* the marked one in sight */
        if (el.offsetTop < thumbs.scrollTop) thumbs.scrollTop = el.offsetTop - 8;
        else if (el.offsetTop + el.offsetHeight > thumbs.scrollTop + thumbs.clientHeight)
          thumbs.scrollTop = el.offsetTop + el.offsetHeight - thumbs.clientHeight + 8;
      } else if (el.className.indexOf(' on') >= 0) {
        el.className = el.className.replace(' on', '');
        el.removeAttribute('aria-current');
      }
    }
  }

  /* ---- the slide show -------------------------------------------------- */
  /*
  * Function: fullEl
  *
  * Description: The element the browser shows on the whole screen, null if none
  *              (the Fullscreen API under the three names the browsers have for
  *              it; Internet Explorer 11 has the ms one).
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
  function fullEl() {
    return document.fullscreenElement || document.webkitFullscreenElement || document.msFullscreenElement || null;
  }
  /*
  * Function: startShow
  *
  * Description: Starts the slide show at slide from (from 0): the stage on the
  *              whole screen where the browser lets a page do that, and covering
  *              the window in any case (the class show on the body) - the browser
  *              may refuse, and the one built into Skype for Business has no such
  *              thing. The stage is given the focus so that the keys go on
  *              reaching the page.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       from       number    IN
  *
  * Side effects: Changes body and stage.
  *               Asks the browser for the whole screen. Goes to the slide (go)
  *               and lays the slide out anew (layout).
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
    var req = stage.requestFullscreen || stage.webkitRequestFullscreen || stage.msRequestFullscreen;
    go(from);
    body.className += ' show';
    if (req) {
      try { req.call(stage); } catch (e) { /* the window then */ }
    }
    stage.focus();
    layout();
  }
  /*
  * Function: endShow
  *
  * Description: Ends the slide show: the whole screen is given back where the
  *              page has it, the class show is taken off, and the slide is laid
  *              out for the window again.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes body.
  *               Leaves the browser's full screen. Lays the slide out anew
  *               (layout).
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
    var exit = document.exitFullscreen || document.webkitExitFullscreen || document.msExitFullscreen;
    if (fullEl() && exit) {
      try { exit.call(document); } catch (e) { /* left as it is */ }
    }
    body.className = body.className.replace(/ show/g, '');
    layout();
  }
  /*
  * Function: showing
  *
  * Description: True while the slide show is on (the class show on the body).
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
  function showing() { return body.className.indexOf(' show') >= 0; }
  /*
  * Function: fullChange
  *
  * Description: The browser has changed what is on the whole screen. If it is no
  *              longer the stage while the slide show is on, the show ends: Esc
  *              on the whole screen goes to the browser, not to the page.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Ends the slide show (endShow).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fullChange() { if (!fullEl() && showing()) endShow(); }
  document.addEventListener('fullscreenchange', fullChange);
  document.addEventListener('webkitfullscreenchange', fullChange);
  document.addEventListener('MSFullscreenChange', fullChange);

  /* ---- keys, buttons, the mouse --------------------------------------- */
  /* By keyCode, which every browser has (Internet Explorer names the keys
   * otherwise than the others). PowerPoint's keys: on with the arrows to
   * the right and down, Page Down, Space, Enter and N; back with the
   * arrows to the left and up, Page Up, Backspace and P; Home and End;
   * F5 starts the slide show at the beginning, Shift+F5 at this slide. A
   * key that goes to a button (Enter, Space) is the button's. */
  document.addEventListener('keydown', function (e) {
    var k = e.keyCode, onButton = e.target && e.target.tagName === 'BUTTON';
    if (ATT || (!parts && !pdfMode) || ended) return;
    if ((e.ctrlKey || e.metaKey) && k === 80 && !BCAST) {
      e.preventDefault();
      window.open(base + 'view.pdf', '_blank', 'noopener');
      return;
    }
    if (e.ctrlKey || e.metaKey || e.altKey) return;
    if ((k === 13 || k === 32) && onButton) return;
    if (k === 39 || k === 40 || k === 34 || k === 32 || k === 13 || k === 78) go(cur + 1);
    else if (k === 37 || k === 38 || k === 33 || k === 8 || k === 80) go(cur - 1);
    else if (k === 36) go(0);
    else if (k === 35 && parts) go(parts - 1);
    else if (k === 116 && !pdfMode) startShow(e.shiftKey ? cur : 0);
    else if (k === 27 && showing()) endShow();
    else return;
    e.preventDefault();
  });
  if (bPrev) bPrev.addEventListener('click', function () { go(cur - 1); });
  if (bNext) bNext.addEventListener('click', function () { go(cur + 1); });
  if (bShow) bShow.addEventListener('click', function () { startShow(cur); });
  if (ATT && bShow) bShow.hidden = true;
  /* a click on the slide in the slide show goes on, as in PowerPoint */
  stage.addEventListener('click', function (e) {
    if (!ATT && showing() && e.target === cv) go(cur + 1);
  });
  /* the wheel goes from slide to slide - one step for a turn of it, not
   * one for every event a touchpad sends while it is moved */
  var wheelAt = 0;
  stage.addEventListener('wheel', function (e) {
    var now = new Date().getTime();
    if (ATT || !parts || pdfMode) return;
    e.preventDefault();
    if (now - wheelAt < 300 || !e.deltaY) return;
    wheelAt = now;
    go(cur + (e.deltaY > 0 ? 1 : -1));
  });
  var resizing = 0;
  window.addEventListener('resize', function () {
    clearTimeout(resizing);
    resizing = setTimeout(layout, 120);
  });
  /* The page is left: the server lets go of the presentation (the
   * reader's part of it; it stays open as long as somebody else looks at
   * it) and of the meeting. Internet Explorer has no sendBeacon; there a
   * request that the page waits for is the one that is sent before the
   * page goes - which matters for a presenter, whose session would drive
   * the meeting until it expires (app.c, show_join). */
  window.addEventListener('pagehide', function () {
    var x;
    if (closed) return;
    closed = true;
    if (navigator.sendBeacon) {
      navigator.sendBeacon(base + 'close');
      return;
    }
    try {
      x = new XMLHttpRequest();
      x.open('POST', base + 'close', false);
      x.send('');
    } catch (e) { /* the session ends when it expires */ }
  });

  /* ---- the start ------------------------------------------------------- */
  /*
  * Function: started
  *
  * Description: What follows once the page knows what it shows (the slides, or
  *              the PDF in a meeting). The presenter asks where the show is and
  *              goes on there - one who loaded the page again would otherwise
  *              take the attendees back to the first slide - and tells the server
  *              the slide. A presenter who has gone to a slide before the answer
  *              came stays there: that is where the show is now. An attendee
  *              begins to follow.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Sends requests (state; tell, follow).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A presenter who moved before the answer came is not taken back
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function started() {
    count();
    if (PRES) {
      /* a presenter who comes back (the page was loaded again) goes on
       * where the show is, instead of taking the attendees back to the
       * first slide */
      request('GET', again('state'), false, function (t) {
        var j = parse(t);
        /* ... unless the presenter has gone to a slide meanwhile: the
         * answer may take a moment on a busy server, and it would take
         * the presenter - and the attendees - back to where the show was */
        if (!movedAt) go(j && typeof j.slide === 'number' ? j.slide - 1 : 0);
        if (shown < 0 && !pdfMode) show(true);
        tell();
      });
    } else if (ATT) {
      follow();
    }
  }
  var tries = 0;               /* how often load was told to come again    */
  /*
  * Function: load
  *
  * Description: Opens the presentation (POST load) and starts the page with the
  *              answer: the slides' size in twips and their number, then the
  *              small pictures, the layout, the role's part (started) and the
  *              reading view's poll.
  *
  *              An answer that asks to come again (the presentation is still
  *              being closed by a page before this one) is followed after a
  *              second, thirty times at most. Any other answer that is not a
  *              presentation with slides of a size turns the page to the PDF
  *              (toPdf).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes cur, docH, docW, parts and tries.
  *               Sends the request. Starts the timer of a repeat.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function load() {
    request('POST', 'load', false, function (t) {
      var j = parse(t);
      if (ended) return;
      /* the presentation is still being closed by an earlier page: in a
       * moment it can be opened again */
      if (j && j.again && tries++ < 30) { setTimeout(load, 1000); return; }
      if (!j || !j.ok || j.kind !== 'slides' || !(j.w > 0) || !(j.h > 0) || !(j.parts > 0)) {
        toPdf();
        if (!ended) started();
        return;
      }
      docW = j.w;
      docH = j.h;
      parts = j.parts;
      buildThumbs();
      if (cur > parts - 1) cur = parts - 1;
      mark();
      layout();
      started();
      poll();
    });
  }
  count();
  /* a meeting's page where no LibreOffice of the service shows
   * presentations (app.c, broadcast_frame_page): the PDF at once */
  if (body.getAttribute('data-pdf')) {
    toPdf();
    started();
  } else {
    load();
  }
})();
