/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onenote.js - the script of the OneNote view's section pages where the
 * view edits (app.c, onenote_document; README, "The OneNote view"). The
 * text of the paragraphs and titles the page marks can be changed, and a
 * change is saved when the paragraph is left - into the section on the
 * host (POST onesave: app.c, h_onenote_save, which hands it to the
 * worker's writer, lokworker.c, run_onesave).
 *
 * What the page gives it. The view marks every run whose text the writer
 * can save with its identity: data-k on the <p> of a paragraph and on the
 * <h3> of a title (onehtml.c, key_attr). Its body says which session and
 * which section it is (data-sid, data-sec); the texts it shows are in the
 * page as data (<script type="application/json" id="ui-texts">, which the
 * page's policy lets stand because it is not run). Where any of that is
 * missing the script does nothing: the page stays the read-only view.
 *
 * What it sends. For each changed run: its page (the number the view gave
 * the page, from the id of its <article>, "s<section>-<page>"), its
 * identity, the text it had when it was last saved or shown - the server
 * saves only if the run still reads that, so a change made elsewhere
 * meanwhile is never overwritten - and its new text. A text is a run's
 * text in the view's form of it: a line break (<br>, Shift+Enter) is the
 * vertical tab OneNote keeps it as, and blanks and line breaks at its end
 * are left out, as the view leaves them out. A paragraph is one run, so
 * Enter does not split it (that is not saved yet), and pasted text is
 * taken as plain text, its line breaks as blanks.
 *
 * One request at a time: a change made while one is under way waits for it
 * and goes with the next. ECMAScript 5, like the other scripts of the
 * server's pages, and ASCII (tools/mk_web_assets.py).
 *
 * A new section. Where the view can add one (a notebook listed as a
 * folder), the band's "Section" is a button (id onenew): it opens a box
 * with a name no tab has yet ("New Section 1", the next number free, in
 * the page's language), Enter sends it (POST onenew: app.c, h_onenote_new,
 * which makes the section in the notebook's folder through cobalt) and
 * Escape or leaving the box closes it. The name is checked as the server
 * checks it before it is sent. Made, the page goes to the new section; why
 * not is said where a save's outcome is. Where it shows a section, the
 * page column's "Page" is a button too (id onepage): the same box, with
 * the title of a new page; Enter adds the page at the end of the section
 * (POST onepage: app.c, h_onenote_page), and the page is read again with
 * the new page shown.
 *
 * The outlines. Where the view marks an outline as one the page may
 * rebuild (data-o: onehtml.c, outline_simple), the whole outline is edited
 * as OneNote Online edits it: new paragraphs (Enter), the look of runs,
 * paragraph styles, bullets, numbers and levels, through the ribbon above
 * the page (the tabs File, Home, Insert, Draw, View, Print, as OneNote
 * Online has them; what this version cannot do yet is shown greyed, with a
 * tooltip that says so). A change is sent a moment after the typing stops
 * and when the outline is left (POST onechange: app.c, h_onenote_change;
 * lokworker.c, run_onechange): the outline's paragraphs, each with its
 * level, style and list, and either its text with its runs and their
 * formats - each as the browser draws it, measured against its paragraph -
 * or, for a paragraph that is as it was shown, its identity, which keeps it
 * as it is - a table likewise, kept by its identity or written anew with
 * its cells' paragraphs (describeTable; Insert, Table makes one: insertTable).
 * A changed paragraph that had an identity names it too ("was"):
 * the writer then keeps who wrote the paragraph first and when, and records
 * the user as who changed it last - OneNote shows the name beside the
 * paragraph (onepkg.c, "Who wrote a paragraph"). A click on an empty place
 * of the page opens a new outline there; text dropped there becomes one, a PNG or JPEG dropped there - or
 * chosen with Insert, Pictures - a picture (uploaded first in parts, POST
 * oneup, with a web version of at most 1024 pixels where it is larger, as
 * [MS-ONE] asks); a picture clicked and Delete takes it away, and so does
 * an outline whose text is all deleted. An outline is moved by the bar
 * above it, a picture by dragging it (POST onechange, "move"). After a new
 * outline or picture, or a removal, the page is read again (the new
 * things' identities are the section's); after an outline's change it is
 * not - the server answers with each paragraph's identity after the change
 * ("keys", one per paragraph line sent, in their order: app.c,
 * onechange_answer), which the page takes as the paragraphs' own, so that
 * the next change keeps them and names them again. Without that answer
 * (from a server before 1.0.1430, or a word the server did not trust) what
 * was sent as new text loses its identity on the page instead, so that it
 * is not kept by an identity the section no longer gives it.
 *
 * Ink. The Draw tab draws, erases and moves ink as OneNote for Windows
 * does - pens and highlighters, the erasers, Lasso Select, Panning Hand,
 * shapes - and each change goes to the section as the containers it takes
 * away and the strokes it puts on (POST onechange, "ink"); the section
 * "ink: the Draw tab" below says how.
 *
 * Saving. Everything is saved by itself, as in OneNote Online; Save - the
 * button at the start of the tab row, File, Save, or Ctrl+S - sends at
 * once what is not saved yet (below, "saving now"). How the last save
 * went is said in the tab row, beside the arrow that folds the ribbon.
 *
 * The tabs' colours. A section's colour is in its file, so the tab of a
 * section the server has not read is grey. Where the page says that there
 * are such (data-ahead on its body), the script asks for the stylesheet
 * that gives the tabs their colours - s<section>.css beside the page,
 * which the server answers when it has read those sections (app.c,
 * onenote_tints).
 */
(function () {
  'use strict';
  var body = document.body;
  var SID = body.getAttribute('data-sid'), SEC = body.getAttribute('data-sec');
  var stat = document.getElementById('onestat');
  if (!SID || !/^[A-Za-z0-9_-]+$/.test(SID) || SEC === null || !/^[0-9]+$/.test(SEC) || !stat) return;

  /* ---- the tabs' colours ---------------------------------------------- */
  /* Added here, not written into the page as the view that does not edit
   * has it: a stylesheet the parser finds holds a deferred script - this
   * one - back until it has come, and this stylesheet takes as long as the
   * reading of the sections does. One the script adds holds nothing back. */
  if (body.getAttribute('data-ahead') !== null) {
    var tints = document.createElement('link');
    tints.rel = 'stylesheet';
    tints.href = '/oo/s/' + SID + '/s' + SEC + '.css';
    document.head.appendChild(tints);
  }

  /* ---- texts ---------------------------------------------------------- */
  var TEXTS = {};
  try {
    TEXTS = JSON.parse(document.getElementById('ui-texts').textContent) || {};
  } catch (e) { TEXTS = {}; }
  function T(key) { return typeof TEXTS[key] === 'string' ? TEXTS[key] : key; }
  /* why the server did not save, as its answer names it, and the text that
   * says so; anything not named is "failed" */
  var WHY = {
    conflict: 'js.one.conflict', refused: 'js.one.refused', locked: 'js.one.locked',
    denied: 'js.one.denied', failed: 'js.one.failed'
  };
  /* how a save went; in the tab row a long text may be cut short, so it
   * is the tooltip too */
  function say(text, bad) {
    if (hintTimer) { clearTimeout(hintTimer); hintTimer = null; }
    hintWas = null;
    stat.textContent = text;
    stat.title = text;
    stat.className = bad ? 'stat bad' : 'stat';
  }
  /* a word about the page itself, not about a save - which keys to use
   * where the browser keeps the clipboard from the page: shown for a moment
   * in the save's place, not as a fault, and then the save's word again */
  var hintTimer = null, hintWas = null;
  function hint(text) {
    if (!hintWas) hintWas = { text: stat.textContent, cls: stat.className };
    stat.textContent = text;
    stat.title = text;
    stat.className = 'stat hint';
    if (hintTimer) clearTimeout(hintTimer);
    hintTimer = setTimeout(function () {
      hintTimer = null;
      stat.textContent = hintWas.text;
      stat.title = hintWas.text;
      stat.className = hintWas.cls;
      hintWas = null;
    }, 8000);
  }
  /* the key that goes with Ctrl, or Cmd on a Mac, in the user's words */
  var MOD = /Mac|iPhone|iPad/.test(navigator.platform || '') ? 'Cmd' : T('js.one.ctrl');
  function keyOf(k) { return MOD + '+' + k; }
  /* why a request was not done, as far as the page can tell (from 1.0):
   * this server's answer names it - in the words of map for this kind of
   * request, "bad" and "session" alike for all -; an answer that is not
   * this server's JSON (a proxy's or a firewall's page) is said as such,
   * with its HTTP status; no answer at all, as that */
  function whyText(x, a, map) {
    if (a && typeof a.why === 'string') {
      if (a.why === 'session') return T('js.one.session');
      if (a.why === 'bad') return T('js.one.bad');
      return T(map[a.why] || map.failed);
    }
    if (!x.status) return T('js.one.unreachable');
    return T('js.one.notours').replace('{1}', String(x.status));
  }
  /* a fault of this script: said where a save's outcome is, so that a page
   * whose changes go nowhere says so (the browser's console has the rest) */
  window.addEventListener('error', function (e) {
    say(T('js.one.scripterr').replace('{1}', String((e && e.message) || '')), true);
  });

  /* ---- a run's text, as the view writes it ---------------------------- */
  /* the element's text: text nodes as they are, <br> as the vertical tab
   * (U+000B), other elements by their content; then blanks, tabs and line
   * breaks at the end left out (onehtml.c, shown_len) */
  function textOf(el) {
    var out = [];
    (function walk(n) {
      var c;
      for (c = n.firstChild; c; c = c.nextSibling) {
        if (c.nodeType === 3) out.push(c.nodeValue);
        else if (c.nodeType === 1 && c.nodeName === 'BR') out.push('\u000b');
        else if (c.nodeType === 1) walk(c);
      }
    })(el);
    return out.join('').replace(/[ \t\r\n\u000b]+$/, '');
  }
  /* the outline a paragraph is in, where the page may rebuild it (data-o),
   * or null */
  function boxOf(el) {
    var a = el;
    while (a && a.nodeType === 1 && !(a.className === 'el' && a.getAttribute('data-o'))) a = a.parentNode;
    return a && a.nodeType === 1 ? a : null;
  }
  /* the page of a run: the number at the end of its <article>'s id */
  function pageOf(el) {
    var a = el;
    while (a && a.nodeName !== 'ARTICLE') a = a.parentNode;
    var m = a && /-([0-9]+)$/.exec(a.id || '');
    return m ? m[1] : null;
  }

  /* ---- the runs ----------------------------------------------------------- */
  var runs = document.querySelectorAll('[data-k]');
  var i;
  for (i = 0; i < runs.length; i++) {
    var el = runs[i];
    if (!/^[0-9a-f]{32}\.[0-9]{1,10}$/.test(el.getAttribute('data-k')) || pageOf(el) === null) continue;
    /* a paragraph of an outline the page rebuilds is edited with its
     * outline (below, "the outlines"), not on its own */
    if (boxOf(el)) continue;
    /* the text the server has: what the view showed, then what was saved */
    el.oneSaved = textOf(el);
    el.setAttribute('contenteditable', 'true');
    el.setAttribute('spellcheck', 'true');
    el.addEventListener('keydown', onKey);
    el.addEventListener('paste', onPaste);
    el.addEventListener('drop', function (e) { e.preventDefault(); });
    el.addEventListener('blur', onLeave);
  }

  function onKey(e) {
    /* Enter would begin a new paragraph, which is not saved yet; with Shift
     * it is a line break inside this one, as in OneNote */
    if ((e.key === 'Enter' || e.keyCode === 13) && !e.shiftKey) {
      e.preventDefault();
      this.blur();
    }
  }
  function onPaste(e) {
    var data = e.clipboardData || window.clipboardData, text;
    e.preventDefault();
    if (!data) return;
    text = String(data.getData('text/plain') || data.getData('Text') || '').replace(/[\r\n\t]+/g, ' ');
    if (!document.execCommand || !document.execCommand('insertText', false, text)) {
      /* a browser without insertText: the text goes in at the caret */
      var sel = window.getSelection && window.getSelection();
      if (sel && sel.rangeCount) {
        var r = sel.getRangeAt(0);
        r.deleteContents();
        r.insertNode(document.createTextNode(text));
        r.collapse(false);
      }
    }
  }

  /* ---- saving --------------------------------------------------------------- */
  var queue = [], busy = false;

  function onLeave() {
    var t = textOf(this), k;
    if (t === this.oneSaved) return;
    for (k = 0; k < queue.length; k++) if (queue[k].el === this) break;
    if (k === queue.length) queue.push({ el: this });
    send();
  }

  function enc(name, v) { return encodeURIComponent(name) + '=' + encodeURIComponent(v); }

  function send() {
    if (busy || !queue.length) return;
    var batch = [], form = [enc('s', SEC)], n = 0, k;
    /* what is sent is the text as it is now; a run changed again while
     * this is under way is queued again when it is left */
    for (k = 0; k < queue.length && n < 32; k++) {
      var el = queue[k].el, t = textOf(el);
      if (t === el.oneSaved) continue;
      form.push(enc('p' + n, pageOf(el)), enc('k' + n, el.getAttribute('data-k')),
                enc('o' + n, el.oneSaved), enc('t' + n, t));
      batch.push({ el: el, t: t });
      n++;
    }
    queue = queue.slice(k);
    if (!n) return;
    form.push(enc('n', n));
    busy = true;
    say(T('js.one.saving'), false);
    var x = new XMLHttpRequest();
    x.open('POST', '/oo/s/' + SID + '/onesave', true);
    x.setRequestHeader('Content-Type', 'application/x-www-form-urlencoded');
    x.onreadystatechange = function () {
      if (x.readyState !== 4) return;
      var a = null, j;
      try { a = JSON.parse(x.responseText); } catch (e) { a = null; }
      busy = false;
      if (x.status === 200 && a && a.ok === true) {
        for (j = 0; j < batch.length; j++) {
          batch[j].el.oneSaved = batch[j].t;
          batch[j].el.className = batch[j].el.className.replace(/(^| )unsaved\b/g, '');
          retitle(batch[j].el, batch[j].t);
        }
        say(T('js.one.saved'), false);
      } else {
        for (j = 0; j < batch.length; j++)
          if (!/(^| )unsaved\b/.test(batch[j].el.className)) batch[j].el.className += ' unsaved';
        say(whyText(x, a, WHY), true);
      }
      send();
    };
    x.send(form.join('&'));
  }

  /* a title that was saved: its page's link in the list says it too */
  function retitle(el, t) {
    if (el.nodeName !== 'H3') return;
    var a = el, link;
    while (a && a.nodeName !== 'ARTICLE') a = a.parentNode;
    link = a && document.querySelector('.plist a[href="#' + a.id + '"]');
    if (link) link.textContent = t.replace(/\u000b/g, ' ');
  }

  /* ---- a new section (POST onenew) ------------------------------------ */
  var add = document.getElementById('onenew'), making = false;
  /* why the server did not make it, as its answer names it */
  var NEWWHY = {
    name: 'js.one.newname', exists: 'js.one.newexists', denied: 'js.one.newdenied',
    unsupported: 'js.one.newunsupported', failed: 'js.one.newfailed'
  };
  /* a name as the server takes it (app.c, onenew_name_ok): 1 to 120 bytes
   * of UTF-8, none of these characters, no blank or point at either end,
   * no tilde first */
  function nameOk(n) {
    var bytes = unescape(encodeURIComponent(n)).length;
    return bytes > 0 && bytes <= 120 && !/["*:<>?\/\\|#%\u0000-\u001f\u007f]/.test(n) &&
      !/^[ .~]/.test(n) && !/[ .]$/.test(n);
  }
  /* "New Section 1", or the first number no tab has */
  function freeName() {
    var stem = T('js.one.newsection'), taken = {}, tabs = document.querySelectorAll('nav.tabs a'), i = 1, k;
    for (k = 0; k < tabs.length; k++) taken[(tabs[k].textContent || '').replace(/^\s+|\s+$/g, '').toLowerCase()] = 1;
    while (taken[(stem + ' ' + i).toLowerCase()]) i++;
    return stem + ' ' + i;
  }
  function make(name, close) {
    var x = new XMLHttpRequest();
    if (!nameOk(name)) { say(T('js.one.newname'), true); return; }
    making = true;
    say(T('js.one.creating'), false);
    x.open('POST', '/oo/s/' + SID + '/onenew', true);
    x.setRequestHeader('Content-Type', 'application/x-www-form-urlencoded');
    x.onreadystatechange = function () {
      var a = null;
      if (x.readyState !== 4) return;
      making = false;
      try { a = JSON.parse(x.responseText); } catch (e) { a = null; }
      if (x.status === 200 && a && a.ok === true && typeof a.section === 'number') {
        location.href = 's' + a.section + '.html';
      } else if (x.status === 200 && a && a.ok === true) {
        close();
        say(T('js.one.created'), false);
      } else {
        close();
        say(whyText(x, a, NEWWHY), true);
      }
    };
    x.send('name=' + encodeURIComponent(name));
  }
  /* the box a name is typed in, over the button that opened it: offered
   * selected, Enter hands what it holds to send (with the function that
   * closes it), Escape or leaving it closes it */
  function nameBox(button, offered, send) {
    var box, closed = false;
    if (making || document.querySelector('.newsec')) return;
    box = document.createElement('input');
    box.type = 'text';
    box.className = 'newsec';
    box.value = offered;
    box.setAttribute('aria-label', button.textContent);
    /* Once only, whoever asks first. Removing the box while it has the
     * focus makes the browser send it "blur" during removeChild, and the
     * blur handler below closes it as well: without the flag set before
     * the removal, that inner close removes the box first and the outer
     * removeChild throws ("no longer a child"), which ended the answer's
     * handling before the page said the outcome - it stayed at "Creating
     * the section..." (seen with SharePoint's answer the server could not
     * read). */
    function close() {
      if (closed) return;
      closed = true;
      if (box.parentNode) box.parentNode.removeChild(box);
      button.style.visibility = '';
    }
    box.addEventListener('keydown', function (e) {
      if (e.keyCode === 27) {
        e.preventDefault();
        close();
        button.focus();
      } else if (e.keyCode === 13) {
        e.preventDefault();
        if (!making) send(box.value.replace(/^\s+|\s+$/g, ''), close);
      }
    });
    box.addEventListener('blur', function () { if (!making) close(); });
    button.parentNode.appendChild(box);
    button.style.visibility = 'hidden';
    box.focus();
    box.select();
  }
  if (add) add.addEventListener('click', function () { nameBox(add, freeName(), make); });

  /* ---- a new page (POST onepage) -------------------------------------- */
  /* In the editing view of a section, the page column's "Page" is a button
   * (id onepage): it opens the same box with the title of a new page in
   * the page's language, Enter sends it (app.c, h_onenote_page, which adds
   * the page at the end of the section through cobalt, as OneNote Online
   * does). Added, the page is read again with the new page shown - the
   * section's last; why not is said where a save's outcome is. */
  var addPage = document.getElementById('onepage');
  var PAGEWHY = {
    name: 'js.one.pagename', denied: 'js.one.pagedenied', unsupported: 'js.one.pageunsupported',
    conflict: 'js.one.pageconflict', failed: 'js.one.pagefailed'
  };
  /* a title as the server takes it (app.c, onepage_title_ok): at most 255
   * UTF-16 code units - a JavaScript string's length counts them - and no
   * control character */
  function titleOk(t) {
    return t.length <= 255 && !/[\u0000-\u001f\u007f]/.test(t);
  }
  function makePage(title, close) {
    var x = new XMLHttpRequest();
    if (!titleOk(title)) { say(T('js.one.pagename'), true); return; }
    making = true;
    say(T('js.one.pagecreating'), false);
    x.open('POST', '/oo/s/' + SID + '/onepage', true);
    x.setRequestHeader('Content-Type', 'application/x-www-form-urlencoded');
    x.onreadystatechange = function () {
      var a = null, n;
      if (x.readyState !== 4) return;
      making = false;
      try { a = JSON.parse(x.responseText); } catch (e) { a = null; }
      close();
      if (x.status === 200 && a && a.ok === true) {
        say(T('js.one.pagecreated'), false);
        /* the new page is the section's last, numbered after the pages the
         * list has now (onehtml.c: "#s<section>-<n>", from 1); the server
         * reads the section again, so the page is loaded anew with the
         * address naming it */
        n = document.querySelectorAll('.plist a').length + 1;
        if (window.history && history.replaceState) history.replaceState(null, '', '#s' + SEC + '-' + n);
        location.reload();
      } else {
        say(whyText(x, a, PAGEWHY), true);
      }
    };
    x.send('s=' + SEC + '&name=' + encodeURIComponent(title));
  }
  if (addPage) addPage.addEventListener('click', function () { nameBox(addPage, T('js.one.newpage'), makePage); });

  /* ==== the editor: the ribbon, the outlines, pictures ===================== */

  /* OneNote's paragraph styles in the order of the writer's (onepkg.h,
   * ONE_STYLE_*), as it writes them: the font, the size in points, the
   * colour (null: automatic), italic. A paragraph shows its style in its
   * style attribute (onehtml.c, para_open); one given another style here
   * gets that look, and its runs are measured against it. */
  var STYLES = [
    { f: 'Calibri', s: 11, c: null, i: false }, { f: 'Calibri', s: 16, c: '#1e4e79', i: false },
    { f: 'Calibri', s: 14, c: '#2e75b5', i: false }, { f: 'Calibri', s: 12, c: '#5b9bd5', i: false },
    { f: 'Calibri', s: 12, c: '#5b9bd5', i: true }, { f: 'Calibri', s: 11, c: '#2e75b5', i: false },
    { f: 'Calibri', s: 11, c: '#2e75b5', i: true }, { f: 'Calibri Light', s: 20, c: null, i: false },
    { f: 'Calibri', s: 9, c: '#595959', i: false }, { f: 'Calibri', s: 11, c: '#595959', i: true },
    { f: 'Consolas', s: 11, c: null, i: false }
  ];
  var STYLE_NAMES = ['js.one.st.p', 'js.one.st.h1', 'js.one.st.h2', 'js.one.st.h3', 'js.one.st.h4', 'js.one.st.h5',
                     'js.one.st.h6', 'js.one.st.title', 'js.one.st.cite', 'js.one.st.quote', 'js.one.st.code'];
  var FONTS = ['Calibri', 'Calibri Light', 'Arial', 'Cambria', 'Consolas', 'Courier New', 'Georgia', 'Segoe UI',
               'Tahoma', 'Times New Roman', 'Verdana'];
  var SIZES = [8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 26, 28, 36, 48, 72];
  var LEVEL_PX = 36, HALF_INCH = 48, PART = 60000, PIC_MAX = 60 * 1024 * 1024, WEB_MAX = 1024;
  var CHGWHY = {
    conflict: 'js.one.chgconflict', denied: 'js.one.denied', unsupported: 'js.one.chgunsupported',
    failed: 'js.one.failed'
  };
  var canvases = document.querySelectorAll('.cv');
  var boxes = document.querySelectorAll('.el[data-o]');
  var article = null;
  /* the page shown, and its identity (data-g): without one the section is
   * not one the page may change (it was not read through cobalt) */
  function shownArticle() {
    var t = document.querySelector('.page:target') || document.querySelector('.page');
    return t && t.getAttribute('data-g') ? t : null;
  }
  function pageKey(a) { return a ? a.getAttribute('data-g') : null; }
  function elOf(node, test) {
    var a = node;
    while (a && a !== body) {
      if (a.nodeType === 1 && test(a)) return a;
      a = a.parentNode;
    }
    return null;
  }

  /* ---- ink: the Draw tab ------------------------------------------------ */
  /* As OneNote for Windows draws: with a pen or a highlighter chosen on the
   * Draw tab the pointer draws on the page; the eraser takes strokes away -
   * the stroke eraser whole strokes, the small, medium and large eraser
   * what they pass over, cutting a stroke in pieces -; Lasso Select chooses
   * the strokes, outlines and pictures a line drawn around them holds, which
   * are then moved by dragging the box around them, taken away with
   * Delete, brought forward or sent back with Arrange - and strokes turned
   * or flipped with Rotate; Insert Space moves what lies below a line down
   * (or right of it, to the right), and back up as far as the line;
   * Panning Hand moves the page; Shapes draws lines, arrows, shapes and
   * axes with the pen chosen. Type ends it, and the page takes text again
   * (so does Escape).
   *
   * What the page draws on. While a tool is chosen, every page that can be
   * changed has a pad over its canvas (div.inkpad, in the canvas's grid
   * cell from the page's corner, larger than what the page holds), which
   * takes the pointer from the outlines and pictures under it; what is
   * being drawn is shown on it (svg.inklive) until it is done.
   *
   * What the page knows of a stroke. The view marks each drawing on the
   * page with its container and where its points are (onehtml.c, ink_svg:
   * data-o, data-b) and each stroke with its pen (ink_lines: data-i), so
   * that the page reads every stroke back - its points in HIMETRIC from the
   * page's corner, its pen - when a tool is first chosen (inkRead). A stroke
   * drawn here becomes a drawing of the same form (inkSvg). One container a
   * stroke, as OneNote for Windows writes them; a container of several
   * strokes (OneNote Online's) is read as several strokes that share it.
   *
   * What is sent. Every change of ink is the containers it takes away and
   * the strokes it puts on the page (POST onechange, "ink": lokworker.c,
   * run_onechange; onepkg.h, one_pkg_ink): a stroke drawn is put on; one
   * erased whole has its container taken away; one cut by an eraser or
   * moved has its container taken away and what is left of it put on again
   * as new strokes with its pen - and so has every other stroke of a
   * container of several. A change waits a moment for the next stroke, so
   * that strokes drawn one after another go together, then goes after the
   * outlines' and the moves' (flush), in parts where one request would
   * carry too much (INK_STROKES, INK_BYTES). The server answers with each
   * new stroke's container ("keys", in the strokes' order), which the page
   * takes as the stroke's own, so that it can be erased or moved again
   * without the page being read again. A stroke whose change could not be
   * saved is drawn dashed, and Save sends it again. An outline or a
   * picture chosen is moved and taken away as its bar and Delete do (the
   * moves: "move", "remove").
   *
   * What lies on what. What lies on a page lies in the order of the page's
   * children, each on those before it (onepkg.h, one_pkg_arrange): Arrange
   * moves what is chosen in that order ("arrange", in the queue of ink
   * changes, so that it names strokes drawn before it by the containers
   * the server gave them). Where the order is not the one the view writes
   * the page in, every element says where it lies (onehtml.c,
   * page_stacked: z-index); the page does the same after Arrange (zArrange)
   * and puts what is drawn or written then on top (zTop). */
  var HM = 2540 / 96;                 /* HIMETRIC a CSS pixel                  */
  var SVGNS = 'http://www.w3.org/2000/svg';
  var INK_STROKES = 40, INK_DROPS = 256, INK_BYTES = 60000, INK_POINTS = 1500, INK_WAIT = 700;
  var INK_MAX = 1270000;              /* HIMETRIC: as far from the corner as a
                                       * point may lie (onepkg.h)            */
  /* a pen: its colour (rrggbb), its tip's width and height in HIMETRIC, the
   * tip (1: a rectangle), its transparency and how it is laid on the page
   * (9: MaskPen, a highlighter) - as OneNote for Windows keeps a pen; mm
   * its thickness. A highlighter's tip is as flat as theirs (5 mm by 0.7) */
  function inkPen(c, mm, hl) {
    var w = Math.round(mm * 100);
    return hl ? { c: c, w: w, h: Math.max(1, Math.round(w * 0.14)), tip: 1, t: 127, rop: 9 }
              : { c: c, w: w, h: w, tip: 0, t: 0, rop: 0 };
  }
  /* the favourite pens, as OneNote for Windows has them first: two rows of
   * pens in black, red, blue, green and grey, and highlighters */
  var INK_FAVS = [
    inkPen('000000', 0.35), inkPen('e81123', 0.35), inkPen('0063b1', 0.35), inkPen('107c10', 0.35),
    inkPen('7a7574', 0.35), inkPen('faf320', 5, true), inkPen('3db8ff', 5, true),
    inkPen('000000', 1), inkPen('e81123', 1), inkPen('0063b1', 1), inkPen('107c10', 1), inkPen('404040', 1),
    inkPen('6be04a', 5, true), inkPen('ff40ff', 5, true)
  ];
  /* the pens built in: each colour in three thicknesses, then the
   * highlighters */
  var INK_COLOURS = ['000000', '404040', '7a7574', 'e81123', 'ff8c00', 'ffb900', '16c60c', '107c10', '00b7c3',
                     '0078d7', '0063b1', '8764b8', 'e3008c', 'ff69b4', '8e562e'];
  var INK_HLS = ['faf320', '6be04a', '3db8ff', 'ff40ff', 'ff8c00', 'b882ff', 'ff5252'];
  var INK_BUILTIN = [];
  (function () {
    var k;
    for (k = 0; k < INK_COLOURS.length; k++)
      INK_BUILTIN.push(inkPen(INK_COLOURS[k], 0.25), inkPen(INK_COLOURS[k], 0.5), inkPen(INK_COLOURS[k], 1));
    for (k = 0; k < INK_HLS.length; k++) INK_BUILTIN.push(inkPen(INK_HLS[k], 5, true));
  })();
  var INK_SIZES = [0.25, 0.35, 0.5, 0.7, 1, 1.4, 2, 3.5];   /* a pen's, in mm      */
  var HL_SIZES = [2, 3.5, 5, 8, 10];                        /* a highlighter's     */
  /* the erasers: how far around the pointer each takes away, in pixels (the
   * stroke eraser takes away a stroke it touches, whole) */
  var ERASERS = { small: 3, medium: 8, large: 16, stroke: 4 };
  var ERASER_KEYS = ['small', 'js.one.rib.erasesmall', 'medium', 'js.one.rib.erasemedium', 'large',
                     'js.one.rib.eraselarge', 'stroke', 'js.one.rib.erasestroke'];
  var GRID = 12;                      /* px: Snap to Grid, an eighth of an inch */
  var inkState = { tool: null, pen: INK_FAVS[0], eraser: 'stroke', shape: null, lock: false, snap: false,
                   back: 'pen' };
  var inkStrokes = [], inkReadDone = false, inkQ = [], inkTimer = null, inkSel = [], boxSel = [], gesture = null;
  var inkTouched = [], inkCtl = { pens: [], shapes: [], erasers: [] };

  /* a pen's colour as CSS writes it, and the width it is drawn with: the
   * long side of its tip, as the view draws it (onehtml.c, ink_pen) */
  function penCss(p) { return '#' + p.c; }
  function penWide(p) { return Math.max(1, p.w, p.h); }
  function penSame(a, b) {
    return a.c === b.c && a.w === b.w && a.h === b.h && a.tip === b.tip && a.t === b.t && a.rop === b.rop;
  }
  /* a class of an SVG element on or off (its className is no string) */
  function svgClass(el, cls, on) {
    var c = (' ' + (el.getAttribute('class') || '') + ' ').replace(' ' + cls + ' ', ' ');
    el.setAttribute('class', (c + (on ? cls : '')).replace(/^ +| +$/g, '').replace(/ +/g, ' '));
  }
  function articleOf(cv) { return elOf(cv, function (a) { return a.nodeName === 'ARTICLE'; }); }

  /* ---- the strokes on the page ----
   * A stroke: its canvas and page (cv, g); its container (key - null while
   * it is not saved); its points (pts: x, y, ... in HIMETRIC from the
   * page's corner); its pen; its drawing and line (svg, poly); the change
   * that puts it on the page while that waits (op) or is under way
   * (flight); whether its container is to be taken away once the server
   * names it (dropLater); and, while an eraser or a move is under way, the
   * stroke it came from (orig). */
  function inkRead() {
    var svgs, k, j, lines, b, cv, g;
    if (inkReadDone) return;
    inkReadDone = true;
    svgs = document.querySelectorAll('svg.ink[data-o][data-b]');
    for (k = 0; k < svgs.length; k++) {
      cv = svgs[k].parentNode;
      g = pageKey(articleOf(cv));
      b = (svgs[k].getAttribute('data-b') || '').split(' ');
      lines = svgs[k].getElementsByTagName('polyline');
      for (j = 0; g && b.length === 4 && j < lines.length; j++) inkReadLine(cv, g, svgs[k], lines[j], b);
    }
  }
  /* one stroke of a drawing the view wrote: its points on the page (from
   * the drawing's corner, at the container's scale: data-b) and its pen
   * (data-i, the colour its line's) */
  function inkReadLine(cv, g, svg, ln, b) {
    var info = (ln.getAttribute('data-i') || '').split(' '), nums = (ln.getAttribute('points') || '').split(/[ ,]+/);
    var pts = [], i;
    if (info.length === 5 && nums.length >= 2) {
      for (i = 0; i + 1 < nums.length; i += 2)
        pts.push(Math.max(0, Math.round(+b[0] + (+nums[i]) * (+b[2]) / 1000)),
                 Math.max(0, Math.round(+b[1] + (+nums[i + 1]) * (+b[3]) / 1000)));
      /* a dot is written as its point twice (onehtml.c, ink_lines) */
      if (pts.length === 4 && pts[0] === pts[2] && pts[1] === pts[3]) pts.length = 2;
      inkStrokes.push({ cv: cv, g: g, key: svg.getAttribute('data-o'), pts: pts,
                        pen: { c: (ln.getAttribute('stroke') || '#000000').slice(1), w: +info[0], h: +info[1],
                               tip: +info[2], t: +info[3], rop: +info[4] },
                        svg: svg, poly: ln, op: null, flight: false, dropLater: false, orig: null });
    }
  }
  /* the drawing of stroke st, as the view writes one (onehtml.c, ink_svg):
   * its box around the points and half the pen around them, the points
   * from its corner, placed by its margins on the canvas before the pad */
  function inkSvg(st) {
    var p = st.pen, half = Math.ceil(penWide(p) / 2), pts = st.pts, n = pts.length / 2, list = [], k, w, h;
    var x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
    var svg = document.createElementNS(SVGNS, 'svg'), ln = document.createElementNS(SVGNS, 'polyline');
    for (k = 0; k < pts.length; k += 2) {
      x0 = Math.min(x0, pts[k]);
      x1 = Math.max(x1, pts[k]);
      y0 = Math.min(y0, pts[k + 1]);
      y1 = Math.max(y1, pts[k + 1]);
    }
    x0 -= half;
    y0 -= half;
    w = x1 + half - x0;
    h = y1 + half - y0;
    /* a dot: its point twice, which the round end draws */
    for (k = 0; k < (n === 1 ? 2 : n); k++) list.push((pts[2 * (k % n)] - x0) + ',' + (pts[2 * (k % n) + 1] - y0));
    svg.setAttribute('class', p.rop === 9 ? 'ink hl' : 'ink');
    svg.setAttribute('data-b', x0 + ' ' + y0 + ' 1000 1000');
    svg.setAttribute('viewBox', '0 0 ' + w + ' ' + h);
    svg.setAttribute('preserveAspectRatio', 'none');
    svg.setAttribute('style', 'margin:' + Math.max(0, Math.round(y0 / HM)) + 'px 0 0 ' + Math.max(0, Math.round(x0 / HM)) +
                     'px;width:' + Math.max(1, Math.round(w / HM)) + 'px;height:' + Math.max(1, Math.round(h / HM)) +
                     'px');
    ln.setAttribute('points', list.join(' '));
    ln.setAttribute('stroke', penCss(p));
    ln.setAttribute('stroke-width', String(penWide(p)));
    if (p.t) ln.setAttribute('opacity', (Math.round((255 - p.t) * 100 / 255) / 100).toFixed(2));
    if (p.tip === 1 || p.rop === 9) ln.setAttribute('class', p.tip !== 1 ? 'hl' : p.rop === 9 ? 'sq hl' : 'sq');
    ln.setAttribute('data-i', p.w + ' ' + p.h + ' ' + p.tip + ' ' + p.t + ' ' + p.rop);
    svg.appendChild(ln);
    st.cv.insertBefore(svg, inkPadOf(st.cv));
    zTop(st.cv, svg);
    st.svg = svg;
    st.poly = ln;
  }
  /* a new stroke on canvas cv, drawn there */
  function inkNew(cv, pts, pen, orig) {
    var st = { cv: cv, g: pageKey(articleOf(cv)), key: null, pts: pts, pen: pen, svg: null, poly: null, op: null,
               flight: false, dropLater: false, orig: orig || null };
    inkSvg(st);
    inkStrokes.push(st);
    return st;
  }
  /* a stroke off the page: its line out of its drawing, and the drawing
   * with it when it holds no other */
  function inkUndraw(st) {
    var k = inkStrokes.indexOf(st);
    if (k >= 0) inkStrokes.splice(k, 1);
    if (st.poly && st.poly.parentNode) st.poly.parentNode.removeChild(st.poly);
    if (st.svg && st.svg.parentNode && !st.svg.getElementsByTagName('polyline').length)
      st.svg.parentNode.removeChild(st.svg);
  }

  /* ---- a change of ink: what it takes away and what it puts on ----
   * During a gesture each stroke an eraser cuts or a move moves is
   * replaced on the page by what is left of it (inkReplace), which
   * remembers the stroke it came from; at the gesture's end (inkCommit) the
   * strokes they came from say what is sent: a saved one its container to
   * take away and every other stroke of that container to put on again; one
   * whose change still waits leaves that change; one whose change is under
   * way has its container taken away once the server named it. What is
   * left is put on. */
  function inkReplace(st, pieces) {
    var o = st.orig || st, k, out = [];
    if (inkTouched.indexOf(o) < 0) inkTouched.push(o);
    inkUndraw(st);
    for (k = 0; k < pieces.length; k++) if (pieces[k].length >= 2) out.push(inkNew(st.cv, pieces[k], st.pen, o));
    return out;
  }
  function inkCommit() {
    var touched = inkTouched, k, j, o, drops = [], adds = [], cv = null, g = null, s, i;
    inkTouched = [];
    for (k = 0; k < touched.length; k++) {
      o = touched[k];
      cv = o.cv;
      g = o.g;
      if (o.key && drops.indexOf(o.key) < 0) {
        drops.push(o.key);
        /* the other strokes of its container go on again, each in a
         * container of its own */
        for (j = inkStrokes.length - 1; j >= 0; j--) {
          s = inkStrokes[j];
          if (s.key === o.key && !s.orig) {
            inkUndraw(s);
            adds.push(inkNew(s.cv, s.pts.slice(0), s.pen, null));
          }
        }
      } else if (!o.key && o.op && !o.flight) {
        i = o.op.adds.indexOf(o);
        if (i >= 0) o.op.adds.splice(i, 1);
      } else if (!o.key && o.flight) {
        o.dropLater = true;
      }
    }
    for (k = 0; k < inkStrokes.length; k++) {
      s = inkStrokes[k];
      if (s.orig && touched.indexOf(s.orig) >= 0) {
        s.orig = null;
        adds.push(s);
      }
    }
    /* a waiting change left with nothing to do goes */
    for (k = inkQ.length - 1; k >= 0; k--)
      if (inkQ[k].arrange === null && !inkQ[k].sending && !inkQ[k].drops.length && !inkQ[k].adds.length)
        inkQ.splice(k, 1);
    if (cv && (drops.length || adds.length)) inkQueue(cv, g, drops, adds, false);
  }
  /* a change queued: strokes drawn one after another join the change that
   * waits for them, which goes a moment after the last; any other goes at
   * once */
  function inkQueue(cv, g, drops, adds, wait) {
    var last = inkQ.length ? inkQ[inkQ.length - 1] : null, op, k;
    if (wait && last && last.arrange === null && !last.sending && last.g === g && !last.drops.length &&
        !drops.length) {
      op = last;
    } else {
      op = { cv: cv, g: g, drops: drops.slice(0), adds: [], sending: false, arrange: null };
      inkQ.push(op);
    }
    for (k = 0; k < adds.length; k++) {
      adds[k].op = op;
      op.adds.push(adds[k]);
    }
    if (inkTimer) clearTimeout(inkTimer);
    inkTimer = setTimeout(function () { inkTimer = null; flush(); }, wait ? INK_WAIT : 0);
  }
  function inkPending() { return inkQ.length > 0 || !!inkTimer; }
  /* the next part of change op as the server reads it (lokworker.c,
   * run_onechange): as many of its containers to take away (INK_DROPS) and
   * of its strokes as one request takes - those in part - and the pens the
   * strokes use */
  function inkText(op, part) {
    var lines = ['ink ' + op.g], pens = [], k, j, st, pi, line, size, room = true;
    for (k = 0; k < op.drops.length && k < INK_DROPS; k++) lines.push('drop ' + op.drops[k]);
    size = lines.join('\n').length + 1;
    for (k = 0; room && k < op.adds.length && part.length < INK_STROKES; k++) {
      st = op.adds[k];
      pi = -1;
      for (j = 0; j < pens.length; j++) if (penSame(pens[j], st.pen)) pi = j;
      line = 'stroke ' + (pi < 0 ? pens.length : pi) + ' ' + st.pts.join(' ');
      room = !part.length || (size + line.length + 64 <= INK_BYTES && (pi >= 0 || pens.length < 16));
      if (room && pi < 0) {
        pens.push(st.pen);
        lines.push('pen ' + st.pen.c + ' ' + st.pen.w + ' ' + st.pen.h + ' ' + st.pen.tip + ' ' + st.pen.t + ' ' +
                   st.pen.rop);
      }
      if (room) {
        lines.push(line);
        size += line.length + 64;
        part.push(st);
      }
    }
    return lines.join('\n') + '\n';
  }
  function sendInk() {
    var op = inkQ[0], part = [], text, k;
    if (op.arrange !== null) {
      sendArrange(op);
      return;
    }
    text = inkText(op, part);
    op.sending = true;
    for (k = 0; k < part.length; k++) part[k].flight = true;
    sendChange(text, function (ok, a) {
      var keys = a && a.keys, good, j, st;
      op.sending = false;
      good = ok && Object.prototype.toString.call(keys) === '[object Array]' && keys.length === part.length;
      for (j = 0; good && j < keys.length; j++) good = typeof keys[j] === 'string' && /^[0-9a-f]{32}\.[0-9]{1,10}$/.test(keys[j]);
      for (j = 0; j < part.length; j++) {
        st = part[j];
        st.flight = false;
        st.op = null;
        /* saved: the container the server names is the stroke's own; one
         * erased or moved meanwhile has it taken away now */
        if (ok && good) {
          st.key = keys[j];
          if (st.svg) {
            st.svg.setAttribute('data-o', keys[j]);
            svgClass(st.svg, 'unsaved', false);
          }
          if (st.dropLater) inkQueue(st.cv, st.g, [keys[j]], [], false);
        } else if (!ok && st.svg) {
          svgClass(st.svg, 'unsaved', true);
        }
      }
      if (ok) {
        op.drops = op.drops.slice(INK_DROPS);
        op.adds = op.adds.slice(part.length);
        if (!op.adds.length && !op.drops.length) inkQ.splice(inkQ.indexOf(op), 1);
      } else {
        /* not saved: the change is given up (Save puts its strokes on
         * again: inkResend), the others go on */
        inkQ.splice(inkQ.indexOf(op), 1);
        for (j = 0; j < op.adds.length; j++) {
          op.adds[j].op = null;
          if (op.adds[j].svg) svgClass(op.adds[j].svg, 'unsaved', true);
        }
      }
      flush();
    });
  }
  /* Arrange: what op chose, named by the identities the page has for it
   * now - an outline's or a picture's, a stroke's container (the change
   * goes after those that put its strokes on: the queue's order) -, each
   * once (strokes of one container move with it), at most INK_DROPS;
   * nothing, where none has one (a stroke not saved) */
  var ARRANGE_WAYS = ['front', 'forward', 'backward', 'back'];   /* onepkg.h, ONE_ARRANGE_* */
  function arrangeText(op) {
    var lines = ['arrange ' + op.g + ' ' + ARRANGE_WAYS[op.arrange]], k, key, b;
    for (k = 0; k < op.boxes.length; k++) {
      b = op.boxes[k];
      key = b.parentNode ? b.getAttribute('data-o') || b.getAttribute('data-p') : null;
      if (key && lines.length <= INK_DROPS) lines.push('child ' + key);
    }
    for (k = 0; k < op.strokes.length; k++) {
      key = inkStrokes.indexOf(op.strokes[k]) >= 0 ? op.strokes[k].key : null;
      if (key && lines.indexOf('child ' + key) < 0 && lines.length <= INK_DROPS) lines.push('child ' + key);
    }
    return lines.length > 1 ? lines.join('\n') + '\n' : '';
  }
  function sendArrange(op) {
    var text = arrangeText(op);
    if (!text) {
      inkQ.splice(inkQ.indexOf(op), 1);
      flush();
      return;
    }
    op.sending = true;
    sendChange(text, function (ok) {
      var named = op.boxes.slice(0), k;
      inkQ.splice(inkQ.indexOf(op), 1);
      for (k = 0; k < op.strokes.length; k++) if (op.strokes[k].svg) named.push(op.strokes[k].svg);
      if (ok) zArrange(op.cv, op.arrange, named);
      flush();
    });
  }
  /* ---- what lies on what ----
   * The elements of canvas cv in the order they lie in: by where each says
   * it lies (z-index), else where it is written - the title not among
   * them, which the page holds apart from its children and the view puts
   * under all (onehtml.c, page_stacked). */
  function zOrder(cv) {
    var all = cv.children, list = [], k, c;
    for (k = 0; k < all.length; k++) {
      c = all[k];
      if (/(^| )(el|ink)( |$)/.test(c.getAttribute('class') || '')) list.push({ el: c, z: +(c.style.zIndex || 0), i: k });
    }
    list.sort(function (a, b) { return a.z - b.z || a.i - b.i; });
    for (k = 0; k < list.length; k++) list[k] = list[k].el;
    return list;
  }
  /* named moved in that order as the server moves them (onepkg.c,
   * kids_order: way how, ONE_ARRANGE_*), and every element saying where it
   * now lies, from 1 - the title saying nothing, under all, as the view
   * writes it */
  function zArrange(cv, how, named) {
    var list = zOrder(cv), n = list.length, i, j, t;
    function is(k) { return named.indexOf(list[k]) >= 0; }
    function swap(k) {
      t = list[k];
      list[k] = list[k + 1];
      list[k + 1] = t;
    }
    for (i = n; how === 1 && i > 1; i--) if (is(i - 2) && !is(i - 1)) swap(i - 2);
    for (i = 1; how === 2 && i < n; i++) if (is(i) && !is(i - 1)) swap(i - 1);
    for (i = n; how === 0 && i > 0; i--) for (j = i - 1; j + 1 < n && is(j) && !is(j + 1); j++) swap(j);
    for (i = 0; how === 3 && i < n; i++) for (j = i; j > 0 && is(j) && !is(j - 1); j--) swap(j - 1);
    for (i = 0; i < n; i++) list[i].style.zIndex = String(i + 1);
  }
  /* el new on canvas cv: on top of all, where the elements say where they
   * lie - the server adds it after the page's children too */
  function zTop(cv, el) {
    var all = cv.children, k, top = 0;
    for (k = 0; k < all.length; k++) if (all[k] !== el && all[k].style.zIndex) top = Math.max(top, +all[k].style.zIndex);
    if (top) el.style.zIndex = String(top + 1);
  }
  /* Save: the strokes that could not be saved, put on again */
  function inkResend() {
    var k, st, by = {}, g;
    for (k = 0; k < inkStrokes.length; k++) {
      st = inkStrokes[k];
      if (!st.key && !st.op && !st.flight && !st.orig) {
        if (!by[st.g]) by[st.g] = { cv: st.cv, list: [] };
        by[st.g].list.push(st);
      }
    }
    for (g in by) if (Object.prototype.hasOwnProperty.call(by, g)) inkQueue(by[g].cv, g, [], by[g].list, false);
  }

  /* ---- the pads ---- */
  function inkPadOf(cv) {
    var c = cv.lastChild;
    return c && c.className === 'inkpad' ? c : null;
  }
  /* as large as what the page holds and more, and at least as the page is
   * shown */
  function inkPadSize(cv, pad) {
    var r = cv.getBoundingClientRect(), art = cv.parentNode, k, c, cr, w = 0, h = 0;
    for (k = 0; k < cv.children.length; k++) {
      c = cv.children[k];
      if (c !== pad) {
        cr = c.getBoundingClientRect();
        w = Math.max(w, cr.right - r.left);
        h = Math.max(h, cr.bottom - r.top);
      }
    }
    pad.style.width = Math.ceil(Math.max(w + 240, art.clientWidth || 0)) + 'px';
    pad.style.height = Math.ceil(Math.max(h + 480, (art.clientHeight || 0) + (art.scrollTop || 0))) + 'px';
  }
  /* a pad over each page that can be changed, or none */
  function inkPads(on) {
    var k, art;
    for (k = 0; k < canvases.length; k++) {
      art = articleOf(canvases[k]);
      if (art && art.getAttribute('data-g')) inkPadOne(canvases[k], inkPadOf(canvases[k]), on);
    }
  }
  function inkPadOne(cv, pad, on) {
    var live;
    if (on && !pad) {
      pad = document.createElement('div');
      pad.className = 'inkpad';
      live = document.createElementNS(SVGNS, 'svg');
      live.setAttribute('class', 'inklive');
      pad.appendChild(live);
      cv.appendChild(pad);
      inkPadEvents(pad, cv);
    }
    if (!on && pad) cv.removeChild(pad);
    if (on) {
      inkPadSize(cv, pad);
      pad.setAttribute('data-tool', inkState.tool);
    }
  }
  /* where an event is: in pixels from the pad's corner and in HIMETRIC from
   * the page's (never left of or above it), and on the screen */
  function inkAt(pad, e) {
    var r = pad.getBoundingClientRect(), ev = e.touches ? (e.touches[0] || e.changedTouches[0]) : e;
    var x = Math.max(0, ev.clientX - r.left), y = Math.max(0, ev.clientY - r.top);
    return { x: x, y: y, hx: Math.min(INK_MAX, Math.round(x * HM)), hy: Math.min(INK_MAX, Math.round(y * HM)),
             cx: ev.clientX, cy: ev.clientY };
  }
  /* a line on the pad while it is drawn: in the pen's colour and width, or
   * dashed grey (the lasso) */
  function liveLine(pad, pen, pts, dash) {
    var live = pad.firstChild, ln = document.createElementNS(SVGNS, 'polyline'), k, list = [];
    for (k = 0; k < pts.length; k += 2) list.push(pts[k] + ',' + pts[k + 1]);
    if (pts.length === 2) list.push(list[0]);
    ln.setAttribute('points', list.join(' '));
    ln.setAttribute('stroke', pen ? penCss(pen) : '#605e5c');
    ln.setAttribute('stroke-width', pen ? String(Math.max(1, penWide(pen) / HM)) : '1');
    if (pen && pen.t) ln.setAttribute('opacity', '0.5');
    if (pen && pen.tip === 1) ln.setAttribute('stroke-linecap', 'square');
    if (dash) ln.setAttribute('stroke-dasharray', '4 3');
    svgClass(live, 'hl', !!(pen && pen.rop === 9));
    live.appendChild(ln);
    return ln;
  }
  function liveClear(pad) {
    var live = pad.firstChild;
    while (live.firstChild) live.removeChild(live.firstChild);
  }

  /* ---- the gestures: a press on the pad, its moves, its end ---- */
  function inkPadEvents(pad, cv) {
    function down(e) {
      if (e.button === undefined || e.button === 0) {
        e.preventDefault();
        e.stopPropagation();
        if (e.pointerId !== undefined && pad.setPointerCapture) {
          try { pad.setPointerCapture(e.pointerId); } catch (x) { /* not captured: the pad still sees it */ }
        }
        inkDown(pad, cv, inkAt(pad, e));
      }
    }
    function move(e) {
      if (gesture && gesture.pad === pad) {
        e.preventDefault();
        inkMove(inkAt(pad, e));
      } else if (inkState.tool === 'erase') {
        inkDot(pad, inkAt(pad, e));
      }
    }
    function up(e) {
      if (gesture && gesture.pad === pad) {
        e.preventDefault();
        inkUp(inkAt(pad, e));
      }
    }
    if (window.PointerEvent) {
      pad.addEventListener('pointerdown', down);
      pad.addEventListener('pointermove', move);
      pad.addEventListener('pointerup', up);
      pad.addEventListener('pointercancel', up);
      pad.addEventListener('pointerleave', function () { inkDot(pad, null); });
    } else {
      pad.addEventListener('mousedown', down);
      document.addEventListener('mousemove', function (e) { if (gesture && gesture.pad === pad) move(e); });
      pad.addEventListener('mousemove', function (e) { if (!gesture) move(e); });
      document.addEventListener('mouseup', function (e) { if (gesture && gesture.pad === pad) up(e); });
      pad.addEventListener('touchstart', down, { passive: false });
      pad.addEventListener('touchmove', move, { passive: false });
      pad.addEventListener('touchend', up);
    }
    /* a press on the pad is no click on the page (a new outline there) */
    pad.addEventListener('click', function (e) { e.stopPropagation(); });
  }
  function snap(v) { return inkState.snap ? Math.round(v / GRID) * GRID : v; }
  function inkDown(pad, cv, at) {
    var t = inkState.tool, art = cv.parentNode, k;
    gesture = { pad: pad, cv: cv, tool: t, start: at, last: at, pts: [at.hx, at.hy], px: [at.x, at.y], line: null };
    if (t === 'pen') {
      gesture.line = liveLine(pad, inkState.pen, gesture.px, false);
    } else if (t === 'erase') {
      inkErase(at, at);
    } else if (t === 'lasso' && (inkSel.length || boxSel.length) && inkInSel(pad, at)) {
      gesture.tool = 'drag';
      gesture.was = [];
      for (k = 0; k < boxSel.length; k++) gesture.was.push(placeOfBox(boxSel[k]));
    } else if (t === 'lasso') {
      inkSelect([]);
      gesture.line = liveLine(pad, null, gesture.px, true);
    } else if (t === 'hand') {
      gesture.scroll = { x: art.scrollLeft, y: art.scrollTop };
    } else if (t === 'shape') {
      gesture.start = { x: snap(at.x), y: snap(at.y), cx: at.cx, cy: at.cy };
    } else if (t === 'space') {
      gesture.dir = null;
    }
  }
  function inkMove(at) {
    var g = gesture, t = g.tool, dx = at.x - g.start.x, dy = at.y - g.start.y, k, list, b;
    if (t === 'pen' && (at.x - g.last.x) * (at.x - g.last.x) + (at.y - g.last.y) * (at.y - g.last.y) >= 1) {
      /* a point at least a pixel from the one before */
      g.pts.push(at.hx, at.hy);
      g.px.push(at.x, at.y);
      g.last = at;
      g.line.setAttribute('points', g.line.getAttribute('points') + ' ' + at.x + ',' + at.y);
      if (at.y > parseFloat(g.pad.style.height) - 120) g.pad.style.height = (parseFloat(g.pad.style.height) + 480) + 'px';
    } else if (t === 'erase') {
      inkErase(g.last, at);
      g.last = at;
      inkDot(g.pad, at);
    } else if (t === 'lasso') {
      g.px.push(at.x, at.y);
      g.line.setAttribute('points', g.line.getAttribute('points') + ' ' + at.x + ',' + at.y);
    } else if (t === 'drag') {
      /* the lines moved in their drawings' own units (HIMETRIC at the
       * container's scale) */
      for (k = 0; k < inkSel.length; k++) {
        b = (inkSel[k].svg.getAttribute('data-b') || '0 0 1000 1000').split(' ');
        inkSel[k].poly.setAttribute('transform', 'translate(' + dx * HM * 1000 / (+b[2] || 1000) + ' ' +
                                    dy * HM * 1000 / (+b[3] || 1000) + ')');
      }
      for (k = 0; k < boxSel.length; k++)
        setPlace(boxSel[k], { x: Math.max(0, g.was[k].x + dx), y: Math.max(0, g.was[k].y + dy) });
      inkSelBox(g.pad, dx, dy);
    } else if (t === 'space') {
      /* the way the line goes is the way the pointer first went: down or
       * up a line across the page, right or left one down it */
      if (!g.dir && Math.abs(dx) + Math.abs(dy) >= 4) g.dir = Math.abs(dy) >= Math.abs(dx) ? 'v' : 'h';
      if (g.dir) inkSpaceBand(g.pad, g.dir === 'v', g.dir === 'v' ? g.start.y : g.start.x,
                              g.dir === 'v' ? dy : dx);
    } else if (t === 'hand') {
      /* the page follows the pointer on the screen (the pad moves with
       * the page) */
      g.cv.parentNode.scrollLeft = g.scroll.x - (at.cx - g.start.cx);
      g.cv.parentNode.scrollTop = g.scroll.y - (at.cy - g.start.cy);
    } else if (t === 'shape') {
      liveClear(g.pad);
      list = inkShape(inkState.shape, g.start.x, g.start.y, snap(at.x), snap(at.y));
      for (k = 0; k < list.length; k++) liveLine(g.pad, inkState.pen, list[k], false);
    }
  }
  function inkUp(at) {
    var g = gesture, t = g.tool, k, any = false;
    gesture = null;
    if (t === 'pen') {
      if (g.line.parentNode) g.line.parentNode.removeChild(g.line);
      inkDrawn(g.cv, g.pts);
    } else if (t === 'erase') {
      inkCommit();
    } else if (t === 'lasso') {
      if (g.line.parentNode) g.line.parentNode.removeChild(g.line);
      inkSelect(inkLassoed(g.cv, g.px), boxLassoed(g.cv, g.px));
    } else if (t === 'drag') {
      /* the outlines and pictures moved go as their bar's moves do, the
       * strokes as ink */
      for (k = 0; k < boxSel.length; k++) any = queueMove(boxSel[k], g.was[k]) || any;
      inkMoved(Math.round((at.x - g.start.x) * HM), Math.round((at.y - g.start.y) * HM));
      if (any) flush();
    } else if (t === 'space') {
      inkSpaceBand(g.pad, false, 0, 0);
      if (g.dir === 'v') inkSpace(g.cv, true, g.start.y, at.y - g.start.y);
      if (g.dir === 'h') inkSpace(g.cv, false, g.start.x, at.x - g.start.x);
    } else if (t === 'shape') {
      liveClear(g.pad);
      if (Math.abs(at.x - g.start.x) + Math.abs(at.y - g.start.y) >= 3)
        inkShaped(g.cv, inkShape(inkState.shape, g.start.x, g.start.y, snap(at.x), snap(at.y)));
    }
  }
  /* a stroke drawn with the pen: put on the page, a long one in pieces the
   * writer takes, each beginning where the one before ended */
  function inkDrawn(cv, all) {
    var k = 0, made = [], more = true;
    while (more) {
      made.push(inkNew(cv, all.slice(k, k + 2 * INK_POINTS), inkState.pen, null));
      k += 2 * (INK_POINTS - 1);
      more = k + 2 < all.length;
    }
    inkQueue(cv, pageKey(articleOf(cv)), [], made, true);
  }
  /* what is chosen, moved by hx, hy HIMETRIC: each stroke in its new place
   * in place of the old - and still chosen */
  function inkMoved(hx, hy) {
    var moved = inkSel.slice(0), boxes = boxSel.slice(0), now = [], k, j, pts;
    inkSelect([]);
    for (k = 0; k < moved.length; k++) moved[k].poly.removeAttribute('transform');
    for (k = 0; (hx || hy) && k < moved.length; k++) {
      pts = moved[k].pts.slice(0);
      for (j = 0; j < pts.length; j += 2) {
        pts[j] = Math.min(INK_MAX, Math.max(0, pts[j] + hx));
        pts[j + 1] = Math.min(INK_MAX, Math.max(0, pts[j + 1] + hy));
      }
      now = now.concat(inkReplace(moved[k], [pts]));
    }
    if (hx || hy) inkCommit();
    inkSelect(hx || hy ? now : moved, boxes);
  }
  /* a shape drawn: its strokes (pixels) put on the page with the pen; then
   * the tool before it again, unless the drawing mode is locked */
  function inkShaped(cv, list) {
    var made = [], k, i, pts;
    for (k = 0; k < list.length; k++) {
      pts = [];
      for (i = 0; i < list[k].length; i++) pts.push(Math.min(INK_MAX, Math.max(0, Math.round(list[k][i] * HM))));
      made.push(inkNew(cv, pts, inkState.pen, null));
    }
    inkQueue(cv, pageKey(articleOf(cv)), [], made, true);
    if (!inkState.lock) inkTool(inkState.back);
  }

  /* ---- erasing ---- */
  /* the distance, squared, from point p to the line from a to b */
  function segDist2(px, py, ax, ay, bx, by) {
    var dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy, t = 0, x, y;
    if (l > 0) t = Math.max(0, Math.min(1, ((px - ax) * dx + (py - ay) * dy) / l));
    x = ax + t * dx - px;
    y = ay + t * dy - py;
    return x * x + y * y;
  }
  /* the distance, squared, between the lines a-b and c-d: none where they
   * cross, else the least from an end of one to the other */
  function segSeg2(ax, ay, bx, by, cx, cy, dx, dy) {
    var d1 = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax), d2 = (bx - ax) * (dy - ay) - (by - ay) * (dx - ax);
    var d3 = (dx - cx) * (ay - cy) - (dy - cy) * (ax - cx), d4 = (dx - cx) * (by - cy) - (dy - cy) * (bx - cx);
    return (d1 > 0) !== (d2 > 0) && (d3 > 0) !== (d4 > 0) ? 0 :
           Math.min(segDist2(ax, ay, cx, cy, dx, dy), segDist2(bx, by, cx, cy, dx, dy),
                    segDist2(cx, cy, ax, ay, bx, by), segDist2(dx, dy, ax, ay, bx, by));
  }
  /* the eraser moved from a to b (pad events): each stroke of the canvas
   * it passes over - the stroke eraser takes it away whole, the others cut
   * out of it what lies within their reach */
  function inkErase(a, b) {
    var r = ERASERS[inkState.eraser] * HM, list = inkStrokes.slice(0), k, st, reach, pts, i, hit;
    for (k = 0; k < list.length; k++) {
      st = list[k];
      reach = (r + penWide(st.pen) / 2) * (r + penWide(st.pen) / 2);
      pts = st.pts;
      if (st.cv === gesture.cv && inkState.eraser === 'stroke') {
        hit = pts.length === 2 && segDist2(pts[0], pts[1], a.hx, a.hy, b.hx, b.hy) <= reach;
        for (i = 0; !hit && i + 3 < pts.length; i += 2)
          hit = segSeg2(a.hx, a.hy, b.hx, b.hy, pts[i], pts[i + 1], pts[i + 2], pts[i + 3]) <= reach;
        if (hit) inkReplace(st, []);
      } else if (st.cv === gesture.cv) {
        inkCut(st, a, b, r, reach);
      }
    }
  }
  /* what of stroke st lies within reach of the eraser's way from a to b,
   * cut out of it: its points first made at most r/2 apart, so that a line
   * between two far points is cut too; the runs of points left are the
   * pieces that replace it, where any point is gone */
  function inkCut(st, a, b, r, reach) {
    var pts = st.pts, dense = [], i, j, n, keep = [], gone, cut = false, pieces = [], cur = [];
    for (i = 0; i < pts.length; i += 2) {
      dense.push(pts[i], pts[i + 1]);
      n = i + 3 < pts.length ? Math.ceil(Math.sqrt((pts[i + 2] - pts[i]) * (pts[i + 2] - pts[i]) +
                                                   (pts[i + 3] - pts[i + 1]) * (pts[i + 3] - pts[i + 1])) / (r / 2)) : 0;
      for (j = 1; j < n; j++)
        dense.push(Math.round(pts[i] + (pts[i + 2] - pts[i]) * j / n), Math.round(pts[i + 1] + (pts[i + 3] - pts[i + 1]) * j / n));
    }
    for (i = 0; i < dense.length; i += 2) {
      gone = segDist2(dense[i], dense[i + 1], a.hx, a.hy, b.hx, b.hy) <= reach;
      keep.push(!gone);
      cut = cut || gone;
    }
    for (i = 0; cut && i < keep.length; i++) {
      if (keep[i]) cur.push(dense[2 * i], dense[2 * i + 1]);
      if (!keep[i] && cur.length) {
        pieces.push(cur);
        cur = [];
      }
    }
    if (cut && cur.length) pieces.push(cur);
    if (cut) inkReplace(st, pieces);
  }
  /* the eraser's mark on the pad: a ring as large as what it takes away */
  function inkDot(pad, at) {
    var d = pad.querySelector('.inkdot'), r = ERASERS[inkState.eraser];
    if (!d && at && inkState.tool === 'erase') {
      d = document.createElement('div');
      d.className = 'inkdot';
      pad.appendChild(d);
    }
    if (d) d.style.display = at && inkState.tool === 'erase' ? 'block' : 'none';
    if (d && at) {
      d.style.width = d.style.height = (2 * r) + 'px';
      d.style.left = (at.x - r) + 'px';
      d.style.top = (at.y - r) + 'px';
    }
  }

  /* ---- choosing: Lasso Select ---- */
  /* whether point x, y lies within the polygon pts (x, y, ...) */
  function inside(x, y, pts) {
    var k, j, n = pts.length / 2, inn = false, xi, yi, xj, yj;
    for (k = 0, j = n - 1; k < n; j = k++) {
      xi = pts[2 * k];
      yi = pts[2 * k + 1];
      xj = pts[2 * j];
      yj = pts[2 * j + 1];
      if ((yi > y) !== (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) inn = !inn;
    }
    return inn;
  }
  /* the strokes of the canvas the lasso (pixels) holds: more than half of
   * their points within it */
  function inkLassoed(cv, poly) {
    var out = [], k, i, st, inn;
    for (k = 0; poly.length >= 6 && k < inkStrokes.length; k++) {
      st = inkStrokes[k];
      inn = 0;
      for (i = 0; st.cv === cv && i < st.pts.length; i += 2) if (inside(st.pts[i] / HM, st.pts[i + 1] / HM, poly)) inn++;
      if (inn * 4 > st.pts.length) out.push(st);
    }
    return out;
  }
  /* the outlines and pictures of canvas cv the page can move and take
   * away (the view marks them: data-o, data-p), and where each is on it,
   * in pixels */
  function inkBoxes(cv) {
    var all = cv.querySelectorAll('.el[data-o], .el[data-p]'), out = [], k;
    for (k = 0; k < all.length; k++) if (all[k].parentNode === cv && all[k].style.display !== 'none') out.push(all[k]);
    return out;
  }
  function boxRect(box, at) {
    at = at || placeOfBox(box);
    return { x: at.x, y: at.y, w: box.offsetWidth, h: box.offsetHeight };
  }
  /* those of them the lasso (pixels) holds: their middle within it */
  function boxLassoed(cv, poly) {
    var out = [], list = inkBoxes(cv), k, r;
    for (k = 0; poly.length >= 6 && k < list.length; k++) {
      r = boxRect(list[k]);
      if (inside(r.x + r.w / 2, r.y + r.h / 2, poly)) out.push(list[k]);
    }
    return out;
  }
  /* strokes list and boxes chosen: marked, with a box around them; what
   * the Edit group does with them offered */
  function inkSelect(list, boxes) {
    var k, cv = list.length ? list[0].cv : boxes && boxes.length ? boxes[0].parentNode : null;
    var pad = cv ? inkPadOf(cv) : null, p, box;
    for (k = 0; k < inkSel.length; k++) if (inkSel[k].svg) svgClass(inkSel[k].svg, 'chosen', false);
    for (k = 0; k < boxSel.length; k++) boxSel[k].className = boxSel[k].className.replace(/ chosen\b/g, '');
    inkSel = list;
    boxSel = boxes || [];
    for (k = 0; k < inkSel.length; k++) if (inkSel[k].svg) svgClass(inkSel[k].svg, 'chosen', true);
    for (k = 0; k < boxSel.length; k++) boxSel[k].className += ' chosen';
    for (k = 0; k < canvases.length; k++) {
      p = inkPadOf(canvases[k]);
      box = p ? p.querySelector('.inksel') : null;
      if (box && p !== pad) box.style.display = 'none';
    }
    if (pad) inkSelBox(pad, 0, 0);
    inkEditUi();
  }
  /* the Edit group: Delete and Arrange for anything chosen, Rotate for
   * strokes (an outline or a picture does not turn); Delete also for
   * what a click chose with Type (pick), as OneNote's Delete takes away
   * whatever is selected */
  function inkEditUi() {
    var any = inkSel.length > 0 || boxSel.length > 0;
    if (inkCtl.del) inkCtl.del.disabled = !any && !picked;
    if (inkCtl.arrange) inkCtl.arrange.disabled = !any;
    if (inkCtl.rotate) inkCtl.rotate.disabled = !inkSel.length;
    if (!any) closeMenus(null);
  }
  /* the box around what is chosen, dx, dy pixels from it while it is
   * dragged */
  function inkSelBox(pad, dx, dy) {
    var box = pad.querySelector('.inksel'), x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity, k, i, h, p, r;
    if (!box) {
      box = document.createElement('div');
      box.className = 'inksel';
      pad.appendChild(box);
    }
    for (k = 0; k < inkSel.length; k++) {
      h = penWide(inkSel[k].pen) / 2;
      p = inkSel[k].pts;
      for (i = 0; i < p.length; i += 2) {
        x0 = Math.min(x0, p[i] - h);
        x1 = Math.max(x1, p[i] + h);
        y0 = Math.min(y0, p[i + 1] - h);
        y1 = Math.max(y1, p[i + 1] + h);
      }
    }
    /* a box where it was while it is dragged (it follows the pointer
     * itself), in HIMETRIC as the strokes */
    for (k = 0; k < boxSel.length; k++) {
      r = boxRect(boxSel[k], gesture && gesture.tool === 'drag' ? gesture.was[k] : null);
      x0 = Math.min(x0, r.x * HM);
      y0 = Math.min(y0, r.y * HM);
      x1 = Math.max(x1, (r.x + r.w) * HM);
      y1 = Math.max(y1, (r.y + r.h) * HM);
    }
    box.style.display = 'block';
    box.style.left = (x0 / HM - 4 + dx) + 'px';
    box.style.top = (y0 / HM - 4 + dy) + 'px';
    box.style.width = ((x1 - x0) / HM + 8) + 'px';
    box.style.height = ((y1 - y0) / HM + 8) + 'px';
  }
  function inkInSel(pad, at) {
    var box = pad.querySelector('.inksel'), l, t;
    if (!box || box.style.display === 'none') return false;
    l = parseFloat(box.style.left);
    t = parseFloat(box.style.top);
    return at.x >= l && at.y >= t && at.x <= l + parseFloat(box.style.width) && at.y <= t + parseFloat(box.style.height);
  }
  /* Delete: what is chosen taken away - strokes as ink; an outline or a
   * picture as boxesGone does; with nothing chosen by Lasso Select, what
   * a click chose with Type (deletePicked) */
  function inkDelete() {
    var list = inkSel.slice(0), boxes = boxSel.slice(0), k;
    if (!list.length && !boxes.length) deletePicked();
    inkSelect([]);
    for (k = 0; k < list.length; k++) inkReplace(list[k], []);
    if (list.length) inkCommit();
    boxesGone(boxes);
  }
  /* outlines and pictures of the page taken away: hidden at once, a
   * change an outline still had to send dropped, and gone once the server
   * took them away - shown again if not (sendMove) */
  function boxesGone(boxes) {
    var k, d, b;
    for (k = 0; k < boxes.length; k++) {
      b = boxes[k];
      d = dirty.indexOf(b);
      if (d >= 0) dirty.splice(d, 1);
      b.style.display = 'none';
      moves.push({ box: b, was: null, gone: true,
                   text: 'remove ' + pageKey(articleOf(b.parentNode)) + ' ' +
                         (b.getAttribute('data-o') || b.getAttribute('data-p')) + '\n' });
    }
    if (boxes.length) flush();
  }

  /* ---- Insert Space ---- */
  /* the band between the line and the pointer while it is dragged (v: a
   * line across the page, at pixel from; d pixels to the pointer), none
   * for d 0 */
  function inkSpaceBand(pad, v, from, d) {
    var band = pad.querySelector('.inkspace');
    if (!band && d) {
      band = document.createElement('div');
      band.className = 'inkspace';
      pad.appendChild(band);
    }
    if (band) band.style.display = d ? 'block' : 'none';
    if (band && d) {
      band.style.left = v ? '0' : Math.min(from, from + d) + 'px';
      band.style.top = v ? Math.min(from, from + d) + 'px' : '0';
      band.style.width = v ? '100%' : Math.abs(d) + 'px';
      band.style.height = v ? Math.abs(d) + 'px' : '100%';
    }
  }
  /* d pixels of space put in at the line at pixel from of canvas cv (v: a
   * line across it, the space below it; otherwise down it, the space to
   * its right), or taken away where d is less than 0: what lies wholly
   * past the line - a stroke all of whose points do, an outline or a
   * picture whose edge does - moves by d; taking space away moves it no
   * further than the line, as OneNote does. Strokes go as ink, the
   * outlines and pictures as their moves */
  function inkSpace(cv, v, from, d) {
    var list = [], boxes = [], all = inkBoxes(cv), room = Infinity, k, j, st, lo, r, pts, hd, moved = false;
    for (k = 0; k < inkStrokes.length; k++) {
      st = inkStrokes[k];
      lo = Infinity;
      for (j = v ? 1 : 0; st.cv === cv && j < st.pts.length; j += 2) lo = Math.min(lo, st.pts[j] / HM);
      if (st.cv === cv && lo >= from) {
        list.push(st);
        room = Math.min(room, lo - from);
      }
    }
    for (k = 0; k < all.length; k++) {
      r = placeOfBox(all[k]);
      lo = v ? r.y : r.x;
      if (lo >= from) {
        boxes.push(all[k]);
        room = Math.min(room, lo - from);
      }
    }
    d = Math.round(d < 0 ? -Math.min(-d, room === Infinity ? 0 : room) : d);
    hd = Math.round(d * HM);
    if (d) inkSelect([]);
    for (k = 0; d && k < list.length; k++) {
      pts = list[k].pts.slice(0);
      for (j = v ? 1 : 0; j < pts.length; j += 2) pts[j] = Math.min(INK_MAX, Math.max(0, pts[j] + hd));
      inkReplace(list[k], [pts]);
    }
    if (d && list.length) inkCommit();
    for (k = 0; d && k < boxes.length; k++) {
      r = placeOfBox(boxes[k]);
      setPlace(boxes[k], v ? { x: r.x, y: Math.max(0, r.y + d) } : { x: Math.max(0, r.x + d), y: r.y });
      moved = queueMove(boxes[k], r) || moved;
    }
    if (moved) flush();
  }

  /* ---- Rotate and Arrange ---- */
  /* the strokes chosen turned about the middle of their box - how 0 a
   * quarter to the right (clockwise on the page, whose y goes down), 1 to
   * the left, 2 flipped left to right, 3 top to bottom -, kept on the
   * page (moved right or down where they would leave it); each in place of
   * the old (its container away, the stroke on again), its pen's tip
   * turned with it. Still chosen. */
  function inkRotate(how) {
    var list = inkSel.slice(0), boxes = boxSel.slice(0), all = [], now = [], k, j, p, pts, x, y, cx, cy, pen;
    var x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity, mx = 0, my = 0;
    closeMenus(null);
    for (k = 0; k < list.length; k++) {
      p = list[k].pts;
      for (j = 0; j < p.length; j += 2) {
        x0 = Math.min(x0, p[j]);
        x1 = Math.max(x1, p[j]);
        y0 = Math.min(y0, p[j + 1]);
        y1 = Math.max(y1, p[j + 1]);
      }
    }
    cx = (x0 + x1) / 2;
    cy = (y0 + y1) / 2;
    for (k = 0; k < list.length; k++) {
      p = list[k].pts;
      pts = [];
      for (j = 0; j < p.length; j += 2) {
        x = p[j];
        y = p[j + 1];
        if (how === 0) pts.push(cx - (y - cy), cy + (x - cx));
        if (how === 1) pts.push(cx + (y - cy), cy - (x - cx));
        if (how === 2) pts.push(2 * cx - x, y);
        if (how === 3) pts.push(x, 2 * cy - y);
        mx = Math.min(mx, pts[pts.length - 2]);
        my = Math.min(my, pts[pts.length - 1]);
      }
      all.push(pts);
    }
    if (list.length) inkSelect([]);
    for (k = 0; k < list.length; k++) {
      for (j = 0; j < all[k].length; j += 2) {
        all[k][j] = Math.min(INK_MAX, Math.round(all[k][j] - mx));
        all[k][j + 1] = Math.min(INK_MAX, Math.round(all[k][j + 1] - my));
      }
      pen = list[k].pen;
      if (how < 2) list[k].pen = { c: pen.c, w: pen.h, h: pen.w, tip: pen.tip, t: pen.t, rop: pen.rop };
      now = now.concat(inkReplace(list[k], [all[k]]));
    }
    if (list.length) {
      inkCommit();
      inkSelect(now, boxes);
    }
  }
  /* Arrange: what is chosen moved in the order things lie in (how,
   * ONE_ARRANGE_*), after every ink change queued before it */
  function inkArrange(how) {
    var cv = inkSel.length ? inkSel[0].cv : boxSel.length ? boxSel[0].parentNode : null;
    closeMenus(null);
    if (!cv) return;
    inkQ.push({ cv: cv, g: pageKey(articleOf(cv)), drops: [], adds: [], sending: false, arrange: how,
                strokes: inkSel.slice(0), boxes: boxSel.slice(0) });
    flush();
  }

  /* ---- shapes ---- */
  /* the strokes of a shape drawn from (x0, y0) to (x1, y1), in pixels: each
   * a list of points x, y, ... */
  function inkShape(kind, x0, y0, x1, y1) {
    var out = [], e = [], k, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, rx = Math.abs(x1 - x0) / 2, ry = Math.abs(y1 - y0) / 2;
    var top = Math.min(y0, y1), bot = Math.max(y0, y1), lft = Math.min(x0, x1), rgt = Math.max(x0, x1);
    /* an arrow's head at b, pointing away from a */
    function head(ax, ay, bx, by) {
      var l = Math.sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay)) || 1, ux = (bx - ax) / l, uy = (by - ay) / l, s = 12;
      return [bx - s * ux + s * 0.5 * uy, by - s * uy - s * 0.5 * ux, bx, by, bx - s * ux - s * 0.5 * uy,
              by - s * uy + s * 0.5 * ux];
    }
    if (kind === 'line' || kind === 'arrow' || kind === 'arrow2') out.push([x0, y0, x1, y1]);
    if (kind === 'arrow' || kind === 'arrow2') out.push(head(x0, y0, x1, y1));
    if (kind === 'arrow2') out.push(head(x1, y1, x0, y0));
    if (kind === 'rect') out.push([lft, top, rgt, top, rgt, bot, lft, bot, lft, top]);
    for (k = 0; kind === 'ellipse' && k <= 64; k++) e.push(cx + rx * Math.cos(Math.PI * k / 32), cy + ry * Math.sin(Math.PI * k / 32));
    if (kind === 'ellipse') out.push(e);
    if (kind === 'para') out.push([lft + (rgt - lft) / 4, top, rgt, top, rgt - (rgt - lft) / 4, bot, lft, bot,
                                   lft + (rgt - lft) / 4, top]);
    if (kind === 'tri') out.push([cx, top, rgt, bot, lft, bot, cx, top]);
    if (kind === 'diamond') out.push([cx, top, rgt, cy, cx, bot, lft, cy, cx, top]);
    if (kind === 'axes') out.push([lft, bot, lft, top], head(lft, bot, lft, top), [lft, bot, rgt, bot], head(lft, bot, rgt, bot));
    if (kind === 'axes2') out.push([lft, bot, lft, top], head(lft, bot, lft, top), [lft, cy, rgt, cy], head(lft, cy, rgt, cy));
    if (kind === 'axes4') out.push([cx, bot, cx, top], head(cx, bot, cx, top), [lft, cy, rgt, cy], head(lft, cy, rgt, cy));
    return out;
  }

  /* ---- the tools ---- */
  /* tool t chosen (null: Type): what has the cursor left (its change goes),
   * the strokes read, the pads put over the pages or taken away, what is
   * chosen let go, the buttons said so */
  function inkTool(t) {
    var a = document.activeElement;
    if (t && a && a.blur && a !== body) a.blur();
    if (t) pick(null);
    if (t) inkRead();
    if (t !== 'lasso') inkSelect([]);
    if (t && t !== 'shape') inkState.back = t;
    inkState.tool = t;
    inkPads(!!t);
    body.className = body.className.replace(/ inking\b/g, '') + (t ? ' inking' : '');
    inkUi();
  }
  function inkUsePen(p) {
    inkState.pen = p;
    inkTool('pen');
  }
  /* the ribbon says what is chosen */
  function inkUi() {
    var k, t = inkState.tool;
    function on(b, yes) {
      if (b) {
        b.className = b.className.replace(/ on\b/g, '') + (yes ? ' on' : '');
        b.setAttribute('aria-pressed', yes ? 'true' : 'false');
      }
    }
    on(inkCtl.type, !t);
    on(inkCtl.lasso, t === 'lasso');
    on(inkCtl.hand, t === 'hand');
    on(inkCtl.eraser, t === 'erase');
    on(inkCtl.space, t === 'space');
    for (k = 0; k < inkCtl.pens.length; k++) on(inkCtl.pens[k].b, t === 'pen' && penSame(inkCtl.pens[k].p, inkState.pen));
    for (k = 0; k < inkCtl.shapes.length; k++) on(inkCtl.shapes[k].b, t === 'shape' && inkCtl.shapes[k].k === inkState.shape);
    for (k = 0; k < inkCtl.erasers.length; k++) on(inkCtl.erasers[k].b, inkCtl.erasers[k].k === inkState.eraser);
    on(inkCtl.lock, inkState.lock);
    on(inkCtl.snap, inkState.snap);
  }
  /* keys while a tool is chosen: Escape lets go of what is chosen, then of
   * the tool; Delete takes away what is chosen */
  document.addEventListener('keydown', function (e) {
    if (typedIn(e)) {
      /* a key typed into the search box is the box's */
    } else if (inkState.tool && !editableOf(document.activeElement) && e.keyCode === 27) {
      e.preventDefault();
      if (inkSel.length || boxSel.length) inkSelect([]);
      else inkTool(null);
    } else if (inkState.tool && !editableOf(document.activeElement) && (e.keyCode === 46 || e.keyCode === 8) &&
               (inkSel.length || boxSel.length)) {
      e.preventDefault();
      inkDelete();
    }
  });
  /* another page shown, the window resized: the pads as large as needed */
  window.addEventListener('hashchange', function () { if (inkState.tool) inkPads(true); });
  window.addEventListener('resize', function () { if (inkState.tool) inkPads(true); });

  /* ---- the Draw tab's controls ---- */
  /* a pen's picture: a wave in its colour, as thick as it is; a
   * highlighter's a broad band */
  function penIcon(p) {
    var svg = document.createElementNS(SVGNS, 'svg'), path = document.createElementNS(SVGNS, 'path');
    svg.setAttribute('viewBox', '0 0 30 20');
    svg.setAttribute('width', '30');
    svg.setAttribute('height', '20');
    svg.setAttribute('aria-hidden', 'true');
    path.setAttribute('d', p.rop === 9 ? 'M4 10h22' : 'M3 13c4-8 7-8 9-2s6 6 9-2 4-4 6-1');
    path.setAttribute('fill', 'none');
    path.setAttribute('stroke', penCss(p));
    path.setAttribute('stroke-width', String(p.rop === 9 ? 9 : Math.max(1, Math.min(5, p.w / 25))));
    path.setAttribute('stroke-linecap', p.rop === 9 ? 'butt' : 'round');
    svg.appendChild(path);
    return svg;
  }
  function penName(p) {
    return T(p.rop === 9 ? 'js.one.ink.hlname' : 'js.one.ink.penname').replace('{1}', String(p.w / 100)) +
           ' (#' + p.c + ')';
  }
  /* a pen of a gallery: chosen by a click, which closes the menu it is in */
  function penButton(parent, p) {
    var b = document.createElement('button');
    b.type = 'button';
    b.className = 'rbtn rpen';
    b.title = penName(p);
    b.setAttribute('aria-label', penName(p));
    b.appendChild(penIcon(p));
    b.addEventListener('mousedown', function (e) { e.preventDefault(); });
    b.addEventListener('click', function () {
      closeMenus(null);
      inkUsePen(p);
    });
    parent.appendChild(b);
    inkCtl.pens.push({ b: b, p: p });
    return b;
  }
  /* a menu below a control, shown and hidden by it; one menu at a time */
  function closeMenus(but) {
    var all = document.querySelectorAll('.rmenu'), k;
    for (k = 0; k < all.length; k++) if (all[k] !== but) all[k].style.display = 'none';
  }
  function dropMenu(wrap, cls) {
    var m = document.createElement('div');
    m.className = 'rmenu ' + cls;
    wrap.appendChild(m);
    return m;
  }
  function menuToggle(m) {
    closeMenus(m);
    m.style.display = m.style.display === 'block' ? 'none' : 'block';
  }
  function menuHead(m, key) {
    var h = document.createElement('div');
    h.className = 'rmhead';
    h.textContent = T(key);
    m.appendChild(h);
  }
  var SHAPES = [
    { k: 'line', key: 'js.one.ink.sh.line', d: 'M4 16L16 4', grp: 0 },
    { k: 'arrow', key: 'js.one.ink.sh.arrow', d: 'M4 16L16 4M10 4h6v6', grp: 0 },
    { k: 'arrow2', key: 'js.one.ink.sh.arrow2', d: 'M4 16L16 4M10 4h6v6M4 10v6h6', grp: 0 },
    { k: 'rect', key: 'js.one.ink.sh.rect', d: 'M3 5h14v10H3z', grp: 1 },
    { k: 'ellipse', key: 'js.one.ink.sh.ellipse', d: 'M3 10a7 5 0 1014 0 7 5 0 10-14 0', grp: 1 },
    { k: 'para', key: 'js.one.ink.sh.para', d: 'M6 5h11l-3 10H3z', grp: 1 },
    { k: 'tri', key: 'js.one.ink.sh.tri', d: 'M10 4l7 12H3z', grp: 1 },
    { k: 'diamond', key: 'js.one.ink.sh.diamond', d: 'M10 3l7 7-7 7-7-7z', grp: 1 },
    { k: 'axes', key: 'js.one.ink.sh.axes', d: 'M4 3v13h13M2 5l2-2 2 2M15 14l2 2-2 2', grp: 2 },
    { k: 'axes2', key: 'js.one.ink.sh.axes2', d: 'M4 3v14M4 10h13M2 5l2-2 2 2M15 8l2 2-2 2', grp: 2 },
    { k: 'axes4', key: 'js.one.ink.sh.axes4', d: 'M10 3v14M3 10h14M8 5l2-2 2 2M15 8l2 2-2 2', grp: 2 }
  ];
  var SHAPE_GROUPS = ['js.one.ink.shlines', 'js.one.ink.shbasic', 'js.one.ink.shgraphs'];
  function shapeButton(parent, sh) {
    var b;
    ICONS['sh_' + sh.k] = sh.d;
    b = button(parent, sh.key, 'sh_' + sh.k, null, function () {
      closeMenus(null);
      inkState.shape = sh.k;
      inkTool('shape');
    });
    inkCtl.shapes.push({ b: b, k: sh.k });
    return b;
  }
  /* Color & Thickness: a pen or a highlighter, its thickness and its
   * colour, as OneNote for Windows asks them; OK draws with it */
  function inkDialog(anchor) {
    var old = document.querySelector('.inkdlg'), dlg, kind, size, colour, row1, k, prev, ok, cancel, sizes, cols;
    function heading(key) {
      var h = document.createElement('div');
      h.className = 'rmhead';
      h.textContent = T(key);
      dlg.appendChild(h);
    }
    function current() { return inkPen(colour, size, kind === 'hl'); }
    function redraw() {
      var j;
      prev.replaceChild(penIcon(current()), prev.firstChild);
      for (j = 0; j < sizes.children.length; j++)
        sizes.children[j].className = 'rbtn' + (+sizes.children[j].getAttribute('data-v') === size ? ' on' : '');
      for (j = 0; j < cols.children.length; j++)
        cols.children[j].className = 'rsw' + (cols.children[j].getAttribute('data-v') === colour ? ' on' : '');
    }
    function sizeButton(v) {
      var b = document.createElement('button');
      b.type = 'button';
      b.textContent = String(v) + ' mm';
      b.setAttribute('data-v', String(v));
      b.addEventListener('mousedown', function (e) { e.preventDefault(); });
      b.addEventListener('click', function () {
        size = v;
        redraw();
      });
      sizes.appendChild(b);
    }
    function fillSizes() {
      var list = kind === 'hl' ? HL_SIZES : INK_SIZES, j;
      while (sizes.firstChild) sizes.removeChild(sizes.firstChild);
      if (list.indexOf(size) < 0) size = list[Math.floor(list.length / 2)];
      for (j = 0; j < list.length; j++) sizeButton(list[j]);
    }
    function kindRadio(v, key) {
      var l = document.createElement('label'), r = document.createElement('input');
      r.type = 'radio';
      r.name = 'inkkind';
      r.checked = kind === v;
      r.addEventListener('change', function () {
        kind = v;
        fillSizes();
        redraw();
      });
      l.appendChild(r);
      l.appendChild(document.createTextNode(' ' + T(key) + ' '));
      row1.appendChild(l);
    }
    function swatch(c) {
      var sw = document.createElement('button');
      sw.type = 'button';
      sw.className = 'rsw';
      sw.title = '#' + c;
      sw.setAttribute('data-v', c);
      sw.style.background = '#' + c;
      sw.addEventListener('mousedown', function (e) { e.preventDefault(); });
      sw.addEventListener('click', function () {
        colour = c;
        redraw();
      });
      cols.appendChild(sw);
    }
    if (old) {
      old.parentNode.removeChild(old);
      return;
    }
    closeMenus(null);
    kind = inkState.pen.rop === 9 ? 'hl' : 'pen';
    size = inkState.pen.w / 100;
    colour = inkState.pen.c;
    dlg = document.createElement('div');
    dlg.className = 'rmenu inkdlg';
    dlg.style.display = 'block';
    dlg.setAttribute('role', 'dialog');
    dlg.setAttribute('aria-label', T('js.one.rib.colourwidth'));
    heading('js.one.rib.colourwidth');
    row1 = document.createElement('div');
    row1.className = 'rrow';
    kindRadio('pen', 'js.one.ink.pen');
    kindRadio('hl', 'js.one.ink.hl');
    dlg.appendChild(row1);
    heading('js.one.ink.thick');
    sizes = document.createElement('div');
    sizes.className = 'rrow inksizes';
    dlg.appendChild(sizes);
    heading('js.one.ink.colour');
    cols = document.createElement('div');
    cols.className = 'inkcols';
    for (k = 0; k < INK_COLOURS.length; k++) swatch(INK_COLOURS[k]);
    for (k = 0; k < INK_HLS.length; k++) swatch(INK_HLS[k]);
    dlg.appendChild(cols);
    prev = document.createElement('div');
    prev.className = 'inkprev';
    prev.appendChild(document.createElement('span'));
    dlg.appendChild(prev);
    fillSizes();
    redraw();
    row1 = document.createElement('div');
    row1.className = 'rrow inkbtns';
    ok = document.createElement('button');
    ok.type = 'button';
    ok.textContent = T('js.one.ink.ok');
    ok.addEventListener('click', function () {
      dlg.parentNode.removeChild(dlg);
      inkUsePen(current());
    });
    cancel = document.createElement('button');
    cancel.type = 'button';
    cancel.textContent = T('js.one.ink.cancel');
    cancel.addEventListener('click', function () { dlg.parentNode.removeChild(dlg); });
    row1.appendChild(ok);
    row1.appendChild(cancel);
    dlg.appendChild(row1);
    /* below the ribbon, under the button */
    dlg.style.left = anchor.offsetLeft + 'px';
    anchor.parentNode.appendChild(dlg);
  }

  /* ---- the ribbon ------------------------------------------------------ */
  var rib = document.createElement('div'), ribBody = document.createElement('div');
  var savedRange = null, painter = null, controls = {};
  rib.className = 'rib';
  rib.setAttribute('role', 'toolbar');
  ribBody.className = 'ribb';
  /* a small drawing for a button: SVG paths in a 20 x 20 box, in the
   * button's colour */
  var ICONS = {
    undo: 'M7 5L3 9l4 4M3 9h9a4 4 0 010 8H8', redo: 'M13 5l4 4-4 4M17 9H8a4 4 0 000 8h4',
    cut: 'M6 3l8 11M14 3L6 14M6 17a2 2 0 100-.1M14 17a2 2 0 100-.1',
    copy: 'M7 6h9v11H7zM4 3h9v3M4 3v11h3', painter: 'M4 3h10v5H4zM14 5h2v5H9v3M8 13h2v5H8z',
    paste: 'M5 4h10v14H5zM8 2h4v3H8zM8 9h4M8 12h4',
    bullets: 'M4 5h1M4 10h1M4 15h1M8 5h9M8 10h9M8 15h9', numbers: 'M3 4h2v3M3 9h2l-2 3h2M8 5h9M8 10h9M8 15h9',
    clear: 'M5 4h10M10 4L7 16M4 16l12-12', outdent: 'M8 5h9M8 10h9M8 15h9M5 7L2 10l3 3',
    indent: 'M8 5h9M8 10h9M8 15h9M2 7l3 3-3 3', align: 'M3 5h14M3 10h9M3 15h14',
    tag: 'M3 3h7l7 7-7 7-7-7zM7 7h.1', spell: 'M3 15l3-10 3 10M4 12h4M11 11l3 3 5-7',
    picture: 'M3 4h14v12H3zM3 13l4-4 4 4 2-2 4 4M13 7h.1', table: 'M3 4h14v12H3zM3 8h14M3 12h14M8 4v12M12 4v12',
    link: 'M8 12l4-4M7 9l-2 2a2.5 2.5 0 004 4l2-2M13 11l2-2a2.5 2.5 0 00-4-4l-2 2',
    pen: 'M4 16l2-6 8-8 4 4-8 8zM4 16l4-2', reader: 'M3 5h6v11H3zM11 5h6v11h-6zM9 5c1 0 1 1 2 0',
    collapse: 'M5 12l5-5 5 5', save: 'M4 3h10l3 3v11H4zM7 3v4h6V3M7 17v-5h7v5',
    print: 'M6 8V3h8v5M6 14H3V8h14v6h-3M6 11h8v6H6z',
    authors: 'M5 7a3 3 0 106 0 3 3 0 10-6 0M2 17c0-3 3-5 6-5s6 2 6 5M16 4v13',
    type: 'M7 4h6M10 4v12M7 16h6', lasso: 'M10 4c4 0 7 2 7 5s-3 5-7 5-7-2-7-5 3-5 7-5M6 13c-1 1-2 2-2 4',
    hand: 'M7 10V5.5a1 1 0 012 0V9M9 9V4a1 1 0 012 0v5M11 9V5a1 1 0 012 0v4M13 9.5V7a1 1 0 012 0v5c0 3-2 5-5 5-2 ' +
          '0-3-1-4-2l-3-4a1 1 0 012-1.5l1 1',
    eraser: 'M4 13l7-7 5 5-6 6H7zM7.5 9.5l5 5M10 17h7',
    colourwidth: 'M10 3a7 7 0 100 14c1 0 1.5-.8 1.5-1.6s.7-1.9 2-1.9H15a2 2 0 002-2c0-4.5-3-8.5-7-8.5M6 10h.1' +
                 'M8 6.5h.1M12 6.5h.1',
    inspace: 'M3 10h14M10 3v4M8 5l2 2 2-2M10 17v-4M8 15l2-2 2 2', del: 'M5 5l10 10M15 5L5 15',
    arrange: 'M3 3h9v9H3zM8 8h9v9H8z', rotate: 'M15.5 7.5A6 6 0 1016 12M16 3v4.5h-4.5'
  };
  function icon(name) {
    var ns = 'http://www.w3.org/2000/svg', svg = document.createElementNS(ns, 'svg'), path;
    svg.setAttribute('viewBox', '0 0 20 20');
    svg.setAttribute('width', '20');
    svg.setAttribute('height', '20');
    svg.setAttribute('aria-hidden', 'true');
    path = document.createElementNS(ns, 'path');
    path.setAttribute('d', ICONS[name] || '');
    path.setAttribute('fill', 'none');
    path.setAttribute('stroke', 'currentColor');
    path.setAttribute('stroke-width', '1.4');
    path.setAttribute('stroke-linecap', 'round');
    path.setAttribute('stroke-linejoin', 'round');
    svg.appendChild(path);
    return svg;
  }
  /* a button of the ribbon: its tooltip and label the text of key; what it
   * does, or nothing - greyed, its tooltip saying that this version does
   * not do that yet. The text selected stays selected: the button takes no
   * focus from it (mousedown is not let through). */
  function button(parent, key, draw, text, act, big) {
    var b = document.createElement('button');
    b.type = 'button';
    b.className = big ? 'rbtn big' : 'rbtn';
    b.title = T(key);
    b.setAttribute('aria-label', T(key));
    if (draw) b.appendChild(icon(draw));
    if (text) {
      var t = document.createElement('span');
      t.textContent = text === true ? T(key) : text;
      b.appendChild(t);
    }
    if (act) {
      b.addEventListener('mousedown', function (e) { e.preventDefault(); });
      b.addEventListener('click', function () { restoreRange(); act(b); });
    } else {
      b.disabled = true;
      b.title = T(key) + ' - ' + T('js.one.rib.later');
    }
    parent.appendChild(b);
    return b;
  }
  /* a group: its rows of controls and its name below them */
  function group(parent, key) {
    var g = document.createElement('div'), rows = document.createElement('div'), name = document.createElement('div');
    g.className = 'rgrp';
    rows.className = 'rrows';
    name.className = 'rname';
    name.textContent = T(key);
    g.appendChild(rows);
    g.appendChild(name);
    parent.appendChild(g);
    return rows;
  }
  function row(parent) {
    var r = document.createElement('div');
    r.className = 'rrow';
    parent.appendChild(r);
    return r;
  }
  function choice(parent, key, values, act, cls) {
    var sel = document.createElement('select'), k, o;
    sel.className = cls;
    sel.title = T(key);
    sel.setAttribute('aria-label', T(key));
    for (k = 0; k < values.length; k++) {
      o = document.createElement('option');
      o.value = String(values[k]);
      o.textContent = String(values[k]);
      sel.appendChild(o);
    }
    sel.addEventListener('change', function () { restoreRange(); act(sel.value); });
    parent.appendChild(sel);
    return sel;
  }
  /* a colour button: the colour chosen last drawn under its letter, and a
   * list of OneNote's colours to choose another from */
  var PALETTE = ['#000000', '#ffffff', '#ff0000', '#ffc000', '#ffff00', '#92d050', '#00b050', '#00b0f0', '#0070c0',
                 '#7030a0', '#7f7f7f', '#c00000'];
  function colourButton(parent, key, letter, first, act) {
    var wrap = document.createElement('span'), b, bar, menu = document.createElement('div'), k;
    var current = first;
    wrap.className = 'rcol';
    b = button(wrap, key, null, letter, function () { act(current); });
    bar = document.createElement('i');
    bar.style.background = current;
    b.appendChild(bar);
    menu.className = 'rmenu';
    for (k = 0; k < PALETTE.length; k++) {
      (function (c) {
        var sw = document.createElement('button');
        sw.type = 'button';
        sw.className = 'rsw';
        sw.title = c;
        sw.style.background = c;
        sw.addEventListener('mousedown', function (e) { e.preventDefault(); });
        sw.addEventListener('click', function () {
          current = c;
          bar.style.background = c;
          menu.style.display = 'none';
          restoreRange();
          act(c);
        });
        menu.appendChild(sw);
      })(PALETTE[k]);
    }
    var more = button(wrap, key, null, '\u25be', function () {
      menu.style.display = menu.style.display === 'block' ? 'none' : 'block';
    });
    more.className = 'rbtn rdrop';
    wrap.appendChild(menu);
    parent.appendChild(wrap);
    return b;
  }

  var tabs = document.createElement('div'), tabBodies = {}, tabRow = [];
  tabs.className = 'rtabs';
  function tab(key, build, act) {
    var t = document.createElement('button'), b = document.createElement('div');
    t.type = 'button';
    t.className = 'rtab';
    t.textContent = T(key);
    t.setAttribute('role', 'tab');
    b.className = 'rtb';
    if (build) build(b);
    t.addEventListener('mousedown', function (e) { e.preventDefault(); });
    t.addEventListener('click', function () {
      var k;
      if (act) { act(); return; }
      for (k = 0; k < tabRow.length; k++) {
        tabRow[k].t.className = tabRow[k].t === t ? 'rtab on' : 'rtab';
        tabRow[k].b.style.display = tabRow[k].t === t ? '' : 'none';
      }
      body.className = body.className.replace(/(^| )ribshut\b/g, '');
    });
    if (!build && !act) {
      t.disabled = true;
      t.title = T(key) + ' - ' + T('js.one.rib.later');
    }
    tabs.appendChild(t);
    ribBody.appendChild(b);
    tabRow.push({ t: t, b: b });
    return t;
  }

  function buildHome(b) {
    var g, r1, r2;
    g = group(b, 'js.one.rib.gundo');
    button(row(g), 'js.one.rib.undo', 'undo', null, function () { exec('undo'); });
    button(row(g), 'js.one.rib.redo', 'redo', null, function () { exec('redo'); });
    g = group(b, 'js.one.rib.gclip');
    r1 = document.createElement('div');
    r1.className = 'rcols';
    g.appendChild(r1);
    /* each with its key in the tooltip, as OneNote Online has it: the keys
     * work where the buttons cannot (clip, paste) */
    button(r1, 'js.one.rib.paste', 'paste', true, paste, true).title =
      T('js.one.rib.pastetip').replace('{1}', keyOf('V'));
    r2 = document.createElement('div');
    r2.className = 'rstack';
    r1.appendChild(r2);
    button(row(r2), 'js.one.rib.cut', 'cut', true, function () { clip('cut', 'X'); }).title =
      T('js.one.rib.cuttip').replace('{1}', keyOf('X'));
    button(row(r2), 'js.one.rib.copy', 'copy', true, function () { clip('copy', 'C'); }).title =
      T('js.one.rib.copytip').replace('{1}', keyOf('C'));
    controls.painter = button(row(r2), 'js.one.rib.painter', 'painter', true, takeLook);
    g = group(b, 'js.one.rib.gtext');
    r1 = row(g);
    controls.font = choice(r1, 'js.one.rib.font', FONTS, function (v) { exec('fontName', v); }, 'rfont');
    controls.size = choice(r1, 'js.one.rib.size', SIZES, setSize, 'rsize');
    button(r1, 'js.one.rib.bullets', 'bullets', null, function () { setList('b'); });
    button(r1, 'js.one.rib.numbering', 'numbers', null, function () { setList('n'); });
    button(r1, 'js.one.rib.clear', 'clear', null, clearLook);
    r2 = row(g);
    controls.bold = button(r2, 'js.one.rib.bold', null, 'B', function () { exec('bold'); });
    controls.italic = button(r2, 'js.one.rib.italic', null, 'I', function () { exec('italic'); });
    controls.underline = button(r2, 'js.one.rib.underline', null, 'U', function () { exec('underline'); });
    controls.strike = button(r2, 'js.one.rib.strike', null, 'abc', function () { exec('strikeThrough'); });
    controls.sub = button(r2, 'js.one.rib.sub', null, 'x\u2082', function () { exec('subscript'); });
    controls.sup = button(r2, 'js.one.rib.super', null, 'x\u00b2', function () { exec('superscript'); });
    controls.bold.className += ' rb';
    controls.italic.className += ' ri';
    controls.underline.className += ' ru';
    controls.strike.className += ' rs';
    colourButton(r2, 'js.one.rib.highlight', 'ab', '#ffff00', function (c) { exec('hiliteColor', c); });
    colourButton(r2, 'js.one.rib.colour', 'A', '#ff0000', function (c) { exec('foreColor', c); });
    button(r2, 'js.one.rib.outdent', 'outdent', null, function () { setLevel(-1); });
    button(r2, 'js.one.rib.indent', 'indent', null, function () { setLevel(1); });
    button(r2, 'js.one.rib.align', 'align', null, null);
    g = group(b, 'js.one.rib.gstyles');
    r1 = document.createElement('div');
    r1.className = 'rgal';
    g.appendChild(r1);
    controls.styles = [];
    var k;
    for (k = 0; k < 5; k++) controls.styles.push(styleTile(r1, k));
    var more = document.createElement('div');
    more.className = 'rmenu rstyles';
    for (k = 5; k < STYLES.length; k++) styleTile(more, k);
    r1.appendChild(more);
    button(r1, 'js.one.rib.morestyles', null, '\u25be', function () {
      more.style.display = more.style.display === 'block' ? 'none' : 'block';
    }).className = 'rbtn rmore';
    g = group(b, 'js.one.rib.gtags');
    button(g, 'js.one.rib.tag', 'tag', true, null, true);
    g = group(b, 'js.one.rib.gspell');
    controls.spell = button(g, 'js.one.rib.spelling', 'spell', true, toggleSpelling, true);
  }
  function styleTile(parent, k) {
    var t = document.createElement('button'), st = STYLES[k];
    t.type = 'button';
    t.className = 'rtile';
    t.textContent = T(STYLE_NAMES[k]);
    t.title = T(STYLE_NAMES[k]);
    t.style.fontFamily = "'" + st.f + "'";
    t.style.fontStyle = st.i ? 'italic' : 'normal';
    if (st.c) t.style.color = st.c;
    t.addEventListener('mousedown', function (e) { e.preventDefault(); });
    t.addEventListener('click', function () {
      if (parent.className.indexOf('rmenu') >= 0) parent.style.display = 'none';
      restoreRange();
      setStyle(k);
    });
    parent.appendChild(t);
    return t;
  }
  /* Insert, as OneNote has it: Tables - Table, its grid choosing how many
   * columns and rows (as many as one request writes: onepkg.h,
   * ONE_TABLE_*, and the objects one request numbers) -, Images -
   * Pictures -, Links - Link, not done yet. A group each, side by side */
  var TABLE_GRID_COLS = 8, TABLE_GRID_ROWS = 6;
  function buildInsert(b) {
    var g = group(b, 'js.one.rib.gtables'), wrap = document.createElement('span'), menu, head, grid, k;
    wrap.className = 'rcol';
    g.appendChild(wrap);
    menu = dropMenu(wrap, 'rtable');
    controls.table = button(wrap, 'js.one.rib.table', 'table', true, function () {
      tableGrid(head, grid, 0, 0);
      menuToggle(menu);
    }, true);
    wrap.insertBefore(controls.table, menu);
    head = document.createElement('div');
    head.className = 'rmhead';
    menu.appendChild(head);
    grid = document.createElement('div');
    grid.className = 'rgrid';
    grid.style.gridTemplateColumns = 'repeat(' + TABLE_GRID_COLS + ',16px)';
    menu.appendChild(grid);
    for (k = 0; k < TABLE_GRID_COLS * TABLE_GRID_ROWS; k++) {
      (function (c, r) {
        var sq = document.createElement('span');
        sq.setAttribute('role', 'button');
        sq.setAttribute('aria-label', c + ' \u00d7 ' + r);
        sq.addEventListener('mouseover', function () { tableGrid(head, grid, c, r); });
        sq.addEventListener('mousedown', function (e) { e.preventDefault(); });
        sq.addEventListener('click', function () {
          closeMenus(null);
          restoreRange();
          insertTable(r, c);
        });
        grid.appendChild(sq);
      })(k % TABLE_GRID_COLS + 1, Math.floor(k / TABLE_GRID_COLS) + 1);
    }
    button(group(b, 'js.one.rib.gimages'), 'js.one.rib.picture', 'picture', true, choosePicture, true);
    button(group(b, 'js.one.rib.glinks'), 'js.one.rib.link', 'link', true, null, true);
  }
  /* the grid: c columns and r rows marked, and said above it */
  function tableGrid(head, grid, c, r) {
    var k, sq = grid.children;
    for (k = 0; k < sq.length; k++)
      sq[k].className = k % TABLE_GRID_COLS < c && Math.floor(k / TABLE_GRID_COLS) < r ? 'on' : '';
    head.textContent = c && r ? c + ' \u00d7 ' + r + ' ' + T('js.one.rib.table') : T('js.one.rib.instable');
  }
  /* Draw, as OneNote for Windows has it (above, "ink: the Draw tab"):
   * Tools - Type, Lasso Select, Panning Hand, the eraser and its sizes, the
   * favourite pens with the built-in ones in their menu, Color & Thickness;
   * Shapes - lines, shapes and axes, Lock Drawing Mode and Snap to Grid in
   * their menu; Edit - Insert Space, Delete, Arrange and Rotate with their
   * menus. Not Convert (Ink to Text, Ink to Math): OneNote for Windows
   * hands ink to the handwriting recognition of Windows on the user's
   * computer and Ink to Math to a service of Microsoft 365, neither of
   * which a server of one's own has - OneNote for the web has no Ink to
   * Text either. */
  var ARRANGE_MENU = [['js.one.rib.bringfwd', 1], ['js.one.rib.bringfront', 0], ['js.one.rib.sendbwd', 2],
                      ['js.one.rib.sendback', 3]];
  var ROTATE_MENU = [['js.one.rib.rotright', 0], ['js.one.rib.rotleft', 1], ['js.one.rib.fliph', 2],
                     ['js.one.rib.flipv', 3]];
  /* a button with its menu below it (items: [text, value]), each item
   * doing act(value) */
  function menuButton(parent, key, draw, cls, items, act) {
    var wrap = document.createElement('span'), menu, b, k;
    wrap.className = 'rcol';
    parent.appendChild(wrap);
    menu = dropMenu(wrap, cls);
    b = button(wrap, key, draw, true, function () { menuToggle(menu); });
    wrap.insertBefore(b, menu);
    b.appendChild(document.createTextNode('\u25be'));
    for (k = 0; k < items.length; k++) {
      (function (v) {
        button(menu, items[k][0], null, true, function () { act(v); });
      })(items[k][1]);
    }
    return b;
  }
  function buildDraw(b) {
    var g = group(b, 'js.one.rib.gdraw'), r1, stack, wrap, menu, gal, rows, pr1, pr2, grid, k, cw;
    r1 = document.createElement('div');
    r1.className = 'rcols';
    g.appendChild(r1);
    inkCtl.type = button(r1, 'js.one.rib.type', 'type', true, function () { inkTool(null); }, true);
    /* three rows beside Type, as OneNote for Windows has them: a little
     * lower than the ribbon's other rows, so that they fit its height */
    stack = document.createElement('div');
    stack.className = 'rstack rtight';
    r1.appendChild(stack);
    inkCtl.lasso = button(row(stack), 'js.one.rib.lasso', 'lasso', true, function () { inkTool('lasso'); });
    inkCtl.hand = button(row(stack), 'js.one.rib.hand', 'hand', true, function () { inkTool('hand'); });
    wrap = document.createElement('span');
    wrap.className = 'rcol';
    row(stack).appendChild(wrap);
    inkCtl.eraser = button(wrap, 'js.one.rib.eraser', 'eraser', true, function () { inkTool('erase'); });
    menu = dropMenu(wrap, 'rerase');
    (function (m) {
      button(wrap, 'js.one.rib.erasers', null, '\u25be', function () { menuToggle(m); }).className = 'rbtn rdrop';
    })(menu);
    for (k = 0; k < ERASER_KEYS.length; k += 2) {
      (function (kind, key) {
        inkCtl.erasers.push({ k: kind, b: button(menu, key, null, true, function () {
          closeMenus(null);
          inkState.eraser = kind;
          inkTool('erase');
        }) });
      })(ERASER_KEYS[k], ERASER_KEYS[k + 1]);
    }
    /* the favourite pens in two rows, all pens in the menu */
    gal = document.createElement('div');
    gal.className = 'rgal rpens';
    r1.appendChild(gal);
    rows = document.createElement('div');
    rows.className = 'rrows';
    gal.appendChild(rows);
    pr1 = row(rows);
    pr2 = row(rows);
    for (k = 0; k < INK_FAVS.length; k++) penButton(k < 7 ? pr1 : pr2, INK_FAVS[k]);
    menu = dropMenu(gal, 'rpenmenu');
    menuHead(menu, 'js.one.rib.favpens');
    grid = document.createElement('div');
    grid.className = 'rpengrid';
    menu.appendChild(grid);
    for (k = 0; k < INK_FAVS.length; k++) penButton(grid, INK_FAVS[k]);
    menuHead(menu, 'js.one.rib.builtinpens');
    grid = document.createElement('div');
    grid.className = 'rpengrid';
    menu.appendChild(grid);
    for (k = 0; k < INK_BUILTIN.length; k++) penButton(grid, INK_BUILTIN[k]);
    (function (m) {
      button(gal, 'js.one.rib.morepens', null, '\u25be', function () { menuToggle(m); }).className = 'rbtn rmore';
    })(menu);
    cw = button(r1, 'js.one.rib.colourwidth', 'colourwidth', true, function () { inkDialog(cw); }, true);
    /* shapes: two rows of them, and the menu with their kinds' names and
     * the two settings */
    g = group(b, 'js.one.rib.gshapes');
    gal = document.createElement('div');
    gal.className = 'rgal rshapes';
    g.appendChild(gal);
    rows = document.createElement('div');
    rows.className = 'rrows';
    gal.appendChild(rows);
    pr1 = row(rows);
    pr2 = row(rows);
    for (k = 0; k < SHAPES.length; k++) shapeButton(k < 6 ? pr1 : pr2, SHAPES[k]);
    menu = dropMenu(gal, 'rshapemenu');
    for (k = 0; k < SHAPES.length; k++) {
      if (!k || SHAPES[k].grp !== SHAPES[k - 1].grp) {
        menuHead(menu, SHAPE_GROUPS[SHAPES[k].grp]);
        grid = row(menu);
      }
      shapeButton(grid, SHAPES[k]);
    }
    inkCtl.lock = button(menu, 'js.one.rib.shlock', null, true, function () {
      inkState.lock = !inkState.lock;
      inkUi();
    });
    inkCtl.snap = button(menu, 'js.one.rib.shsnap', null, true, function () {
      inkState.snap = !inkState.snap;
      inkUi();
    });
    (function (m) {
      button(gal, 'js.one.rib.moreshapes', null, '\u25be', function () { menuToggle(m); }).className = 'rbtn rmore';
    })(menu);
    g = group(b, 'js.one.rib.gedit');
    r1 = row(g);
    inkCtl.space = button(r1, 'js.one.rib.inspace', 'inspace', true, function () { inkTool('space'); });
    inkCtl.del = button(r1, 'js.one.rib.delete', 'del', true, inkDelete);
    r1 = row(g);
    inkCtl.arrange = menuButton(r1, 'js.one.rib.arrange', 'arrange', 'rarrange', ARRANGE_MENU, inkArrange);
    inkCtl.rotate = menuButton(r1, 'js.one.rib.rotate', 'rotate', 'rrotate', ROTATE_MENU, inkRotate);
    inkEditUi();
    inkUi();
  }
  function buildView(b) {
    var g = group(b, 'js.one.rib.gview'), hide;
    button(g, 'js.one.rib.reader', 'reader', true, null, true);
    hide = button(group(b, 'js.one.rib.gauthors'), 'js.one.rib.authors', 'authors', true, function (btn) {
      var now = !/(^| )noauthors\b/.test(body.className);
      authorsShow(now);
      btn.className = now ? 'rbtn big on' : 'rbtn big';
      btn.setAttribute('aria-pressed', now ? 'true' : 'false');
    }, true);
    hide.title = T('js.one.rib.authorstip');
    hide.className = authorsHidden() ? 'rbtn big on' : 'rbtn big';
    hide.setAttribute('aria-pressed', authorsHidden() ? 'true' : 'false');
  }

  /* File: Save and Print, as far as this version has them */
  function buildFile(b) {
    var save = button(group(b, 'js.one.rib.save'), 'js.one.rib.save', 'save', true, function () { saveNow(); },
                      true);
    save.title = T('js.one.rib.savetip');
    button(group(b, 'js.one.rib.print'), 'js.one.rib.print', 'print', true, function () { window.print(); }, true);
  }
  /* Save at the start of the tab row, where Office keeps it */
  var quickSave = button(tabs, 'js.one.rib.save', 'save', null, function () { saveNow(); });
  quickSave.className = 'rbtn rsave';
  quickSave.title = T('js.one.rib.savetip');
  tab('js.one.rib.file', buildFile);
  var homeTab = tab('js.one.rib.home', buildHome);
  tab('js.one.rib.insert', buildInsert);
  tab('js.one.rib.draw', buildDraw);
  tab('js.one.rib.view', buildView);
  tab('js.one.rib.print', null, function () { window.print(); });
  var tell = document.createElement('span');
  tell.className = 'rtell';
  tell.textContent = T('js.one.rib.tellme');
  tell.title = T('js.one.rib.tellme') + ' - ' + T('js.one.rib.later');
  tabs.appendChild(tell);
  /* how the last save went: in the tab row, before the arrow - fixed at
   * the window's corner, the ribbon would cover it. Its place (rstate)
   * takes the row's free width even when it says nothing, so the arrow
   * stays at the row's end. */
  var state = document.createElement('span');
  state.className = 'rstate';
  state.appendChild(stat);
  tabs.appendChild(state);
  var shut = button(tabs, 'js.one.rib.collapse', 'collapse', null, function () {
    if (/(^| )ribshut\b/.test(body.className)) body.className = body.className.replace(/(^| )ribshut\b/g, '');
    else body.className += ' ribshut';
  });
  shut.className = 'rbtn rshut';
  rib.appendChild(tabs);
  rib.appendChild(ribBody);
  /* the Home tab first, as OneNote Online opens */
  (function () {
    var k;
    for (k = 0; k < tabRow.length; k++) {
      tabRow[k].t.className = tabRow[k].t === homeTab ? 'rtab on' : 'rtab';
      tabRow[k].b.style.display = tabRow[k].t === homeTab ? '' : 'none';
    }
  })();
  var one = document.querySelector('.one');
  if (one) {
    one.insertBefore(rib, one.firstChild);
    body.className += ' ribbed';
  }

  /* ---- the selection, and the commands on it --------------------------- */
  function editableOf(node) {
    return elOf(node, function (a) { return a.getAttribute('contenteditable') === 'true'; });
  }
  /* a key typed into a field of the page - the search box -, not on the
   * page itself: Delete and Escape are the field's there */
  function typedIn(e) {
    return !!e.target && /^(INPUT|TEXTAREA|SELECT)$/.test(e.target.nodeName);
  }
  document.addEventListener('selectionchange', function () {
    var sel = window.getSelection && window.getSelection();
    if (sel && sel.rangeCount && editableOf(sel.anchorNode)) {
      savedRange = sel.getRangeAt(0).cloneRange();
      showLook();
    }
  });
  function restoreRange() {
    var sel = window.getSelection && window.getSelection(), ed;
    if (!savedRange || !sel) return;
    ed = editableOf(savedRange.startContainer);
    if (ed && document.activeElement !== ed) ed.focus();
    sel.removeAllRanges();
    sel.addRange(savedRange);
  }
  function exec(cmd, value) {
    if (!savedRange || !editableOf(savedRange.startContainer)) return;
    try { document.execCommand('styleWithCSS', false, true); } catch (e) { /* older browsers */ }
    document.execCommand(cmd, false, value === undefined ? null : value);
    touched(editableOf(savedRange.startContainer));
  }
  /* Cut and Copy: the browser's own commands, which a click may give a
   * page in most browsers; where the browser does not, the key that does */
  function clip(cmd, key) {
    var done;
    try { done = document.execCommand(cmd, false, null); } catch (e) { done = false; }
    if (!done) {
      hint(T(cmd === 'cut' ? 'js.one.cutblocked' : 'js.one.copyblocked').replace('{1}', keyOf(key)));
      return;
    }
    if (cmd === 'cut' && savedRange) touched(editableOf(savedRange.startContainer));
  }
  /* Paste: the page may read the clipboard only if the browser lets it -
   * after the user's yes, and in a frame only if the frame was given
   * clipboard-read: the host's frame by the host's page (allow=, as Office
   * Online's hosts must give it), this server's own frame (app.c,
   * frame_page) by the browser, as it is of the same origin. Where it may
   * not, Ctrl+V does what the button cannot: the paste handlers take it
   * (onPaste, and an outline's own). */
  function paste() {
    var tip = T('js.one.pasteblocked').replace('{1}', keyOf('V'));
    if (!navigator.clipboard || !navigator.clipboard.readText) {
      hint(tip);
      return;
    }
    navigator.clipboard.readText().then(function (t) {
      restoreRange();
      document.execCommand('insertText', false, String(t).replace(/\r\n?/g, '\n'));
    }, function () { hint(tip); });
  }
  /* a size in points: the browser's largest step first, then that span
   * given the size asked for (execCommand knows sizes 1 to 7 only) */
  function setSize(v) {
    var ed = savedRange && editableOf(savedRange.startContainer), k, spans;
    if (!ed) return;
    exec('fontSize', '7');
    spans = ed.querySelectorAll('span[style*="xxx-large"], font[size="7"]');
    for (k = 0; k < spans.length; k++) {
      spans[k].removeAttribute('size');
      spans[k].style.fontSize = v + 'pt';
    }
    touched(ed);
  }
  function clearLook() {
    exec('removeFormat');
    exec('hiliteColor', 'transparent');
  }
  /* Format Painter: the look of the text at the caret taken, and given to
   * the next text selected */
  function takeLook() {
    var n = savedRange && savedRange.startContainer, el;
    if (!n) return;
    el = n.nodeType === 1 ? n : n.parentNode;
    painter = lookOf(el, paraOf(el));
    controls.painter.className += ' on';
  }
  document.addEventListener('mouseup', function () {
    var sel = window.getSelection && window.getSelection(), p = painter;
    if (!p || !sel || sel.isCollapsed || !editableOf(sel.anchorNode)) return;
    painter = null;
    controls.painter.className = controls.painter.className.replace(/ on\b/g, '');
    savedRange = sel.getRangeAt(0).cloneRange();
    clearLook();
    if (p.flags & 1) exec('bold');
    if (p.flags & 2) exec('italic');
    if (p.flags & 4) exec('underline');
    if (p.flags & 8) exec('strikeThrough');
    if (p.flags & 16) exec('superscript');
    if (p.flags & 32) exec('subscript');
    if (p.colour !== '-') exec('foreColor', '#' + p.colour);
    if (p.highlight !== '-') exec('hiliteColor', '#' + p.highlight);
    if (p.font !== '-') exec('fontName', p.font);
    if (p.size) setSize(p.size / 2);
  });
  function toggleSpelling(b) {
    var on = !/ on\b/.test(b.className), k, eds = document.querySelectorAll('[contenteditable="true"]');
    b.className = on ? b.className + ' on' : b.className.replace(/ on\b/g, '');
    for (k = 0; k < eds.length; k++) eds[k].setAttribute('spellcheck', on ? 'true' : 'false');
  }
  /* the paragraphs the selection touches, in an outline the page rebuilds */
  function selectedParas() {
    var r = savedRange, out = [], box, cell, ps, k;
    if (!r) return out;
    box = elOf(r.startContainer, function (a) { return /(^| )el\b/.test(a.className); });
    if (!box || box.getAttribute('contenteditable') !== 'true') return out;
    /* in a table's cell: the cell's paragraphs */
    cell = elOf(r.startContainer, function (a) { return a.nodeName === 'TD'; });
    ps = paras(cell && box.contains(cell) ? cell : box);
    for (k = 0; k < ps.length; k++)
      if (r.intersectsNode ? r.intersectsNode(ps[k]) : ps[k].contains(r.startContainer)) out.push(ps[k]);
    return out;
  }
  function setStyle(k) {
    var ps = selectedParas(), j;
    for (j = 0; j < ps.length; j++) styleParagraph(ps[j], k);
    if (ps.length) touched(boxOfPara(ps[0]));
  }
  function styleParagraph(p, k) {
    var st = STYLES[k];
    p.setAttribute('data-s', String(k));
    p.style.fontFamily = "'" + st.f + "'";
    p.style.fontSize = st.s + 'pt';
    p.style.fontStyle = st.i ? 'italic' : '';
    p.style.color = st.c || '';
  }
  function setList(kind) {
    var ps = selectedParas(), all = ps.length > 0, j;
    for (j = 0; j < ps.length; j++) if (ps[j].getAttribute('data-li') !== kind) all = false;
    for (j = 0; j < ps.length; j++) {
      if (all) {
        ps[j].removeAttribute('data-li');
        ps[j].removeAttribute('data-n');
      } else {
        ps[j].setAttribute('data-li', kind);
      }
    }
    if (ps.length) {
      renumber(boxOfPara(ps[0]));
      touched(boxOfPara(ps[0]));
    }
  }
  function setLevel(step) {
    var ps = selectedParas(), j, l;
    for (j = 0; j < ps.length; j++) {
      l = levelOf(ps[j]) + step;
      ps[j].setAttribute('data-l', String(l < 1 ? 1 : l > 9 ? 9 : l));
    }
    if (ps.length) {
      renumber(boxOfPara(ps[0]));
      touched(boxOfPara(ps[0]));
    }
  }
  /* what the ribbon shows for the text at the caret: its font and size,
   * whether it is bold, italic, underlined, struck through, its style */
  function showLook() {
    var n = savedRange && savedRange.startContainer, el, cs, p, k, fam;
    if (!n || !controls.font) return;
    el = n.nodeType === 1 ? n : n.parentNode;
    cs = window.getComputedStyle(el);
    fam = String(cs.fontFamily).split(',')[0].replace(/["']/g, '').replace(/^\s+|\s+$/g, '');
    controls.font.value = FONTS.indexOf(fam) >= 0 ? fam : '';
    k = Math.round(parseFloat(cs.fontSize) * 0.75 * 2) / 2;
    controls.size.value = SIZES.indexOf(k) >= 0 ? String(k) : '';
    p = lookOf(el, paraOf(el));
    mark(controls.bold, parseInt(cs.fontWeight, 10) >= 600);
    mark(controls.italic, cs.fontStyle === 'italic');
    mark(controls.underline, (p.flags & 4) !== 0);
    mark(controls.strike, (p.flags & 8) !== 0);
    mark(controls.sup, (p.flags & 16) !== 0);
    mark(controls.sub, (p.flags & 32) !== 0);
    var para = paraOf(el), s = para ? parseInt(para.getAttribute('data-s') || '0', 10) : -1;
    for (k = 0; k < controls.styles.length; k++) mark(controls.styles[k], k === s);
  }
  function mark(b, on) {
    if (!b) return;
    b.className = b.className.replace(/ on\b/g, '') + (on ? ' on' : '');
    b.setAttribute('aria-pressed', on ? 'true' : 'false');
  }

  /* ---- an outline's paragraphs, and their look ------------------------- */
  /* the paragraphs and pictures of an outline - or of a table's cell -
   * in their order; with its tables (blocks) */
  function paras(box) {
    var out = [], c;
    for (c = box.firstChild; c; c = c.nextSibling)
      if (c.nodeType === 1 && (c.nodeName === 'P' || c.nodeName === 'DIV' || c.nodeName === 'IMG')) out.push(c);
    return out;
  }
  function blocks(box) {
    var out = [], c;
    for (c = box.firstChild; c; c = c.nextSibling)
      if (c.nodeType === 1 && /^(P|DIV|IMG|TABLE)$/.test(c.nodeName)) out.push(c);
    return out;
  }
  /* a picture of an outline: the view's "pic" paragraph around it (its
   * identity data-c: onehtml.c, items), or a new one on its way (data-np:
   * insertPicture) - or, as the view wrote it before, the <img> itself */
  function isPic(p) {
    return p.nodeName === 'IMG' ||
           (p.nodeName === 'P' && (p.getAttribute('data-c') !== null || p.getAttribute('data-np') !== null));
  }
  /* a table's cells, row by row (onehtml.c, table_html) */
  function cellsOf(t) {
    var out = [], r, c;
    for (r = 0; r < t.rows.length; r++) for (c = 0; c < t.rows[r].cells.length; c++) out.push(t.rows[r].cells[c]);
    return out;
  }
  function paraOf(el) {
    return elOf(el, function (a) {
      return (a.nodeName === 'P' || a.nodeName === 'DIV') && a.parentNode &&
             (a.parentNode.nodeName === 'TD' || /(^| )el\b/.test(a.parentNode.className));
    });
  }
  /* the outline a paragraph is in, also one of a table's cell */
  function boxOfPara(p) { return p ? elOf(p, function (a) { return /(^| )el\b/.test(a.className || ''); }) : null; }
  function levelOf(p) {
    var l = parseInt(p.getAttribute('data-l') || '1', 10);
    return l >= 1 && l <= 9 ? l : 1;
  }
  /* each paragraph's level kept from one deeper than the one before it,
   * its indent, and the markers of its list: a number counts on while the
   * items of a number list follow each other at one level */
  function renumber(box) {
    var ps = box ? blocks(box) : [], count = [], prev = 0, k, l, li, cs, j;
    if (!box) return;
    for (k = 0; k < ps.length; k++) {
      /* a table: its cells' paragraphs from level 1, each cell by itself */
      for (cs = ps[k].nodeName === 'TABLE' ? cellsOf(ps[k]) : [], j = 0; j < cs.length; j++) renumber(cs[j]);
      l = levelOf(ps[k]);
      if (l > prev + 1) l = prev + 1;
      ps[k].setAttribute('data-l', String(l));
      ps[k].style.marginLeft = ((l - 1) * LEVEL_PX) + 'px';
      count.length = l + 1;
      li = ps[k].getAttribute('data-li');
      if (li === 'n') {
        count[l] = (count[l] || 0) + 1;
        ps[k].setAttribute('data-n', count[l] + '.');
      } else {
        count[l] = 0;
        if (li === 'b') ps[k].setAttribute('data-n', ps[k].getAttribute('data-n') === null ||
                                                     /^[0-9]+\.$/.test(ps[k].getAttribute('data-n'))
                                                     ? '\u2022' : ps[k].getAttribute('data-n'));
        else ps[k].removeAttribute('data-n');
      }
      prev = l;
    }
  }
  function hex(c) {
    var m = /rgba?\(\s*([0-9]+)\s*,\s*([0-9]+)\s*,\s*([0-9]+)(?:\s*,\s*([0-9.]+))?/.exec(String(c));
    if (!m || (m[4] !== undefined && parseFloat(m[4]) === 0)) return null;
    return [m[1], m[2], m[3]].map(function (v) {
      var h = (+v).toString(16);
      return h.length < 2 ? '0' + h : h;
    }).join('');
  }
  function family(cs) {
    return String(cs.fontFamily).split(',')[0].replace(/["']/g, '').replace(/^\s+|\s+$/g, '');
  }
  /* how the text in element el looks where it differs from its paragraph
   * p, as the writer takes it: flags (bold 1, italic 2, underline 4,
   * strike 8, superscript 16, subscript 32), the size in half-points, the
   * colour and the highlight as rrggbb, the font ("-": the paragraph's) */
  function lookOf(el, p, link) {
    var f = { flags: 0, size: 0, colour: '-', highlight: '-', font: '-' }, a, cs, pcs, d, v, raised = false;
    if (!p) return f;
    cs = window.getComputedStyle(el);
    pcs = window.getComputedStyle(p);
    /* text of a link (runsOf): a link run (128; onepkg.h, ONE_FMT_LINK),
     * whose blue and underline are the link's (app.c: ".el a"), not a look
     * of its own - its colour is one only where it differs from the
     * link's */
    if (link) f.flags |= 128;
    if (parseInt(cs.fontWeight, 10) >= 600 && parseInt(pcs.fontWeight, 10) < 600) f.flags |= 1;
    if (cs.fontStyle === 'italic' && pcs.fontStyle !== 'italic') f.flags |= 2;
    for (a = el; a && a !== p; a = a.parentNode) {
      d = window.getComputedStyle(a);
      v = String(d.textDecorationLine || d.textDecoration || '');
      if ((/underline/.test(v) && a.nodeName !== 'A') || a.nodeName === 'U') f.flags |= 4;
      if (/line-through/.test(v) || a.nodeName === 'S' || a.nodeName === 'STRIKE') f.flags |= 8;
      if (d.verticalAlign === 'super' || a.nodeName === 'SUP') { f.flags |= 16; raised = true; }
      if (d.verticalAlign === 'sub' || a.nodeName === 'SUB') { f.flags |= 32; raised = true; }
      if (f.highlight === '-' && hex(d.backgroundColor)) f.highlight = hex(d.backgroundColor);
    }
    if ((f.flags & 48) === 48) f.flags &= ~32;
    if (!raised && Math.abs(parseFloat(cs.fontSize) - parseFloat(pcs.fontSize)) > 0.2)
      f.size = Math.round(parseFloat(cs.fontSize) * 0.75 * 2);
    if (f.size && (f.size < 2 || f.size > 400)) f.size = 0;
    if (family(cs) !== family(pcs) && /^[A-Za-z0-9 _-]{1,31}$/.test(family(cs))) f.font = family(cs);
    d = link ? window.getComputedStyle(link) : pcs;
    if (hex(cs.color) && hex(cs.color) !== hex(d.color)) f.colour = hex(cs.color);
    return f;
  }
  /* a link's field code as the view keeps it (onehtml.c, link_open:
   * data-f, the field code after U+FDDF), or '' for an element that is no
   * link of the view's */
  function linkField(a) {
    var f = a.nodeName === 'A' ? a.getAttribute('data-f') || '' : '';
    return /^HYPERLINK /.test(f) ? f : '';
  }
  function fmtLine(f) {
    return 'fmt ' + f.flags + ' ' + f.size + ' ' + f.colour + ' ' + f.highlight + ' ' + f.font;
  }
  /* a paragraph's runs: its text nodes, a <br> as a vertical tab, each
   * with its look; runs of one look joined; blanks and line breaks at the
   * end left out, as the view leaves them out (onehtml.c, shown_len). A
   * link of the view's (linkField) as OneNote writes one (onepkg.h,
   * ONE_FMT_LINK): its field code, hidden (64 | 128), then its text as
   * link runs - one with no text left (the browser keeps an empty <a>
   * now and then) is no link any more and goes */
  function runsOf(p) {
    var out = [];
    (function walk(n, link) {
      var c, t, f, last;
      for (c = n.firstChild; c; c = c.nextSibling) {
        if (c.nodeType === 3 || (c.nodeType === 1 && c.nodeName === 'BR')) {
          t = c.nodeType === 3 ? String(c.nodeValue).replace(/[\r\n]+/g, ' ') : '\u000b';
          if (!t) continue;
          f = fmtLine(lookOf(c.nodeType === 3 ? c.parentNode : n, p, link));
          last = out[out.length - 1];
          if (last && last.f === f) last.t += t;
          else out.push({ f: f, t: t });
        } else if (c.nodeType === 1 && !link && linkField(c) && c.textContent.length) {
          out.push({ f: fmtLine({ flags: 192, size: 0, colour: '-', highlight: '-', font: '-' }),
                     t: '\ufddf' + linkField(c) });
          walk(c, c);
        } else if (c.nodeType === 1) {
          walk(c, link);
        }
      }
    })(p, null);
    while (out.length) {
      var l = out[out.length - 1];
      /* a field code with no link text after it any more goes too */
      l.t = /^fmt 192 /.test(l.f) ? '' : l.t.replace(/[ \t\u000b]+$/, '');
      if (l.t) break;
      out.pop();
    }
    return out;
  }
  /* what a paragraph holds, as a string: its style and runs - what decides
   * whether it is as it was shown (and kept by its identity) */
  function contentOf(p) {
    var r = runsOf(p), s = (p.getAttribute('data-s') || '0'), k;
    for (k = 0; k < r.length; k++) s += '\n' + r[k].f + '\n' + r[k].t;
    return s;
  }

  /* ---- who changed a paragraph last ------------------------------------- */
  /* The view marks each paragraph of an outline as OneNote does (onehtml.c,
   * para_open): data-an the name, data-ai the initials, data-ac the colour
   * of the bar, data-au the initials where a group of one person's
   * paragraphs begins, data-at when it was changed (seconds since 1970);
   * the style sheet draws them beside the paragraph. Here: the time in the
   * person's own clock and language (data-ad, shown with the name over a
   * paragraph); after a change, the paragraphs it wrote marked as written
   * by the user the server names (app.c, onechange_answer: "who"), and the
   * groups of the outline made anew - without reading the page again. */
  function authorTime(p) {
    var at = parseInt(p.getAttribute('data-at') || '', 10);
    if (at > 0) {
      try { p.setAttribute('data-ad', new Date(at * 1000).toLocaleString()); } catch (e) { /* no date then */ }
    }
  }
  var timed = document.querySelectorAll('.el p[data-at]'), t0;
  for (t0 = 0; t0 < timed.length; t0++) authorTime(timed[t0]);
  /* "who" as the server sends it, checked: a name, initials of at most two
   * characters, a colour of the style sheet's */
  function whoOk(w) {
    return !!w && typeof w.n === 'string' && w.n.length > 0 && w.n.length <= 512 && typeof w.i === 'string' &&
           w.i.length > 0 && w.i.length <= 8 && typeof w.c === 'number' && w.c >= 0 && w.c <= 7 &&
           Math.floor(w.c) === w.c;
  }
  function authorMark(p, w) {
    p.setAttribute('data-an', w.n);
    p.setAttribute('data-ai', w.i);
    p.setAttribute('data-ac', String(w.c));
    p.setAttribute('data-at', String(Math.floor(new Date().getTime() / 1000)));
    authorTime(p);
  }
  /* the groups of an outline: the initials (data-au) on a paragraph whose
   * author is not the one of the marked paragraph before it */
  function authorGroups(box) {
    var ps = blocks(box), k, prev = null, name;
    for (k = 0; k < ps.length; k++) {
      if ((ps[k].nodeName === 'P' || ps[k].nodeName === 'TABLE') && ps[k].getAttribute('data-ac') !== null) {
        name = ps[k].getAttribute('data-an');
        if (prev !== null && name === prev) ps[k].removeAttribute('data-au');
        else ps[k].setAttribute('data-au', ps[k].getAttribute('data-ai') || '');
        prev = name;
      }
    }
  }
  /* View, Hide Authors: the marks taken away, and left away on the next
   * page of this browser too, as OneNote keeps it (where the browser lets
   * the page keep it) */
  /* (the key a literal in both: the ribbon, built above, asks before this
   * part of the script has run, and only the functions are there then) */
  function authorsHidden() {
    try { return window.localStorage.getItem('oos.one.noauthors') === '1'; } catch (e) { return false; }
  }
  function authorsShow(hide) {
    if (hide && !/(^| )noauthors\b/.test(body.className)) body.className += ' noauthors';
    if (!hide) body.className = body.className.replace(/(^| )noauthors\b/g, '');
    try { window.localStorage.setItem('oos.one.noauthors', hide ? '1' : '0'); } catch (e) { /* this page only */ }
  }
  if (authorsHidden()) authorsShow(true);

  /* ---- the outlines the page rebuilds ----------------------------------- */
  /* the outlines changed and not yet sent, the moves not yet sent (an
   * outline's text before its place: both are made on the section as the
   * host has it, one request after the other) */
  var dirty = [], moves = [], sending = false, timer = null;
  function outlinesPending() { return dirty.length > 0 || moves.length > 0 || sending || inkPending(); }
  function prepare(box) {
    var ps = blocks(box), k;
    box.setAttribute('contenteditable', 'true');
    box.setAttribute('spellcheck', 'true');
    for (k = 0; k < ps.length; k++) shown(ps[k]);
    box.addEventListener('input', function () { touched(box); });
    box.addEventListener('focusout', function () { if (dirty.indexOf(box) >= 0) flush(); });
    tabKey(box);
    box.addEventListener('paste', function (e) {
      /* pasted as text: its lines as paragraphs the browser makes */
      var data = e.clipboardData || window.clipboardData, t;
      if (!data) return;
      e.preventDefault();
      t = String(data.getData('text/plain') || data.getData('Text') || '').replace(/\r\n?/g, '\n');
      document.execCommand('insertText', false, t);
    });
  }
  var k0;
  try { document.execCommand('defaultParagraphSeparator', false, 'p'); } catch (e) { /* older browsers */ }
  for (k0 = 0; k0 < boxes.length; k0++) prepare(boxes[k0]);
  /* Tab a level in, Shift+Tab a level out, as in OneNote; in a table's
   * cell Tab goes to the next cell - from the last one to a new row - and
   * Shift+Tab to the one before: in an outline of the page and in a new
   * one (newBox) */
  function tabKey(box) {
    box.addEventListener('keydown', function (e) {
      var sel = window.getSelection(), cell, ts;
      if (e.keyCode === 9) {
        e.preventDefault();
        if (sel && sel.rangeCount) savedRange = sel.getRangeAt(0).cloneRange();
        cell = savedRange ? elOf(savedRange.startContainer, function (a) { return a.nodeName === 'TD'; }) : null;
        if (cell && box.contains(cell)) cellStep(box, cell, e.shiftKey ? -1 : 1);
        else setLevel(e.shiftKey ? -1 : 1);
      } else if ((e.keyCode === 46 || e.keyCode === 8) && sel && sel.rangeCount && !sel.isCollapsed) {
        /* tables selected whole go as tables (tablesGone) */
        ts = tablesIn(box, sel.getRangeAt(0));
        if (ts.length) {
          e.preventDefault();
          tablesGone(box, ts);
        }
      }
    });
  }
  /* what a paragraph, a picture or a table holds as the page shows it,
   * kept to tell later whether it changed: a text's runs (contentOf); a
   * table's size, its borders and each cell's paragraphs with their levels
   * and lists - a table that changed is written anew, one that did not is
   * kept by its identity (describeParas) */
  function shown(b) {
    var cs, k, ps, j;
    if (isPic(b)) b.setAttribute('contenteditable', 'false');
    else if (b.nodeName === 'TABLE') {
      b.oneShown = tableShown(b);
      for (cs = cellsOf(b), k = 0; k < cs.length; k++)
        for (ps = paras(cs[k]), j = 0; j < ps.length; j++) shown(ps[j]);
    } else if (b.getAttribute('data-k')) b.oneShown = contentOf(b);
  }
  function tableShown(t) {
    var cs = cellsOf(t), out = [t.rows.length, cs.length, / nb\b/.test(' ' + t.className)], k, ps, j;
    for (k = 0; k < cs.length; k++)
      for (ps = paras(cs[k]), j = 0; j < ps.length; j++)
        out.push(k + '|' + ps[j].nodeName + '|' + levelOf(ps[j]) + '|' + (ps[j].getAttribute('data-li') || '') + '|' +
                 (isPic(ps[j]) ? ps[j].getAttribute('data-c') : contentOf(ps[j])));
    return out.join('\n');
  }
  /* an empty paragraph of the style Normal, as a new cell holds one */
  function emptyPara() {
    var p = document.createElement('p');
    p.setAttribute('data-l', '1');
    p.setAttribute('data-s', '0');
    styleParagraph(p, 0);
    p.appendChild(document.createElement('br'));
    return p;
  }
  /* the caret at the start of el */
  function caretIn(el) {
    var r = document.createRange(), sel = window.getSelection();
    r.setStart(el, 0);
    r.collapse(true);
    sel.removeAllRanges();
    sel.addRange(r);
    savedRange = r.cloneRange();
  }
  /* Tab in a table's cell: the next cell (step 1) or the one before (-1);
   * past the last a new row, as OneNote adds one */
  function cellStep(box, cell, step) {
    var t = elOf(cell, function (a) { return a.nodeName === 'TABLE'; }), cs = cellsOf(t), k = cs.indexOf(cell) + step;
    var row, j, td;
    if (k >= cs.length) {
      row = t.rows[t.rows.length - 1].cloneNode(false);
      for (j = 0; j < t.rows[0].cells.length; j++) {
        td = document.createElement('td');
        td.appendChild(emptyPara());
        row.appendChild(td);
      }
      t.rows[t.rows.length - 1].parentNode.appendChild(row);
      cs = cellsOf(t);
      touched(box);
    }
    if (k >= 0) caretIn(paras(cs[k])[0] || cs[k]);
  }
  function touched(box) {
    if (!box || !box.getAttribute('data-o')) return;
    if (dirty.indexOf(box) < 0) dirty.push(box);
    if (timer) clearTimeout(timer);
    timer = setTimeout(flush, 1500);
  }
  /* the change of an outline as run_onechange reads it: the formats its
   * runs use, then each paragraph - a picture and a paragraph as it was
   * shown by its identity, any other with its runs */
  function describe(box, used, sent) {
    var g = pageKey(elOf(box, function (a) { return a.nodeName === 'ARTICLE'; }));
    var lines = ['outline ' + g + ' ' + box.getAttribute('data-o') + ' 0 0 0'];
    return describeParas(box, lines, used, sent);
  }
  /* text the browser put straight into the outline - after all of it was
   * deleted and typed anew - gathered into paragraphs of its own, so that
   * every line of the outline is a paragraph. The line breaks between the
   * view's paragraphs (onehtml.c writes each on a line) are no text of the
   * outline: they go. */
  function normalize(box) {
    var c = box.firstChild, p = null, next;
    while (c) {
      next = c.nextSibling;
      if (c.nodeType === 1 && /^(P|DIV|IMG|TABLE)$/.test(c.nodeName)) {
        p = null;
      } else if (c.nodeType === 3 && !p && /^[ \t\r\n]*$/.test(c.nodeValue)) {
        box.removeChild(c);
      } else if (c.nodeType === 3 || c.nodeType === 1) {
        if (!p) {
          p = document.createElement('p');
          p.setAttribute('data-l', '1');
          p.setAttribute('data-s', '0');
          styleParagraph(p, 0);
          box.insertBefore(p, c);
        }
        p.appendChild(c);
      }
      c = next;
    }
  }
  /* the paragraph lines of an outline's change: used gets the paragraphs
   * sent with their text, sent (where given) every paragraph a line was
   * written for, in the order of the lines - the order of the identities
   * the server answers with (applyKeys) -, each with what it held as it was
   * sent (c; null for a picture) */
  function describeParas(box, lines, used, sent) {
    var ps, fmts = [], plines = [], kept = {}, k;
    sent = sent || [];
    normalize(box);
    renumber(box);
    ps = blocks(box);
    for (k = 0; k < ps.length; k++) {
      if (ps[k].nodeName === 'TABLE') describeTable(ps[k], plines, fmts, kept, used, sent);
      else describePara(ps[k], plines, fmts, kept, used, sent);
    }
    return lines.concat(fmts, plines).join('\n') + '\n';
  }
  /* the line of one paragraph or picture - of the outline or of a table's
   * cell - and its runs: a picture and a paragraph as it was shown by its
   * identity, any other with its runs (the formats they use added to
   * fmts) */
  function describePara(p, plines, fmts, kept, used, sent) {
    var li = p.getAttribute('data-li') === 'b' ? 1 : p.getAttribute('data-li') === 'n' ? 2 : 0;
    var head = 'para ' + levelOf(p) + ' ' + (parseInt(p.getAttribute('data-s') || '0', 10) || 0) + ' ' + li;
    var key = p.getAttribute(isPic(p) ? 'data-c' : 'data-k'), r, j, idx;
    if (p.getAttribute('data-np') !== null) {
      /* a new picture (insertPicture): its level, sizes, extension and
       * file's size, the files uploaded before */
      sent.push({ p: p, c: null });
      plines.push('picture ' + levelOf(p) + ' ' + p.getAttribute('data-np'));
    } else if (isPic(p)) {
      if (key) {
        sent.push({ p: p, c: null });
        plines.push('para ' + levelOf(p) + ' 0 0 ' + key);
      }
    } else if (key && !kept[key] && typeof p.oneShown === 'string' && contentOf(p) === p.oneShown) {
      sent.push({ p: p, c: contentOf(p) });
      kept[key] = 1;
      plines.push(head + ' ' + key);
    } else {
      sent.push({ p: p, c: contentOf(p) });
      used.push(p);
      /* changed: the identity it was shown with says which paragraph it
       * was - also for the second half of a paragraph split in two, which
       * the browser gives the first half's attributes */
      plines.push(key ? head + ' was ' + key : head);
      r = runsOf(p);
      for (j = 0; j < r.length; j++) {
        idx = fmts.indexOf(r[j].f);
        if (idx < 0) {
          fmts.push(r[j].f);
          idx = fmts.length - 1;
        }
        plines.push('run ' + idx + ' ' + r[j].t);
      }
    }
  }
  /* a table (lokworker.c, run_onechange: "table", "cell", "endtable"): kept
   * by its identity where nothing of it changed since it was shown
   * (tableShown), else written anew - its size, borders and each column as
   * wide as it is shown (as the view wrote it, or a new table made it,
   * where that is within two pixels: OneNote widens a column for what it
   * holds), then each cell's paragraphs. Rows with fewer cells than the
   * longest get empty ones, a cell without a paragraph an empty one: the
   * server takes only whole tables */
  function describeTable(t, plines, fmts, kept, used, sent) {
    var key = t.getAttribute('data-t'), rows = t.rows.length, cols = 0;
    var cg = t.getElementsByTagName('col'), w = [], k, j, ps, cs, now, px, td;
    for (k = 0; k < rows; k++) cols = Math.max(cols, t.rows[k].cells.length);
    for (k = 0; k < rows; k++) {
      while (t.rows[k].cells.length < cols) {
        td = document.createElement('td');
        t.rows[k].appendChild(td);
      }
    }
    cs = cellsOf(t);
    for (k = 0; k < cs.length; k++) {
      normalize(cs[k]);
      if (!paras(cs[k]).length) cs[k].appendChild(emptyPara());
    }
    now = tableShown(t);
    if (key && t.oneShown === now) {
      sent.push({ p: t, c: null });
      plines.push('para ' + levelOf(t) + ' 0 0 ' + key);
    } else {
      for (k = 0; k < cols; k++) {
        px = t.rows[0].cells[k].offsetWidth;
        w.push(cg[k] && Math.abs(parseFloat(cg[k].style.width) - px) <= 2
               ? cg[k].getAttribute('data-w') || (parseFloat(cg[k].style.width) / HALF_INCH).toFixed(3)
               : (Math.max(12, px) / HALF_INCH).toFixed(3));
      }
      sent.push({ p: t, c: null, t: now });
      used.push(t);
      plines.push('table ' + levelOf(t) + ' ' + rows + ' ' + cols + ' ' + (/ nb\b/.test(' ' + t.className) ? 0 : 1) +
                  ' ' + w.join(' '));
      for (k = 0; k < cs.length; k++) {
        plines.push('cell');
        for (ps = paras(cs[k]), j = 0; j < ps.length; j++) describePara(ps[j], plines, fmts, kept, used, sent);
      }
      plines.push('endtable');
    }
  }
  function blank(box) {
    var ps, k, any = false;
    normalize(box);
    ps = blocks(box);
    for (k = 0; k < ps.length; k++) any = any || isPic(ps[k]) || ps[k].nodeName === 'TABLE' || runsOf(ps[k]).length > 0;
    return !any;
  }

  /* the identities the server answered a change with (app.c,
   * onechange_answer: one per paragraph line, in their order) taken as the
   * paragraphs' own: a text paragraph gets its data-k, and what it held as
   * it was sent as what the section has under it - not what it holds now:
   * text typed while the change was on its way is then still a change, and
   * goes with the next one (the typing marked the outline again). A
   * picture and a kept table keep their own (the server hands it back
   * unchanged); a table written anew takes its new one (data-t). false -
   * nothing taken - where the answer has none or not as many as lines went:
   * the caller then treats what went as new text as new. */
  function applyKeys(a, sent) {
    var keys = a && a.keys, k, ok;
    ok = Object.prototype.toString.call(keys) === '[object Array]' && keys.length === sent.length;
    for (k = 0; ok && k < keys.length; k++) ok = typeof keys[k] === 'string' && /^[0-9a-f]{32}\.[0-9]{1,10}$/.test(keys[k]);
    for (k = 0; ok && k < sent.length; k++) {
      if (sent[k].t) {
        /* a table written anew: its new identity, and what it held then */
        sent[k].p.setAttribute('data-t', keys[k]);
        sent[k].p.oneShown = sent[k].t;
      } else if (sent[k].c !== null) {
        sent[k].p.setAttribute('data-k', keys[k]);
        sent[k].p.oneShown = sent[k].c;
      }
    }
    return ok;
  }
  /* the outlines changed, one after another - then the moves */
  function flush() {
    var box, text, used = [], sent = [], g;
    if (timer) { clearTimeout(timer); timer = null; }
    if (sending) return;
    if (!dirty.length) {
      if (moves.length) sendMove(moves.shift());
      else if (inkQ.length && !inkTimer) sendInk();
      return;
    }
    box = dirty.shift();
    g = pageKey(elOf(box, function (a) { return a.nodeName === 'ARTICLE'; }));
    if (!g) return;
    if (blank(box)) {
      text = 'remove ' + g + ' ' + box.getAttribute('data-o') + '\n';
    } else {
      text = describe(box, used, sent);
    }
    sendChange(text, function (ok, a) {
      var k;
      if (ok && /^remove /.test(text)) {
        if (box.parentNode) box.parentNode.removeChild(box);
      } else if (ok) {
        /* each paragraph takes its identity after the change; without
         * them, what went as new text has an identity the page does not
         * know. An outline not saved before is now. */
        if (!applyKeys(a, sent)) {
          for (k = 0; k < used.length; k++) {
            used[k].removeAttribute('data-k');
            used[k].oneShown = undefined;
          }
        }
        /* what went as new text was written by the user now */
        if (a && whoOk(a.who)) {
          for (k = 0; k < used.length; k++) authorMark(used[k], a.who);
          authorGroups(box);
        }
        box.className = box.className.replace(/ unsaved\b/g, '');
      } else if (dirty.indexOf(box) < 0 && !/ unsaved\b/.test(box.className)) {
        box.className += ' unsaved';
      }
      flush();
    });
  }
  /* a change sent: done(true, the server's answer) when it was made,
   * done(false) when not */
  function sendChange(text, done, reload) {
    var x = new XMLHttpRequest();
    if (unescape(encodeURIComponent(text)).length > 65535) {
      say(T('js.one.chgbig'), true);
      done(false);
      return;
    }
    sending = true;
    say(T('js.one.saving'), false);
    x.open('POST', '/oo/s/' + SID + '/onechange?s=' + SEC, true);
    x.setRequestHeader('Content-Type', 'text/plain; charset=utf-8');
    x.onreadystatechange = function () {
      var a = null;
      if (x.readyState !== 4) return;
      sending = false;
      try { a = JSON.parse(x.responseText); } catch (e) { a = null; }
      if (x.status === 200 && a && a.ok === true) {
        say(T('js.one.saved'), false);
        if (reload) {
          location.reload();
          return;
        }
        done(true, a);
      } else {
        say(whyText(x, a, CHGWHY), true);
        done(false);
      }
    };
    x.send(text);
  }

  /* ---- a new outline: a click on an empty place, text dropped --------- */
  function placeOf(cv, e) {
    var r = cv.getBoundingClientRect();
    var x = Math.max(0, e.clientX - r.left), y = Math.max(0, e.clientY - r.top);
    return { x: x, y: y, hx: (x / HALF_INCH).toFixed(2), hy: (y / HALF_INCH).toFixed(2) };
  }
  function newBox(cv, at, text) {
    var box = document.createElement('div'), lines = String(text || '').split('\n'), k, p, g, done = false;
    box.className = 'el newbox';
    box.style.margin = at.y + 'px 0 0 ' + at.x + 'px';
    box.style.width = (12 * HALF_INCH) + 'px';
    box.setAttribute('contenteditable', 'true');
    box.setAttribute('spellcheck', 'true');
    tabKey(box);
    for (k = 0; k < lines.length; k++) {
      p = document.createElement('p');
      p.setAttribute('data-l', '1');
      p.setAttribute('data-s', '0');
      styleParagraph(p, 0);
      if (lines[k]) p.textContent = lines[k].replace(/\t/g, ' ');
      else p.appendChild(document.createElement('br'));
      box.appendChild(p);
    }
    cv.appendChild(box);
    zTop(cv, box);
    g = pageKey(elOf(cv, function (a) { return a.nodeName === 'ARTICLE'; }));
    /* once: the box may be left more than once before the first send
     * runs (each time the focus goes out of it), and a second send would
     * put the outline on the page twice - as it did with a new table */
    function send() {
      var used = [];
      if (!done && blank(box)) {
        done = true;
        if (box.parentNode) box.parentNode.removeChild(box);
      } else if (!done) {
        done = true;
        box.removeAttribute('contenteditable');
        sendChange(describeParas(box, ['outline ' + g + ' new ' + at.hx + ' ' + at.hy + ' 12'], used),
                   function (ok) { if (!ok) box.className += ' unsaved'; }, true);
      }
    }
    if (text) {
      send();
    } else {
      box.addEventListener('focusout', function () { setTimeout(send, 0); });
      box.focus();
    }
    return box;
  }
  /* ---- a new table: Insert, Table ---------------------------------------
   * As OneNote inserts one: rows of empty cells, each column as wide as
   * OneNote makes a new one (1.031 half-inches, which it widens for what a
   * cell holds), its borders shown; after the paragraph the caret is in -
   * at its level - where that is in an outline the page rewrites, else in
   * a new outline below what the page shows, where its title begins; the
   * caret in its first cell. It goes to the section as the outline's other
   * changes do (describeTable). */
  var TABLE_COL_HALF = '1.031';
  function newTable(rows, cols) {
    var t = document.createElement('table'), cg = document.createElement('colgroup'), tb = document.createElement('tbody');
    var r, c, tr, td, col;
    t.className = 'tb';
    for (c = 0; c < cols; c++) {
      col = document.createElement('col');
      col.style.width = Math.round(parseFloat(TABLE_COL_HALF) * HALF_INCH) + 'px';
      col.setAttribute('data-w', TABLE_COL_HALF);
      cg.appendChild(col);
    }
    t.appendChild(cg);
    for (r = 0; r < rows; r++) {
      tr = document.createElement('tr');
      for (c = 0; c < cols; c++) {
        td = document.createElement('td');
        td.appendChild(emptyPara());
        tr.appendChild(td);
      }
      tb.appendChild(tr);
    }
    t.appendChild(tb);
    return t;
  }
  function insertTable(rows, cols) {
    var r = savedRange, t = newTable(rows, cols), box = null, b = null, art, cv, k, c, bottom = 0, ttl, x, at;
    if (r) box = elOf(r.startContainer, function (a) { return /(^| )el\b/.test(a.className || ''); });
    if (box && box.getAttribute('contenteditable') === 'true') {
      /* the block of the outline the caret is in - a table's too: tables
       * do not nest */
      b = elOf(r.startContainer, function (a) { return a.parentNode === box; });
      t.setAttribute('data-l', b && b.nodeType === 1 ? String(levelOf(b)) : '1');
      box.insertBefore(t, b ? b.nextSibling : null);
      renumber(box);
      touched(box);
    } else {
      art = shownArticle();
      cv = art ? art.querySelector('.cv') : null;
      if (!cv || !pageKey(art)) return;
      for (k = 0; k < cv.children.length; k++) {
        c = cv.children[k];
        if (/(^| )(el|ttl)( |$)/.test(c.className || '')) bottom = Math.max(bottom, (parseFloat(c.style.marginTop) || 0) + c.offsetHeight);
      }
      ttl = cv.querySelector('.ttl');
      x = ttl ? parseFloat(ttl.style.marginLeft) || HALF_INCH : HALF_INCH;
      at = { x: Math.round(x), y: Math.round(bottom + 24) };
      at.hx = (at.x / HALF_INCH).toFixed(2);
      at.hy = (at.y / HALF_INCH).toFixed(2);
      box = newBox(cv, at, '');
      while (box.firstChild) box.removeChild(box.firstChild);
      t.setAttribute('data-l', '1');
      box.appendChild(t);
    }
    caretIn(paras(t.rows[0].cells[0])[0]);
  }
  function emptyPlace(e, cv) {
    var t = e.target;
    return t === cv || (t.nodeName === 'ARTICLE' && t.contains(cv));
  }
  var c0;
  for (c0 = 0; c0 < canvases.length; c0++) {
    (function (cv) {
      var art = elOf(cv, function (a) { return a.nodeName === 'ARTICLE'; });
      if (!art || !art.getAttribute('data-g')) return;
      cv.addEventListener('click', function (e) {
        if (emptyPlace(e, cv) && !document.querySelector('.newbox[contenteditable]')) newBox(cv, placeOf(cv, e), '');
      });
      cv.addEventListener('dragover', function (e) {
        if (elOf(e.target, function (a) { return a.getAttribute('contenteditable') === 'true'; }) &&
            !(e.dataTransfer && e.dataTransfer.types && hasFiles(e.dataTransfer))) return;
        e.preventDefault();
        if (e.dataTransfer) e.dataTransfer.dropEffect = 'copy';
      });
      cv.addEventListener('drop', function (e) {
        var dt = e.dataTransfer, at = placeOf(cv, e), f, k, text;
        if (!dt) return;
        if (hasFiles(dt)) {
          e.preventDefault();
          for (k = 0; k < dt.files.length; k++) {
            f = dt.files[k];
            if (/^image\/(png|jpeg)$/.test(f.type)) { addPicture(cv, at, f); return; }
          }
          say(T('js.one.pickind'), true);
          return;
        }
        if (editableOf(e.target)) return;
        text = String(dt.getData('text/plain') || dt.getData('Text') || '').replace(/\r\n?/g, '\n');
        if (!text) return;
        e.preventDefault();
        newBox(cv, at, text);
      });
    })(canvases[c0]);
  }
  function hasFiles(dt) {
    var k;
    if (!dt.types) return false;
    for (k = 0; k < dt.types.length; k++) if (dt.types[k] === 'Files') return true;
    return false;
  }

  /* ---- pictures -------------------------------------------------------- */
  var chooser = document.createElement('input');
  chooser.type = 'file';
  chooser.accept = 'image/png,image/jpeg';
  chooser.style.display = 'none';
  body.appendChild(chooser);
  function choosePicture() {
    chooser.value = '';
    chooser.click();
  }
  chooser.addEventListener('change', function () {
    var art = shownArticle(), cv = art && art.querySelector('.cv'), f = chooser.files && chooser.files[0];
    var r = savedRange, box = null, b = null, cell;
    if (!cv || !f) return;
    if (!/^image\/(png|jpeg)$/.test(f.type)) { say(T('js.one.pickind'), true); return; }
    /* as OneNote inserts one: after the paragraph the caret is in, in the
     * outline the page rewrites (in a table's cell, in the cell) */
    if (r) box = elOf(r.startContainer, function (a) { return /(^| )el\b/.test(a.className || ''); });
    if (box && box.getAttribute('contenteditable') === 'true' && box.getAttribute('data-o') && cv.contains(box)) {
      cell = elOf(r.startContainer, function (a) { return a.nodeName === 'TD'; });
      cell = cell && box.contains(cell) ? cell : null;
      b = elOf(r.startContainer, function (a) { return a.parentNode === (cell || box); });
      addPicture(cv, null, f, { box: box, into: cell || box, after: b && b.nodeType === 1 ? b : null });
      return;
    }
    /* else in a new outline below what the page has, at the left of its
     * text */
    addPicture(cv, { x: HALF_INCH, y: cv.scrollHeight + 12, hx: '1.00', hy: ((cv.scrollHeight + 12) / HALF_INCH).toFixed(2) }, f);
  });
  /* a picture: its bytes and its size read, a web version made where it is
   * larger than 1024 pixels, both uploaded in parts, then the change sent;
   * the page is read again with it. In a new outline at at, as OneNote
   * puts a picture dropped on the page ("picture": lokworker.c); or - to,
   * the outline the caret is in - a paragraph of that outline after the
   * caret's (to.after, in to.into: the outline or a cell), sent as the
   * outline's change with the picture's line (insertPicture) */
  function addPicture(cv, at, file, to) {
    var art = elOf(cv, function (a) { return a.nodeName === 'ARTICLE'; }), g = pageKey(art);
    var ext = file.type === 'image/png' ? '.png' : '.jpg', rd = new FileReader();
    if (!g) return;
    if (file.size > PIC_MAX) { say(T('js.one.picbig'), true); return; }
    say(T('js.one.picadding'), false);
    rd.onload = function () {
      var url = String(rd.result), img = new Image();
      img.onload = function () {
        var w = img.naturalWidth, h = img.naturalHeight, sw = Math.min(w, 600), sh = Math.round(h * sw / w);
        /* half-inches, at least a tenth of one (5 px): the writer takes no
         * smaller size (onepkg.c, PIC_SIZE_MIN) */
        function hi(px) { return Math.max(0.1, px / HALF_INCH).toFixed(2); }
        var orig = dataBytes(url), web = null;
        if (Math.max(w, h) > WEB_MAX) {
          var scale = WEB_MAX / Math.max(w, h), c = document.createElement('canvas');
          c.width = Math.max(1, Math.round(w * scale));
          c.height = Math.max(1, Math.round(h * scale));
          c.getContext('2d').drawImage(img, 0, 0, c.width, c.height);
          web = dataBytes(c.toDataURL(file.type === 'image/png' ? 'image/png' : 'image/jpeg', 0.85));
        }
        upload(web ? concat(orig, web) : orig, function (ok, why) {
          if (!ok) { say(why, true); return; }
          if (to) insertPicture(to, url, sw, sh, hi(sw) + ' ' + hi(sh) + ' ' + hi(w) + ' ' + hi(h) + ' ' + ext + ' ' +
                                orig.length);
          else sendChange('picture ' + g + ' ' + at.hx + ' ' + at.hy + ' ' + hi(sw) + ' ' + hi(sh) + ' ' + hi(w) + ' ' +
                          hi(h) + ' ' + ext + ' ' + orig.length + '\n', function () {}, true);
        });
      };
      img.onerror = function () { say(T('js.one.pickind'), true); };
      img.src = url;
    };
    rd.readAsDataURL(file);
  }
  /* the picture after the caret's paragraph, at its level: shown at once
   * (a "pic" paragraph, data-np its line's words), then the outline's
   * change with it sent - with whatever else of the outline is not sent yet
   * - and the page read again; not saved, the picture goes from the page
   * again (the page says why) and the outline's other changes wait for the
   * next change */
  function insertPicture(to, url, sw, sh, words) {
    var p = document.createElement('p'), img = document.createElement('img'), box = to.box, d, text;
    p.className = 'pic';
    p.setAttribute('contenteditable', 'false');
    p.setAttribute('data-np', words);
    p.setAttribute('data-l', to.after ? String(levelOf(to.after)) : '1');
    img.setAttribute('alt', '');
    img.src = url;
    img.style.width = sw + 'px';
    img.style.height = sh + 'px';
    p.appendChild(img);
    to.into.insertBefore(p, to.after ? to.after.nextSibling : to.into.firstChild);
    d = dirty.indexOf(box);
    if (d >= 0) dirty.splice(d, 1);
    text = describe(box, [], []);
    sendChange(text, function (ok) {
      if (!ok && p.parentNode) p.parentNode.removeChild(p);
      if (!ok) touched(box);
    }, true);
  }
  function dataBytes(url) {
    var b = atob(url.slice(url.indexOf(',') + 1)), out = new Uint8Array(b.length), k;
    for (k = 0; k < b.length; k++) out[k] = b.charCodeAt(k);
    return out;
  }
  function concat(a, b) {
    var out = new Uint8Array(a.length + b.length);
    out.set(a, 0);
    out.set(b, a.length);
    return out;
  }
  /* the picture's file in parts, one after the other; a part is taken
   * when the server says so ({"ok":true}), else done says why not */
  function upload(bytes, done) {
    var n = 0;
    function next() {
      var x;
      if (n * PART >= bytes.length) { done(true, ''); return; }
      x = new XMLHttpRequest();
      x.open('POST', '/oo/s/' + SID + '/oneup?s=' + SEC + '&n=' + n, true);
      x.setRequestHeader('Content-Type', 'application/octet-stream');
      x.onreadystatechange = function () {
        var a = null;
        if (x.readyState !== 4) return;
        try { a = JSON.parse(x.responseText); } catch (e) { a = null; }
        if (x.status !== 200 || !a || a.ok !== true) { done(false, whyText(x, a, CHGWHY)); return; }
        n++;
        next();
      };
      x.send(bytes.subarray(n * PART, Math.min(bytes.length, (n + 1) * PART)));
    }
    next();
  }
  /* ---- moving an outline or a picture --------------------------------- */
  /* As in OneNote Online: an outline is moved by the bar that appears above
   * it while the pointer is over it or the cursor is in it, a picture on
   * the page by dragging the picture itself. The element follows the
   * pointer on the page, never above or left of its corner, and where it
   * is let go is sent in half-inches from the page's corner - as a new
   * outline's place is - after any change of the outline's text not yet
   * sent ("move <page> <element> <x> <y>": lokworker.c, run_onechange). If
   * the move is not made, the element goes back to where it was. */
  var grip = document.createElement('div'), gripFor = null, gripHide = null, drag = null, over = null;
  grip.className = 'grip';
  grip.setAttribute('title', T('js.one.move'));
  grip.setAttribute('aria-hidden', 'true');
  function movable(node) {
    return elOf(node, function (a) {
      return a.className.indexOf && /(^| )el\b/.test(a.className) &&
             (a.getAttribute('data-o') || a.getAttribute('data-p')) &&
             !!pageKey(elOf(a, function (b) { return b.nodeName === 'ARTICLE'; }));
    });
  }
  function placeOfBox(box) {
    return { x: parseFloat(box.style.marginLeft) || 0, y: parseFloat(box.style.marginTop) || 0 };
  }
  function setPlace(box, at) {
    box.style.marginTop = Math.round(at.y) + 'px';
    box.style.marginLeft = Math.round(at.x) + 'px';
  }
  /* the bar above an outline: on its canvas, in the same grid cell, just
   * above the box and as wide as it */
  function showGrip(box) {
    var at;
    if (gripHide) { clearTimeout(gripHide); gripHide = null; }
    if (!box || !box.getAttribute('data-o') || drag) return;
    at = placeOfBox(box);
    gripFor = box;
    if (grip.parentNode !== box.parentNode) box.parentNode.appendChild(grip);
    grip.style.marginTop = Math.max(0, at.y - 10) + 'px';
    grip.style.marginLeft = at.x + 'px';
    grip.style.width = box.offsetWidth + 'px';
    grip.style.display = 'block';
  }
  /* the bar goes a moment after the pointer and the cursor left its
   * outline - the moment it takes to reach the bar - but not while either
   * is still there, nor during a drag */
  function hideGrip() {
    if (gripHide) clearTimeout(gripHide);
    gripHide = setTimeout(function () {
      gripHide = null;
      if (drag || !gripFor || over === gripFor || gripFor.contains(document.activeElement)) return;
      grip.style.display = 'none';
      gripFor = null;
    }, 400);
  }
  document.addEventListener('mouseover', function (e) {
    var box = e.target === grip ? gripFor : movable(e.target);
    over = box;
    if (box && box.getAttribute('data-o')) showGrip(box);
    else if (gripFor) hideGrip();
  });
  document.addEventListener('focusin', function (e) {
    var box = movable(e.target);
    if (box && box.getAttribute('data-o')) showGrip(box);
  });
  document.addEventListener('focusout', function () {
    if (gripFor) hideGrip();
  });
  /* a drag begins on the bar, or on a picture of the page; it is a move
   * only once the pointer went 3 pixels - less is a click, which chooses a
   * picture. The default of a press on a picture is kept: it takes the
   * focus from an outline, so that Delete takes the picture away, not the
   * outline's text. While it lasts, nothing of the page is selected
   * (body.moving). */
  function dragStart(e, box) {
    var ev = e.touches ? e.touches[0] : e;
    if (!box || (e.button !== undefined && e.button !== 0)) return;
    drag = { box: box, was: placeOfBox(box), x: ev.clientX, y: ev.clientY, moved: false };
  }
  /* the element follows the pointer; a page that would scroll under a
   * finger does not while it drags */
  function dragMove(e) {
    var ev = e.touches ? e.touches[0] : e, dx, dy, at;
    if (!drag) return;
    e.preventDefault();
    dx = ev.clientX - drag.x;
    dy = ev.clientY - drag.y;
    if (!drag.moved && Math.abs(dx) + Math.abs(dy) < 3) return;
    if (!drag.moved) {
      drag.moved = true;
      body.className += ' moving';
      drag.box.className += ' moving';
    }
    at = { x: Math.max(0, drag.was.x + dx), y: Math.max(0, drag.was.y + dy) };
    setPlace(drag.box, at);
    if (gripFor === drag.box) {
      grip.style.marginTop = Math.max(0, at.y - 10) + 'px';
      grip.style.marginLeft = at.x + 'px';
    }
  }
  /* box where it is now, if not where it was (was), queued for the
   * section: true if it was (flush sends the outlines' texts first, then
   * the moves, one by one) - for a drag here and for what the Draw tab
   * moves (Lasso Select, Insert Space) */
  function queueMove(box, was) {
    var at = placeOfBox(box), g;
    if (at.x === was.x && at.y === was.y) return false;
    g = pageKey(elOf(box, function (a) { return a.nodeName === 'ARTICLE'; }));
    moves.push({ box: box, was: was, gone: false,
                 text: 'move ' + g + ' ' + (box.getAttribute('data-o') || box.getAttribute('data-p')) + ' ' +
                       (at.x / HALF_INCH).toFixed(2) + ' ' + (at.y / HALF_INCH).toFixed(2) + '\n' });
    return true;
  }
  /* let go: where it is goes to the section */
  function dragEnd() {
    var d = drag;
    drag = null;
    /* the bar pressed and let go where it was: a click, which chooses its
     * outline (pick) - as a click on the bar of a container does in
     * OneNote */
    if (d && !d.moved && d.box.getAttribute('data-o')) pick(d.box);
    if (!d || !d.moved) return;
    body.className = body.className.replace(/ moving\b/g, '');
    d.box.className = d.box.className.replace(/ moving\b/g, '');
    if (queueMove(d.box, d.was)) flush();
  }
  /* a move or a removal (the Draw tab's Delete) sent: a box moved goes
   * back where it was if it was not saved; one taken away goes once it
   * is, and is shown again if not */
  function sendMove(m) {
    sendChange(m.text, function (ok) {
      if (m.gone && ok && m.box.parentNode) m.box.parentNode.removeChild(m.box);
      if (m.gone && !ok) m.box.style.display = '';
      if (!m.gone && !ok) setPlace(m.box, m.was);
      if (gripFor === m.box && !m.gone) showGrip(m.box);
      flush();
    });
  }
  grip.addEventListener('mousedown', function (e) { dragStart(e, gripFor); e.preventDefault(); });
  grip.addEventListener('touchstart', function (e) { dragStart(e, gripFor); e.preventDefault(); }, { passive: false });
  document.addEventListener('mousedown', function (e) {
    var box = movable(e.target);
    if (box && box.getAttribute('data-p')) dragStart(e, box);
  });
  document.addEventListener('touchstart', function (e) {
    var box = movable(e.target);
    if (box && box.getAttribute('data-p')) dragStart(e, box);
  }, { passive: false });
  document.addEventListener('mousemove', dragMove);
  document.addEventListener('touchmove', dragMove, { passive: false });
  document.addEventListener('mouseup', dragEnd);
  document.addEventListener('touchend', dragEnd);
  /* a picture of the page is never dragged as a file: dropped on the page,
   * it would be inserted a second time */
  document.addEventListener('dragstart', function (e) {
    var box = movable(e.target);
    if (box && box.getAttribute('data-p')) e.preventDefault();
  });

  /* ---- an element chosen, and Delete ---------------------------------- */
  /* As in OneNote with Type (the Draw tab's Type, or no tool of it): a
   * click on a picture chooses it - one on the page (data-p) or one in an
   * outline of the page (a "pic" paragraph: onehtml.c, items) -, a click
   * on the bar above an outline the whole outline (dragEnd). What is
   * chosen is framed; Delete or Backspace takes it away, and so does the
   * Draw tab's Delete (inkDelete); Escape, a click elsewhere on the page,
   * or a tool of the Draw tab lets go of it. An outline or a picture of
   * the page goes as a removal (boxesGone), a picture in an outline as a
   * change of the outline without it (deletePicked). A table is taken
   * away as its cells are selected whole (tablesGone). Ink is chosen with
   * Lasso Select, which has its own Delete. */
  var picked = null;
  /* what a click on node chooses: a picture of the page; a picture of an
   * outline the editing page rewrites (data-o, prepared) - not a new one
   * still on its way (data-np: it has no identity to keep or drop yet) -;
   * nothing on a page that cannot be changed (no page key: movable), nor
   * while a tool of the Draw tab is chosen (its pad takes the pointer) */
  function pickable(node) {
    var box = inkState.tool ? null : movable(node), p = null;
    if (box && !box.getAttribute('data-p') && box.getAttribute('contenteditable') === 'true') {
      p = elOf(node, function (a) { return a.nodeName === 'P' && /(^| )pic\b/.test(a.className); });
      p = p && box.contains(p) && p.getAttribute('data-c') !== null ? p : null;
    }
    return box && box.getAttribute('data-p') ? box : p;
  }
  /* x chosen (null: nothing): framed, the cursor taken out of the text -
   * the keys are for what is chosen now, not for the outline the cursor
   * was in (its change goes as the outline is left) -, the Draw tab's
   * Delete offered */
  function pick(x) {
    var a = document.activeElement, sel = window.getSelection && window.getSelection();
    if (picked && picked !== x) picked.className = picked.className.replace(/ picked\b/g, '');
    picked = x || null;
    if (picked && !/ picked\b/.test(picked.className)) picked.className += ' picked';
    if (picked && a && a !== body && editableOf(a) && a.blur) a.blur();
    if (picked && sel) sel.removeAllRanges();
    inkEditUi();
  }
  /* what is chosen taken away. A picture of an outline: out of its
   * paragraphs - the cell it was in keeps an empty paragraph, as OneNote
   * leaves one -, the outline's change sent as for any change of its text
   * (touched; an outline left with nothing goes as a whole: flush), the
   * cursor where the picture was. Taken out here rather than by the
   * browser's Delete, which may join the paragraphs on either side of it
   * into one */
  function deletePicked() {
    var x = picked, box = null, parent, next = null, prev = null;
    pick(null);
    if (x && /(^| )el\b/.test(x.className)) {
      boxesGone([x]);
    } else if (x && x.parentNode) {
      box = elOf(x, function (a) { return a.className.indexOf && /(^| )el\b/.test(a.className); });
      parent = x.parentNode;
      next = textBlockFrom(x.nextSibling, 'nextSibling');
      prev = next ? null : textBlockFrom(x.previousSibling, 'previousSibling');
      parent.removeChild(x);
      if (parent.nodeName === 'TD' && !paras(parent).length) {
        next = emptyPara();
        parent.appendChild(next);
      }
      touched(box);
      if (next || prev) {
        box.focus();
        caretAt(next || prev, !next);
      }
    }
  }
  /* the first paragraph of text from n on, going by way (nextSibling or
   * previousSibling): where the cursor may stand - not a picture, not a
   * table */
  function textBlockFrom(n, way) {
    var c = n;
    while (c && !(c.nodeType === 1 && (c.nodeName === 'P' || c.nodeName === 'DIV') && !isPic(c))) c = c[way];
    return c;
  }
  /* the cursor at the start of el, or at its end */
  function caretAt(el, atEnd) {
    var r = document.createRange(), sel = window.getSelection();
    r.selectNodeContents(el);
    r.collapse(!atEnd);
    sel.removeAllRanges();
    sel.addRange(r);
  }
  /* a press on a picture of an outline neither puts the cursor beside it
   * nor drags it as a file (dropped, the browser would move the <img> out
   * of its paragraph): the click chooses it */
  document.addEventListener('mousedown', function (e) {
    var x = pickable(e.target);
    if (x && x.nodeName === 'P') e.preventDefault();
  });
  /* a link of a page (onehtml.c, link_open: data-f) with an address the
   * browser may open (href) opens at a click in a page of its own, as
   * OneNote opens one - not while text is being chosen, nor with a tool of
   * the Draw tab; the cursor goes into its text with the arrow keys, as in
   * OneNote. The page learns neither where it was opened from nor the
   * view's address, which names its session (noopener, noreferrer). Only
   * such a link: the tabs and the page list are links too, which go to a
   * section or a page in this tab (1.0.1570 opened them in a new one) */
  document.addEventListener('click', function (e) {
    var a = elOf(e.target, function (x) { return x.nodeName === 'A' && x.getAttribute('data-f') !== null; });
    var sel = window.getSelection();
    if (a && a.getAttribute('href') && !inkState.tool && (!sel || sel.isCollapsed)) {
      e.preventDefault();
      window.open(a.href, '_blank', 'noopener,noreferrer');
    }
  });
  /* a click on the page chooses what it is on, or nothing; not one on the
   * ribbon (its Delete takes away what is chosen), nor on the bar, which
   * chooses as it is let go (dragEnd) */
  document.addEventListener('click', function (e) {
    if (e.target !== grip && !rib.contains(e.target)) pick(pickable(e.target));
  });
  document.addEventListener('keydown', function (e) {
    if (typedIn(e)) {
      /* a key typed into the search box is the box's */
    } else if (picked && !inkState.tool && !editableOf(document.activeElement) &&
               (e.keyCode === 46 || e.keyCode === 8)) {
      e.preventDefault();
      deletePicked();
    } else if (picked && !inkState.tool && e.keyCode === 27) {
      pick(null);
    }
  });
  /* tables whose cells the selection r holds whole, in the outline box -
   * not one in another such table, which goes with it. Whole: from before
   * the first cell's first character (or empty paragraph) to past the
   * last cell's last one, where the browser's selection may stand at the
   * text's own first and last place rather than at the cell's edge */
  function tablesIn(box, r) {
    var ts = box.getElementsByTagName('table'), whole = [], out = [], k, j, inner;
    for (k = 0; k < ts.length; k++) if (cellsOf(ts[k]).length && holds(r, ts[k])) whole.push(ts[k]);
    for (k = 0; k < whole.length; k++) {
      inner = false;
      for (j = 0; j < whole.length; j++) inner = inner || (j !== k && whole[j].contains(whole[k]));
      if (!inner) out.push(whole[k]);
    }
    return out;
  }
  function holds(r, t) {
    var cs = cellsOf(t), a = document.createRange(), z = document.createRange(), f = cs[0], l = cs[cs.length - 1];
    while (f.firstChild) f = f.firstChild;
    while (l.lastChild) l = l.lastChild;
    a.setStart(f, 0);
    z.setStart(l, l.nodeType === 3 ? l.length : 0);
    return r.compareBoundaryPoints(Range.START_TO_START, a) <= 0 && r.compareBoundaryPoints(Range.END_TO_END, z) >= 0;
  }
  /* Delete or Backspace with a table's cells selected whole: the table
   * taken away, as OneNote takes away a table selected whole - the
   * browser would only empty its cells -, then what else is selected,
   * around it, as the browser deletes text (its paragraphs joined); a
   * table that stood alone in a cell leaves an empty paragraph there. The
   * outline's change goes as for any change of its text, without the
   * table (describeParas). Where the selection was the tables alone, the
   * cursor goes where the first one was, into the paragraph after it (or
   * before it): left between the outline's paragraphs, what is typed
   * next would stand outside any of them */
  function tablesGone(box, ts) {
    var k, parent, sel, next = textBlockFrom(ts[0].nextSibling, 'nextSibling');
    var prev = next ? null : textBlockFrom(ts[0].previousSibling, 'previousSibling');
    for (k = 0; k < ts.length; k++) {
      parent = ts[k].parentNode;
      parent.removeChild(ts[k]);
      if (parent.nodeName === 'TD' && !paras(parent).length) {
        next = emptyPara();
        parent.appendChild(next);
      }
    }
    sel = window.getSelection();
    if (sel && sel.rangeCount && !sel.isCollapsed) document.execCommand('delete', false, null);
    else if (next || prev) caretAt(next || prev, !next);
    touched(box);
  }

  /* ---- Search this page ------------------------------------------------ */
  /* As OneNote's search on the page (Ctrl+F; Microsoft's "Find text in
   * notes in OneNote for the web"): what is typed into the box above the
   * page list (app.c, onenote_document: "Search this page") is looked for
   * in the page shown - its title, outlines and tables -, every place it
   * is found marked and the first one shown; Enter, F3 or the magnifier
   * goes to the next, Shift+Enter or Shift+F3 to the one before, the box
   * saying which of how many; Escape empties it. What is typed is looked
   * for as it stands, as one - "Line 7" finds "Line 7", not every "Line"
   * and every "7" (words looked for each by themselves marked a page
   * full of places no one asked for) -, not minding case, inside a longer
   * word too, a space in it matching any space of the text (a no-break
   * space as well); quotes around it are left out.
   * The marks lie over the text, in a layer of their own on the page's
   * canvas (findDraw), never in it: the text of an outline is what goes
   * to the server when it changes (describeParas), and a search must not
   * add a single element to it. They are made again when the page changes
   * under them - text typed, an outline moved or taken away, another page
   * shown, the window resized -, the place shown kept where it can be. */
  var findBox = document.getElementById('onefind'), findCnt = document.getElementById('onefindn');
  var findHits = [], findMarks = [], findAt = -1, findLayer = null, findTimer = null, findObs = null, findPage = null;
  var findNew = false;
  /* the page shown: the one the address names, else the first one the
   * section shows (as the style sheet chooses it: .page:target) */
  function findShown() {
    var ps = document.querySelectorAll('.page'), k, out = null;
    for (k = 0; k < ps.length && !out; k++) if (ps[k].offsetWidth > 0 || ps[k].offsetHeight > 0) out = ps[k];
    return out;
  }
  /* s in lower case, character by character, every space (a tab, a
   * no-break space) a plain one - a character whose lower case is longer
   * (as "\u0130" is) kept as it is, so that a place in the lower case text
   * is the same place in the text */
  function lowerOf(s) {
    var out = '', k, c;
    for (k = 0; k < s.length; k++) {
      c = /\s/.test(s.charAt(k)) ? ' ' : s.charAt(k).toLowerCase();
      out += c.length === 1 ? c : s.charAt(k);
    }
    return out;
  }
  /* what is looked for: the text typed as one, in lower case, its spaces
   * at either end and quotes around it left out, a run of spaces in it
   * one; none for a box without text */
  function findTerms(q) {
    var t = lowerOf(q).replace(/ +/g, ' ').replace(/^ | $/g, '');
    t = t.length > 1 && t.charAt(0) === '"' && t.charAt(t.length - 1) === '"' ? t.slice(1, -1) : t;
    return t.length ? [t] : [];
  }
  /* the paragraph a text belongs to: what is found stays within one */
  function findBlockOf(n) {
    return elOf(n.parentNode, function (a) { return /^(P|DIV|TD|TH|LI|H[1-6])$/.test(a.nodeName); });
  }
  /* the place x of a paragraph's text g (its text nodes, where each
   * begins) as a node and an offset in it: a start in the node it begins,
   * an end in the node it ends */
  function findPoint(g, x, end) {
    var j = 0;
    while (j + 1 < g.nodes.length && (end ? g.at[j + 1] < x : g.at[j + 1] <= x)) j++;
    return { n: g.nodes[j], o: x - g.at[j] };
  }
  /* each place of the terms in the paragraph's text g, in its order, one
   * that overlaps the one before it left out ("aa" found in "aaa" once,
   * as a reader counts it), as a range of the page */
  function findIn(g, terms, hits) {
    var low = lowerOf(g.text), found = [], k, i, t, end = -1, a, z, r;
    for (k = 0; k < terms.length; k++) {
      t = terms[k];
      for (i = low.indexOf(t); i >= 0; i = low.indexOf(t, i + t.length)) found.push([i, i + t.length]);
    }
    found.sort(function (x, y) { return x[0] - y[0]; });
    for (k = 0; k < found.length; k++) {
      if (found[k][0] >= end) {
        a = findPoint(g, found[k][0], false);
        z = findPoint(g, found[k][1], true);
        r = document.createRange();
        r.setStart(a.n, a.o);
        r.setEnd(z.n, z.o);
        hits.push(r);
        end = found[k][1];
      }
    }
  }
  /* the search made on the page shown: its places found (findHits), the
   * one shown kept by its number where it can be (keep) or the first, its
   * marks drawn; show: the place shown brought into view */
  function findRun(keep, show) {
    var pg = findShown(), terms = findTerms(findBox.value), hits = [], groups = [], g = null, w, n, blk, k;
    if (findTimer) {
      clearTimeout(findTimer);
      findTimer = null;
    }
    findNew = false;
    if (pg && terms.length) {
      w = document.createTreeWalker(pg, NodeFilter.SHOW_TEXT, null, false);
      for (n = w.nextNode(); n; n = w.nextNode()) {
        blk = findBlockOf(n);
        if (!g || g.blk !== blk) {
          g = { blk: blk, nodes: [], at: [], text: '' };
          groups.push(g);
        }
        g.nodes.push(n);
        g.at.push(g.text.length);
        g.text += n.nodeValue;
      }
      for (k = 0; k < groups.length; k++) findIn(groups[k], terms, hits);
    }
    /* what is not shown - an outline hidden as it is taken away - is not
     * found */
    findHits = [];
    for (k = 0; k < hits.length; k++) if (hits[k].getClientRects().length) findHits.push(hits[k]);
    findAt = !findHits.length ? -1 : keep && findAt >= 0 ? Math.min(findAt, findHits.length - 1) : 0;
    findWatch(pg);
    findDraw();
    findSay();
    if (show) findShow();
  }
  /* the marks: a layer over the page's canvas, a box over each line of
   * each place found (pointer-events none: the page under it takes the
   * pointer), the place shown in a colour of its own */
  function findDraw() {
    var pg = findShown(), cv = pg ? pg.querySelector('.cv') : null, base, k, j, rs, r, i, list;
    if (findLayer && findLayer.parentNode) findLayer.parentNode.removeChild(findLayer);
    findLayer = null;
    findMarks = [];
    if (cv && findHits.length) {
      findLayer = document.createElement('div');
      findLayer.className = 'findhl';
      findLayer.setAttribute('aria-hidden', 'true');
      base = cv.getBoundingClientRect();
      for (k = 0; k < findHits.length; k++) {
        list = [];
        rs = findHits[k].getClientRects();
        for (j = 0; j < rs.length; j++) {
          r = rs[j];
          i = document.createElement('i');
          i.style.left = (r.left - base.left - cv.clientLeft) + 'px';
          i.style.top = (r.top - base.top - cv.clientTop) + 'px';
          i.style.width = r.width + 'px';
          i.style.height = r.height + 'px';
          if (k === findAt) i.className = 'cur';
          findLayer.appendChild(i);
          list.push(i);
        }
        findMarks.push(list);
      }
      /* first among the canvas's children: its last is the Draw tab's pad
       * while a tool is chosen (inkPadOf), and the layer lies over the
       * page by its z-index wherever it is written */
      cv.insertBefore(findLayer, cv.firstChild);
    }
  }
  /* which of how many, or that nothing was found; nothing with the box
   * empty */
  function findSay() {
    var q = findTerms(findBox.value).length;
    findCnt.textContent = !q ? '' : findHits.length ? T('js.one.findof').replace('{1}', String(findAt + 1))
                                                        .replace('{2}', String(findHits.length))
                                                    : T('js.one.findnone');
  }
  /* the place shown brought into view, in the middle where the page can */
  function findShow() {
    var m = findAt >= 0 && findMarks[findAt] ? findMarks[findAt][0] : null;
    if (m) {
      try { m.scrollIntoView({ block: 'center', inline: 'nearest' }); } catch (e) { m.scrollIntoView(true); }
    }
  }
  /* the next place found (step 1) or the one before (-1), round. Asked
   * before the search of a text just typed has run, it runs now and shows
   * the first place (findNew); before a search made again as the page
   * changed, that one runs and the step is taken from where it keeps */
  function findGo(step) {
    var k, fresh = !!findTimer && findNew;
    if (findTimer) findRun(!fresh, fresh);
    if (!fresh && findHits.length) {
      for (k = 0; findMarks[findAt] && k < findMarks[findAt].length; k++) findMarks[findAt][k].className = '';
      findAt = (findAt + step + findHits.length) % findHits.length;
      for (k = 0; findMarks[findAt] && k < findMarks[findAt].length; k++) findMarks[findAt][k].className = 'cur';
      findSay();
      findShow();
    }
  }
  /* the search made again a moment after the page changed under it, the
   * place shown kept; the page's own changes are watched, not the marks'
   * layer, which the search itself puts on and takes away */
  function findSoon(keep, show) {
    if (findTimer) clearTimeout(findTimer);
    findNew = findNew || !keep;
    findTimer = setTimeout(function () { findRun(keep && !findNew, show || findNew); }, keep ? 300 : 150);
  }
  function findOurs(m) {
    var k, ours = m.target === findLayer || (findLayer && findLayer.contains(m.target));
    for (k = 0; !ours && m.addedNodes && k < m.addedNodes.length; k++) ours = m.addedNodes[k] === findLayer;
    for (k = 0; !ours && m.removedNodes && k < m.removedNodes.length; k++)
      ours = m.removedNodes[k].className === 'findhl';
    return ours;
  }
  function findWatch(pg) {
    var want = findTerms(findBox.value).length && pg ? pg : null;
    if (findObs && findPage !== want) {
      findObs.disconnect();
      findPage = null;
    }
    if (want && findPage !== want && window.MutationObserver) {
      if (!findObs) {
        findObs = new MutationObserver(function (ms) {
          var k, any = false;
          for (k = 0; k < ms.length; k++) any = any || !findOurs(ms[k]);
          if (any) findSoon(true, false);
        });
      }
      findObs.observe(want, { childList: true, characterData: true, subtree: true, attributes: true,
                              attributeFilter: ['style'] });
      findPage = want;
    }
  }
  if (findBox && findCnt) {
    findBox.addEventListener('input', function () { findSoon(false, true); });
    findBox.addEventListener('keydown', function (e) {
      if (e.keyCode === 13) {
        e.preventDefault();
        findGo(e.shiftKey ? -1 : 1);
      } else if (e.keyCode === 27) {
        e.preventDefault();
        findBox.value = '';
        findRun(false, false);
        findBox.blur();
      }
    });
    findBox.parentNode.querySelector('.mag').addEventListener('click', function () {
      if (findTerms(findBox.value).length) findGo(1);
      else findBox.focus();
    });
    /* Ctrl+F as in OneNote: to the box, its text chosen to be typed over;
     * F3 the next place, Shift+F3 the one before */
    document.addEventListener('keydown', function (e) {
      if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey && (e.keyCode === 70 || e.key === 'f' || e.key === 'F')) {
        e.preventDefault();
        findBox.focus();
        findBox.select();
      } else if (e.keyCode === 114 && findHits.length) {
        e.preventDefault();
        findGo(e.shiftKey ? -1 : 1);
      }
    });
    window.addEventListener('hashchange', function () { if (findTerms(findBox.value).length) findSoon(false, true); });
    window.addEventListener('resize', function () { if (findTerms(findBox.value).length) findSoon(true, false); });
  }

  /* ---- saving now: Save, File, Save, Ctrl+S ---------------------------- */
  /* What is not sent yet goes at once, and where the cursor is stays: the
   * run the cursor is in, as if it were left (onLeave); the outlines
   * changed, their timer cut short, then the moves (flush); and what did
   * not save before - an outline or a run marked unsaved - is sent again.
   * A new outline is saved when it is left, and then the page is read
   * again, so Save leaves it. With nothing to send and nothing under way,
   * the page says that every change is saved. */
  function saveNow() {
    var a = document.activeElement, k, bs;
    if (a && a.className && / newbox\b/.test(' ' + a.className) && a.getAttribute('contenteditable') === 'true') {
      a.blur();
      return;
    }
    if (a && a.getAttribute && a.getAttribute('data-k') && a.getAttribute('contenteditable') === 'true') {
      onLeave.call(a);
    }
    bs = document.querySelectorAll('.el[data-o].unsaved');
    for (k = 0; k < bs.length; k++) if (dirty.indexOf(bs[k]) < 0) dirty.push(bs[k]);
    for (k = 0; k < runs.length; k++)
      if (/(^| )unsaved\b/.test(runs[k].className) && runs[k] !== a) onLeave.call(runs[k]);
    /* the ink: what waits goes now, what could not be saved again */
    inkResend();
    if (inkTimer) {
      clearTimeout(inkTimer);
      inkTimer = null;
    }
    if (dirty.length || moves.length || inkQ.length) flush();
    if (!outlinesPending() && !busy && !queue.length) say(T('js.one.allsaved'), false);
  }
  document.addEventListener('keydown', function (e) {
    if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey && (e.keyCode === 83 || e.key === 's' || e.key === 'S')) {
      e.preventDefault();
      saveNow();
    }
  });

  /* leaving the page with a change not yet saved: the browser asks */
  window.addEventListener('beforeunload', function (e) {
    var k;
    if (outlinesPending()) {
      e.preventDefault();
      e.returnValue = '';
      return '';
    }
    for (k = 0; k < runs.length; k++)
      if (typeof runs[k].oneSaved === 'string' && textOf(runs[k]) !== runs[k].oneSaved) {
        e.preventDefault();
        e.returnValue = '';
        return '';
      }
  });
})();
