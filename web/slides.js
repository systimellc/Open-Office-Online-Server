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

  function $(id) { return document.getElementById(id); }
  var body = document.body;
  /* the texts of the page's language: data of the page (app.c,
   * edit_frame_page), as in editor.js; the key where one is missing */
  var TEXTS = {};
  try {
    TEXTS = JSON.parse(document.getElementById('ui-texts').textContent) || {};
  } catch (e) { TEXTS = {}; }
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
  var stage = $('stage'), cv = $('slide'), thumbs = $('thumbs'), waitEl = $('wait'), endedEl = $('ended');
  var countEl = $('s-slide'), statusEl = $('status');
  var bPrev = $('b-prev'), bNext = $('b-next'), bShow = $('b-show');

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
  /* A request to the session. done(answer, status): the text - or with
   * binary the bytes, an ArrayBuffer - if the status is 200, else null.
   * 404 and 401: the session is gone (it expired, or the server was
   * restarted); 410: the presentation was closed on the server, its
   * LibreOffice failed (app.c, edit_ended). The questions that are asked
   * again and again (state, events) carry a number that changes: Internet
   * Explorer answers a GET it has answered before from its cache even
   * where the answer says no-store, and an attendee would never see the
   * presenter move on. */
  function request(method, path, binary, done) {
    var x = new XMLHttpRequest(), called = false;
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
  function again(path) { return path + (path.indexOf('?') < 0 ? '?' : '&') + 'r=' + (++nonce); }
  function parse(t) {
    if (!t) return null;
    try { return JSON.parse(t); } catch (e) { return null; }
  }

  /* ---- the end -------------------------------------------------------- */
  /* why: 'session' - this session is gone, the page can only be opened
   * again; 'ended' - the presentation's LibreOffice is gone: the reading
   * view shows the PDF instead, which a LibreOffice of its own makes, and
   * so does the meeting's page, which goes on following the presenter. */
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
  function pdfShow() {
    var frame = $('pdf');
    if (frame) frame.src = base + 'view.pdf#page=' + (cur + 1);
    count();
  }

  /* ---- the pieces of a slide ------------------------------------------ */
  /* A slide is fetched in pieces of at most TILE by TILE pixels (a tile;
   * the server takes up to 1024, wframe.h), each the twips of the slide
   * that fall on its pixels. The answer is in bands of 32 rows, packed
   * (tile.h); z=0 says the page has none of them, so all come.
   *
   * unpack: the bands of an answer into the pixels of img (an ImageData of
   * cw x ch). All of it is checked before it is taken: a band that does
   * not end exactly where its pixels do is no answer. Written byte by byte
   * - Internet Explorer has neither TypedArray fill nor new ImageData. */
  var TILE = 512, BAND = 32;
  function unpack(buf, cw, ch, img) {
    var b = new Uint8Array(buf), d = img.data, n, i, at = 1, len, end, o, oend, c, k, j, r, g, bl, a;
    if (b.length < 1) return false;
    n = b[0];
    if (n !== Math.ceil(ch / BAND)) return false;
    for (i = 0; i < n; i++) {
      /* the band's number (8 bytes), and 1: its pixels follow */
      if (at + 13 > b.length || b[at + 8] !== 1) return false;
      at += 9;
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

  /* A job: one slide to paint at one size, onto a canvas of its own -
   * the big one, or a small picture beside it. Its tiles, each with its
   * pixels (x, y, w, h) and its twips (tx, ty, tw, th), and a state:
   * 0 to be fetched, 1 asked for, 2 painted. left: how many are not
   * painted yet. */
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
  var wake = 0;                /* the timer for a tile that waits          */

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

  /* the next tile to fetch: the slide shown, then - once it is complete -
   * the next one, so that it is there when the presenter moves on, then
   * the small pictures that are in sight */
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

  /* Two tiles at a time, as the editor asks: LibreOffice paints one after
   * the other anyway, and a page that asked for all at once would hold up
   * every other reader of the presentation behind its own. */
  var timer = 0;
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
  var movedAt = 0;             /* when the page last went to another slide */
  /* The slide shown is painted onto the canvas of the page. Another slide
   * replaces the one on it when it is complete - a slide that came in
   * pieces would show its pieces - or after 0.6 s, when the page shows
   * what there is rather than nothing at all (force). */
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

  /* the size of the slide: as large as the window lets it be, with a
   * margin unless it is the slide show. The canvas has a pixel for every
   * pixel of the screen (devicePixelRatio, up to 2), within what the
   * server paints: at least 2.5 twips a pixel (wframe.h allows 15/8, and
   * the tiles are rounded), and at most 1500. */
  function layout() {
    var sw, sh, m, w, h, dpr, pw, ph;
    if (!parts || pdfMode) return;
    sw = stage.clientWidth;
    sh = stage.clientHeight;
    m = body.className.indexOf(' show') >= 0 ? 0 : 16;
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
  function count() {
    /* "Slide 2 of 7" in the page's language (it was English in every
     * language up to 0.53.0) */
    var t = parts ? T('js.slide_of', cur + 1, parts) : T('js.slide_n', cur + 1);
    if (countEl) countEl.textContent = t;
    if (statusEl && ATT) statusEl.textContent = T('js.following');
    if (bPrev) bPrev.disabled = ATT || cur <= 0;
    if (bNext) bNext.disabled = ATT || (parts > 0 && cur >= parts - 1);
  }

  /* to slide n (from 0): shown, the small picture of it marked, and - by
   * the presenter - told to the server for the attendees */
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
      slideJob(cur);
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
  var telling = false, told = -1;
  function tell() {
    if (telling || told === cur || ended) return;
    telling = true;
    told = cur;
    request('POST', 'slide?n=' + (cur + 1), false, function () {
      telling = false;
      tell();
    });
  }

  /* An attendee asks which slide the presenter shows; gen changes with
   * every move of the presenter. Asked again when the answer is in, so
   * there is never more than one question underway. */
  var gen = -1;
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

  /* Every twenty seconds the reading view asks whether its presentation
   * is still open (GET events): an answer 410 turns it into the PDF view,
   * and the question keeps its session alive while somebody looks at one
   * slide for long - a session nobody asks for expires. */
  function poll() {
    if (ended || pdfMode) return;
    request('GET', again('events'), false, function () {
      if (!ended && !pdfMode) setTimeout(poll, 20000);
    });
  }

  /* ---- the small pictures ---------------------------------------------- */
  var tjobs = [];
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
  /* those in sight, and a little above and below it */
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
  /* The stage on the whole screen, where the browser lets a page do that
   * (the Fullscreen API, ms-prefixed in Internet Explorer 11); where it
   * does not, the stage covers the window (the class "show"). Esc ends
   * it either way. */
  function fullEl() {
    return document.fullscreenElement || document.webkitFullscreenElement || document.msFullscreenElement || null;
  }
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
  function endShow() {
    var exit = document.exitFullscreen || document.webkitExitFullscreen || document.msExitFullscreen;
    if (fullEl() && exit) {
      try { exit.call(document); } catch (e) { /* left as it is */ }
    }
    body.className = body.className.replace(/ show/g, '');
    layout();
  }
  function showing() { return body.className.indexOf(' show') >= 0; }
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
  function started() {
    count();
    if (PRES) {
      /* a presenter who comes back (the page was loaded again) goes on
       * where the show is, instead of taking the attendees back to the
       * first slide */
      request('GET', again('state'), false, function (t) {
        var j = parse(t);
        go(j && typeof j.slide === 'number' ? j.slide - 1 : 0);
        if (shown < 0 && !pdfMode) show(true);
        tell();
      });
    } else if (ATT) {
      follow();
    }
  }
  var tries = 0;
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
