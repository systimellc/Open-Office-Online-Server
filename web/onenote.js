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
 * as it is. A changed paragraph that had an identity names it too ("was"):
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
    authors: 'M5 7a3 3 0 106 0 3 3 0 10-6 0M2 17c0-3 3-5 6-5s6 2 6 5M16 4v13'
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
  function buildInsert(b) {
    var g = group(b, 'js.one.rib.gins');
    button(g, 'js.one.rib.table', 'table', true, null, true);
    button(g, 'js.one.rib.picture', 'picture', true, choosePicture, true);
    button(g, 'js.one.rib.link', 'link', true, null, true);
  }
  function buildDraw(b) {
    var g = group(b, 'js.one.rib.gdraw');
    button(g, 'js.one.rib.pen', 'pen', true, null, true);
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
    var r = savedRange, out = [], box, ps, k;
    if (!r) return out;
    box = elOf(r.startContainer, function (a) { return /(^| )el\b/.test(a.className); });
    if (!box || box.getAttribute('contenteditable') !== 'true') return out;
    ps = paras(box);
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
  function paras(box) {
    var out = [], c;
    for (c = box.firstChild; c; c = c.nextSibling)
      if (c.nodeType === 1 && (c.nodeName === 'P' || c.nodeName === 'DIV' || c.nodeName === 'IMG')) out.push(c);
    return out;
  }
  function paraOf(el) {
    return elOf(el, function (a) {
      return (a.nodeName === 'P' || a.nodeName === 'DIV') && a.parentNode && /(^| )el\b/.test(a.parentNode.className);
    });
  }
  function boxOfPara(p) { return p ? p.parentNode : null; }
  function levelOf(p) {
    var l = parseInt(p.getAttribute('data-l') || '1', 10);
    return l >= 1 && l <= 9 ? l : 1;
  }
  /* each paragraph's level kept from one deeper than the one before it,
   * its indent, and the markers of its list: a number counts on while the
   * items of a number list follow each other at one level */
  function renumber(box) {
    var ps = paras(box), count = [], prev = 0, k, l, li;
    if (!box) return;
    for (k = 0; k < ps.length; k++) {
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
  function lookOf(el, p) {
    var f = { flags: 0, size: 0, colour: '-', highlight: '-', font: '-' }, a, cs, pcs, d, v, raised = false;
    if (!p) return f;
    cs = window.getComputedStyle(el);
    pcs = window.getComputedStyle(p);
    if (parseInt(cs.fontWeight, 10) >= 600 && parseInt(pcs.fontWeight, 10) < 600) f.flags |= 1;
    if (cs.fontStyle === 'italic' && pcs.fontStyle !== 'italic') f.flags |= 2;
    for (a = el; a && a !== p; a = a.parentNode) {
      d = window.getComputedStyle(a);
      v = String(d.textDecorationLine || d.textDecoration || '');
      if (/underline/.test(v) || a.nodeName === 'U') f.flags |= 4;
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
    if (hex(cs.color) && hex(cs.color) !== hex(pcs.color)) f.colour = hex(cs.color);
    return f;
  }
  function fmtLine(f) {
    return 'fmt ' + f.flags + ' ' + f.size + ' ' + f.colour + ' ' + f.highlight + ' ' + f.font;
  }
  /* a paragraph's runs: its text nodes, a <br> as a vertical tab, each
   * with its look; runs of one look joined; blanks and line breaks at the
   * end left out, as the view leaves them out (onehtml.c, shown_len) */
  function runsOf(p) {
    var out = [];
    (function walk(n) {
      var c, t, f, last;
      for (c = n.firstChild; c; c = c.nextSibling) {
        if (c.nodeType === 3 || (c.nodeType === 1 && c.nodeName === 'BR')) {
          t = c.nodeType === 3 ? String(c.nodeValue).replace(/[\r\n]+/g, ' ') : '\u000b';
          if (!t) continue;
          f = fmtLine(lookOf(c.nodeType === 3 ? c.parentNode : n, p));
          last = out[out.length - 1];
          if (last && last.f === f) last.t += t;
          else out.push({ f: f, t: t });
        } else if (c.nodeType === 1) {
          walk(c);
        }
      }
    })(p);
    while (out.length) {
      var l = out[out.length - 1];
      l.t = l.t.replace(/[ \t\u000b]+$/, '');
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
    var ps = paras(box), k, prev = null, name;
    for (k = 0; k < ps.length; k++) {
      if (ps[k].nodeName === 'P' && ps[k].getAttribute('data-ac') !== null) {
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
  function outlinesPending() { return dirty.length > 0 || moves.length > 0 || sending; }
  function prepare(box) {
    var ps = paras(box), k;
    box.setAttribute('contenteditable', 'true');
    box.setAttribute('spellcheck', 'true');
    for (k = 0; k < ps.length; k++) {
      if (ps[k].nodeName === 'IMG') ps[k].setAttribute('contenteditable', 'false');
      else if (ps[k].getAttribute('data-k')) ps[k].oneShown = contentOf(ps[k]);
    }
    box.addEventListener('input', function () { touched(box); });
    box.addEventListener('focusout', function () { if (dirty.indexOf(box) >= 0) flush(); });
    box.addEventListener('keydown', function (e) {
      /* Tab a level in, Shift+Tab a level out, as in OneNote */
      if (e.keyCode === 9) {
        e.preventDefault();
        var sel = window.getSelection();
        if (sel && sel.rangeCount) savedRange = sel.getRangeAt(0).cloneRange();
        setLevel(e.shiftKey ? -1 : 1);
      }
    });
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
      if (c.nodeType === 1 && (c.nodeName === 'P' || c.nodeName === 'DIV' || c.nodeName === 'IMG')) {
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
    var ps, fmts = [], plines = [], kept = {}, k, j, p, r, head, key, li, idx;
    sent = sent || [];
    normalize(box);
    ps = paras(box);
    renumber(box);
    for (k = 0; k < ps.length; k++) {
      p = ps[k];
      li = p.getAttribute('data-li') === 'b' ? 1 : p.getAttribute('data-li') === 'n' ? 2 : 0;
      head = 'para ' + levelOf(p) + ' ' + (parseInt(p.getAttribute('data-s') || '0', 10) || 0) + ' ' + li;
      key = p.getAttribute(p.nodeName === 'IMG' ? 'data-c' : 'data-k');
      if (p.nodeName === 'IMG') {
        if (!key) continue;
        sent.push({ p: p, c: null });
        plines.push('para ' + levelOf(p) + ' 0 0 ' + key);
        continue;
      }
      sent.push({ p: p, c: contentOf(p) });
      if (key && !kept[key] && typeof p.oneShown === 'string' && contentOf(p) === p.oneShown) {
        kept[key] = 1;
        plines.push(head + ' ' + key);
        continue;
      }
      used.push(p);
      /* changed: the identity it was shown with says which paragraph it
       * was - also for the second half of a paragraph split in two, which
       * the browser gives the first half's attributes */
      plines.push(key ? head + ' was ' + key : head);
      r = runsOf(p);
      for (j = 0; j < r.length; j++) {
        idx = fmts.indexOf(r[j].f);
        if (idx < 0) { fmts.push(r[j].f); idx = fmts.length - 1; }
        plines.push('run ' + idx + ' ' + r[j].t);
      }
    }
    return lines.concat(fmts, plines).join('\n') + '\n';
  }
  function blank(box) {
    var ps, k;
    normalize(box);
    ps = paras(box);
    for (k = 0; k < ps.length; k++) if (ps[k].nodeName === 'IMG' || runsOf(ps[k]).length) return false;
    return true;
  }
  /* the identities the server answered a change with (app.c,
   * onechange_answer: one per paragraph line, in their order) taken as the
   * paragraphs' own: a text paragraph gets its data-k, and what it held as
   * it was sent as what the section has under it - not what it holds now:
   * text typed while the change was on its way is then still a change, and
   * goes with the next one (the typing marked the outline again). A
   * picture keeps its own (the server hands it back unchanged). false -
   * nothing taken - where the answer has none or not as many as lines went:
   * the caller then treats what went as new text as new. */
  function applyKeys(a, sent) {
    var keys = a && a.keys, k, ok;
    ok = Object.prototype.toString.call(keys) === '[object Array]' && keys.length === sent.length;
    for (k = 0; ok && k < keys.length; k++) ok = typeof keys[k] === 'string' && /^[0-9a-f]{32}\.[0-9]{1,10}$/.test(keys[k]);
    for (k = 0; ok && k < sent.length; k++) {
      if (sent[k].c === null) continue;
      sent[k].p.setAttribute('data-k', keys[k]);
      sent[k].p.oneShown = sent[k].c;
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
    var box = document.createElement('div'), lines = String(text || '').split('\n'), k, p, g;
    box.className = 'el newbox';
    box.style.margin = at.y + 'px 0 0 ' + at.x + 'px';
    box.style.width = (12 * HALF_INCH) + 'px';
    box.setAttribute('contenteditable', 'true');
    box.setAttribute('spellcheck', 'true');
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
    g = pageKey(elOf(cv, function (a) { return a.nodeName === 'ARTICLE'; }));
    function send() {
      var used = [];
      if (blank(box)) {
        if (box.parentNode) box.parentNode.removeChild(box);
        return;
      }
      box.removeAttribute('contenteditable');
      sendChange(describeParas(box, ['outline ' + g + ' new ' + at.hx + ' ' + at.hy + ' 12'], used),
                 function (ok) { if (!ok) box.className += ' unsaved'; }, true);
    }
    if (text) {
      send();
    } else {
      box.addEventListener('focusout', function () { setTimeout(send, 0); });
      box.focus();
    }
    return box;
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
    if (!cv || !f) return;
    if (!/^image\/(png|jpeg)$/.test(f.type)) { say(T('js.one.pickind'), true); return; }
    /* below what the page has, at the left of its text */
    addPicture(cv, { x: HALF_INCH, y: cv.scrollHeight + 12, hx: '1.00', hy: ((cv.scrollHeight + 12) / HALF_INCH).toFixed(2) }, f);
  });
  /* a picture: its bytes and its size read, a web version made where it is
   * larger than 1024 pixels, both uploaded in parts, then the change sent;
   * the page is read again with it */
  function addPicture(cv, at, file) {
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
          sendChange('picture ' + g + ' ' + at.hx + ' ' + at.hy + ' ' + hi(sw) + ' ' + hi(sh) + ' ' + hi(w) + ' ' +
                     hi(h) + ' ' + ext + ' ' + orig.length + '\n', function () {}, true);
        });
      };
      img.onerror = function () { say(T('js.one.pickind'), true); };
      img.src = url;
    };
    rd.readAsDataURL(file);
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
  /* a picture on the page: chosen by a click, taken away with Delete */
  var picked = null;
  document.addEventListener('click', function (e) {
    var box = elOf(e.target, function (a) { return a.className.indexOf && /(^| )el\b/.test(a.className) &&
                                                      a.getAttribute('data-p'); });
    if (picked && picked !== box) picked.className = picked.className.replace(/ picked\b/g, '');
    picked = box;
    if (box && !/ picked\b/.test(box.className)) box.className += ' picked';
  });
  document.addEventListener('keydown', function (e) {
    var g;
    if (!picked || (e.keyCode !== 46 && e.keyCode !== 8) || editableOf(document.activeElement)) return;
    e.preventDefault();
    g = pageKey(elOf(picked, function (a) { return a.nodeName === 'ARTICLE'; }));
    if (g) sendChange('remove ' + g + ' ' + picked.getAttribute('data-p') + '\n', function () {}, true);
  });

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
  /* let go: where it is, if not where it was, is queued for the section
   * (flush sends the outlines' texts first, then the moves, one by one) */
  function dragEnd() {
    var d = drag, at, g;
    drag = null;
    if (!d || !d.moved) return;
    body.className = body.className.replace(/ moving\b/g, '');
    d.box.className = d.box.className.replace(/ moving\b/g, '');
    at = placeOfBox(d.box);
    if (at.x === d.was.x && at.y === d.was.y) return;
    g = pageKey(elOf(d.box, function (a) { return a.nodeName === 'ARTICLE'; }));
    moves.push({ box: d.box, was: d.was,
                 text: 'move ' + g + ' ' + (d.box.getAttribute('data-o') || d.box.getAttribute('data-p')) + ' ' +
                       (at.x / HALF_INCH).toFixed(2) + ' ' + (at.y / HALF_INCH).toFixed(2) + '\n' });
    flush();
  }
  function sendMove(m) {
    sendChange(m.text, function (ok) {
      if (!ok) setPlace(m.box, m.was);
      if (gripFor === m.box) showGrip(m.box);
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
    if (dirty.length || moves.length) flush();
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
