/*
 * Copyright (C) Bruli, 2026
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * onenote.js - the script of the OneNote view's section pages where the
 * view edits (app.c, onenote_document; README, "The OneNote view"). A test
 * version: the text of the paragraphs and titles the page marks can be
 * changed, and a change is saved when the paragraph is left - into the
 * section on the host (POST onesave: app.c, h_onenote_save, which hands it
 * to the worker's writer, lokworker.c, run_onesave).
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
  function say(text, bad) {
    stat.textContent = text;
    stat.className = bad ? 'stat bad' : 'stat';
  }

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
        say(T(WHY[a && a.why] || WHY.failed), true);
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
        say(T(NEWWHY[a && a.why] || NEWWHY.failed), true);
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
        say(T(PAGEWHY[a && a.why] || PAGEWHY.failed), true);
      }
    };
    x.send('s=' + SEC + '&name=' + encodeURIComponent(title));
  }
  if (addPage) addPage.addEventListener('click', function () { nameBox(addPage, T('js.one.newpage'), makePage); });

  /* leaving the page with a change not yet saved: the browser asks */
  window.addEventListener('beforeunload', function (e) {
    var k;
    for (k = 0; k < runs.length; k++)
      if (typeof runs[k].oneSaved === 'string' && textOf(runs[k]) !== runs[k].oneSaved) {
        e.preventDefault();
        e.returnValue = '';
        return '';
      }
  });
})();
