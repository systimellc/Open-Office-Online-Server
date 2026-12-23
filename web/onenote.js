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
 * One request of a kind at a time: a change made while one is under way
 * waits for it and goes with the next (send, for the paragraphs saved each
 * by itself; sendChange, for everything else). The two kinds may be under
 * way together: the server makes them one after the other (app.c,
 * h_onenote_save, h_onenote_change), and each names what it changes.
 * ECMAScript 5, like the other scripts of the server's pages, and ASCII
 * (tools/mk_web_assets.py).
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
 * the new page shown. A right click on a page of that column - or the menu
 * key - opens a menu, as Microsoft's Office Online Server has one there,
 * with what this server can do: New Page, and Delete for a page the view
 * marks as one that can be taken out of its section (data-x: onehtml.c);
 * Delete asks, and sends a change of its own (POST onechange, "unpage");
 * Increase Indent and Decrease Indent for a page the view marks as one
 * whose level may change that way (data-i, data-d), a change too
 * ("level");
 * Show Versions for a page that has earlier states in the section: they
 * are listed under it, and one is read from the server when it is chosen
 * (GET onever: app.c, h_onenote_version) and shown, read-only.
 *
 * The outlines. Where the view marks an outline as one the page may
 * rebuild (data-o: onehtml.c, outline_simple), the whole outline is edited
 * as OneNote Online edits it: new paragraphs (Enter), the look of runs,
 * paragraph styles, bullets, numbers and levels, through the ribbon above
 * the page (the tabs File, Home, Insert, Draw, View, Print, as OneNote
 * Online has them, without what this server cannot do: an option that does
 * nothing is left out, not shown grey). A change is sent a moment after the typing stops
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
  /* the page's body: its data attributes say which session and section
   * this is (app.c), its classes what the page is doing - inking, moving,
   * ribshut (the ribbon folded), noauthors, overtag */
  var body = document.body;
  var SID = body.getAttribute('data-sid'), SEC = body.getAttribute('data-sec');
  /* the line that says how the last save went (say, hint); it is moved
   * into the ribbon's tab row when that is built */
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
  /*
  * Function: T
  *
  * Description: The text of the page's language for key (the .lang files in lang,
  *              the keys that begin with js.one.); the key itself where the page
  *              was given no such text, so that what is missing shows by its
  *              name. A place in the text for a value ({1}) is filled by the
  *              caller.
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
  function T(key) { return typeof TEXTS[key] === 'string' ? TEXTS[key] : key; }
  /*
  * Function: named
  *
  * Description: The text of key (T) with name in its place for a value ({1}) -
  *              taken as it is: a name is a person's, a page's title or a
  *              section's, and may hold what String.replace would read as a
  *              pattern of its own ("$&", "$1") if it were given as the
  *              replacement itself.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       key        string    IN
  *       name       string    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (a page moved or copied: the section's name)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function named(key, name) {
    return T(key).replace('{1}', function () { return name; });
  }
  /* why the server did not save, as its answer names it, and the text that
   * says so; anything not named is "failed" */
  var WHY = {
    conflict: 'js.one.conflict', refused: 'js.one.refused', locked: 'js.one.locked',
    denied: 'js.one.denied', failed: 'js.one.failed'
  };
  /*
  * Function: say
  *
  * Description: Says how a save went - or any other request - in the tab row:
  *              text, as a fault where bad is set. In the tab row a long text may
  *              be cut short, so it is the line's tooltip too. A hint that is
  *              showing gives way to it, and does not come back.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       text       string    IN
  *       bad        boolean   IN
  *
  * Side effects: Changes hintTimer, hintWas and stat.
  *               Stops the hint's timer.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  var hintTimer = null;   /* the timer that ends the hint; null: none shows   */
  var hintWas = null;     /* {text, cls}: the save's word the hint stands for */
  /*
  * Function: hint
  *
  * Description: Says a word about the page itself, not about a save - which keys
  *              to use where the browser keeps the clipboard from the page, that
  *              a paragraph can have no more tags: for eight seconds in the
  *              save's place, not as a fault, and then the save's word again as
  *              it was. A second hint within that time takes the first one's
  *              place, and what comes back is still the save's word.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       text       string    IN
  *
  * Side effects: Changes hintTimer, hintWas and stat.
  *               Starts the timer that brings the save's word back, in place of
  *               the one before.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: keyOf
  *
  * Description: A key pressed with Ctrl - Cmd on a Mac - in the user's words:
  *              "Ctrl+V".
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       k          string    IN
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
  function keyOf(k) { return MOD + '+' + k; }
  /*
  * Function: whyText
  *
  * Description: Why a request was not done, as far as the page can tell, in the
  *              user's words (from 1.0). x is the request, a its answer as JSON
  *              or null, map the texts of this kind of request by the reason the
  *              server names.
  *
  *              This server's answer names the reason (why): in the words of map
  *              - what map does not have is its "failed" -, and "bad" and
  *              "session" alike for every kind. An answer that is not this
  *              server's JSON - a proxy's or a firewall's page - is said as such,
  *              with its HTTP status; no answer at all, as that the server cannot
  *              be reached.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       x          XMLHttpRequest  IN
  *       a          object or null  IN
  *       map        object          IN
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
  /*
  * Function: textOf
  *
  * Description: The text of the element el in the view's form of it, which is
  *              what the server compares and saves: text nodes as they are, a
  *              line break (br) as the vertical tab OneNote keeps it as (U+000B),
  *              other elements by their content; blanks, tabs and line breaks at
  *              the end left out (onehtml.c, shown_len).
  *
  *              A link's field code, which the view hides (data-f: onehtml.c,
  *              link_open), is part of the text the section has, and goes before
  *              the link's text behind U+FDDF - unless seen is set, which gives
  *              the text as the user sees it. The server compares the whole text
  *              before it changes it (lokworker.c, onesave_shown), and without
  *              the field code refused every paragraph with a link (1.0.1570 to
  *              1.0.1580).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       el         Element   IN
  *       seen       boolean   IN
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
  function textOf(el, seen) {
    var out = [];
    /*
    * Function: walk
    *
    * Description: Adds the text of what is below the node n to out, in the order of
    *              the document (textOf says in which form); calls itself for the
    *              elements below it.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       n          Node      IN
    *
    * Side effects: Changes out.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    (function walk(n) {
      var c;
      for (c = n.firstChild; c; c = c.nextSibling) {
        if (c.nodeType === 3) {
          out.push(c.nodeValue);
        } else if (c.nodeType === 1 && c.nodeName === 'BR') {
          out.push('\u000b');
        } else if (c.nodeType === 1) {
          if (!seen && linkField(c) && c.textContent.length) out.push('\ufddf' + linkField(c));
          walk(c);
        }
      }
    })(el);
    return out.join('').replace(/[ \t\r\n\u000b]+$/, '');
  }
  /*
  * Function: boxOf
  *
  * Description: The outline el is in, where the page may rebuild it (an element
  *              of the class el with data-o: onehtml.c, outline_simple); null
  *              where el is in no such outline.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       el         Node      IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       The class el among others (an outline has "el w" now)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function boxOf(el) {
    var a = el;
    while (a && a.nodeType === 1 && !(/(^| )el( |$)/.test(a.className || '') && a.getAttribute('data-o'))) {
      a = a.parentNode;
    }
    return a && a.nodeType === 1 ? a : null;
  }
  /*
  * Function: pageOf
  *
  * Description: The page a run is on, as the server names it: the number at the
  *              end of the id of its article ("s<section>-<page>"), as a string;
  *              null where el is in no article with such an id.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       el         Node      IN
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
  function pageOf(el) {
    var a = el;
    while (a && a.nodeName !== 'ARTICLE') a = a.parentNode;
    var m = a && /-([0-9]+)$/.exec(a.id || '');
    return m ? m[1] : null;
  }

  /* ---- the runs ----------------------------------------------------------- */
  /* every run of the page the view marked; those saved by themselves
   * carry the text the server has as oneSaved (the loop below) */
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

  /*
  * Function: onKey
  *
  * Description: A key in a run that is saved by itself (a title; a paragraph of
  *              an outline the page may not rebuild). Enter would begin a new
  *              paragraph, which such a run cannot become; it ends the editing
  *              instead, which saves (onLeave). With Shift it is a line break
  *              inside the run, as in OneNote, and is left to the browser. The
  *              run is this.
  *
  * Parameters:
  *
  *       Parameter  Datatype       Input/Output/Both
  *       e          KeyboardEvent  IN/OUT
  *
  * Side effects: Takes the focus from the run.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function onKey(e) {
    /* Enter would begin a new paragraph, which is not saved yet; with Shift
     * it is a line break inside this one, as in OneNote */
    if ((e.key === 'Enter' || e.keyCode === 13) && !e.shiftKey) {
      e.preventDefault();
      this.blur();
    }
  }
  /*
  * Function: onPaste
  *
  * Description: Paste into a run that is saved by itself: the clipboard's text is
  *              taken as plain text, its line breaks and tabs as blanks - a run
  *              holds no paragraphs and no markup of another page. It goes in at
  *              the caret by the browser's insertText, which keeps Undo; where a
  *              browser has none, by the selection's range.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       e          ClipboardEvent  IN/OUT
  *
  * Side effects: Puts the text into the run and moves the caret.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  var queue = [];         /* {el}: the runs changed and not yet sent (send)   */
  var busy = false;       /* a request that saves runs is underway           */
  var sentNo = 0;         /* how many requests that change the section were
                           * sent so far - runs saved (send), changes to a
                           * page (sendChange): a page that is moved is taken
                           * out of its section only if none was sent since
                           * it was copied (pageCopy)                         */

  /*
  * Function: onLeave
  *
  * Description: A run that is saved by itself is left (blur; the run is this): if
  *              its text is not what the server has (oneSaved) it is queued,
  *              once, and the queue is sent (send).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes queue.
  *               Sends a request (send).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function onLeave() {
    var t = textOf(this), k;
    if (t === this.oneSaved) return;
    for (k = 0; k < queue.length; k++) if (queue[k].el === this) break;
    if (k === queue.length) queue.push({ el: this });
    send();
  }

  /*
  * Function: enc
  *
  * Description: A field of a form: name=v, both encoded for
  *              application/x-www-form-urlencoded.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       name       string    IN
  *       v          string    IN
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
  function enc(name, v) { return encodeURIComponent(name) + '=' + encodeURIComponent(v); }

  /*
  * Function: send
  *
  * Description: Saves the queued runs (POST onesave), up to 32 in one request and
  *              one request at a time: a run left while one is underway waits for
  *              the answer and goes with the next. For each run it sends its
  *              page, its identity (data-k), the text the server has - the server
  *              saves only if the run still reads that, so a change made
  *              elsewhere meanwhile is never overwritten - and the text as it is
  *              now; a run that reads again what the server has is passed over.
  *
  *              Saved, each run's text is what the server has from now on, its
  *              mark of an unsaved change goes, and a title's link in the list of
  *              pages is renamed. Not saved, the runs are marked (the class
  *              unsaved) and the reason is said; they are sent again when they
  *              are left again, or by Save.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes busy, queue and sentNo.
  *               Sends the request. Says how it went (say). Then sends what waits
  *               (send) and lets Save's promise settle (settle).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       Counts what it sends (sentNo): a move asks whether anything was
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
    sentNo++;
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
          retitle(batch[j].el, textOf(batch[j].el, true));
        }
        say(T('js.one.saved'), false);
      } else {
        for (j = 0; j < batch.length; j++)
          if (!/(^| )unsaved\b/.test(batch[j].el.className)) batch[j].el.className += ' unsaved';
        say(whyText(x, a, WHY), true);
      }
      send();
      settle();
    };
    x.send(form.join('&'));
  }

  /*
  * Function: retitle
  *
  * Description: A title that was saved is the name of its page: the page's link
  *              in the list of pages is given the new text t, a line break in it
  *              as a blank. Nothing for a run that is no title (h3).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       el         Element   IN/OUT
  *       t          string    IN
  *
  * Side effects: Renames the link in the list of pages.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function retitle(el, t) {
    if (el.nodeName !== 'H3') return;
    var a = el, link;
    while (a && a.nodeName !== 'ARTICLE') a = a.parentNode;
    link = a && document.querySelector('.plist a[href="#' + a.id + '"]');
    if (link) link.textContent = t.replace(/\u000b/g, ' ');
  }

  /* ---- a new section (POST onenew) ------------------------------------ */
  var add = document.getElementById('onenew');
  var making = false;     /* a section or a page is being made: the name box
                           * takes no second Enter and does not close itself */
  /* why the server did not make it, as its answer names it */
  var NEWWHY = {
    name: 'js.one.newname', exists: 'js.one.newexists', denied: 'js.one.newdenied',
    unsupported: 'js.one.newunsupported', failed: 'js.one.newfailed'
  };
  /*
  * Function: nameOk
  *
  * Description: True if n can be a section's name as the server takes it (app.c,
  *              onenew_name_ok): 1 to 120 bytes of UTF-8, none of the characters
  *              a file's name cannot have in a library (" * : < > ? / \ | # % and
  *              control characters), no blank or point at either end, no tilde
  *              first. Checked here so that the user is told at once; the server
  *              checks again.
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
    var bytes = unescape(encodeURIComponent(n)).length;
    return bytes > 0 && bytes <= 120 && !/["*:<>?\/\\|#%\u0000-\u001f\u007f]/.test(n) &&
      !/^[ .~]/.test(n) && !/[ .]$/.test(n);
  }
  /*
  * Function: freeName
  *
  * Description: The name offered for a new section: "New Section 1" in the page's
  *              language, with the first number no tab's name has (compared
  *              without regard to capitals, as a library compares file names).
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
  function freeName() {
    var stem = T('js.one.newsection'), taken = {}, tabs = document.querySelectorAll('nav.tabs a'), i = 1, k;
    for (k = 0; k < tabs.length; k++) taken[(tabs[k].textContent || '').replace(/^\s+|\s+$/g, '').toLowerCase()] = 1;
    while (taken[(stem + ' ' + i).toLowerCase()]) i++;
    return stem + ' ' + i;
  }
  /*
  * Function: make
  *
  * Description: Makes the section name (POST onenew: app.c, h_onenote_new, which
  *              makes it in the notebook's folder through cobalt); close closes
  *              the box the name was typed in. A name the server would refuse is
  *              said and not sent, and the box stays.
  *
  *              Made, the page goes to the new section where the answer names it;
  *              where it does not, the box closes and the page says that the
  *              section was made. Not made, the box closes and the reason is said
  *              where a save's outcome is.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       name       string    IN
  *       close      function  IN
  *
  * Side effects: Changes location and making.
  *               Sends the request. Says how it went (say). Leaves the page for
  *               the new section.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: nameBox
  *
  * Description: Opens the box a name is typed in, over the button that opened it:
  *              offered is in it, selected. Enter hands what it holds, without
  *              blanks around it, to send together with the function that closes
  *              the box; Escape closes it and gives the button the focus back;
  *              leaving it closes it. Nothing while a request that makes
  *              something is underway (making) or a box is open already.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       button     Element   IN/OUT
  *       offered    string    IN
  *       send       function  IN
  *
  * Side effects: Adds the box to the page, hides the button and moves the focus.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function nameBox(button, offered, send) {
    var box, closed = false;
    if (making || document.querySelector('.newsec')) return;
    box = document.createElement('input');
    box.type = 'text';
    box.className = 'newsec';
    box.value = offered;
    box.setAttribute('aria-label', button.textContent);
    /*
    * Function: close
    *
    * Description: Closes the name box and shows its button again - once only,
    *              whoever asks first.
    *
    *              Removing the box while it has the focus makes the browser send it
    *              "blur" during removeChild, and the blur listener closes it as
    *              well: without the flag set before the removal, that inner close
    *              removes the box first and the outer removeChild throws ("no
    *              longer a child"), which ended the answer's handling before the
    *              page said the outcome - it stayed at "Creating the section..."
    *              (seen with an answer of SharePoint's that the server could not
    *              read).
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes box, button and closed.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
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
  /*
  * Function: titleOk
  *
  * Description: True if t can be a page's title as the server takes it (app.c,
  *              onepage_title_ok): at most 255 UTF-16 code units - a JavaScript
  *              string's length counts them - and no control character.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       t          string    IN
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
  function titleOk(t) {
    return t.length <= 255 && !/[\u0000-\u001f\u007f]/.test(t);
  }
  /*
  * Function: pageLinks
  *
  * Description: The links of the section's pages in the page list, in their order
  *              - without the entries of the pages' versions, which stand between
  *              them (onehtml.c: the class pv). A page's address is built from
  *              its place among these (onehtml.c: "#s<section>-<n>", from 1), so
  *              whatever counts pages counts these.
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
  *   2026-12-22  Bruli       Claude       New: a new page's place, a deleted page's, a copied one's
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageLinks() {
    return document.querySelectorAll('.plist a:not(.pv)');
  }
  /*
  * Function: pageNo
  *
  * Description: The place among the section's pages (from 1) of the page the
  *              address id names - an article's id or a link's address, as the
  *              view writes them (onehtml.c: "s<section>-<n>", and for a version
  *              of that page "s<section>-<n>v<k>": the version's page then). 0
  *              for an address that names no page.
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
  *   2026-12-22  Bruli       Claude       New: a page's place read from its address, not counted
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageNo(id) {
    var m = /-([0-9]+)(v[0-9]+)?$/.exec(String(id || ''));
    return m ? Number(m[1]) : 0;
  }
  /*
  * Function: makePage
  *
  * Description: Adds a page with the title title at the end of the section (POST
  *              onepage: app.c, h_onenote_page, through cobalt, as OneNote Online
  *              does); close closes the box the title was typed in. A title the
  *              server would refuse is said and not sent.
  *
  *              Added, the page is loaded anew with the address naming the new
  *              page - the section's last, numbered after the pages the list has
  *              now (onehtml.c: "#s<section>-<n>", from 1): the server has read
  *              the section again, and the identities are its. Not added, the
  *              reason is said where a save's outcome is.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       title      string    IN
  *       close      function  IN
  *
  * Side effects: Changes making.
  *               Sends the request. Says how it went (say). Changes the address
  *               and loads the page anew.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       The new page's place counts pages, not their versions (pageLinks)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
        n = pageLinks().length + 1;
        if (window.history && history.replaceState) history.replaceState(null, '', '#s' + SEC + '-' + n);
        location.reload();
      } else {
        say(whyText(x, a, PAGEWHY), true);
      }
    };
    x.send('s=' + SEC + '&name=' + encodeURIComponent(title));
  }
  if (addPage) addPage.addEventListener('click', function () { nameBox(addPage, T('js.one.newpage'), makePage); });

  /* ---- the page list's menu (POST onechange: "unpage") ----------------- */
  /* In the editing view a right click on a page of the page column - or the
   * menu key, or Shift+F10, with the focus on it - opens a menu, as
   * Microsoft's Office Online Server has one there. It holds what this
   * server can do with a page: New Page, Delete for a page that can be taken
   * out of its section, Move or Copy, Increase Indent and Decrease Indent,
   * and the page's versions. The view says which page can be taken out
   * (onehtml.c, data-x): in a section that keeps another page, a page
   * without subpages, a subpage, and a page whose subpages the page before
   * it can take - and which page may become a subpage or go a level deeper
   * (data-i) and which a level less deep (data-d). What the
   * server cannot do is not in the menu, not even greyed: copy and paste, a
   * link to the page. On the column's empty part the menu has New Page
   * alone. */
  /* the page list's menu, or the question Delete asks, while it is open;
   * null: none */
  var pageMenu = null;
  /* the link of the page list the menu was opened on; null: on no page */
  var pageMenuOn = null;
  /* what is done with a page once everything changed is saved - it is taken
   * out of the section (pageDelete), copied or moved (pageCopy) -, for
   * flush to call (pageOutNow): a function called with true where something
   * could not be saved, which then only says why nothing is done; null:
   * nothing waits */
  var pageOut = null;
  /*
  * Function: pageMenuClose
  *
  * Description: Closes the page list's menu, or the question Delete asks. With
  *              back the page it was opened on has the focus again, as before it
  *              opened.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       back       boolean   IN
  *
  * Side effects: Changes pageMenu and pageMenuOn.
  *               Takes the menu out of the page. Moves the focus.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the page list's menu)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageMenuClose(back) {
    var on = pageMenuOn;
    if (pageMenu && pageMenu.parentNode) pageMenu.parentNode.removeChild(pageMenu);
    pageMenu = null;
    pageMenuOn = null;
    if (back && on) on.focus();
  }
  /*
  * Function: pageMenuBox
  *
  * Description: Makes the box of the page list's menu, empty, in the place of the
  *              one that was open: role is what it is to a screen reader ("menu",
  *              or "alertdialog" for the question), link the page it is for
  *              (null: none). Returns it. Where it stands is set once it is
  *              filled (pageMenuPlace).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       link       Element or null  IN
  *       role       string           IN
  *
  * Side effects: Changes document, pageMenu and pageMenuOn.
  *               Adds the box to the page.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the page list's menu)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageMenuBox(link, role) {
    var m = document.createElement('div');
    pageMenuClose(false);
    m.className = 'pmenu';
    m.setAttribute('role', role);
    m.setAttribute('aria-label', T('js.one.pmenu'));
    document.body.appendChild(m);
    pageMenu = m;
    pageMenuOn = link;
    return m;
  }
  /*
  * Function: pageMenuPlace
  *
  * Description: Puts the menu m where the pointer was (x, y, in the window),
  *              moved as far as it must be to lie inside the window - a menu
  *              opened at the window's edge would be cut off.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       m          Element   IN/OUT
  *       x          number    IN
  *       y          number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the page list's menu)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageMenuPlace(m, x, y) {
    m.style.left = Math.max(0, Math.min(x, window.innerWidth - m.offsetWidth - 4)) + 'px';
    m.style.top = Math.max(0, Math.min(y, window.innerHeight - m.offsetHeight - 4)) + 'px';
  }
  /*
  * Function: pageMenuButton
  *
  * Description: Adds a button to parent - the menu, or the row of the question's
  *              buttons - with the text of key in the page's language; a click
  *              calls act. role is "menuitem" in the menu and empty in the
  *              question, whose buttons are buttons. Returns it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       parent     Element   IN/OUT
  *       key        string    IN
  *       role       string    IN
  *       act        function  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the page list's menu)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageMenuButton(parent, key, role, act) {
    var b = document.createElement('button');
    b.type = 'button';
    if (role) b.setAttribute('role', role);
    b.textContent = T(key);
    b.addEventListener('click', act);
    parent.appendChild(b);
    return b;
  }
  /*
  * Function: pageMenuOpen
  *
  * Description: Opens the page list's menu at x, y for the page whose link in the
  *              list is link - null on the list's empty part. New Page does what
  *              the page column's button does. Delete is there only for a page
  *              the view marks as one that can be taken out (data-x), and asks
  *              first (pageAsk). Move or Copy is there for a page the section
  *              names by an identity, and asks where to (moveAsk). Increase
  *              Indent and Decrease Indent are there for a page the view marks as
  *              one whose level may change that way (data-i, data-d), and change
  *              it at once (pageLevel). Show Versions is there only for a page
  *              that has versions, and is Hide Versions while they are listed
  *              (versionsShow, versionsHide).
  *
  *              The first entry has the focus; the arrow keys, Home and End move
  *              it, Escape and Tab close the menu and give the page its focus
  *              back.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       link       Element or null  IN
  *       x          number           IN
  *       y          number           IN
  *
  * Side effects: Changes addPage.
  *               Opens the menu (pageMenuBox) and moves the focus into it.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the page list's menu)
  *   2026-12-22  Bruli       Claude       Show Versions, Hide Versions for a page with versions
  *   2026-12-22  Bruli       Claude       Move or Copy for a page with an identity (moveAsk)
  *   2026-12-22  Bruli       Claude       Increase Indent, Decrease Indent where the level may change
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageMenuOpen(link, x, y) {
    var m = pageMenuBox(link, 'menu');
    pageMenuButton(m, 'js.one.pmenu.new', 'menuitem', function () {
      pageMenuClose(false);
      addPage.click();
    });
    if (link && link.getAttribute('data-x') === '1') {
      pageMenuButton(m, 'js.one.pmenu.delete', 'menuitem', function () { pageAsk(link, x, y); });
    }
    if (link && pageKey(document.getElementById(String(link.getAttribute('href') || '').slice(1)))) {
      pageMenuButton(m, 'js.one.pmenu.move', 'menuitem', function () { moveAsk(link, x, y); });
    }
    if (link && link.getAttribute('data-i') === '1') {
      pageMenuButton(m, 'js.one.pmenu.indent', 'menuitem', function () {
        pageMenuClose(true);
        pageLevel(link, true);
      });
    }
    if (link && link.getAttribute('data-d') === '1') {
      pageMenuButton(m, 'js.one.pmenu.outdent', 'menuitem', function () {
        pageMenuClose(true);
        pageLevel(link, false);
      });
    }
    if (link && versionsOf(link).length) {
      pageMenuButton(m, versionsShown(link) ? 'js.one.pmenu.noversions' : 'js.one.pmenu.versions', 'menuitem',
                     function () {
                       var shown = versionsShown(link);
                       pageMenuClose(true);
                       if (shown) versionsHide(link);
                       else versionsShow(link);
                     });
    }
    m.addEventListener('keydown', function (e) {
      var bs = m.querySelectorAll('button'), at = [].indexOf.call(bs, document.activeElement), to = -1;
      if (e.keyCode === 40) to = (at + 1) % bs.length;
      else if (e.keyCode === 38) to = (at + bs.length - 1) % bs.length;
      else if (e.keyCode === 36) to = 0;
      else if (e.keyCode === 35) to = bs.length - 1;
      if (to >= 0) {
        e.preventDefault();
        bs[to].focus();
      } else if (e.keyCode === 27 || e.keyCode === 9) {
        e.preventDefault();
        pageMenuClose(true);
      }
    });
    pageMenuPlace(m, x, y);
    m.querySelector('button').focus();
  }
  /*
  * Function: pageHasSubs
  *
  * Description: Whether the page whose link in the page list is link has
  *              subpages: it is a page, not a subpage itself, and the link after
  *              its own is that of a subpage of the second level (the classes l2
  *              and l3 of a link are the levels: onehtml.c). What Delete and Move
  *              say of such a page: its subpages stay, under the page before it
  *              (lokworker.c, "unpage").
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (a page with subpages deleted or moved)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageHasSubs(link) {
    var links = pageLinks(), at = [].indexOf.call(links, link), next = at >= 0 && at + 1 < links.length ? links[at + 1] : null;
    return !/(^| )l[23]( |$)/.test(link.className) && !!next && /(^| )l2( |$)/.test(next.className);
  }
  /*
  * Function: pageAsk
  *
  * Description: Asks, in the place of the menu, whether the page whose link is
  *              link is to be deleted: its title, what deleting means here - the
  *              page does not go to the notebook's recycle bin, as it does in
  *              OneNote, and this server cannot bring it back -, for a page that
  *              has subpages that these stay, as subpages of the page before it
  *              (lokworker.c, "unpage"), Delete and Cancel. Cancel has the focus,
  *              so that Enter pressed by habit deletes nothing; Escape is Cancel.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *       x          number    IN
  *       y          number    IN
  *
  * Side effects: Opens the question (pageMenuBox) and moves the focus into it.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the page list's menu)
  *   2026-12-22  Bruli       Claude       A page with subpages: that they stay, under the page before it
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageAsk(link, x, y) {
    var m = pageMenuBox(link, 'alertdialog'), title = document.createElement('div'), ask = document.createElement('div'),
      row = document.createElement('div'), sub, no;
    m.className = 'pmenu pmdlg';
    title.className = 'pmttl';
    title.textContent = link.textContent;
    ask.className = 'pmask';
    ask.textContent = T('js.one.pmenu.ask');
    row.className = 'pmrow';
    m.appendChild(title);
    m.appendChild(ask);
    /* a page with subpages: they stay, under the page before it */
    if (pageHasSubs(link)) {
      sub = document.createElement('div');
      sub.className = 'pmask';
      sub.textContent = T('js.one.pmenu.asksub');
      m.appendChild(sub);
    }
    m.appendChild(row);
    pageMenuButton(row, 'js.one.pmenu.yes', '', function () {
      pageMenuClose(false);
      pageDelete(link);
    });
    no = pageMenuButton(row, 'js.one.ink.cancel', '', function () { pageMenuClose(true); });
    m.addEventListener('keydown', function (e) {
      if (e.keyCode === 27) {
        e.preventDefault();
        pageMenuClose(true);
      }
    });
    pageMenuPlace(m, x, y);
    no.focus();
  }
  /*
  * Function: pageDelete
  *
  * Description: Takes the page whose link in the list is link out of the section
  *              (POST onechange, "unpage": lokworker.c). What is changed and not
  *              saved yet is sent first (saveNow), and the page goes only once
  *              all of it is saved (flush, pageOutNow): a change of the page sent
  *              after the page is gone would be refused, and the page would wait
  *              for it for ever.
  *
  *              Gone, the section is read again (sendChange, reload) with the
  *              address naming the page that is shown then. Pages are named by
  *              their place in the list (onehtml.c: "#s<section>-<n>", from 1):
  *              the page shown keeps its place if it stands before the one that
  *              went, moves up by one if it stands after it, and where it is the
  *              one that went the page before it is shown - the next one, where
  *              it was the first.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *
  * Side effects: Changes pageOut.
  *               Sends requests (saveNow, flush). Says how it went (say). Changes
  *               the address; the page is loaded anew (settle).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the page list's menu)
  *   2026-12-22  Bruli       Claude       The page's place counts pages, not their versions (pageLinks)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageDelete(link) {
    var art = document.getElementById(String(link.getAttribute('href') || '').slice(1)), g = pageKey(art);
    var gone = pageNo(link.getAttribute('href')), shown = pageNo(shownPage() ? shownPage().id : '');
    /*
    * Function: pageOut
    *
    * Description: Sends the page's removal ("unpage" with the page's identity),
    *              when flush comes to it (pageOutNow). Gone, that is said, and the
    *              address is set to the page that is shown once the section is read
    *              again (pageDelete says which); the page is loaded anew when
    *              nothing waits any more (sendChange, reload). Not gone, why not is
    *              said where a save's outcome is (sendChange). With left - a change
    *              could not be saved - nothing is sent, and that is said.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       left       boolean   IN
    *
    * Side effects: Sends the request (sendChange). Says how it went (say). Sets the
    *               address.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       New (the page list's menu)
    *   2026-12-22  Bruli       Claude       Told whether a change is left unsaved; then it only says so
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    pageOut = function (left) {
      if (left) {
        say(T('js.one.pmenu.unsaved'), true);
        return;
      }
      sendChange('unpage ' + g + '\n', function (ok) {
        var to = shown > gone ? shown - 1 : shown === gone ? Math.max(1, gone - 1) : shown;
        if (ok) {
          say(T('js.one.pagedeleted'), false);
          if (window.history && history.replaceState) history.replaceState(null, '', '#s' + SEC + '-' + to);
        }
      }, true);
    };
    if (unsaved()) saveNow();
    else flush();
  }
  /*
  * Function: pageLevel
  *
  * Description: Makes the page whose link in the page list is link a level deeper
  *              (deeper: Increase Indent - a page becomes a subpage of the page
  *              before it, a subpage one of the subpage before it) or a level
  *              less deep (Decrease Indent), POST onechange, "level" with the
  *              page's identity and "in" or "out" (lokworker.c). Only this page's
  *              level changes; its place in the list and what is on it stay.
  *
  *              The view offers the change only where the list stays one a reader
  *              expects (onehtml.c, data-i and data-d), and the server decides
  *              anew from the section as the host has it then: someone may have
  *              changed it meanwhile. Made, that is said and the section is read
  *              again (sendChange, reload) - the list is the server's to write,
  *              with the levels as they are then. Not made, why not is said where
  *              a save's outcome is (sendChange).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *       deeper     boolean   IN
  *
  * Side effects: Sends the request (sendChange). Says how it went (say). The page
  *               is loaded anew (settle).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (a page made a subpage, or a subpage a page)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageLevel(link, deeper) {
    var g = pageKey(document.getElementById(String(link.getAttribute('href') || '').slice(1)));
    sendChange('level ' + g + (deeper ? ' in' : ' out') + '\n', function (ok) {
      if (ok) say(T(deeper ? 'js.one.pmenu.indented' : 'js.one.pmenu.outdented'), false);
    }, true);
  }
  /*
  * Function: pageOutNow
  *
  * Description: Called by flush when nothing waits to be sent any more and
  *              something is to be done with a page (pageOut): does it - and
  *              tells it whether something is still not saved, a change the
  *              server refused: then it does nothing but say so. Either way
  *              nothing waits afterwards: a removal or a copy left waiting would
  *              happen at some later save, when nobody expects it.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes pageOut.
  *               Through pageOut: sends the request, or says why not (say).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the page list's menu)
  *   2026-12-22  Bruli       Claude       What waits is told what is left unsaved, and says it itself
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageOutNow() {
    var go = pageOut;
    pageOut = null;
    go(unsaved());
  }
  /* ---- a page moved or copied (POST onecopy) --------------------------- */
  /* Move/Copy in the page list's menu opens a box, as Microsoft's Office
   * Online Server has one: the notebook's sections with their groups, as the
   * tabs column lists them, and Move, Copy, Cancel. The page goes to the end
   * of the section chosen - the one it is in is among them: a copy beside
   * the page.
   *
   * A copy is one request (POST onecopy: app.c, h_onenote_copy). The server
   * takes the page as the document library holds it, so what is changed
   * here and not saved yet is sent first, as before a page is deleted
   * (pageOut). A move is that request - the copy is then the page for the
   * notebook, named as it was - and, once it is answered, the page's removal
   * from this section (POST onechange, "unpage"), as Delete sends it; so
   * Move is in the box only for a page Delete is in the menu for (data-x).
   * The two are two changes of two files, and the second can fail after the
   * first was made: the page is then in both sections, and that is said. */
  /* why the server did not copy the page, as its answer names it */
  var COPYWHY = {
    denied: 'js.one.move.denied', unsupported: 'js.one.move.unsupported', conflict: 'js.one.move.conflict',
    failed: 'js.one.move.failed'
  };
  /*
  * Function: moveSections
  *
  * Description: The notebook's sections and section groups, in the order of the
  *              tabs column, which the server writes into every section's page
  *              (app.c, nb_tabs: a group is a summary, a section a link to
  *              "s<n>.html", each with its depth as the class d<depth>): for each
  *              its name, its depth and, for a section, its number as the server
  *              counts it - null for a group.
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
  *   2026-12-22  Bruli       Claude       New (a page moved or copied)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function moveSections() {
    var out = [], els = document.querySelectorAll('.tabs summary, .tabs a'), k, d, m;
    for (k = 0; k < els.length; k++) {
      d = /(^| )d([0-9]+)( |$)/.exec(els[k].className || '');
      m = els[k].nodeName === 'A' ? /^s([0-9]+)\.html$/.exec(els[k].getAttribute('href') || '') : null;
      /* a link that names no section is none of the notebook's */
      if (els[k].nodeName !== 'A' || m) {
        out.push({ name: els[k].textContent, depth: d ? Number(d[2]) : 0, sec: m ? m[1] : null });
      }
    }
    return out;
  }
  /*
  * Function: movePick
  *
  * Description: Makes the entry o the one chosen in the list of sections list:
  *              the entry chosen before is not any more, the list names o as its
  *              active entry - it keeps the focus itself, so that a screen reader
  *              follows the choice -, and the list is scrolled as far as it must
  *              be for o to be seen.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       list       Element   IN/OUT
  *       o          Element   IN/OUT
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (a page moved or copied)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function movePick(list, o) {
    var was = list.querySelector('[aria-selected="true"]');
    if (was) was.setAttribute('aria-selected', 'false');
    o.setAttribute('aria-selected', 'true');
    list.setAttribute('aria-activedescendant', o.id);
    if (o.offsetTop < list.scrollTop) list.scrollTop = o.offsetTop;
    else if (o.offsetTop + o.offsetHeight > list.scrollTop + list.clientHeight) {
      list.scrollTop = o.offsetTop + o.offsetHeight - list.clientHeight;
    }
  }
  /*
  * Function: pageCopy
  *
  * Description: Copies the page whose link in the page list is link to the end of
  *              section to (its number as the server counts it; name, its name,
  *              for what is said) - and, with move, takes it out of this section
  *              afterwards. What is changed and not saved yet is sent first
  *              (saveNow), and the page is copied only once all of it is saved
  *              (flush, pageOutNow): the server copies the page as the document
  *              library holds it.
  *
  *              Copied into this section, the section is read again (stale,
  *              settle) and shows the page that was shown. Moved, the address
  *              names the page that is shown once the section is read again: the
  *              page before the one that went where that one was shown - or,
  *              moved within this section, the page itself, now the last -, else
  *              the page that was shown, one place up where it stood after the
  *              one that went.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *       to         string    IN
  *       name       string    IN
  *       move       boolean   IN
  *
  * Side effects: Changes pageOut.
  *               Sends requests (saveNow, flush). Says how it went (say). Changes
  *               the address; the page is loaded anew (settle).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (a page moved or copied)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pageCopy(link, to, name, move) {
    var g = pageKey(document.getElementById(String(link.getAttribute('href') || '').slice(1)));
    var at = pageNo(link.getAttribute('href')), shown = pageNo(shownPage() ? shownPage().id : '');
    /*
    * Function: pageOut
    *
    * Description: Sends the page's copy, when flush comes to it (pageOutNow).
    *              Copied, that is said - and, for a move, the page's removal from
    *              this section is sent ("unpage", as pageDelete sends it): gone,
    *              the move is said and the address set (pageCopy says to which
    *              page); not gone, it is said that the page is in both sections
    *              now. A page that was changed here while it was copied - a change
    *              sent since, underway or waiting - is not taken away: the copy
    *              does not have the change, and that is said. Not copied, why not
    *              is said. With left - a change could not be saved - nothing is
    *              sent, and that is said.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       left       boolean   IN
    *
    * Side effects: Changes stale.
    *               Sends the requests. Says how it went (say). Sets the address.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       New (a page moved or copied)
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    pageOut = function (left) {
      var x = new XMLHttpRequest(), mark = sentNo;
      if (left) {
        say(T('js.one.move.unsaved'), true);
        return;
      }
      say(T(move ? 'js.one.move.moving' : 'js.one.move.copying'), false);
      x.open('POST', '/oo/s/' + SID + '/onecopy', true);
      x.setRequestHeader('Content-Type', 'application/x-www-form-urlencoded');
      x.onreadystatechange = function () {
        var a = null;
        if (x.readyState !== 4) return;
        try { a = JSON.parse(x.responseText); } catch (e) { a = null; }
        if (!(x.status === 200 && a && a.ok === true)) {
          say(whyText(x, a, COPYWHY), true);
        } else if (!move) {
          say(named(to === SEC ? 'js.one.move.copied' : 'js.one.move.copiedto', name), false);
          /* a copy in this section: its page list has one page more */
          stale = stale || to === SEC;
          flush();
        } else if (sentNo !== mark || sending || unsaved()) {
          /* something was changed here while the page was copied: the copy
           * does not have it, so the page is not taken away */
          say(named('js.one.move.changed', name), true);
        } else {
          sendChange('unpage ' + g + '\n', function (ok) {
            var then = shown > at ? shown - 1 : shown === at ? Math.max(1, at - 1) : shown;
            /* moved within this section, the page is its last now */
            if (to === SEC && shown === at) then = pageLinks().length;
            if (ok) {
              say(named('js.one.move.movedto', name), false);
              if (window.history && history.replaceState) history.replaceState(null, '', '#s' + SEC + '-' + then);
            } else {
              say(named('js.one.move.half', name), true);
            }
          }, true);
        }
      };
      x.send('s=' + SEC + '&t=' + to + '&m=' + (move ? '1' : '0') + '&p=' + encodeURIComponent(g));
    };
    if (unsaved()) saveNow();
    else flush();
  }
  /*
  * Function: moveAsk
  *
  * Description: Asks, in the place of the menu, where the page whose link is link
  *              is to go: what the box is for, the page's title, the notebook's
  *              sections under their groups (moveSections) as a list of which one
  *              is chosen - at first the section the page is in -, and Move,
  *              Copy, Cancel. Move is there only for a page that can be taken out
  *              of its section (data-x). For a page that has versions the box
  *              says that they are not copied, for one that has subpages that
  *              these stay where they are when it is moved. In the list a click
  *              or the arrow keys, Home and End choose; Move and Copy send the
  *              page to the section chosen (pageCopy); Escape is Cancel.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *       x          number    IN
  *       y          number    IN
  *
  * Side effects: Opens the box (pageMenuBox) and moves the focus into it.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (a page moved or copied)
  *   2026-12-22  Bruli       Claude       Says that a moved page leaves its subpages here
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function moveAsk(link, x, y) {
    var m = pageMenuBox(link, 'dialog'), title = document.createElement('div'), ask = document.createElement('div'),
      list = document.createElement('div'), row = document.createElement('div'), secs = moveSections(), k, o;
    /*
    * Function: go
    *
    * Description: Sends the page to the section chosen in the list, moved or
    *              copied, and closes the box; with no section chosen it does
    *              nothing.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       move       boolean   IN
    *
    * Side effects: Closes the box. Through pageCopy: sends requests.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       New (a page moved or copied)
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function go(move) {
      var on = list.querySelector('[aria-selected="true"]');
      if (on) {
        pageMenuClose(false);
        pageCopy(link, on.getAttribute('data-s'), on.textContent, move);
      }
    }
    m.className = 'pmenu pmdlg pmmove';
    m.setAttribute('aria-label', T('js.one.move.title'));
    title.className = 'pmttl';
    title.textContent = T('js.one.move.title');
    ask.className = 'pmask';
    ask.textContent = named('js.one.move.ask', link.textContent);
    list.className = 'pmlist';
    list.setAttribute('role', 'listbox');
    list.setAttribute('aria-label', T('js.one.move.sections'));
    list.tabIndex = 0;
    row.className = 'pmrow';
    for (k = 0; k < secs.length; k++) {
      o = document.createElement('div');
      o.textContent = secs[k].name;
      o.style.paddingLeft = (10 + 14 * secs[k].depth) + 'px';
      if (secs[k].sec === null) {
        o.className = 'pmgrp';
      } else {
        o.id = 'pmsec' + secs[k].sec;
        o.setAttribute('role', 'option');
        o.setAttribute('aria-selected', 'false');
        o.setAttribute('data-s', secs[k].sec);
      }
      list.appendChild(o);
    }
    m.appendChild(title);
    m.appendChild(ask);
    m.appendChild(list);
    /* a page's versions are its own section's: said before it is moved */
    if (versionsOf(link).length) {
      o = document.createElement('div');
      o.className = 'pmask pmnote';
      o.textContent = T('js.one.move.versions');
      m.appendChild(o);
    }
    /* ... and so are its subpages, where it can be moved at all: they stay
     * here, under the page before it */
    if (link.getAttribute('data-x') === '1' && pageHasSubs(link)) {
      o = document.createElement('div');
      o.className = 'pmask pmnote';
      o.textContent = T('js.one.move.subs');
      m.appendChild(o);
    }
    m.appendChild(row);
    list.addEventListener('click', function (e) {
      if (e.target.getAttribute && e.target.getAttribute('role') === 'option') movePick(list, e.target);
    });
    list.addEventListener('keydown', function (e) {
      var os = list.querySelectorAll('[role="option"]'), to = -1;
      var at = [].indexOf.call(os, list.querySelector('[aria-selected="true"]'));
      if (e.keyCode === 40) to = Math.min(os.length - 1, at + 1);
      else if (e.keyCode === 38) to = Math.max(0, at - 1);
      else if (e.keyCode === 36) to = 0;
      else if (e.keyCode === 35) to = os.length - 1;
      if (to >= 0 && os.length) {
        e.preventDefault();
        movePick(list, os[to]);
      }
    });
    if (link.getAttribute('data-x') === '1') pageMenuButton(row, 'js.one.move.move', '', function () { go(true); });
    pageMenuButton(row, 'js.one.move.copy', '', function () { go(false); });
    pageMenuButton(row, 'js.one.ink.cancel', '', function () { pageMenuClose(true); });
    m.addEventListener('keydown', function (e) {
      if (e.keyCode === 27) {
        e.preventDefault();
        pageMenuClose(true);
      }
    });
    pageMenuPlace(m, x, y);
    o = document.getElementById('pmsec' + SEC) || list.querySelector('[role="option"]');
    if (o) movePick(list, o);
    list.focus();
  }
  if (addPage && document.querySelector('.plist')) {
    document.querySelector('.plist').addEventListener('contextmenu', function (e) {
      var a = e.target, r;
      while (a && a.nodeName !== 'A' && a !== e.currentTarget) a = a.parentNode;
      if (!a || a.nodeName !== 'A') a = null;
      e.preventDefault();
      /* opened by the keyboard there is no pointer: under the page's
       * link then (a browser gives 0, 0 or the link's middle) */
      r = a && e.button !== 2 ? a.getBoundingClientRect() : null;
      pageMenuOpen(a, r ? r.left + 16 : e.clientX, r ? r.bottom : e.clientY);
    });
    /* a click anywhere else closes it, and so does anything that moves
     * what it belongs to from under it */
    document.addEventListener('mousedown', function (e) {
      if (pageMenu && !pageMenu.contains(e.target)) pageMenuClose(false);
    });
    document.querySelector('.plist').addEventListener('scroll', function () { pageMenuClose(false); });
    window.addEventListener('resize', function () { pageMenuClose(false); });
    window.addEventListener('blur', function () { pageMenuClose(false); });
  }

  /* ---- the versions of a page (GET onever) ------------------------------ */
  /* A section keeps earlier states of its pages, and Microsoft's Office
   * Online Server lists them under their page: Show Versions in the page
   * list's menu, each version an entry with the day it was made and who
   * made it, shown read-only when it is chosen. The view writes the entries
   * after their page's, hidden (onehtml.c: the class pv, the page's link
   * with their number, data-v): Show Versions shows them, Hide Versions
   * hides them again. A version's page is not in the section's page - it is
   * as large as the page itself - and is asked of the server when its entry
   * is chosen (app.c, h_onenote_version); it comes as an article with the
   * entry's address, is put after its page, and the address names it, so
   * that the style sheet shows it as it shows a page. Nothing in it names
   * an object, so nothing of it can be changed; a bar over it says what it
   * is and has Delete, which takes the version off its page's history
   * (versionDelete). Restoring a version is not offered: the server cannot
   * do it. */
  /*
  * Function: versionsOf
  *
  * Description: The entries of the versions of the page whose link in the page
  *              list is link: the links of the class pv that follow it, up to the
  *              next page's link, in their order - the newest first.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the versions of a page)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function versionsOf(link) {
    var out = [], a = link.nextElementSibling;
    while (a && /(^| )pv( |$)/.test(a.className || '')) {
      out.push(a);
      a = a.nextElementSibling;
    }
    return out;
  }
  /*
  * Function: versionsShown
  *
  * Description: True if the versions of the page whose link is link are listed:
  *              its first entry is not hidden. False for a page without versions.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the versions of a page)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function versionsShown(link) {
    var vs = versionsOf(link);
    return vs.length > 0 && !vs[0].hasAttribute('hidden');
  }
  /*
  * Function: versionsShow
  *
  * Description: Lists the versions of the page whose link is link under it, as
  *              Office Online Server does: each entry says the day the version
  *              was made, in the page's language and the browser's time zone, and
  *              who made it. The view gives the time in seconds since 1970
  *              (data-t; 0: not known - the name alone then) and the name as the
  *              entry's text, which is kept (data-w) so that the day is written
  *              once.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *
  * Side effects: Shows the entries and writes their texts.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the versions of a page)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function versionsShow(link) {
    var vs = versionsOf(link), k, t, day, who;
    for (k = 0; k < vs.length; k++) {
      if (!vs[k].hasAttribute('data-w')) {
        who = vs[k].textContent;
        t = parseInt(vs[k].getAttribute('data-t') || '0', 10) || 0;
        day = '';
        if (t > 0) {
          try {
            day = new Date(t * 1000).toLocaleDateString(document.documentElement.getAttribute('lang') || undefined,
                                                        { day: '2-digit', month: '2-digit', year: 'numeric' });
          } catch (e) { day = new Date(t * 1000).toLocaleDateString(); }
        }
        vs[k].setAttribute('data-w', who);
        vs[k].textContent = day && who ? day + ' ' + who : day || who;
      }
      vs[k].removeAttribute('hidden');
    }
  }
  /*
  * Function: versionsHide
  *
  * Description: Hides the versions of the page whose link is link again. A
  *              version of that page that is shown gives way to the page itself,
  *              and the versions that were read are taken out of the page: each
  *              is as large as its page, and is read again when it is asked for
  *              again.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       link       Element   IN
  *
  * Side effects: Changes location.
  *               Hides the entries, removes the versions' articles and changes
  *               the address.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the versions of a page)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function versionsHide(link) {
    var vs = versionsOf(link), k, art, shown = shownPage();
    for (k = 0; k < vs.length; k++) {
      vs[k].setAttribute('hidden', '');
      vs[k].className = 'pv';
      art = document.getElementById(String(vs[k].getAttribute('href') || '').slice(1));
      if (art && art === shown) location.hash = link.getAttribute('href');
      if (art && art.parentNode) art.parentNode.removeChild(art);
    }
  }
  /*
  * Function: versionBar
  *
  * Description: Puts the bar over the version's article art that says what it is
  *              - the version's number and that it cannot be changed - with Hide
  *              Versions on it, which lists the page's versions no more
  *              (versionsHide), and Delete, which asks first (versionAsk) and is
  *              there for a version whose entry names it (data-c); link is the
  *              page's link, n the version's number, entry the version's entry in
  *              the page list.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       art        Element   IN/OUT
  *       link       Element   IN
  *       n          string    IN
  *       entry      Element   IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the versions of a page)
  *   2026-12-22  Bruli       Claude       Delete on the bar, for a version its entry names (versionAsk)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function versionBar(art, link, n, entry) {
    var bar = document.createElement('div'), text = document.createElement('span'), hide = document.createElement('button');
    var del = document.createElement('button');
    bar.className = 'vbar';
    bar.setAttribute('role', 'note');
    text.textContent = T('js.one.ver.name') + ' ' + n + ' ' + T('js.one.ver.note');
    hide.type = 'button';
    hide.textContent = T('js.one.pmenu.noversions');
    hide.addEventListener('click', function () { versionsHide(link); });
    bar.appendChild(text);
    bar.appendChild(hide);
    /* Delete, for a version its entry names by the context its page is
     * in: the question opens under the button */
    if (entry.getAttribute('data-c')) {
      del.type = 'button';
      del.textContent = T('js.one.ver.delete');
      del.addEventListener('click', function () {
        var r = del.getBoundingClientRect();
        versionAsk(entry, link, n, r.left, r.bottom);
      });
      bar.appendChild(del);
    }
    art.insertBefore(bar, art.firstChild);
  }
  /*
  * Function: versionAsk
  *
  * Description: Asks, at x, y, whether the version whose entry in the page list
  *              is entry is to be deleted: which version it is - its number n,
  *              its day and who made it, as its entry says -, that it cannot be
  *              brought back here, Delete and Cancel. Cancel has the focus, so
  *              that Enter pressed by habit deletes nothing; Escape is Cancel.
  *              link is the link of the version's page.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       entry      Element   IN
  *       link       Element   IN
  *       n          string    IN
  *       x          number    IN
  *       y          number    IN
  *
  * Side effects: Opens the question (pageMenuBox) and moves the focus into it.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (a version of a page deleted)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function versionAsk(entry, link, n, x, y) {
    var m = pageMenuBox(link, 'alertdialog'), title = document.createElement('div'), ask = document.createElement('div'),
      row = document.createElement('div'), no;
    m.className = 'pmenu pmdlg';
    title.className = 'pmttl';
    title.textContent = T('js.one.ver.name') + ' ' + n + ': ' + entry.textContent;
    ask.className = 'pmask';
    ask.textContent = T('js.one.ver.ask');
    row.className = 'pmrow';
    m.appendChild(title);
    m.appendChild(ask);
    m.appendChild(row);
    pageMenuButton(row, 'js.one.pmenu.yes', '', function () {
      pageMenuClose(false);
      versionDelete(entry, link);
    });
    no = pageMenuButton(row, 'js.one.ink.cancel', '', function () { pageMenuClose(false); });
    m.addEventListener('keydown', function (e) {
      if (e.keyCode === 27) {
        e.preventDefault();
        pageMenuClose(false);
      }
    });
    pageMenuPlace(m, x, y);
    no.focus();
  }
  /*
  * Function: versionDelete
  *
  * Description: Takes the version whose entry in the page list is entry off its
  *              page's history (POST onechange, "unversion": lokworker.c), named
  *              by its page's identity and the context its own page is in, as the
  *              entry says it (data-c) - not by its number, which changes when a
  *              version before it goes. The page itself is not changed.
  *
  *              Gone, that is said, the address goes to the page - link is its
  *              link - and the section is read again (sendChange, reload): the
  *              versions that are left are numbered anew. Not gone, why not is
  *              said where a save's outcome is (sendChange).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       entry      Element   IN
  *       link       Element   IN
  *
  * Side effects: Sends the request (sendChange). Says how it went (say). Sets the
  *               address; the page is loaded anew (settle).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (a version of a page deleted)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function versionDelete(entry, link) {
    var g = pageKey(document.getElementById(String(link.getAttribute('href') || '').slice(1)));
    sendChange('unversion ' + g + ' ' + entry.getAttribute('data-c') + '\n', function (ok) {
      if (ok) {
        say(T('js.one.ver.deleted'), false);
        if (window.history && history.replaceState) history.replaceState(null, '', link.getAttribute('href'));
      }
    }, true);
  }
  /*
  * Function: versionOpen
  *
  * Description: Shows the version whose entry in the page list is entry. Read
  *              already, the address goes to it. Else it is asked of the server
  *              (GET onever: the section, the page's identity, its place in the
  *              list and the version's number - the entry's address says the last
  *              two) and, when it has come, put after its page with its bar
  *              (versionBar), and the address goes to it.
  *
  *              What comes is taken only if it is what was asked for: one article
  *              of the class ver with the entry's address. Why a version is not
  *              shown is said where a save's outcome is: it is not in the section
  *              any more (404: someone changed the section meanwhile), or the
  *              server could not read it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       entry      Element   IN
  *
  * Side effects: Changes location.
  *               Sends the request. Says how it went (say). Adds the article to
  *               the page and changes the address.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the versions of a page)
  *   2026-12-22  Bruli       Claude       The entry handed to the bar: it names the version for Delete
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function versionOpen(entry) {
    var id = String(entry.getAttribute('href') || '').slice(1), m = /^(s\d+-(\d+))v(\d+)$/.exec(id);
    var page = m ? document.getElementById(m[1]) : null, link = m ? document.querySelector('.plist a[href="#' + m[1] + '"]') : null;
    var x;
    if (!page || !link || !pageKey(page)) return;
    if (document.getElementById(id)) {
      location.hash = '#' + id;
      return;
    }
    say(T('js.one.ver.reading'), false);
    x = new XMLHttpRequest();
    x.open('GET', '/oo/s/' + SID + '/onever?s=' + SEC + '&p=' + encodeURIComponent(pageKey(page)) + '&n=' + m[2] +
           '&v=' + m[3], true);
    x.onreadystatechange = function () {
      var box, art;
      if (x.readyState !== 4) return;
      box = document.createElement('div');
      if (x.status === 200) box.innerHTML = x.responseText;
      art = box.children.length === 1 ? box.children[0] : null;
      if (art && art.nodeName === 'ARTICLE' && art.id === id && /(^| )ver( |$)/.test(art.className)) {
        if (!document.getElementById(id)) {
          versionBar(art, link, m[3], entry);
          page.parentNode.insertBefore(art, page.nextSibling);
        }
        say('', false);
        location.hash = '#' + id;
      } else {
        say(T(x.status === 404 ? 'js.one.ver.gone' : 'js.one.ver.failed'), true);
      }
    };
    x.send(null);
  }
  if (document.querySelector('.plist')) {
    document.querySelector('.plist').addEventListener('click', function (e) {
      var a = e.target;
      while (a && a.nodeName !== 'A' && a !== e.currentTarget) a = a.parentNode;
      if (a && a.nodeName === 'A' && /(^| )pv( |$)/.test(a.className || '')) {
        e.preventDefault();
        versionOpen(a);
      }
    });
    /* the entry of the version shown is marked, as the style sheet marks
     * the link of the page shown - which it cannot do for an article that
     * was not there when the page was written */
    window.addEventListener('hashchange', function () {
      var vs = document.querySelectorAll('.plist a.pv'), k;
      for (k = 0; k < vs.length; k++)
        vs[k].className = vs[k].getAttribute('href') === location.hash ? 'pv on' : 'pv';
    });
  }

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
  /* a font's name as a run can carry it: what the page sends as a run's
   * font (lookOf) and the server writes into a page (onehtml.c, css_fmt) -
   * so also the only names the font box takes from the server (fontsTake) */
  var FONT_NAME = /^[A-Za-z0-9 _-]{1,31}$/;
  /* What a page adds to a family's name for the family as a rule declares
   * it: wherever a text is given a font, the family is named first and
   * that name after it. The browser draws with the reader's own font where
   * it knows one of that family; where it does not, the rule finds the
   * font on the reader's machine by its full name - the browsers on Windows
   * sort the installed fonts into other families than OneNote names them
   * by - or, last, gives the server's copy. The view and the server's
   * stylesheets say the same (src/common/onefont.h, ONE_FONT_FACE, tells
   * the whole of it, and why a rule never declares the family's own name).
   * Until 1.0.1800 the addition was " @server" and stood for the copy
   * alone. The character before the word is one no family's name has here
   * (FONT_NAME). */
  var FONT_FACE = ' @face';
  var SIZES = [8, 9, 10, 11, 12, 14, 16, 18, 20, 22, 24, 26, 28, 36, 48, 72];
  var LEVEL_PX = 36, HALF_INCH = 48, PART = 60000, PIC_MAX = 60 * 1024 * 1024, WEB_MAX = 1024;
  var CHGWHY = {
    conflict: 'js.one.chgconflict', denied: 'js.one.denied', unsupported: 'js.one.chgunsupported',
    failed: 'js.one.failed'
  };
  /* the canvas of every page of the section, on which its outlines,
   * pictures and ink lie; and the outlines the view says the page may
   * rebuild */
  var canvases = document.querySelectorAll('.cv');
  var boxes = document.querySelectorAll('.el[data-o]');
  /*
  * Function: shownPage
  *
  * Description: The page of the section that is shown: the one the address names,
  *              else the first - as the style sheet chooses it (.page:target),
  *              which is why it is asked of the layout and not worked out here.
  *              Null where none is shown.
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
  function shownPage() {
    var ps = document.querySelectorAll('.page'), k, out = null;
    for (k = 0; k < ps.length && !out; k++) if (ps[k].offsetWidth > 0 || ps[k].offsetHeight > 0) out = ps[k];
    return out;
  }
  /*
  * Function: shownArticle
  *
  * Description: The page shown, if it has an identity (data-g); null otherwise.
  *              Without one the section is not one the page may change: it was
  *              not read through cobalt.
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
  function shownArticle() {
    var t = shownPage();
    return t && t.getAttribute('data-g') ? t : null;
  }
  /*
  * Function: pageKey
  *
  * Description: The identity of the page a (its data-g) as the server takes it;
  *              null for no page.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       a          Element or null  IN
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
  function pageKey(a) { return a ? a.getAttribute('data-g') : null; }
  /*
  * Function: elOf
  *
  * Description: The nearest element from node upwards - node itself included -
  *              for which test(element) is true, within the page's body; null
  *              where there is none.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       node       Node      IN
  *       test       function  IN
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
  /*
  * Function: inkPen
  *
  * Description: A pen as OneNote for Windows keeps one: {c, w, h, tip, t, rop} -
  *              its colour (rrggbb), its tip's width and height in HIMETRIC, the
  *              tip (0 round, 1 a rectangle), its transparency (0 none to 255)
  *              and how it is laid on the page (9: MaskPen, a highlighter). c is
  *              the colour, mm the thickness in millimetres, hl whether it is a
  *              highlighter, whose tip is as flat as theirs (5 mm by 0.7) and
  *              lets half through.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       c          string    IN
  *       mm         number    IN
  *       hl         boolean   IN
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
  /* what the Draw tab has chosen: the tool (null: Type), the pen, the
   * eraser's kind, the shape, Lock Drawing Mode, Snap to Grid, and the
   * tool to come back to after a shape */
  var inkState = { tool: null, pen: INK_FAVS[0], eraser: 'stroke', shape: null, lock: false, snap: false,
                   back: 'pen' };
  var inkStrokes = [];    /* every stroke on the section's pages ("the
                           * strokes on the page", below)                    */
  var inkReadDone = false; /* the view's strokes have been read (inkRead)    */
  var inkQ = [];          /* the changes of ink that wait, the first maybe
                           * underway: {cv, g, drops, adds, sending,
                           * arrange} - and strokes, boxes for an Arrange    */
  var inkTimer = null;    /* the timer that sends them; null: none set       */
  var inkSel = [];        /* the strokes Lasso Select chose                  */
  var boxSel = [];        /* the outlines and pictures it chose              */
  var gesture = null;     /* the gesture underway on a pad (inkDown)         */
  var inkTouched = [];    /* the strokes the gesture has cut or moved, as
                           * they were before it (inkReplace)                */
  /* the Draw tab's buttons that show what is chosen: each pen's with its
   * pen, each shape's with its kind, each eraser's with its kind, and by
   * name type, lasso, hand, eraser, space, lock, snap, del, arrange,
   * rotate (buildDraw) */
  var inkCtl = { pens: [], shapes: [], erasers: [] };

  /*
  * Function: penCss
  *
  * Description: The pen's colour as CSS writes it.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       p          object (pen)  IN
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
  function penCss(p) { return '#' + p.c; }
  /*
  * Function: penWide
  *
  * Description: The width the pen's line is drawn with, in HIMETRIC: the long
  *              side of its tip, as the view draws it (onehtml.c, ink_pen); 1 at
  *              least.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       p          object (pen)  IN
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
  function penWide(p) { return Math.max(1, p.w, p.h); }
  /*
  * Function: penSame
  *
  * Description: True if a and b are the same pen: every one of their six values.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       a          object (pen)  IN
  *       b          object (pen)  IN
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
  function penSame(a, b) {
    return a.c === b.c && a.w === b.w && a.h === b.h && a.tip === b.tip && a.t === b.t && a.rop === b.rop;
  }
  /*
  * Function: svgClass
  *
  * Description: Turns the class cls of the SVG element el on or off. Its
  *              className is no string, and Internet Explorer has no classList
  *              for it: the attribute is rewritten.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       el         SVGElement  IN/OUT
  *       cls        string      IN
  *       on         boolean     IN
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
  function svgClass(el, cls, on) {
    var c = (' ' + (el.getAttribute('class') || '') + ' ').replace(' ' + cls + ' ', ' ');
    el.setAttribute('class', (c + (on ? cls : '')).replace(/^ +| +$/g, '').replace(/ +/g, ' '));
  }
  /*
  * Function: articleOf
  *
  * Description: The page (article) the canvas cv is on; null where it is on none.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cv         Node      IN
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
  function articleOf(cv) { return elOf(cv, function (a) { return a.nodeName === 'ARTICLE'; }); }

  /* ---- the strokes on the page ----
   * A stroke: its canvas and page (cv, g); its container (key - null while
   * it is not saved); its points (pts: x, y, ... in HIMETRIC from the
   * page's corner); its pen; its drawing and line (svg, poly); the change
   * that puts it on the page while that waits (op) or is under way
   * (flight); whether its container is to be taken away once the server
   * names it (dropLater); and, while an eraser or a move is under way, the
   * stroke it came from (orig). */
  /*
  * Function: inkRead
  *
  * Description: Reads every stroke the view wrote on the section's pages into
  *              inkStrokes, once - when a tool of the Draw tab is first chosen.
  *              The view marks each drawing with its container and where its
  *              points are (onehtml.c, ink_svg: data-o, data-b); a drawing of a
  *              page without an identity, which cannot be changed, is passed
  *              over.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes inkReadDone.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkReadLine
  *
  * Description: Reads one stroke of a drawing the view wrote and adds it to
  *              inkStrokes: ln is its line in the drawing svg on the canvas cv of
  *              the page g. Its points are the line's, from the drawing's corner
  *              at the container's scale (b: data-b, the corner and the scale in
  *              thousandths), as HIMETRIC from the page's corner; its pen is the
  *              line's data-i, with the colour the line is drawn in. A dot, which
  *              the view writes as its point twice (onehtml.c, ink_lines), is one
  *              point again. A line without a pen or without points is no stroke.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       cv         Element          IN
  *       g          string           IN
  *       svg        SVGElement       IN
  *       ln         SVGElement       IN
  *       b          Array of string  IN
  *
  * Side effects: Changes inkStrokes.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkSvg
  *
  * Description: Draws the stroke st on its canvas, as the view writes a drawing
  *              (onehtml.c, ink_svg) - so that the page can read it like one of
  *              the view's: a box around the points with half the pen around
  *              them, the points from its corner, placed by its margins, with the
  *              pen in data-i. It goes before the pad that takes the pointer, and
  *              on top of what lies on the page (zTop). A dot is its point twice,
  *              which the line's round end draws. The stroke is given its drawing
  *              and its line (svg, poly).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       st         object (stroke)  IN/OUT
  *
  * Side effects: Adds the drawing to the canvas.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkNew
  *
  * Description: A new stroke on the canvas cv: its points (pts: x, y, ... in
  *              HIMETRIC from the page's corner) and its pen; orig is the stroke
  *              it came from while an eraser or a move is underway, else null. It
  *              is drawn (inkSvg), added to inkStrokes and returned. It has no
  *              container yet: the section does not have it.
  *
  * Parameters:
  *
  *       Parameter  Datatype                 Input/Output/Both
  *       cv         Element                  IN
  *       pts        Array of number          IN
  *       pen        object (pen)             IN
  *       orig       object (stroke) or null  IN
  *
  * Side effects: Changes inkStrokes.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkNew(cv, pts, pen, orig) {
    var st = { cv: cv, g: pageKey(articleOf(cv)), key: null, pts: pts, pen: pen, svg: null, poly: null, op: null,
               flight: false, dropLater: false, orig: orig || null };
    inkSvg(st);
    inkStrokes.push(st);
    return st;
  }
  /*
  * Function: inkUndraw
  *
  * Description: Takes the stroke st off the page and out of inkStrokes: its line
  *              out of its drawing, and the drawing with it when it holds no
  *              other line.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       st         object (stroke)  IN/OUT
  *
  * Side effects: Changes inkStrokes.
  *               Removes the line, and an empty drawing, from the page.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkReplace
  *
  * Description: During a gesture: replaces the stroke st on the page by what is
  *              left of it - pieces, the points of each piece; one of fewer than
  *              a point is dropped - and returns the new strokes, which remember
  *              the stroke they came from. That stroke (st's own origin where st
  *              is itself a piece) is noted as touched: at the gesture's end it
  *              says what is sent (inkCommit).
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       st         object (stroke)           IN/OUT
  *       pieces     Array of Array of number  IN
  *
  * Side effects: Changes inkTouched.
  *               Redraws the page's ink (inkUndraw, inkNew).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkReplace(st, pieces) {
    var o = st.orig || st, k, out = [];
    if (inkTouched.indexOf(o) < 0) inkTouched.push(o);
    inkUndraw(st);
    for (k = 0; k < pieces.length; k++) if (pieces[k].length >= 2) out.push(inkNew(st.cv, pieces[k], st.pen, o));
    return out;
  }
  /*
  * Function: inkCommit
  *
  * Description: Ends a gesture of an eraser or a move: makes the change of ink
  *              that the strokes touched during it (inkReplace) amount to, and
  *              queues it.
  *
  *              A touched stroke the section has (it has a container) has that
  *              container taken away, and every other stroke of the same
  *              container - OneNote Online writes several into one - put on
  *              again, each in a container of its own. One whose change still
  *              waits is taken out of that change: the section never gets it. One
  *              whose change is underway has its container taken away as soon as
  *              the server has named it (dropLater). What is left of the touched
  *              strokes on the page is put on. A waiting change that is left with
  *              nothing to do goes.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes inkQ, inkStrokes and inkTouched.
  *               Redraws strokes that share a container (inkUndraw, inkNew).
  *               Starts the timer that sends (inkQueue).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkQueue
  *
  * Description: Queues a change of ink on the canvas cv of the page g: the
  *              containers it takes away (drops) and the strokes it puts on
  *              (adds), each of which is told its change (op).
  *
  *              With wait, strokes drawn one after another join the change that
  *              waits for them - the last of the queue, if it is of the same
  *              page, not underway, and takes nothing away - and it goes INK_WAIT
  *              after the last stroke; any other change is one of its own and
  *              goes at once. "Goes" is flush: after the outlines' and the moves'
  *              changes.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       cv         Element                   IN
  *       g          string                    IN
  *       drops      Array of string           IN
  *       adds       Array of object (stroke)  IN/OUT
  *       wait       boolean                   IN
  *
  * Side effects: Changes inkQ and inkTimer.
  *               Starts the timer that sends, in place of the one before.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkPending
  *
  * Description: True while a change of ink waits or is underway.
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
  function inkPending() { return inkQ.length > 0 || !!inkTimer; }
  /*
  * Function: inkText
  *
  * Description: The next part of the change op as the server reads it
  *              (lokworker.c, run_onechange): the page, as many of its containers
  *              to take away as one request takes (INK_DROPS), the pens its
  *              strokes use and as many of its strokes as fit - at most
  *              INK_STROKES, INK_BYTES and sixteen pens, and one stroke at least,
  *              however long. The strokes that are in this part are added to
  *              part, which the caller gives empty.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       op         object (change)           IN
  *       part       Array of object (stroke)  IN/OUT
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
  /*
  * Function: sendInk
  *
  * Description: Sends the first change of the queue of ink - an Arrange by
  *              sendArrange, any other in parts (inkText) - and takes the answer.
  *
  *              Saved: the server names each new stroke's container (keys, in the
  *              strokes' order), which the page takes as the stroke's own, so
  *              that it can be erased or moved again without the page being read
  *              again; a stroke that was erased or moved while it was underway
  *              has its container taken away now. What is left of the change
  *              stays first in the queue, for the next part.
  *
  *              Not saved: the change is given up and the others go on. Its
  *              strokes are drawn dashed until Save does all of it again
  *              (inkResend), and the containers it was to take away are kept for
  *              that (inkLost) - without them a stroke that was moved was put on
  *              again while the old one stayed.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes inkLost and inkQ.
  *               Sends the request (sendChange). Marks the strokes as saved or
  *               not.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
        /* not saved: the change is given up, the others go on. Save does
         * all of it again (inkResend): its strokes are drawn dashed until
         * then, and the containers it takes away are kept - without them
         * a stroke moved was put on again while the old one stayed */
        inkQ.splice(inkQ.indexOf(op), 1);
        if (op.drops.length) inkLost.push({ cv: op.cv, g: op.g, drops: op.drops });
        for (j = 0; j < op.adds.length; j++) {
          op.adds[j].op = null;
          if (op.adds[j].svg) svgClass(op.adds[j].svg, 'unsaved', true);
        }
      }
    });
  }
  /* Arrange: what op chose, named by the identities the page has for it
   * now - an outline's or a picture's, a stroke's container (the change
   * goes after those that put its strokes on: the queue's order) -, each
   * once (strokes of one container move with it), at most INK_DROPS;
   * nothing, where none has one (a stroke not saved) */
  var ARRANGE_WAYS = ['front', 'forward', 'backward', 'back'];   /* onepkg.h, ONE_ARRANGE_* */
  /*
  * Function: arrangeText
  *
  * Description: An Arrange as the server reads it: the page, the way (front,
  *              forward, backward, back) and what op chose, named by the
  *              identities the page has for it now - an outline's or a picture's,
  *              a stroke's container - each once (strokes of one container move
  *              with it), INK_DROPS at most. The empty string where none has one:
  *              an outline that is gone, a stroke that was never saved.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       op         object (change)  IN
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
  /*
  * Function: sendArrange
  *
  * Description: Sends the Arrange op, which is first in the queue of ink - after
  *              the changes that put its strokes on, so that it names them by the
  *              containers the server gave them. Saved, the page puts what was
  *              named in the same order as the server does (zArrange). One with
  *              nothing to name is dropped, and the queue goes on.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       op         object (change)  IN/OUT
  *
  * Side effects: Changes inkQ.
  *               Sends the request (sendChange), or the next change (flush).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
    });
  }
  /* ---- what lies on what ----
   * The elements of canvas cv in the order they lie in: by where each says
   * it lies (z-index), else where it is written - the title not among
   * them, which the page holds apart from its children and the view puts
   * under all (onehtml.c, page_stacked). */
  /*
  * Function: zOrder
  *
  * Description: The outlines, pictures and drawings of the canvas cv in the order
  *              they lie in, the lowest first: by where each says it lies
  *              (z-index), else where it is written. The title is not among them
  *              - the page holds it apart from its children, and the view puts it
  *              under all (onehtml.c, page_stacked).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cv         Element   IN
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
  /*
  * Function: zArrange
  *
  * Description: Moves the elements named in the order of the canvas cv as the
  *              server moves them (onepkg.c, kids_order; how is ONE_ARRANGE_: 0
  *              to the front, 1 forward by one, 2 backward by one, 3 to the
  *              back), and has every element say where it lies now (z-index, from
  *              1). Several that are named keep their order among themselves.
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       cv         Element           IN
  *       how        number            IN
  *       named      Array of Element  IN
  *
  * Side effects: Sets the z-index of the canvas' elements.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function zArrange(cv, how, named) {
    var list = zOrder(cv), n = list.length, i, j, t;
    /*
    * Function: is
    *
    * Description: True if the element at place k of the order is one of those
    *              named.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       k          number    IN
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
    function is(k) { return named.indexOf(list[k]) >= 0; }
    /*
    * Function: swap
    *
    * Description: Exchanges the elements at the places k and k + 1 of the order.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       k          number    IN
    *
    * Side effects: Changes list and t.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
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
  /*
  * Function: zTop
  *
  * Description: Puts el, which is new on the canvas cv, on top of all - where the
  *              elements say where they lie; the server adds it after the page's
  *              other children too. Where none says so the order is the order
  *              they are written in, and el is written last.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cv         Element   IN
  *       el         Element   IN/OUT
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
  function zTop(cv, el) {
    var all = cv.children, k, top = 0;
    for (k = 0; k < all.length; k++) if (all[k] !== el && all[k].style.zIndex) top = Math.max(top, +all[k].style.zIndex);
    if (top) el.style.zIndex = String(top + 1);
  }
  /*
  * Function: inkAstray
  *
  * Description: True for a stroke of the page that the section has not and no
  *              change carries: its change could not be saved.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       st         object (stroke)  IN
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
  function inkAstray(st) { return !st.key && !st.op && !st.flight && !st.orig; }
  /* true while ink could not be saved: a stroke, or the containers a change
   * was to take away (inkLost) */
  var inkLost = [];
  /*
  * Function: inkUnsaved
  *
  * Description: True while ink could not be saved: a stroke (inkAstray), or the
  *              containers a change was to take away (inkLost).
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
  function inkUnsaved() {
    var k, any = inkLost.length > 0;
    for (k = 0; !any && k < inkStrokes.length; k++) any = inkAstray(inkStrokes[k]);
    return any;
  }
  /*
  * Function: inkResend
  *
  * Description: Save: what of the ink could not be saved, once more - for each
  *              page its strokes put on again and the containers its changes were
  *              to take away, as one change.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes inkLost.
  *               Starts the timer that sends (inkQueue).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkResend() {
    var k, by = {}, g;
    /*
    * Function: page
    *
    * Description: The change that is being put together for the page key, whose
    *              canvas is cv: {cv, drops, adds}, made the first time the page is
    *              asked for.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       cv         Element   IN
    *       key        string    IN
    *
    * Side effects: Changes by.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function page(cv, key) {
      if (!by[key]) by[key] = { cv: cv, drops: [], adds: [] };
      return by[key];
    }
    for (k = 0; k < inkLost.length; k++) {
      g = page(inkLost[k].cv, inkLost[k].g);
      g.drops = g.drops.concat(inkLost[k].drops);
    }
    inkLost = [];
    for (k = 0; k < inkStrokes.length; k++)
      if (inkAstray(inkStrokes[k])) page(inkStrokes[k].cv, inkStrokes[k].g).adds.push(inkStrokes[k]);
    for (g in by) if (Object.prototype.hasOwnProperty.call(by, g)) inkQueue(by[g].cv, g, by[g].drops, by[g].adds, false);
  }

  /* ---- the pads ---- */
  /*
  * Function: inkPadOf
  *
  * Description: The pad over the canvas cv - its last child while a tool of the
  *              Draw tab is chosen - or null.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cv         Element   IN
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
  function inkPadOf(cv) {
    var c = cv.lastChild;
    return c && c.className === 'inkpad' ? c : null;
  }
  /*
  * Function: inkPadSize
  *
  * Description: Sizes the pad over the canvas cv: as large as what the page holds
  *              and more (240 pixels to the right, 480 below), and at least as
  *              large as the page is shown - so that there is room to draw beside
  *              and below what is there.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cv         Element   IN
  *       pad        Element   IN/OUT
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
  /*
  * Function: inkPads
  *
  * Description: Puts a pad over each page that can be changed (it has an
  *              identity), or takes them all away (on false). While a tool is
  *              chosen the pad takes the pointer from the outlines and pictures
  *              under it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       on         boolean   IN
  *
  * Side effects: Changes canvases.
  *               Adds the pads to the pages' canvases, or removes them
  *               (inkPadOne).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkPads(on) {
    var k, art;
    for (k = 0; k < canvases.length; k++) {
      art = articleOf(canvases[k]);
      if (art && art.getAttribute('data-g')) inkPadOne(canvases[k], inkPadOf(canvases[k]), on);
    }
  }
  /*
  * Function: inkPadOne
  *
  * Description: Puts the pad on the canvas cv, or takes it off. pad is the one it
  *              has, null for none. A new pad has the drawing that shows what is
  *              being drawn (svg.inklive) and the listeners of the gestures; one
  *              that stays is sized anew and told the tool (data-tool, by which
  *              the style sheet chooses the pointer).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       cv         Element          IN/OUT
  *       pad        Element or null  IN/OUT
  *       on         boolean          IN
  *
  * Side effects: Adds or removes the pad.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkAt
  *
  * Description: Where the event e is, as {x, y, hx, hy, cx, cy}: in pixels from
  *              the pad's corner (never left of or above it), in HIMETRIC from
  *              the page's corner (no further than INK_MAX, as far as the writer
  *              takes a point), and on the screen. Of a touch event it is the
  *              first finger.
  *
  * Parameters:
  *
  *       Parameter  Datatype                                  Input/Output/Both
  *       pad        Element                                   IN
  *       e          MouseEvent or PointerEvent or TouchEvent  IN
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
  function inkAt(pad, e) {
    var r = pad.getBoundingClientRect(), ev = e.touches ? (e.touches[0] || e.changedTouches[0]) : e;
    var x = Math.max(0, ev.clientX - r.left), y = Math.max(0, ev.clientY - r.top);
    return { x: x, y: y, hx: Math.min(INK_MAX, Math.round(x * HM)), hy: Math.min(INK_MAX, Math.round(y * HM)),
             cx: ev.clientX, cy: ev.clientY };
  }
  /*
  * Function: liveLine
  *
  * Description: Draws a line on the pad while a gesture is underway, and returns
  *              it: the points pts (x, y, ... in pixels of the pad) in the pen's
  *              colour and width, or - without a pen - thin and grey; dash makes
  *              it dashed (the lasso). A highlighter's line lets through what is
  *              under it, as its stroke will.
  *
  * Parameters:
  *
  *       Parameter  Datatype              Input/Output/Both
  *       pad        Element               IN/OUT
  *       pen        object (pen) or null  IN
  *       pts        Array of number       IN
  *       dash       boolean               IN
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
  /*
  * Function: liveClear
  *
  * Description: Takes away what is drawn on the pad for the gesture underway.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       pad        Element   IN/OUT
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
  function liveClear(pad) {
    var live = pad.firstChild;
    while (live.firstChild) live.removeChild(live.firstChild);
  }

  /* ---- the gestures: a press on the pad, its moves, its end ---- */
  /*
  * Function: inkPadEvents
  *
  * Description: Gives the pad of the canvas cv its listeners: a press, its moves
  *              and its end are a gesture of the tool chosen (inkDown, inkMove,
  *              inkUp); a move without a press shows the eraser's ring. Pointer
  *              events where the browser has them - the pad then keeps the
  *              pointer for the gesture, also beyond its edge -, else the
  *              mouse's, listened for on the document while a gesture is
  *              underway, and a finger's. A press on the pad is no click on the
  *              page, which would open a new outline there.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       pad        Element   IN/OUT
  *       cv         Element   IN
  *
  * Side effects: Changes document.
  *               Adds listeners to the pad and, without pointer events, to the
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
  function inkPadEvents(pad, cv) {
    /*
    * Function: down
    *
    * Description: A press on the pad - of the left button, or of a pen or a finger
    *              - begins a gesture (inkDown). The browser's own answer to it (a
    *              selection, a scroll) is prevented.
    *
    * Parameters:
    *
    *       Parameter  Datatype                                  Input/Output/Both
    *       e          PointerEvent or MouseEvent or TouchEvent  IN/OUT
    *
    * Side effects: Changes pad.
    *               Captures the pointer for the pad.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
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
    /*
    * Function: move
    *
    * Description: A move over the pad: the next step of the gesture that began on
    *              it (inkMove), or - with no gesture and an eraser chosen - the
    *              eraser's ring at the pointer.
    *
    * Parameters:
    *
    *       Parameter  Datatype                                  Input/Output/Both
    *       e          PointerEvent or MouseEvent or TouchEvent  IN/OUT
    *
    * Side effects: Changes pad.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function move(e) {
      if (gesture && gesture.pad === pad) {
        e.preventDefault();
        inkMove(inkAt(pad, e));
      } else if (inkState.tool === 'erase') {
        inkDot(pad, inkAt(pad, e));
      }
    }
    /*
    * Function: up
    *
    * Description: The press ends: the gesture that began on this pad ends where the
    *              pointer is (inkUp). A press that was cancelled ends it the same
    *              way.
    *
    * Parameters:
    *
    *       Parameter  Datatype                                  Input/Output/Both
    *       e          PointerEvent or MouseEvent or TouchEvent  IN/OUT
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
  /*
  * Function: snap
  *
  * Description: v pixels on the grid, where Snap to Grid is on (GRID, an eighth
  *              of an inch): the nearest line of it; v itself otherwise.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       v          number    IN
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
  function snap(v) { return inkState.snap ? Math.round(v / GRID) * GRID : v; }
  /*
  * Function: inkDown
  *
  * Description: Begins a gesture of the tool chosen at the place at, on the pad
  *              of the canvas cv. The gesture holds the pad and canvas, the tool,
  *              where it began and was last, and its points in HIMETRIC and in
  *              pixels.
  *
  *              A pen begins its line; an eraser erases at once; the lasso begins
  *              its line - or, pressed inside what is chosen, becomes a drag of
  *              that, which notes where the chosen outlines and pictures are; the
  *              hand notes where the page is scrolled to; a shape begins at the
  *              grid, where that is on; Insert Space waits for the way the
  *              pointer goes.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       pad        Element         IN/OUT
  *       cv         Element         IN
  *       at         object (place)  IN
  *
  * Side effects: Changes gesture.
  *               Draws on the pad. Erases (inkErase). Changes what is chosen
  *               (inkSelect).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkMove
  *
  * Description: The gesture's next step, at the place at. The pen adds a point
  *              where the pointer is at least a pixel from the last, and the pad
  *              grows downwards before the line reaches its end; the eraser
  *              erases along the way from the last place; the lasso adds to its
  *              line; a drag moves what is chosen with the pointer - the strokes
  *              by a transform of their lines, in their drawings' own units, the
  *              outlines and pictures by their place; Insert Space shows the band
  *              it would open, down or right, as the pointer first went; the hand
  *              scrolls the page with the pointer; a shape is drawn anew from
  *              where it began to here.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       at         object (place)  IN
  *
  * Side effects: Changes boxSel, gesture and inkSel.
  *               Draws on the pad and moves elements of the page.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkUp
  *
  * Description: Ends the gesture at the place at, and makes of it what its tool
  *              does: the pen's line becomes a stroke (inkDrawn); what the eraser
  *              took is sent (inkCommit); the lasso chooses what its line holds;
  *              a drag moves what is chosen for good - the outlines and pictures
  *              as their bar's moves do, the strokes as ink; Insert Space opens
  *              or closes the space; a shape of more than a few pixels is put on
  *              the page (inkShaped).
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       at         object (place)  IN
  *
  * Side effects: Changes gesture.
  *               Redraws the page's ink, moves its elements, and queues the
  *               changes.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkDrawn
  *
  * Description: A stroke drawn with the pen on the canvas cv, its points all
  *              (HIMETRIC): put on the page and queued, to go with the strokes
  *              drawn right after it. A long one goes in pieces of INK_POINTS
  *              points, which is what the writer takes for a stroke, each
  *              beginning with the point the one before ended with, so that the
  *              line has no gap.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       cv         Element          IN
  *       all        Array of number  IN
  *
  * Side effects: Starts the timer that sends (inkQueue).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkDrawn(cv, all) {
    var k = 0, made = [], more = true;
    while (more) {
      made.push(inkNew(cv, all.slice(k, k + 2 * INK_POINTS), inkState.pen, null));
      k += 2 * (INK_POINTS - 1);
      more = k + 2 < all.length;
    }
    inkQueue(cv, pageKey(articleOf(cv)), [], made, true);
  }
  /*
  * Function: inkMoved
  *
  * Description: Moves the strokes that are chosen by hx, hy HIMETRIC, for good:
  *              each is replaced by a stroke in the new place, within the page,
  *              and the change is queued (inkCommit). What was chosen is chosen
  *              afterwards too - the new strokes, and the outlines and pictures
  *              as before. The transform that showed the move while it was
  *              dragged is taken off; a move by nothing changes nothing else.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       hx         number    IN
  *       hy         number    IN
  *
  * Side effects: Redraws the page's ink and chooses the strokes that moved.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkShaped
  *
  * Description: A shape was drawn on the canvas cv: its lines (list, the points
  *              of each in pixels) are put on the page as strokes of the pen
  *              chosen, and queued. Then the tool before the shape is chosen
  *              again, unless the drawing mode is locked.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       cv         Element                   IN
  *       list       Array of Array of number  IN
  *
  * Side effects: Starts the timer that sends (inkQueue). Chooses a tool
  *               (inkTool).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: segDist2
  *
  * Description: The distance, squared, from the point p to the line from a to b -
  *              to its nearest end where the foot of the perpendicular is beyond
  *              it, and to a where a and b are the same point.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       px         number    IN
  *       py         number    IN
  *       ax         number    IN
  *       ay         number    IN
  *       bx         number    IN
  *       by         number    IN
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
  function segDist2(px, py, ax, ay, bx, by) {
    var dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy, t = 0, x, y;
    if (l > 0) t = Math.max(0, Math.min(1, ((px - ax) * dx + (py - ay) * dy) / l));
    x = ax + t * dx - px;
    y = ay + t * dy - py;
    return x * x + y * y;
  }
  /*
  * Function: segSeg2
  *
  * Description: The distance, squared, between the lines a-b and c-d: 0 where
  *              they cross, else the least from an end of one to the other.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       ax         number    IN
  *       ay         number    IN
  *       bx         number    IN
  *       by         number    IN
  *       cx         number    IN
  *       cy         number    IN
  *       dx         number    IN
  *       dy         number    IN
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
  function segSeg2(ax, ay, bx, by, cx, cy, dx, dy) {
    var d1 = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax), d2 = (bx - ax) * (dy - ay) - (by - ay) * (dx - ax);
    var d3 = (dx - cx) * (ay - cy) - (dy - cy) * (ax - cx), d4 = (dx - cx) * (by - cy) - (dy - cy) * (bx - cx);
    return (d1 > 0) !== (d2 > 0) && (d3 > 0) !== (d4 > 0) ? 0 :
           Math.min(segDist2(ax, ay, cx, cy, dx, dy), segDist2(bx, by, cx, cy, dx, dy),
                    segDist2(cx, cy, ax, ay, bx, by), segDist2(dx, dy, ax, ay, bx, by));
  }
  /*
  * Function: inkErase
  *
  * Description: The eraser moved from a to b: each stroke of the gesture's canvas
  *              it passes over is erased. The stroke eraser takes a stroke it
  *              touches away whole; the others cut out of it what lies within
  *              their reach (inkCut). The reach is the eraser's radius and half
  *              the stroke's width.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       a          object (place)  IN
  *       b          object (place)  IN
  *
  * Side effects: Redraws the page's ink (inkReplace).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkCut
  *
  * Description: Cuts out of the stroke st what lies within reach (squared,
  *              HIMETRIC) of the eraser's way from a to b. Its points are first
  *              made at most r/2 apart - r is the eraser's radius -, so that a
  *              line between two far points is cut too and not only where a point
  *              happens to be; the runs of points that are left are the pieces
  *              that replace the stroke. A stroke the eraser does not reach is
  *              left as it is.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       st         object (stroke)  IN/OUT
  *       a          object (place)   IN
  *       b          object (place)   IN
  *       r          number           IN
  *       reach      number           IN
  *
  * Side effects: Redraws the page's ink (inkReplace).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkDot
  *
  * Description: Shows the eraser's mark on the pad at the place at: a ring as
  *              large as what the eraser takes away. Hidden for no place (the
  *              pointer left the pad) and while another tool is chosen.
  *
  * Parameters:
  *
  *       Parameter  Datatype                Input/Output/Both
  *       pad        Element                 IN/OUT
  *       at         object (place) or null  IN
  *
  * Side effects: Adds the ring to the pad the first time.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inside
  *
  * Description: True if the point x, y lies within the polygon pts (x, y, ...): a
  *              line from the point to the right crosses its edge an odd number
  *              of times.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       x          number           IN
  *       y          number           IN
  *       pts        Array of number  IN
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
  /*
  * Function: inkLassoed
  *
  * Description: The strokes of the canvas cv that the lasso holds - poly, its
  *              line in pixels, taken as a closed shape: those with more than
  *              half of their points within it. None for a lasso of fewer than
  *              three points.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       cv         Element          IN
  *       poly       Array of number  IN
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
  /*
  * Function: inkBoxes
  *
  * Description: The outlines and pictures of the canvas cv that the page can move
  *              and take away - the view marks them (data-o, data-p) - and that
  *              are shown: one taken away is hidden until the server has taken it
  *              away.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cv         Element   IN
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
  function inkBoxes(cv) {
    var all = cv.querySelectorAll('.el[data-o], .el[data-p]'), out = [], k;
    for (k = 0; k < all.length; k++) if (all[k].parentNode === cv && all[k].style.display !== 'none') out.push(all[k]);
    return out;
  }
  /*
  * Function: boxRect
  *
  * Description: Where the outline or picture box is on its canvas and how large,
  *              {x, y, w, h} in pixels; at is the place to take for it instead of
  *              where it is (where it was before a drag).
  *
  * Parameters:
  *
  *       Parameter  Datatype                 Input/Output/Both
  *       box        Element                  IN
  *       at         object ({x, y}) or null  IN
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
  function boxRect(box, at) {
    at = at || placeOfBox(box);
    return { x: at.x, y: at.y, w: box.offsetWidth, h: box.offsetHeight };
  }
  /*
  * Function: boxLassoed
  *
  * Description: The outlines and pictures of the canvas cv that the lasso (poly,
  *              pixels) holds: those whose middle lies within it.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       cv         Element          IN
  *       poly       Array of number  IN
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
  function boxLassoed(cv, poly) {
    var out = [], list = inkBoxes(cv), k, r;
    for (k = 0; poly.length >= 6 && k < list.length; k++) {
      r = boxRect(list[k]);
      if (inside(r.x + r.w / 2, r.y + r.h / 2, poly)) out.push(list[k]);
    }
    return out;
  }
  /*
  * Function: inkSelect
  *
  * Description: Chooses the strokes list and the outlines and pictures boxes
  *              (none where it is left out) in place of what was chosen: they are
  *              marked, a box is drawn around them on their page's pad - and
  *              hidden on every other page's -, and the Edit group offers what
  *              can be done with them (inkEditUi).
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       list       Array of object (stroke)  IN
  *       boxes      Array of Element          IN
  *
  * Side effects: Changes boxSel and inkSel.
  *               Marks strokes and elements of the page (the class chosen).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkEditUi
  *
  * Description: Sets what the Edit group of the Draw tab offers: Delete and
  *              Arrange for anything chosen, Rotate for strokes (an outline or a
  *              picture does not turn). Delete also for what a click chose with
  *              Type (pick), as OneNote's Delete takes away whatever is selected.
  *              With nothing chosen the group's open menus close.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes inkCtl.
  *               Sets the buttons of the ribbon.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkEditUi() {
    var any = inkSel.length > 0 || boxSel.length > 0;
    if (inkCtl.del) inkCtl.del.disabled = !any && !picked;
    if (inkCtl.arrange) inkCtl.arrange.disabled = !any;
    if (inkCtl.rotate) inkCtl.rotate.disabled = !inkSel.length;
    if (!any) closeMenus(null);
  }
  /*
  * Function: inkSelBox
  *
  * Description: Draws the box around what is chosen on the pad, with a little
  *              room around it, dx, dy pixels from where it belongs while what is
  *              chosen is dragged. A chosen outline or picture counts where it
  *              was before the drag: it follows the pointer itself.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       pad        Element   IN/OUT
  *       dx         number    IN
  *       dy         number    IN
  *
  * Side effects: Adds the box to the pad the first time.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkInSel
  *
  * Description: True if the place at is inside the box around what is chosen, as
  *              it is shown on the pad.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       pad        Element         IN
  *       at         object (place)  IN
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
  function inkInSel(pad, at) {
    var box = pad.querySelector('.inksel'), l, t;
    if (!box || box.style.display === 'none') return false;
    l = parseFloat(box.style.left);
    t = parseFloat(box.style.top);
    return at.x >= l && at.y >= t && at.x <= l + parseFloat(box.style.width) && at.y <= t + parseFloat(box.style.height);
  }
  /*
  * Function: inkDelete
  *
  * Description: Delete: takes away what is chosen - the strokes as a change of
  *              ink, an outline or a picture as boxesGone does. With nothing
  *              chosen by Lasso Select it takes away what a click chose with Type
  *              (deletePicked).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Redraws the page's ink, moves its elements, and queues the
  *               changes.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkDelete() {
    var list = inkSel.slice(0), boxes = boxSel.slice(0), k;
    if (!list.length && !boxes.length) deletePicked();
    inkSelect([]);
    for (k = 0; k < list.length; k++) inkReplace(list[k], []);
    if (list.length) inkCommit();
    boxesGone(boxes);
  }
  /*
  * Function: boxesGone
  *
  * Description: Takes the outlines and pictures boxes off the page: each is
  *              hidden at once, a change an outline still had to send is dropped,
  *              and its removal is queued among the moves ("remove"); it is gone
  *              once the server has taken it away, and shown again if not
  *              (sendMove).
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       boxes      Array of Element  IN/OUT
  *
  * Side effects: Changes dirty and moves.
  *               Sends what waits (flush).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkSpaceBand
  *
  * Description: Shows on the pad the band between the line and the pointer while
  *              Insert Space is dragged: v for a line across the page, at pixel
  *              from; d pixels from it to the pointer, on either side. No band
  *              for d 0.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       pad        Element   IN/OUT
  *       v          boolean   IN
  *       from       number    IN
  *       d          number    IN
  *
  * Side effects: Adds the band to the pad the first time.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkSpace
  *
  * Description: Insert Space: puts d pixels of space in at the line at pixel from
  *              of the canvas cv - v for a line across it, the space below it;
  *              otherwise a line down it, the space to its right - or takes space
  *              away where d is less than 0.
  *
  *              What lies wholly past the line moves by d: a stroke all of whose
  *              points do, an outline or a picture whose edge does. Taking space
  *              away moves it no further than the line, as OneNote does. The
  *              strokes go as a change of ink, the outlines and pictures as their
  *              moves.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cv         Element   IN
  *       v          boolean   IN
  *       from       number    IN
  *       d          number    IN
  *
  * Side effects: Redraws the page's ink, moves its elements, and queues the
  *               changes.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkRotate
  *
  * Description: Turns the strokes that are chosen about the middle of the box
  *              around them: how 0 a quarter to the right (clockwise on the page,
  *              whose y goes down), 1 a quarter to the left, 2 flipped left to
  *              right, 3 top to bottom. They are kept on the page - moved right
  *              or down where they would leave it. Each goes in place of the old
  *              one (its container away, the stroke on again), its pen's tip
  *              turned with it, and they are still chosen afterwards.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       how        number    IN
  *
  * Side effects: Closes the ribbon's menus. Changes the page's ink and queues the
  *               change.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkArrange
  *
  * Description: Arrange: moves what is chosen in the order things lie in on the
  *              page (how, ONE_ARRANGE_: 0 to the front, 1 forward, 2 backward, 3
  *              to the back). The change joins the queue of ink, after every
  *              change queued before it, so that it names the strokes those put
  *              on by the containers the server gave them.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       how        number    IN
  *
  * Side effects: Changes inkQ.
  *               Closes the ribbon's menus. Sends what waits (flush).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkArrange(how) {
    var cv = inkSel.length ? inkSel[0].cv : boxSel.length ? boxSel[0].parentNode : null;
    closeMenus(null);
    if (!cv) return;
    inkQ.push({ cv: cv, g: pageKey(articleOf(cv)), drops: [], adds: [], sending: false, arrange: how,
                strokes: inkSel.slice(0), boxes: boxSel.slice(0) });
    flush();
  }

  /* ---- shapes ---- */
  /*
  * Function: inkShape
  *
  * Description: The lines of the shape kind drawn from (x0, y0) to (x1, y1), in
  *              pixels: an array of lines, each its points x, y, ... - a line, an
  *              arrow or a double arrow from the one point to the other; a
  *              rectangle, an ellipse, a parallelogram, a triangle or a diamond
  *              in the box the two points span; or axes in it (from a corner,
  *              from the middle of the left edge, or crossing in the middle).
  *              Nothing for an unknown kind.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       kind       string    IN
  *       x0         number    IN
  *       y0         number    IN
  *       x1         number    IN
  *       y1         number    IN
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
  function inkShape(kind, x0, y0, x1, y1) {
    var out = [], e = [], k, cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, rx = Math.abs(x1 - x0) / 2, ry = Math.abs(y1 - y0) / 2;
    var top = Math.min(y0, y1), bot = Math.max(y0, y1), lft = Math.min(x0, x1), rgt = Math.max(x0, x1);
    /*
    * Function: head
    *
    * Description: An arrow's head at b, pointing away from a: the points of its two
    *              barbs with the tip between them.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       ax         number    IN
    *       ay         number    IN
    *       bx         number    IN
    *       by         number    IN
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
  /*
  * Function: inkTool
  *
  * Description: Chooses the tool t of the Draw tab - 'pen', 'erase', 'lasso',
  *              'hand', 'space', 'shape' - or none (null: Type, the page takes
  *              text again).
  *
  *              With a tool: what has the cursor is left, so that its change
  *              goes; what a click chose is let go; the strokes of the view are
  *              read, the first time. What the lasso chose is let go unless the
  *              lasso is chosen again. The pads are put over the pages or taken
  *              away, the body says that the page is being drawn on (the class
  *              inking), and the ribbon says what is chosen. The tool is
  *              remembered as the one to come back to after a shape.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       t          string or null  IN
  *
  * Side effects: Changes body, document and inkState.
  *               Moves the focus. Changes the pages (inkPads) and the ribbon
  *               (inkUi).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkUsePen
  *
  * Description: Chooses the pen p, and the pen as the tool.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       p          object (pen)  IN
  *
  * Side effects: Changes inkState.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkUsePen(p) {
    inkState.pen = p;
    inkTool('pen');
  }
  /*
  * Function: inkUi
  *
  * Description: Makes the Draw tab say what is chosen: the tool, the pen among
  *              the pens, the shape, the eraser's size, and whether the drawing
  *              mode is locked and Snap to Grid is on.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes inkCtl.
  *               Marks the buttons of the ribbon.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkUi() {
    var k, t = inkState.tool;
    mark(inkCtl.type, !t);
    mark(inkCtl.lasso, t === 'lasso');
    mark(inkCtl.hand, t === 'hand');
    mark(inkCtl.eraser, t === 'erase');
    mark(inkCtl.space, t === 'space');
    for (k = 0; k < inkCtl.pens.length; k++) mark(inkCtl.pens[k].b, t === 'pen' && penSame(inkCtl.pens[k].p, inkState.pen));
    for (k = 0; k < inkCtl.shapes.length; k++) mark(inkCtl.shapes[k].b, t === 'shape' && inkCtl.shapes[k].k === inkState.shape);
    for (k = 0; k < inkCtl.erasers.length; k++) mark(inkCtl.erasers[k].b, inkCtl.erasers[k].k === inkState.eraser);
    mark(inkCtl.lock, inkState.lock);
    mark(inkCtl.snap, inkState.snap);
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
  /*
  * Function: penIcon
  *
  * Description: A pen's picture for its button: a wave in its colour, as thick as
  *              the pen; a highlighter's is a broad band. Returns the SVG
  *              element.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       p          object (pen)  IN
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
  /*
  * Function: penName
  *
  * Description: A pen's name for its button's tooltip: what it is, its thickness
  *              in millimetres and its colour.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       p          object (pen)  IN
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
  function penName(p) {
    return T(p.rop === 9 ? 'js.one.ink.hlname' : 'js.one.ink.penname').replace('{1}', String(p.w / 100)) +
           ' (#' + p.c + ')';
  }
  /*
  * Function: penButton
  *
  * Description: Adds the button of the pen p to parent - the ribbon, or a gallery
  *              in a menu - and returns it: a click chooses the pen and closes
  *              the menu it is in. A press on it does not take the focus. The
  *              button is kept among the pens' (inkCtl), by which inkUi marks the
  *              one chosen.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       parent     Element       IN/OUT
  *       p          object (pen)  IN
  *
  * Side effects: Changes inkCtl.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: closeMenus
  *
  * Description: Closes every menu of the ribbon but the one named (but; null:
  *              all) - one menu at a time. A menu is hidden; a dialog (inkDialog,
  *              linkDialog: the class rdlg) is made each time it opens, so it is
  *              taken out of the page, as its Cancel does it: only hidden, the
  *              next click on its button would have found it there and closed it
  *              a second time instead of opening it.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       but        Element or null  IN
  *
  * Side effects: Hides or removes the menus.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function closeMenus(but) {
    var all = document.querySelectorAll('.rmenu'), k;
    for (k = 0; k < all.length; k++) {
      if (all[k] !== but && /(^| )rdlg\b/.test(all[k].className)) all[k].parentNode.removeChild(all[k]);
      else if (all[k] !== but) all[k].style.display = 'none';
    }
  }
  /*
  * Function: dropMenu
  *
  * Description: Makes the menu that drops below a control: an empty one of the
  *              class cls, in the control's wrapper wrap, hidden until its button
  *              shows it. Returns it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       wrap       Element   IN/OUT
  *       cls        string    IN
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
  function dropMenu(wrap, cls) {
    var m = document.createElement('div');
    m.className = 'rmenu ' + cls;
    wrap.appendChild(m);
    return m;
  }
  /*
  * Function: menuToggle
  *
  * Description: Shows the menu m if it is hidden and hides it if it is shown; any
  *              other menu is closed.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       m          Element   IN/OUT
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
  function menuToggle(m) {
    closeMenus(m);
    m.style.display = m.style.display === 'block' ? 'none' : 'block';
  }
  /*
  * Function: menuHead
  *
  * Description: Adds a heading to the menu m: the text of key.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       m          Element   IN/OUT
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
  /*
  * Function: shapeButton
  *
  * Description: Adds the button of the shape sh to parent - the ribbon's two
  *              rows, or the menu of all shapes - and returns it: a click chooses
  *              the shape and the shape tool. Its drawing (sh.d) becomes an icon
  *              of the ribbon's; the button is kept among the shapes' (inkCtl),
  *              by which inkUi marks the one chosen.
  *
  * Parameters:
  *
  *       Parameter  Datatype                   Input/Output/Both
  *       parent     Element                    IN/OUT
  *       sh         object ({k, key, d, grp})  IN
  *
  * Side effects: Changes ICONS, inkCtl and inkState.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: inkDialog
  *
  * Description: Opens Color & Thickness below the button anchor, as OneNote for
  *              Windows asks it: a pen or a highlighter, its thickness - the
  *              sizes are those of the kind chosen - and its colour, with a
  *              picture of the pen they make; OK draws with it, Cancel does not.
  *              It begins with the pen chosen now. A click on the button while
  *              the dialog is open closes it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       anchor     Element   IN/OUT
  *
  * Side effects: Adds the dialog to the ribbon, or removes it. Closes the other
  *               menus.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function inkDialog(anchor) {
    var old = document.querySelector('.inkdlg'), dlg, kind, size, colour, row1, k, prev, ok, cancel, sizes, cols;
    /*
    * Function: heading
    *
    * Description: Adds a heading to the dialog: the text of key.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       key        string    IN
    *
    * Side effects: Changes dlg.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function heading(key) {
      var h = document.createElement('div');
      h.className = 'rmhead';
      h.textContent = T(key);
      dlg.appendChild(h);
    }
    /*
    * Function: current
    *
    * Description: The pen the dialog's choices make now.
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
    function current() { return inkPen(colour, size, kind === 'hl'); }
    /*
    * Function: redraw
    *
    * Description: Shows the dialog's choices: the picture of the pen they make, and
    *              the size and the colour that are chosen marked.
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes cols, prev and sizes.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function redraw() {
      var j;
      prev.replaceChild(penIcon(current()), prev.firstChild);
      for (j = 0; j < sizes.children.length; j++)
        sizes.children[j].className = 'rbtn' + (+sizes.children[j].getAttribute('data-v') === size ? ' on' : '');
      for (j = 0; j < cols.children.length; j++)
        cols.children[j].className = 'rsw' + (cols.children[j].getAttribute('data-v') === colour ? ' on' : '');
    }
    /*
    * Function: sizeButton
    *
    * Description: Adds the button of the thickness v (millimetres) to the dialog's
    *              sizes; a click chooses it.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       v          number    IN
    *
    * Side effects: Changes size and sizes.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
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
    /*
    * Function: fillSizes
    *
    * Description: Fills the dialog's sizes with those of the kind chosen - a pen's
    *              or a highlighter's. A size the kind does not have gives way to
    *              the middle one of its list.
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes size and sizes.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function fillSizes() {
      var list = kind === 'hl' ? HL_SIZES : INK_SIZES, j;
      while (sizes.firstChild) sizes.removeChild(sizes.firstChild);
      if (list.indexOf(size) < 0) size = list[Math.floor(list.length / 2)];
      for (j = 0; j < list.length; j++) sizeButton(list[j]);
    }
    /*
    * Function: kindRadio
    *
    * Description: Adds the choice of the kind v ('pen' or 'hl'), named by the text
    *              of key, to the dialog's first row; choosing it brings that kind's
    *              sizes.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       v          string    IN
    *       key        string    IN
    *
    * Side effects: Changes kind and row1.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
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
    /*
    * Function: swatch
    *
    * Description: Adds the button of the colour c (rrggbb) to the dialog's colours;
    *              a click chooses it.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       c          string    IN
    *
    * Side effects: Changes colour and cols.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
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
    dlg.className = 'rmenu rdlg inkdlg';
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
  var rib = document.createElement('div');      /* the ribbon              */
  var ribBody = document.createElement('div');  /* the bodies of its tabs  */
  var savedRange = null;  /* the selection as it was last seen in something
                           * that can be typed in: what a command of the
                           * ribbon applies to                               */
  var painter = null;     /* the look Format Painter took; null: none        */
  var controls = {};      /* the ribbon's controls that show the selection's
                           * state, by name (buildHome, buildInsert)         */
  rib.className = 'rib';
  rib.setAttribute('role', 'toolbar');
  ribBody.className = 'ribb';
  var ACCENT = '#7719aa';   /* the ribbon's accent: the colour of its chosen tab */
  /* A small drawing for a button, in a 20 x 20 box: its layers, one after
   * the other with "|" between them, each an SVG path. A layer by itself is
   * an outline in the button's colour; one that begins with a letter and a
   * colon is something else - "a:" an outline in the ribbon's accent, "t:" a
   * shape filled with a tint of the accent (what gives a drawing a body),
   * "f:" one filled with the accent, "d:" one filled with the button's
   * colour (a dot), "b:" a heavier outline (a letter). The outlines are 1.5
   * wide with round ends and corners, the shapes' corners rounded, as the
   * icons of today's Office are drawn (icon). A shape of the Draw tab is a
   * drawing of one layer (shapeButton). */
  var ICONS = {
    undo: 'M7.5 4L4 7.5 7.5 11M4 7.5h7.5a4.75 4.75 0 010 9.5H9',
    redo: 'M12.5 4L16 7.5 12.5 11M16 7.5H8.5a4.75 4.75 0 000 9.5H11',
    cut: 'M7.4 12.9L14 3.5M12.6 12.9L6 3.5|a:M3.75 15a2.25 2.25 0 104.5 0 2.25 2.25 0 10-4.5 0' +
         'M11.75 15a2.25 2.25 0 104.5 0 2.25 2.25 0 10-4.5 0',
    copy: 't:M8 6.5h7A1.5 1.5 0 0116.5 8v8a1.5 1.5 0 01-1.5 1.5H8A1.5 1.5 0 016.5 16V8A1.5 1.5 0 018 6.5z' +
          '|M8 6.5h7A1.5 1.5 0 0116.5 8v8a1.5 1.5 0 01-1.5 1.5H8A1.5 1.5 0 016.5 16V8A1.5 1.5 0 018 6.5z' +
          '|a:M13.5 4V4A1.5 1.5 0 0012 2.5H5A1.5 1.5 0 003.5 4v8A1.5 1.5 0 005 13.5',
    painter: 't:M4.5 3.5h8.5a1 1 0 011 1v3a1 1 0 01-1 1H4.5a1 1 0 01-1-1v-3a1 1 0 011-1z' +
             '|M4.5 3.5h8.5a1 1 0 011 1v3a1 1 0 01-1 1H4.5a1 1 0 01-1-1v-3a1 1 0 011-1z' +
             '|M14 6h1.5a1 1 0 011 1v3a1 1 0 01-1 1H10a1 1 0 00-1 1v1|a:M8 13h2v3.5a1 1 0 01-2 0z',
    paste: 't:M6 4.5h8A1.5 1.5 0 0115.5 6v10a1.5 1.5 0 01-1.5 1.5H6A1.5 1.5 0 014.5 16V6A1.5 1.5 0 016 4.5z' +
           '|M7 4.5H6A1.5 1.5 0 004.5 6v10A1.5 1.5 0 006 17.5h8a1.5 1.5 0 001.5-1.5V6A1.5 1.5 0 0014 4.5h-1' +
           '|a:M8 3h4a1 1 0 011 1v1a1 1 0 01-1 1H8a1 1 0 01-1-1V4a1 1 0 011-1z|M7.5 10h5M7.5 13h3',
    bullets: 'f:M2.75 5a1.25 1.25 0 102.5 0 1.25 1.25 0 10-2.5 0M2.75 10a1.25 1.25 0 102.5 0 1.25 1.25 0 10-2.5 0' +
             'M2.75 15a1.25 1.25 0 102.5 0 1.25 1.25 0 10-2.5 0|M8.5 5h8.5M8.5 10h8.5M8.5 15h8.5',
    numbers: 'a:M3 5l1.4-1v4.2M2.8 12.4a1.3 1.3 0 012.5.5c0 1-2.5 1.6-2.5 3h2.6|M8.5 6h8.5M8.5 14h8.5',
    clear: 'M3.5 15.5L7.5 4.5l4 11M4.9 11.8h5.2|a:M13 12.5l4 4M17 12.5l-4 4',
    outdent: 'M9 5h8M9 10h8M9 15h8|a:M5.5 7.5L3 10l2.5 2.5',
    indent: 'M9 5h8M9 10h8M9 15h8|a:M3 7.5L5.5 10 3 12.5',
    align: 'M3 5h14M3 15h14|a:M3 10h9', alignc: 'M3 5h14M3 15h14|a:M5.5 10h9', alignr: 'M3 5h14M3 15h14|a:M8 10h9',
    tag: 't:M3.5 4.5a1 1 0 011-1h5.1a1 1 0 01.7.3l6 6a1 1 0 010 1.4l-5.1 5.1a1 1 0 01-1.4 0l-6-6a1 1 0 01-.3-.7z' +
         '|M3.5 4.5a1 1 0 011-1h5.1a1 1 0 01.7.3l6 6a1 1 0 010 1.4l-5.1 5.1a1 1 0 01-1.4 0l-6-6a1 1 0 01-.3-.7z' +
         '|f:M6 7.1a1.1 1.1 0 102.2 0 1.1 1.1 0 10-2.2 0',
    spell: 'M2.5 14L6 4.5 9.5 14M3.8 10.6h4.4|a:M10.5 13l2.6 2.6L18 9',
    picture: 't:M3.5 13.8l3.8-3.9a1 1 0 011.4 0L12 13.1l1.2-1.2a1 1 0 011.4 0l1.9 1.9V15a1.5 1.5 0 01-1.5 1.5H5' +
             'A1.5 1.5 0 013.5 15z|M5 3.5h10A1.5 1.5 0 0116.5 5v10a1.5 1.5 0 01-1.5 1.5H5A1.5 1.5 0 013.5 15V5' +
             'A1.5 1.5 0 015 3.5z|a:M3.6 13.7l3.7-3.8a1 1 0 011.4 0L13 14.2M11.9 13.1l1.3-1.2a1 1 0 011.4 0l1.8 1.8' +
             '|f:M11.5 7.4a1.3 1.3 0 102.6 0 1.3 1.3 0 10-2.6 0',
    table: 't:M4.5 3.5h11A1.5 1.5 0 0117 5v3H3V5a1.5 1.5 0 011.5-1.5z' +
           '|M4.5 3.5h11A1.5 1.5 0 0117 5v10a1.5 1.5 0 01-1.5 1.5h-11A1.5 1.5 0 013 15V5a1.5 1.5 0 011.5-1.5z' +
           '|M3 8h14M3 12.2h14M7.7 8v8.5M12.3 8v8.5',
    link: 'M8 12l4-4|M9 6.6l1.5-1.5a3.2 3.2 0 014.5 4.5L13.5 11|a:M11 13.4l-1.5 1.5a3.2 3.2 0 01-4.5-4.5L6.5 9',
    pen: 't:M13.2 3.6a1.6 1.6 0 012.3 0l.9.9a1.6 1.6 0 010 2.3L7.5 15.7l-4 1 1-4z' +
         '|M13.2 3.6a1.6 1.6 0 012.3 0l.9.9a1.6 1.6 0 010 2.3L7.5 15.7l-4 1 1-4z|M11.8 5l3.2 3.2',
    collapse: 'M5 12.5l5-5 5 5', chev: 'M5.5 7.5L10 12l4.5-4.5',
    save: 'M4.5 3h8.6a1 1 0 01.7.3l2.9 2.9a1 1 0 01.3.7v8.6a1.5 1.5 0 01-1.5 1.5h-11A1.5 1.5 0 013 15.5v-11' +
          'A1.5 1.5 0 014.5 3z|M6.5 3.2v3.3a.5.5 0 00.5.5h5a.5.5 0 00.5-.5V3.2' +
          '|t:M6 17v-5a1 1 0 011-1h6a1 1 0 011 1v5z|a:M6 17v-5a1 1 0 011-1h6a1 1 0 011 1v5',
    print: 'M6 7V4a1 1 0 011-1h6a1 1 0 011 1v3|M6 14.5H4a1 1 0 01-1-1v-5A1.5 1.5 0 014.5 7h11A1.5 1.5 0 0117 8.5v5' +
           'a1 1 0 01-1 1h-2|t:M6 11.5h8V16a1 1 0 01-1 1H7a1 1 0 01-1-1z|a:M6 11.5h8V16a1 1 0 01-1 1H7a1 1 0 01-1-1z',
    authors: 't:M4.5 7a3 3 0 106 0 3 3 0 10-6 0|M4.5 7a3 3 0 106 0 3 3 0 10-6 0' +
             '|M2 16.5c0-2.6 2.5-4.3 5.5-4.3s5.5 1.7 5.5 4.3|a:M16.5 4v12.5',
    type: 'M6.5 3.5c1.9 0 3.5.9 3.5 2.6 0-1.7 1.6-2.6 3.5-2.6M6.5 16.5c1.9 0 3.5-.9 3.5-2.6 0 1.7 1.6 2.6 3.5 2.6' +
          'M10 6.1v7.8|a:M8.2 10h3.6',
    lasso: 't:M10 3.5c4 0 7 2.1 7 4.9s-3 4.9-7 4.9-7-2.1-7-4.9 3-4.9 7-4.9z' +
           '|M10 3.5c4 0 7 2.1 7 4.9s-3 4.9-7 4.9-7-2.1-7-4.9 3-4.9 7-4.9z|a:M6.2 12.6c-.2 1.7-1.6 2.3-1.9 4.2',
    hand: 'M7 10V5.5a1 1 0 012 0V9M9 9V4a1 1 0 012 0v5M11 9V5a1 1 0 012 0v4M13 9.5V7a1 1 0 012 0v5c0 3-2 5-5 5-2 ' +
          '0-3-1-4-2l-3-4a1 1 0 012-1.5l1 1',
    eraser: 't:M4.3 12.2L8 8.5l5 5-2.9 3H7.3l-3-3a.9.9 0 010-1.3z|M4.3 12.2l6.4-6.4a1.5 1.5 0 012.1 0l3.4 3.4a1.5 ' +
            '1.5 0 010 2.1L10.6 17H7.3l-3-3a1.3 1.3 0 010-1.8z|M8 8.5l5 5|a:M11.5 17H17',
    colourwidth: 't:M10 3a7 7 0 100 14c1 0 1.5-.8 1.5-1.6s.7-1.9 2-1.9H15a2 2 0 002-2c0-4.5-3-8.5-7-8.5z' +
                 '|M10 3a7 7 0 100 14c1 0 1.5-.8 1.5-1.6s.7-1.9 2-1.9H15a2 2 0 002-2c0-4.5-3-8.5-7-8.5z' +
                 '|#d13438:M5 10a1.1 1.1 0 102.2 0 1.1 1.1 0 10-2.2 0|#f2a82f:M7 6.6a1.1 1.1 0 102.2 0 1.1 1.1 0 10-2.2 0' +
                 '|#0f6cbd:M11 6.6a1.1 1.1 0 102.2 0 1.1 1.1 0 10-2.2 0',
    inspace: 'M3 10h14|a:M10 7.5V3M7.8 5.2L10 3l2.2 2.2M10 12.5V17M7.8 14.8L10 17l2.2-2.2',
    del: 'M4 5.5h12M8 5.5V4.3a1 1 0 011-1h2a1 1 0 011 1v1.2M5.5 5.5l.7 10.1A1.5 1.5 0 007.7 17h4.6a1.5 1.5 0 001.5-1.4' +
         'l.7-10.1|a:M8.5 8.5V14M11.5 8.5V14',
    arrange: 'M4.5 3.5h6a1 1 0 011 1v6a1 1 0 01-1 1h-6a1 1 0 01-1-1v-6a1 1 0 011-1z' +
             '|t:M9.5 8.5h6a1 1 0 011 1v6a1 1 0 01-1 1h-6a1 1 0 01-1-1v-6a1 1 0 011-1z' +
             '|a:M9.5 8.5h6a1 1 0 011 1v6a1 1 0 01-1 1h-6a1 1 0 01-1-1v-6a1 1 0 011-1z',
    rotate: 'M15.7 7.3A6 6 0 1016 11.5|a:M16.3 3.5v4h-4'
  };
  /*
  * Function: icon
  *
  * Description: The small drawing of a button: the layers ICONS has under name
  *              (see there), each a path in a box of 20 by 20 - an outline in the
  *              button's colour or in the accent, or a shape filled with a tint
  *              of the accent, with the accent, with the button's colour or with
  *              a colour the layer names. What has a colour of its own says it as
  *              an attribute (#rrggbb), by which the page's style draws it in the
  *              button's colour where the button cannot be used (app.c:
  *              .rbtn:disabled .ric). Returns the SVG element, of the class ric -
  *              an empty drawing for a name ICONS does not have.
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
  *   2026-12-22  Bruli       Claude       Layers: outlines, the accent, tinted shapes (today's look)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function icon(name) {
    var svg = document.createElementNS(SVGNS, 'svg'), layers = String(ICONS[name] || '').split('|'), k, at, kind, path;
    svg.setAttribute('viewBox', '0 0 20 20');
    svg.setAttribute('width', '20');
    svg.setAttribute('height', '20');
    svg.setAttribute('aria-hidden', 'true');
    svg.setAttribute('class', 'ric');
    for (k = 0; k < layers.length; k++) {
      /* a path has no colon: one before it ends the layer's kind */
      at = layers[k].indexOf(':');
      kind = at > 0 ? layers[k].slice(0, at) : '';
      path = document.createElementNS(SVGNS, 'path');
      path.setAttribute('d', at > 0 ? layers[k].slice(at + 1) : layers[k]);
      if (kind === 't' || kind === 'f' || kind === 'd' || kind.charAt(0) === '#') {
        path.setAttribute('stroke', 'none');
        path.setAttribute('fill', kind === 'd' ? 'currentColor' : kind.charAt(0) === '#' ? kind : ACCENT);
        if (kind === 't') path.setAttribute('fill-opacity', '.16');
      } else {
        path.setAttribute('fill', 'none');
        path.setAttribute('stroke', kind === 'a' ? ACCENT : 'currentColor');
        path.setAttribute('stroke-width', kind === 'b' ? '2.2' : '1.5');
        path.setAttribute('stroke-linecap', 'round');
        path.setAttribute('stroke-linejoin', 'round');
      }
      svg.appendChild(path);
    }
    return svg;
  }
  /*
  * Function: chevron
  *
  * Description: The small arrow that says a button opens a menu - a chevron, as
  *              today's ribbons draw it, in place of a filled triangle. Returns
  *              the SVG element (icon), with the class rchev by which the page's
  *              style sizes it.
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
  *   2026-12-22  Bruli       Claude       New (the ribbon's drawings in today's look)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function chevron() {
    var svg = icon('chev');
    svg.setAttribute('class', 'ric rchev');
    return svg;
  }
  /*
  * Function: button
  *
  * Description: Adds a button of the ribbon to parent and returns it: its tooltip
  *              and label are the text of key; draw names its drawing (icon),
  *              text is what it says - true for the text of key itself, a string
  *              for that string, nothing for a button that is its drawing alone;
  *              act(button) is what a click does; big makes it one of the large
  *              buttons.
  *
  *              The text selected on the page stays selected: the button takes no
  *              focus from it (its mousedown is not let through), and the
  *              selection as it was last seen is put back before act is called
  *              (restoreRange). What this server cannot do has no button, not a
  *              grey one.
  *
  * Parameters:
  *
  *       Parameter  Datatype                   Input/Output/Both
  *       parent     Element                    IN/OUT
  *       key        string                     IN
  *       draw       string or null             IN
  *       text       boolean or string or null  IN
  *       act        function                   IN
  *       big        boolean                    IN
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
    b.addEventListener('mousedown', function (e) { e.preventDefault(); });
    b.addEventListener('click', function () { restoreRange(); act(b); });
    parent.appendChild(b);
    return b;
  }
  /*
  * Function: group
  *
  * Description: Adds a group to a tab's body parent: its rows of controls, and
  *              its name - the text of key - below them. Returns the element the
  *              rows go into.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       parent     Element   IN/OUT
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
  /*
  * Function: row
  *
  * Description: Adds a row of controls to parent, and returns it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       parent     Element   IN/OUT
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
  function row(parent) {
    var r = document.createElement('div');
    r.className = 'rrow';
    parent.appendChild(r);
    return r;
  }
  /*
  * Function: choice
  *
  * Description: Adds a list of the ribbon to parent and returns it: its tooltip
  *              the text of key, its choices values, its class cls; choosing one
  *              calls act(value) with the selection on the page put back first -
  *              the list had the focus while it was open.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       parent     Element   IN/OUT
  *       key        string    IN
  *       values     Array     IN
  *       act        function  IN
  *       cls        string    IN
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
  /*
  * Function: colourButton
  *
  * Description: Adds a colour button to parent and returns it: the letter it
  *              shows, with the colour chosen last under it - first to begin with
  *              -, which a click applies again (act(colour)); and beside it the
  *              button that opens the list of OneNote's colours (PALETTE) to
  *              choose another from, which is applied at once.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       parent     Element   IN/OUT
  *       key        string    IN
  *       letter     string    IN
  *       first      string    IN
  *       act        function  IN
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
    var more = button(wrap, key, null, null, function () { menuToggle(menu); });
    more.className = 'rbtn rdrop';
    more.appendChild(chevron());
    wrap.appendChild(menu);
    parent.appendChild(wrap);
    return b;
  }

  var tabs = document.createElement('div');   /* the row of the tabs' buttons */
  var tabRow = [];        /* the tabs: {t, b}, the button and the body it shows */
  tabs.className = 'rtabs';
  /*
  * Function: tab
  *
  * Description: Adds a tab to the ribbon and returns its button: key names it,
  *              build(body) fills its body with groups. A click shows its body
  *              and hides the others', and opens the ribbon where it was folded.
  *              A tab with act has no body to show: the click does act instead
  *              (Print).
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       key        string            IN
  *       build      function or null  IN
  *       act        function or null  IN
  *
  * Side effects: Changes body, ribBody, tabRow and tabs.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
    tabs.appendChild(t);
    ribBody.appendChild(b);
    tabRow.push({ t: t, b: b });
    return t;
  }

  /* Paragraph Alignment (onepkg.h, ONE_ALIGN_*) */
  var ALIGN_MENU = [['js.one.rib.alignleft', 0, 'align'], ['js.one.rib.aligncentre', 1, 'alignc'],
                    ['js.one.rib.alignright', 2, 'alignr']];
  /*
  * Function: buildHome
  *
  * Description: Fills the Home tab, as OneNote Online has it: Undo and Redo; the
  *              clipboard - Paste, Cut and Copy with their keys in the tooltip,
  *              as the keys work where the buttons cannot, and Format Painter;
  *              the text - font, size, bullets, numbering, Clear Formatting, the
  *              looks of a run, the two colours, the level and Paragraph
  *              Alignment; the paragraph styles, five in the row and the rest in
  *              a menu; Tags; and Spelling. The controls that show the state of
  *              the selection are kept (controls) for showLook.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       b          Element   IN/OUT
  *
  * Side effects: Changes controls.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
    controls.font = choice(r1, 'js.one.rib.font', FONTS, function (v) { exec('fontName', fontCss(v)); }, 'rfont');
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
    controls.align = menuButton(r2, 'js.one.rib.align', 'align', 'ralign', ALIGN_MENU, function (v) {
      closeMenus(null);
      setAlign(v);
    }, true);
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
    var moreStyles = button(r1, 'js.one.rib.morestyles', null, null, function () { menuToggle(more); });
    moreStyles.className = 'rbtn rmore';
    moreStyles.appendChild(chevron());
    /* Tags, as OneNote has them: its built-in ones, those the page has
     * besides, and Remove Tag (tagMenu) */
    g = group(b, 'js.one.rib.gtags');
    r1 = document.createElement('span');
    r1.className = 'rcol';
    g.appendChild(r1);
    more = dropMenu(r1, 'rtags');
    controls.tag = button(r1, 'js.one.rib.tag', 'tag', true, function () {
      tagMenu(more);
      menuToggle(more);
    }, true);
    controls.tag.title = T('js.one.rib.tagtip').replace('{1}', keyOf('1'));
    controls.tag.lastChild.appendChild(chevron());
    r1.insertBefore(controls.tag, more);
    g = group(b, 'js.one.rib.gspell');
    controls.spell = button(g, 'js.one.rib.spelling', 'spell', true, toggleSpelling, true);
  }
  /*
  * Function: styleTile
  *
  * Description: Adds the tile of the paragraph style k (STYLES) to parent - the
  *              row of styles or the menu of the rest - and returns it: its name
  *              written in the style's own font and colour; a click gives the
  *              paragraphs selected that style, and closes the menu the tile is
  *              in.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       parent     Element   IN/OUT
  *       k          number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A style's font with the server's copy of it after it (fontCss)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function styleTile(parent, k) {
    var t = document.createElement('button'), st = STYLES[k];
    t.type = 'button';
    t.className = 'rtile';
    t.textContent = T(STYLE_NAMES[k]);
    t.title = T(STYLE_NAMES[k]);
    t.style.fontFamily = fontCss(st.f);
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
   * Pictures -, Links - Link. A group each, side by side */
  var TABLE_GRID_COLS = 8, TABLE_GRID_ROWS = 6;
  /*
  * Function: buildInsert
  *
  * Description: Fills the Insert tab, as OneNote has it, a group each: Tables -
  *              Table, whose grid chooses how many columns and rows, up to
  *              TABLE_GRID_COLS by TABLE_GRID_ROWS -, Images - Pictures -, and
  *              Links - Link, with its key in the tooltip.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       b          Element   IN/OUT
  *
  * Side effects: Changes controls.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
    controls.link = button(group(b, 'js.one.rib.glinks'), 'js.one.rib.link', 'link', true, linkDialog, true);
    controls.link.title = T('js.one.link.tip').replace('{1}', keyOf('K'));
  }
  /*
  * Function: tableGrid
  *
  * Description: Shows the table grid with c columns and r rows marked, and says
  *              the size above it (head); with none marked the heading says what
  *              the grid is for.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       head       Element   IN/OUT
  *       grid       Element   IN/OUT
  *       c          number    IN
  *       r          number    IN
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
  /*
  * Function: menuButton
  *
  * Description: Adds a button with its menu below it to parent and returns the
  *              button: key names it, draw is its drawing, cls the menu's class;
  *              items are the menu's entries - [key of the text, value] and the
  *              entry's drawing where it has one -, each doing act(value). bare
  *              makes the button its drawing alone, its name in its tooltip. The
  *              entries' buttons are kept with the button (oneItems), so that the
  *              one that is in effect can be marked (showLook).
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       parent     Element         IN/OUT
  *       key        string          IN
  *       draw       string          IN
  *       cls        string          IN
  *       items      Array of Array  IN
  *       act        function        IN
  *       bare       boolean         IN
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
  function menuButton(parent, key, draw, cls, items, act, bare) {
    var wrap = document.createElement('span'), menu, b, k;
    wrap.className = 'rcol';
    parent.appendChild(wrap);
    menu = dropMenu(wrap, cls);
    b = button(wrap, key, draw, bare ? null : true, function () { menuToggle(menu); });
    wrap.insertBefore(b, menu);
    b.appendChild(chevron());
    b.oneItems = [];
    for (k = 0; k < items.length; k++) {
      (function (v, drawn) {
        b.oneItems.push({ b: button(menu, items[k][0], drawn || null, true, function () { act(v); }), v: v });
      })(items[k][1], items[k][2]);
    }
    return b;
  }
  /*
  * Function: buildDraw
  *
  * Description: Fills the Draw tab, as OneNote for Windows has it: Tools - Type,
  *              Lasso Select, Panning Hand, the eraser with its sizes, the
  *              favourite pens in two rows with all pens in their menu, and Color
  *              & Thickness; Shapes - lines, shapes and axes, with Lock Drawing
  *              Mode and Snap to Grid in their menu; Edit - Insert Space, Delete,
  *              Arrange and Rotate with their menus.
  *
  *              Not Convert (Ink to Text, Ink to Math): OneNote for Windows hands
  *              ink to the handwriting recognition of Windows on the user's
  *              computer and Ink to Math to a service of Microsoft 365, neither
  *              of which a server of one's own has. The buttons are kept (inkCtl)
  *              for inkUi and inkEditUi.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       b          Element   IN/OUT
  *
  * Side effects: Changes inkCtl and inkState.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
      var drop = button(wrap, 'js.one.rib.erasers', null, null, function () { menuToggle(m); });
      drop.className = 'rbtn rdrop';
      drop.appendChild(chevron());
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
      var drop = button(gal, 'js.one.rib.morepens', null, null, function () { menuToggle(m); });
      drop.className = 'rbtn rmore';
      drop.appendChild(chevron());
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
      var drop = button(gal, 'js.one.rib.moreshapes', null, null, function () { menuToggle(m); });
      drop.className = 'rbtn rmore';
      drop.appendChild(chevron());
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
  /*
  * Function: buildView
  *
  * Description: Fills the View tab: Hide Authors, which shows as pressed while
  *              the initials beside the paragraphs are hidden (authorsShow). Not
  *              the Immersive Reader: a service of Microsoft's, which a server of
  *              one's own has not.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       b          Element   IN/OUT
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
  function buildView(b) {
    var hide = button(group(b, 'js.one.rib.gauthors'), 'js.one.rib.authors', 'authors', true, function (btn) {
      var now = !/(^| )noauthors\b/.test(body.className);
      authorsShow(now);
      btn.className = now ? 'rbtn big on' : 'rbtn big';
      btn.setAttribute('aria-pressed', now ? 'true' : 'false');
    }, true);
    hide.title = T('js.one.rib.authorstip');
    hide.className = authorsHidden() ? 'rbtn big on' : 'rbtn big';
    hide.setAttribute('aria-pressed', authorsHidden() ? 'true' : 'false');
  }

  /*
  * Function: buildFile
  *
  * Description: Fills the File tab: Save, which sends at once what is not saved
  *              yet (saveNow), and Print, the browser's printing of the page.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       b          Element   IN/OUT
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

  /* ---- the font box's fonts (GET onefonts) ------------------------------- */
  /* The font box lists OneNote Online's eleven fonts (FONTS). The editors
   * of text, sheets and slides list every font the server has, as
   * LibreOffice draws their text there. Here the browser draws the text, so
   * from 1.0.1750 the box offers, besides its own, those fonts of the
   * server (GET onefonts: app.c, h_onenote_fonts - those whose names a
   * run of a page can carry, see lookOf) that this browser can draw: one
   * it cannot draw it would show in another font, and choosing it would
   * change nothing the user sees. From 1.0.1760 the server gives its
   * pages its fonts (the stylesheet onefonts.css declares them, and the
   * browser fetches the ones a page uses): the answer names those families
   * too (web), and they are listed as they are (fontsGiven); what follows
   * is for a font the server has and does not give. A font is one the
   * browser can draw
   * if a text set in it is not as wide as the same text in the generic
   * family the browser falls back to - measured on a canvas, which every
   * browser this page runs in has, with a text of Latin letters and one of
   * other scripts' letters (FONT_TEXTS), so that a font without Latin
   * letters is found too. A font that has none of these letters - one of
   * symbols at places of private use, say - is not found, and not offered:
   * text typed in it would be drawn in another font as well. */
  var FONT_TEXTS = ['mmmmmmmmmmlli10OQ@W',
                    '\u03b1\u03b2\u03c9\u0436\u0448\u044b\u05d0\u05d1\u05e9\u0627\u0628\u062c\u0915\u0916' +
                    '\u0e01\u0e02\u6f22\u5b57\u3042\u30a2\ud55c\uae00'];
  var FONT_GENERIC = ['monospace', 'sans-serif', 'serif'];
  var fontList = FONTS;   /* what the font box offers, in its order (fontsFill) */
  var fontProbe = null;   /* what measures a font: {c, w} - a canvas's 2D
                           * context, and how wide each test text is in each
                           * generic family (w[text][family]); null before the
                           * first font is asked about, false where there is
                           * no canvas                                        */
  /*
  * Function: fontWidth
  *
  * Description: How wide the canvas c draws text in the font family - a family's
  *              name in quotation marks, or nothing - before the generic family
  *              generic. The generic family alone is set first: a description the
  *              browser does not take leaves the canvas's font as it was, which
  *              then is the generic one and not the font measured before.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       c          CanvasRenderingContext2D  IN/OUT
  *       family     string                    IN
  *       generic    string                    IN
  *       text       string                    IN
  *
  * Side effects: Sets the canvas's font.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the server's fonts in the font box)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontWidth(c, family, generic, text) {
    c.font = '72px ' + generic;
    if (family) c.font = '72px ' + family + ', ' + generic;
    return c.measureText(text).width;
  }
  /*
  * Function: fontHere
  *
  * Description: Whether this browser can draw the font name: one of the test
  *              texts set in "name, then a generic family" is wider or narrower
  *              than in that generic family alone, for one of the three at least
  *              (a font the browser does not have falls back to the generic one
  *              each time, and so does one that is a generic family's own font -
  *              for that family, not for the other two). A name with a quote or a
  *              backslash - which would end the name in the font's description -
  *              is no font of the box, and without a canvas none is.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       name       string    IN
  *
  * Side effects: Changes fontProbe.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the server's fonts in the font box)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontHere(name) {
    var c, j, k, here = false;
    if (fontProbe === null) {
      c = document.createElement('canvas');
      c = c.getContext ? c.getContext('2d') : null;
      fontProbe = c ? { c: c, w: [] } : false;
      for (j = 0; c && j < FONT_TEXTS.length; j++) {
        fontProbe.w.push([]);
        for (k = 0; k < FONT_GENERIC.length; k++) fontProbe.w[j].push(fontWidth(c, '', FONT_GENERIC[k], FONT_TEXTS[j]));
      }
    }
    if (!fontProbe || /["\\]/.test(name)) return false;
    for (j = 0; !here && j < FONT_TEXTS.length; j++)
      for (k = 0; !here && k < FONT_GENERIC.length; k++)
        here = fontWidth(fontProbe.c, '"' + name + '"', FONT_GENERIC[k], FONT_TEXTS[j]) !== fontProbe.w[j][k];
    return here;
  }
  /*
  * Function: fontCss
  *
  * Description: The font name as a style and the browser's font command take it,
  *              which read it as CSS: the family in quotation marks - a word that
  *              begins with a digit is no word of CSS, and "LM Sans Quot 8"
  *              unquoted would change nothing -, and after it the family as a
  *              rule declares it (FONT_FACE), which the browser draws with where
  *              it knows no font of that family: the reader's own font by its
  *              full name, or the server's copy. Whoever reads a font back takes
  *              the first of the two (family). The names of the box have no
  *              quotation mark and no backslash in them (fontHere).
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
  *   2026-12-22  Bruli       Claude       New (the server's fonts in the font box)
  *   2026-12-23  Bruli       Claude       The family, then the server's copy of it (FONT_SERVED)
  *   2026-12-23  Bruli       Claude       The second name is the family as a rule declares it (FONT_FACE)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontCss(name) {
    return '"' + name + '","' + name + FONT_FACE + '"';
  }
  /*
  * Function: fontNamed
  *
  * Description: The font of the box's list that name names - a font's name is the
  *              same in any case of its letters - as the list spells it; an empty
  *              string where the list has no such font.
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
  *   2026-12-22  Bruli       Claude       New (the server's fonts in the font box)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontNamed(name) {
    var low = String(name).toLowerCase(), k, found = '';
    for (k = 0; !found && k < fontList.length; k++) if (fontList[k].toLowerCase() === low) found = fontList[k];
    return found;
  }
  /*
  * Function: fontsFill
  *
  * Description: Makes the font box offer its own fonts and more, the fonts of the
  *              server this browser can draw: all of them in the order of the
  *              alphabet, so that one is found among many. With no font more the
  *              box stays as it is, OneNote's fonts in OneNote's order. The box
  *              goes on showing the font it showed, and then the caret's: that
  *              may be one the box did not have before (showLook).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       more       Array     IN
  *
  * Side effects: Changes controls and fontList.
  *               Writes the font box's choices anew.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the server's fonts in the font box)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontsFill(more) {
    var all = FONTS.concat(more), was = controls.font.value, k, o;
    if (!more.length) return;
    all.sort(function (a, b) {
      var x = a.toLowerCase(), y = b.toLowerCase();
      return x < y ? -1 : x > y ? 1 : 0;
    });
    while (controls.font.firstChild) controls.font.removeChild(controls.font.firstChild);
    for (k = 0; k < all.length; k++) {
      o = document.createElement('option');
      o.value = all[k];
      o.textContent = all[k];
      controls.font.appendChild(o);
    }
    fontList = all;
    controls.font.value = was;
    showLook();
  }
  /*
  * Function: fontNew
  *
  * Description: Whether name is a font the box can take and does not have yet: a
  *              text that is a name a run can carry (FONT_NAME) - the lists are
  *              the server's, read as what they are, and the box offers nothing
  *              the page would not send -, and neither one of OneNote's own fonts
  *              nor one of found, in any case of its letters.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       name       string    IN
  *       found      Array     IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-23  Bruli       Claude       New (the server's fonts given to the page as web fonts)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontNew(name, found) {
    var low = typeof name === 'string' && FONT_NAME.test(name) ? name.toLowerCase() : '', have = !low, j;
    for (j = 0; !have && j < FONTS.length; j++) have = FONTS[j].toLowerCase() === low;
    for (j = 0; !have && j < found.length; j++) have = found[j].toLowerCase() === low;
    return !have;
  }
  /*
  * Function: fontsGiven
  *
  * Description: Of the families the server gives its pages as web fonts (web: the
  *              stylesheet onefonts.css declares each, and the browser fetches
  *              the ones a page uses and its machine lacks), those the box can
  *              take and does not have yet (fontNew), in the server's order. None
  *              in a browser from before web fonts in this form - one without the
  *              FontFace interface does not read WOFF2 either (Internet Explorer
  *              11) -, where the box goes by what the machine has, as it did
  *              before 1.0.1760.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       web        Array     IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-23  Bruli       Claude       New (the server's fonts given to the page as web fonts)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontsGiven(web) {
    var found = [], k;
    for (k = 0; window.FontFace && k < web.length; k++) if (fontNew(web[k], found)) found.push(web[k]);
    return found;
  }
  /*
  * Function: fontsSheet
  *
  * Description: Makes sure the page has the rules that declare the server's
  *              fonts: the stylesheet the page came with is empty if the page was
  *              made before the server had its fonts ready (it makes them in the
  *              first seconds after its start), and then it is linked once more -
  *              the empty one was not to be kept, so the browser asks again.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes document.
  *               May add a stylesheet to the page.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-23  Bruli       Claude       New (the server's fonts given to the page as web fonts)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontsSheet() {
    var links = document.querySelectorAll('link[href="onefonts.css"]'), rules = 0, k, l;
    for (k = 0; k < links.length; k++) {
      try {
        rules += links[k].sheet ? links[k].sheet.cssRules.length : 0;
      } catch (e) {
        rules += 0;
      }
    }
    if (rules) return;
    l = document.createElement('link');
    l.rel = 'stylesheet';
    l.href = 'onefonts.css';
    document.body.appendChild(l);
  }
  /*
  * Function: fontsTake
  *
  * Description: Goes through the server's fonts names from at on, forty at a time
  *              - measuring a font takes the browser a moment, and the page is
  *              not to stand still for six hundred of them -, and keeps in found
  *              those the box does not have yet and this browser can draw
  *              (fontHere); the rest of the list follows when the browser has
  *              done what else it has to do, and after the last one the box is
  *              filled (fontsFill). found comes with the fonts the server gives
  *              the page (fontsGiven): those are not measured - the browser would
  *              fetch each to measure it, and it can draw them all.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       names      Array     IN
  *       at         number    IN
  *       found      Array     IN/OUT
  *
  * Side effects: Through fontHere: changes fontProbe. Through fontsFill: changes
  *               fontList and writes the font box's choices anew.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the server's fonts in the font box)
  *   2026-12-22  Bruli       Claude       Begins with the fonts the server gives the page (fontsGiven)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontsTake(names, at, found) {
    var end = Math.min(names.length, at + 40), k;
    for (k = at; k < end; k++) if (fontNew(names[k], found) && fontHere(names[k])) found.push(names[k]);
    if (end < names.length) setTimeout(function () { fontsTake(names, end, found); }, 0);
    else fontsFill(found);
  }
  /*
  * Function: fontsAsk
  *
  * Description: Asks the server which fonts it has (GET onefonts) and, when the
  *              answer has come, has the font box offer them: the ones the server
  *              gives the page as web fonts (web; fontsGiven), for which the page
  *              then has the rules (fontsSheet), and of the others those this
  *              browser can draw with what its machine has (fonts; fontsTake). An
  *              answer that does not come or is no such lists changes nothing:
  *              the box keeps OneNote's fonts. Nothing where the ribbon has no
  *              font box.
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
  *   2026-12-22  Bruli       Claude       New (the server's fonts in the font box)
  *   2026-12-22  Bruli       Claude       The web fonts of the server are listed without being measured
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function fontsAsk() {
    var x;
    if (!controls.font) return;
    x = new XMLHttpRequest();
    x.open('GET', '/oo/s/' + SID + '/onefonts', true);
    x.onreadystatechange = function () {
      var j = null, given;
      if (x.readyState !== 4 || x.status !== 200) return;
      try {
        j = JSON.parse(x.responseText);
      } catch (e) {
        j = null;
      }
      if (!j) return;
      given = Array.isArray(j.web) ? fontsGiven(j.web) : [];
      if (given.length) fontsSheet();
      fontsTake(Array.isArray(j.fonts) ? j.fonts : [], 0, given);
    };
    x.send(null);
  }
  fontsAsk();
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
  /*
  * Function: editableOf
  *
  * Description: The element from node upwards that the user can type in
  *              (contenteditable) - a run that is saved by itself, or an outline
  *              the page rebuilds; null where node is in none.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       node       Node or null  IN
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
  function editableOf(node) {
    return elOf(node, function (a) { return a.getAttribute('contenteditable') === 'true'; });
  }
  /*
  * Function: typedIn
  *
  * Description: True for a key typed into a field of the page - the search box, a
  *              dialog's - and not on the page itself: Delete and Escape are the
  *              field's there.
  *
  * Parameters:
  *
  *       Parameter  Datatype       Input/Output/Both
  *       e          KeyboardEvent  IN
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
  /* another page shown: the caret stays behind on a page nobody sees, and
   * the ribbon would write there - a table, a bullet, saved without a word.
   * Left, as a click elsewhere leaves it: what was typed goes to the
   * section, and the commands wait for a caret on the page shown */
  window.addEventListener('hashchange', function () {
    var a = document.activeElement, sel = window.getSelection && window.getSelection();
    if (a && a !== body && a.blur && editableOf(a)) a.blur();
    if (sel && savedRange) sel.removeAllRanges();
    savedRange = null;
  });
  /*
  * Function: restoreRange
  *
  * Description: Puts the selection back where it was last seen in something that
  *              can be typed in (savedRange), and gives that the focus: a control
  *              of the ribbon that took the focus - a list - or a click that
  *              moved the selection would otherwise leave the command without its
  *              text. Nothing where no selection was seen.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes window.
  *               Moves the selection and the focus.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function restoreRange() {
    var sel = window.getSelection && window.getSelection(), ed;
    if (!savedRange || !sel) return;
    ed = editableOf(savedRange.startContainer);
    if (ed && document.activeElement !== ed) ed.focus();
    sel.removeAllRanges();
    sel.addRange(savedRange);
  }
  /*
  * Function: exec
  *
  * Description: A command of the browser's editing (execCommand) on the selection
  *              last seen: cmd, with value where the command takes one. The look
  *              goes into style attributes, not into the tags of old
  *              (styleWithCSS), which is how the page reads it back (lookOf).
  *              What the selection is in is marked as changed. Nothing where the
  *              selection last seen is in nothing that can be typed in.
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       cmd        string               IN
  *       value      string or undefined  IN
  *
  * Side effects: Edits the page's text or its look. Marks the change (touched).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function exec(cmd, value) {
    if (!savedRange || !editableOf(savedRange.startContainer)) return;
    try { document.execCommand('styleWithCSS', false, true); } catch (e) { /* older browsers */ }
    document.execCommand(cmd, false, value === undefined ? null : value);
    touched(editableOf(savedRange.startContainer));
  }
  /*
  * Function: clip
  *
  * Description: Cut and Copy (cmd 'cut' or 'copy'): the browser's own commands,
  *              which a click may give a page in most browsers; where the browser
  *              does not, the page says the key that does (key, with Ctrl or
  *              Cmd). A cut marks what it was cut from as changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       cmd        string    IN
  *       key        string    IN
  *
  * Side effects: Writes the clipboard and, cutting, edits the page's text. Says
  *               the key (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function clip(cmd, key) {
    var done;
    try { done = document.execCommand(cmd, false, null); } catch (e) { done = false; }
    if (!done) {
      hint(T(cmd === 'cut' ? 'js.one.cutblocked' : 'js.one.copyblocked').replace('{1}', keyOf(key)));
      return;
    }
    if (cmd === 'cut' && savedRange) touched(editableOf(savedRange.startContainer));
  }
  /*
  * Function: paste
  *
  * Description: Paste: the clipboard's text goes in at the selection last seen,
  *              its line ends as line feeds.
  *
  *              The page may read the clipboard only if the browser lets it -
  *              after the user's yes, and in a frame only if the frame was given
  *              clipboard-read: the host's frame by the host's page (allow=, as
  *              Office Online's hosts must give it), this server's own frame
  *              (app.c, frame_page) by the browser, as it is of the same origin.
  *              Where it may not, the page says that Ctrl+V does what the button
  *              cannot: the paste listeners take that (onPaste, and an outline's
  *              own).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Reads the clipboard. Changes the page's text. Says the key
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
  /*
  * Function: setSize
  *
  * Description: Gives the selected text the size v, in points. execCommand knows
  *              the sizes 1 to 7 only: the browser's largest step is applied
  *              first, and the spans that made are then given the size asked for.
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       v          number or string  IN
  *
  * Side effects: Edits the look of the page's text. Marks the change (touched).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: clearLook
  *
  * Description: Clear Formatting: the selected text loses the look of its runs,
  *              and its highlight - which the browser's removeFormat leaves.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Edits the look of the page's text (exec).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function clearLook() {
    exec('removeFormat');
    exec('hiliteColor', 'transparent');
  }
  /*
  * Function: takeLook
  *
  * Description: Format Painter: takes the look of the text at the caret - but not
  *              the blue of a link the caret is in, which is the link's - to give
  *              it to the next text that is selected (the listener of mouseup).
  *              The button shows as pressed until then. Nothing where no
  *              selection was seen.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes controls and painter.
  *               Marks the button.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function takeLook() {
    var n = savedRange && savedRange.startContainer, el;
    if (!n) return;
    el = n.nodeType === 1 ? n : n.parentNode;
    /* not the blue of the link the caret is in: that is the link's */
    painter = lookOf(el, paraOf(el), elOf(el, isLink));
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
    if (p.font !== '-') exec('fontName', fontCss(p.font));
    if (p.size) setSize(p.size / 2);
  });
  /*
  * Function: toggleSpelling
  *
  * Description: Spelling: turns the browser's checking of what can be typed in on
  *              or off, and the button b with it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       b          Element   IN/OUT
  *
  * Side effects: Sets spellcheck on everything that can be typed in.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function toggleSpelling(b) {
    var on = !/ on\b/.test(b.className), k, eds = document.querySelectorAll('[contenteditable="true"]');
    b.className = on ? b.className + ' on' : b.className.replace(/ on\b/g, '');
    for (k = 0; k < eds.length; k++) eds[k].setAttribute('spellcheck', on ? 'true' : 'false');
  }
  /*
  * Function: selectedParas
  *
  * Description: The paragraphs the selection last seen touches, in an outline the
  *              page rebuilds - within a table's cell the cell's paragraphs.
  *              Empty where there is no selection or it is in no such outline.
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
  /*
  * Function: setStyle
  *
  * Description: Gives the paragraphs selected the paragraph style k (STYLES), and
  *              marks their outline as changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       k          number    IN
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
  function setStyle(k) {
    var ps = selectedParas(), j;
    for (j = 0; j < ps.length; j++) styleParagraph(ps[j], k);
    if (ps.length) touched(boxOfPara(ps[0]));
  }
  /*
  * Function: styleParagraph
  *
  * Description: Gives the paragraph p the style k: its number (data-s), as the
  *              view writes it, and its look - font, size, italic and colour - as
  *              the view would draw it (onehtml.c, para_open). The runs of the
  *              paragraph are measured against this look when the paragraph is
  *              sent.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN/OUT
  *       k          number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A style's font with the server's copy of it after it (fontCss)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function styleParagraph(p, k) {
    var st = STYLES[k];
    p.setAttribute('data-s', String(k));
    p.style.fontFamily = fontCss(st.f);
    p.style.fontSize = st.s + 'pt';
    p.style.fontStyle = st.i ? 'italic' : '';
    p.style.color = st.c || '';
  }
  /*
  * Function: setList
  *
  * Description: Bullets ('b') or Numbering ('n') for the paragraphs selected:
  *              they become items of that kind - or, where all of them are
  *              already, plain paragraphs again, as the buttons of OneNote
  *              toggle. The outline's numbers are counted anew, and it is marked
  *              as changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       kind       string    IN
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
  /*
  * Function: setLevel
  *
  * Description: Moves the paragraphs selected in (step 1) or out (-1) by a level,
  *              within the levels 1 to 9. The outline's numbers are counted anew,
  *              and it is marked as changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       step       number    IN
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
  /*
  * Function: textParas
  *
  * Description: The paragraphs of text the selection touches where the page may
  *              give them a look, an alignment, a tag or a link: in an outline it
  *              rewrites, and no paragraph that is a picture.
  *
  *              Where there are none that is said: the command would have done
  *              something, and the user is to know why it did not - the caret is
  *              in no text, or in one of an outline that holds something this
  *              page cannot write anew (an attached file), whose text alone can
  *              be changed.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Says so (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function textParas() {
    var ps = selectedParas(), out = [], k;
    for (k = 0; k < ps.length; k++) if (!isPic(ps[k])) out.push(ps[k]);
    if (!out.length) hint(T('js.one.notext'));
    return out;
  }
  /*
  * Function: setAlign
  *
  * Description: Paragraph Alignment for the paragraphs of text selected: v 0 left
  *              - which is no mark at all -, 1 centred, 2 right (onepkg.h,
  *              ONE_ALIGN_). The outline is marked as changed, and the ribbon
  *              shows the alignment.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       v          number    IN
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
  function setAlign(v) {
    var ps = textParas(), j;
    for (j = 0; j < ps.length; j++) {
      if (v) ps[j].setAttribute('data-al', String(v));
      else ps[j].removeAttribute('data-al');
    }
    if (ps.length) {
      touched(boxOfPara(ps[0]));
      showLook();
    }
  }
  /*
  * Function: alignOf
  *
  * Description: The alignment of the paragraph p as the view wrote it or setAlign
  *              put it (data-al): 0 left, 1 centred, 2 right (onehtml.c,
  *              para_open).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN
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
  function alignOf(p) {
    var a = p.getAttribute('data-al');
    return a === '1' ? 1 : a === '2' ? 2 : 0;
  }
  /* ---- note tags ------------------------------------------------------- */
  /*
  * Function: tagsOf
  *
  * Description: The note tags of p - a paragraph, a picture in its paragraph or a
  *              table - as an array of {d, s, done, made, at}: the tag's
  *              definition, its shape, whether it is done, when it was put there
  *              and when it was done (Time32; 0: now, the server's time).
  *
  *              They are in the element's data-tg, as the view writes them
  *              (onehtml.c, tag_attr): the five with a space between, a semicolon
  *              between the tags. They are drawn as the element's background
  *              (tagsDraw; web/onetags.css), so that nothing of them is among the
  *              text. What a paragraph has goes back with it when it changes
  *              (describePara), and so no tag is lost, whatever it is.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN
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
  function tagsOf(p) {
    var s = p.getAttribute('data-tg'), out = [], gs = s ? s.split(';') : [], k, f;
    for (k = 0; k < gs.length; k++) {
      f = gs[k].split(' ');
      if (f.length === 5) out.push({ d: f[0], s: +f[1], done: +f[2], made: +f[3], at: +f[4] });
    }
    return out;
  }
  /*
  * Function: tagDefs
  *
  * Description: The definitions of note tags the page art has, by name, each {d,
  *              s, ty, hl, lb}: its name, its shape, its number among the user's
  *              tags, the colour it marks text with and its label. Read once from
  *              the elements the view writes after the page's canvas (onehtml.c,
  *              tag_defs) and kept on the page (oneTags); those chosen here are
  *              added to the same (tagFind).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       art        Element   IN/OUT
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
  function tagDefs(art) {
    var is, k, d;
    if (!art.oneTags) {
      art.oneTags = {};
      is = art.querySelectorAll('i.td');
      for (k = 0; k < is.length; k++) {
        d = is[k];
        art.oneTags[d.getAttribute('data-d')] = {
          d: d.getAttribute('data-d'), s: +d.getAttribute('data-sh'), ty: +d.getAttribute('data-ty'),
          hl: d.getAttribute('data-hl') || '', lb: d.getAttribute('data-lb') || ''
        };
      }
    }
    return art.oneTags;
  }
  /*
  * Function: tagArticle
  *
  * Description: The page (article) p is on.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Node      IN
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
  function tagArticle(p) { return elOf(p, function (a) { return a.nodeName === 'ARTICLE'; }); }
  /*
  * Function: tagsPut
  *
  * Description: Sets the tags of p to list - none takes the mark off - and draws
  *              them.
  *
  * Parameters:
  *
  *       Parameter  Datatype               Input/Output/Both
  *       p          Element                IN/OUT
  *       list       Array of object (tag)  IN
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
  function tagsPut(p, list) {
    var s = [], k;
    for (k = 0; k < list.length; k++)
      s.push(list[k].d + ' ' + list[k].s + ' ' + list[k].done + ' ' + list[k].made + ' ' + list[k].at);
    if (s.length) p.setAttribute('data-tg', s.join(';'));
    else p.removeAttribute('data-tg');
    tagsDraw(p);
  }
  /*
  * Function: tagsDraw
  *
  * Description: Draws the tags of p as the view writes them (onehtml.c, tag_css):
  *              the drawing of each shape, a ticked one's where the tag is done,
  *              side by side as the element's background, and the colour of the
  *              first tag that has one behind the text. A tag of shape 0 has no
  *              drawing, but may have a colour.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN/OUT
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
  function tagsDraw(p) {
    var list = tagsOf(p), defs = tagDefs(tagArticle(p)), img = [], hl = '', k, v;
    for (k = 0; k < list.length; k++) {
      v = 'var(--t' + list[k].s;
      if (list[k].s) img.push(list[k].done ? v + 'd,' + v + ',var(--tx)))' : v + ',var(--tx))');
      if (!hl && defs[list[k].d]) hl = defs[list[k].d].hl;
    }
    if (list.length) p.style.setProperty('--tn', String(img.length));
    else p.style.removeProperty('--tn');
    p.style.backgroundImage = img.join(',');
    p.style.backgroundColor = hl ? '#' + hl : '';
  }
  /* seconds from 1970-01-01 to 1980-01-01, where the times of a section
   * begin ([MS-ONE] Time32; onehtml.c, author_attrs has the same number) */
  var TIME32_EPOCH = 315532800;
  /*
  * Function: tagsStamp
  *
  * Description: The change just made was saved at the server's time t32: the tags
  *              of p that the change wrote with that time - one put there (made
  *              0), one ticked (done, at 0) - take it. Without that they would be
  *              written with a new time at every later change of the paragraph,
  *              until the page is read again.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN/OUT
  *       t32        number    IN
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
  function tagsStamp(p, t32) {
    var list = tagsOf(p), k, any = false;
    for (k = 0; k < list.length; k++) {
      if (!list[k].made) { list[k].made = t32; any = true; }
      if (list[k].done && !list[k].at) { list[k].at = t32; any = true; }
    }
    if (any) tagsPut(p, list);
  }
  /*
  * Function: tagsHeld
  *
  * Description: The tags of p as a part of what p holds (contentOf), by which a
  *              change is known: which they are, and whether they are done - not
  *              when, which the section says once it has them.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN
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
  function tagsHeld(p) {
    var list = tagsOf(p), s = '', k;
    for (k = 0; k < list.length; k++) s += ' ' + list[k].d + ':' + list[k].done;
    return s;
  }
  /*
  * Function: tagTicks
  *
  * Description: True for the shapes that are check boxes ([MS-ONE] NoteTagShape):
  *              only these can be ticked. A tag of any other shape is done as it
  *              is put there, at the same moment, as OneNote writes one.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       shape      number    IN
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
  function tagTicks(shape) {
    return (shape >= 1 && shape <= 12) || (shape >= 89 && shape <= 99) ||
           [28, 30, 32, 48, 50, 52, 69, 71, 73].indexOf(shape) >= 0;
  }
  /* OneNote's built-in tags, in its order, which is their number among the
   * user's tags (ActionItemType): the name's text, the shape by [MS-ONE]'s
   * table, the colour it marks a text with. To Do and Project A and B are
   * as real sections have them */
  var TAGS = [
    ['js.one.tag.todo', 3], ['js.one.tag.important', 13], ['js.one.tag.question', 15],
    ['js.one.tag.later', 0, 'ffff00'], ['js.one.tag.definition', 0, '00ff00'], ['js.one.tag.highlight', 136],
    ['js.one.tag.contact', 118], ['js.one.tag.address', 23], ['js.one.tag.phone', 109], ['js.one.tag.web', 125],
    ['js.one.tag.idea', 21], ['js.one.tag.password', 131], ['js.one.tag.critical', 17], ['js.one.tag.projecta', 100],
    ['js.one.tag.projectb', 101], ['js.one.tag.movie', 122], ['js.one.tag.book', 132], ['js.one.tag.music', 121],
    ['js.one.tag.source', 135], ['js.one.tag.blog', 24], ['js.one.tag.persona', 94], ['js.one.tag.personb', 95],
    ['js.one.tag.manager', 96], ['js.one.tag.email', 106], ['js.one.tag.meeting', 12], ['js.one.tag.callback', 10],
    ['js.one.tag.prio1', 28], ['js.one.tag.prio2', 71], ['js.one.tag.client', 8]
  ];
  var TAGS_MAX = 9;     /* tags of one paragraph (onepkg.h, ONE_TAGS_MAX) */
  /*
  * Function: tagBuiltin
  *
  * Description: The built-in tag number k (TAGS) as a definition without a name:
  *              its shape, its number, its colour and its label in the page's
  *              language.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       k          number    IN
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
  function tagBuiltin(k) { return { d: '', s: TAGS[k][1], ty: k, hl: TAGS[k][2] || '', lb: T(TAGS[k][0]) }; }
  /*
  * Function: tagSame
  *
  * Description: True if a and b are the same tag to the user: the same shape,
  *              colour and label. The server finds a page's own definition the
  *              same way (onepkg.c, who_tag).
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       a          object (definition)  IN
  *       b          object (definition)  IN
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
  function tagSame(a, b) { return a.s === b.s && a.hl === b.hl && a.lb === b.lb; }
  /*
  * Function: tagFind
  *
  * Description: The page art's own definition of what t is; where it has none,
  *              null - or, with add, t added under a name of this script's
  *              ("new1", the first that is free), which the server adds to the
  *              section or finds there (onepkg.c, who_tag).
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       art        Element              IN/OUT
  *       t          object (definition)  IN
  *       add        boolean              IN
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
  function tagFind(art, t, add) {
    var defs = tagDefs(art), n, k;
    for (n in defs) if (Object.prototype.hasOwnProperty.call(defs, n) && tagSame(defs[n], t)) return defs[n];
    if (!add) return null;
    for (k = 1; defs['new' + k]; k++) { /* the first name that is free */ }
    n = 'new' + k;
    defs[n] = { d: n, s: t.s, ty: t.ty, hl: t.hl, lb: t.lb };
    return defs[n];
  }
  /*
  * Function: tagAt
  *
  * Description: Which of p's tags is what t is: its place in the list, -1 for
  *              none.
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       p          Element              IN
  *       t          object (definition)  IN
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
  function tagAt(p, t) {
    var list = tagsOf(p), defs = tagDefs(tagArticle(p)), k;
    for (k = 0; k < list.length; k++) if (defs[list[k].d] && tagSame(defs[list[k].d], t)) return k;
    return -1;
  }
  /*
  * Function: setTag
  *
  * Description: The tag t for the paragraphs chosen, as OneNote's button and
  *              Ctrl+1 do it: it is put on those that have it not; where all have
  *              it, a check box that is not ticked is ticked; and where all have
  *              it ticked - or it is no check box - it is taken off. A paragraph
  *              has at most nine tags (onepkg.h, ONE_TAGS_MAX): a tenth is not
  *              put there, and that is said - OneNote does not keep one.
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       t          object (definition)  IN
  *
  * Side effects: Marks the outline as changed (touched). Says that a paragraph is
  *               full (hint).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       Ticking several keeps when one was ticked before
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function setTag(t) {
    var ps = textParas(), lacks = false, open = false, full = false, j, k, list, d;
    for (j = 0; j < ps.length; j++) {
      k = tagAt(ps[j], t);
      lacks = lacks || k < 0;
      open = open || (k >= 0 && tagTicks(t.s) && !tagsOf(ps[j])[k].done);
    }
    for (j = 0; j < ps.length; j++) {
      list = tagsOf(ps[j]);
      k = tagAt(ps[j], t);
      if (lacks && k < 0 && list.length >= TAGS_MAX) full = true;
      if (lacks && k < 0 && list.length < TAGS_MAX) {
        d = tagFind(tagArticle(ps[j]), t, true);
        list.push({ d: d.d, s: d.s, done: tagTicks(d.s) ? 0 : 1, made: 0, at: 0 });
      } else if (!lacks && open) {
        /* (one that is ticked already keeps when it was: with "at" set
         * to 0 the server would write it as ticked now) */
        if (!list[k].done) {
          list[k].done = 1;
          list[k].at = 0;
        }
      } else if (!lacks) {
        list.splice(k, 1);
      }
      tagsPut(ps[j], list);
    }
    if (ps.length) touched(boxOfPara(ps[0]));
    /* said, not passed over: a tenth tag is one OneNote does not keep */
    if (full) hint(T('js.one.tag.full'));
  }
  /*
  * Function: clearTags
  *
  * Description: Remove Tag: takes every tag off the paragraphs chosen, and marks
  *              their outline as changed.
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
  function clearTags() {
    var ps = textParas(), j;
    for (j = 0; j < ps.length; j++) tagsPut(ps[j], []);
    if (ps.length) touched(boxOfPara(ps[0]));
  }
  /*
  * Function: tagMenu
  *
  * Description: Fills the Tags menu as it opens: OneNote's built-in tags in its
  *              order, then the other tags the page has, then Remove Tag. Those
  *              the paragraph at the caret has are marked. The page is the one of
  *              that paragraph, or the page shown where the caret is in none.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       menu       Element   IN/OUT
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
  function tagMenu(menu) {
    var p = savedRange ? paraOf(savedRange.startContainer) : null, art = p ? tagArticle(p) : shownArticle();
    var defs = art ? tagDefs(art) : {}, others = [], n, k, known;
    /*
    * Function: item
    *
    * Description: Adds the entry of the tag t to the menu: its drawing and colour,
    *              its label, marked where the paragraph at the caret has it; a
    *              click puts it on the paragraphs chosen (setTag).
    *
    * Parameters:
    *
    *       Parameter  Datatype             Input/Output/Both
    *       t          object (definition)  IN
    *
    * Side effects: Changes menu.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function item(t) {
      var b = button(menu, 'js.one.rib.tag', null, t.lb, function () {
        closeMenus(null);
        setTag(t);
      }), i = document.createElement('span');
      b.title = t.lb;
      b.setAttribute('aria-label', t.lb);
      i.className = 'rtagi';
      if (t.s) i.style.backgroundImage = 'var(--t' + t.s + ',var(--tx))';
      if (t.hl) i.style.backgroundColor = '#' + t.hl;
      b.insertBefore(i, b.firstChild);
      mark(b, p !== null && tagAt(p, t) >= 0);
    }
    while (menu.firstChild) menu.removeChild(menu.firstChild);
    for (k = 0; k < TAGS.length; k++) item(tagBuiltin(k));
    for (n in defs) {
      if (Object.prototype.hasOwnProperty.call(defs, n) && defs[n].lb) {
        known = false;
        for (k = 0; !known && k < TAGS.length; k++) known = tagSame(defs[n], tagBuiltin(k));
        for (k = 0; !known && k < others.length; k++) known = tagSame(defs[n], others[k]);
        if (!known) others.push(defs[n]);
      }
    }
    if (others.length) menuHead(menu, 'js.one.tag.others');
    for (k = 0; k < others.length; k++) item(others[k]);
    button(menu, 'js.one.tag.remove', 'del', true, function () {
      closeMenus(null);
      clearTags();
    }).className += ' rtagrm';
  }
  /*
  * Function: tagUnder
  *
  * Description: The check box of the page under the pointer, in an outline the
  *              page rewrites: {p, k} - the element it is of and which of its
  *              tags -, or null where there is none.
  *
  *              Each tag's drawing is 18 pixels wide before the text, in the
  *              paragraph's first line (web/onetags.css), which is how the place
  *              is known: the drawings are backgrounds and no elements. A drawing
  *              that is no check box is nothing to click. One of a picture stays
  *              as it is, as the picture does when its outline changes; and while
  *              a tool of the Draw tab is chosen the pointer is the tool's.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       e          MouseEvent  IN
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
  function tagUnder(e) {
    var p = elOf(e.target, function (a) { return a.getAttribute('data-tg') !== null; });
    var r, list, k, n, box = p && !inkState.tool && !isPic(p) ? boxOfPara(p) : null;
    if (!box || box.getAttribute('contenteditable') !== 'true') return null;
    r = p.getBoundingClientRect();
    n = Math.floor((e.clientX - r.left) / 18);
    if (n < 0 || e.clientY - r.top > 20) return null;
    list = tagsOf(p);
    for (k = 0; k < list.length; k++) if (list[k].s && n-- === 0) return tagTicks(list[k].s) ? { p: p, k: k } : null;
    return null;
  }
  document.addEventListener('mousedown', function (e) {
    var u = e.button ? null : tagUnder(e), list;
    if (u) {
      /* the box ticked, or its tick taken away; the caret stays */
      e.preventDefault();
      list = tagsOf(u.p);
      list[u.k].done = list[u.k].done ? 0 : 1;
      list[u.k].at = 0;
      tagsPut(u.p, list);
      touched(boxOfPara(u.p));
    }
  });
  document.addEventListener('mousemove', function (e) {
    var on = tagUnder(e) !== null, was = /(^| )overtag\b/.test(body.className);
    if (on && !was) body.className += ' overtag';
    else if (!on && was) body.className = body.className.replace(/(^| )overtag\b/g, '');
  });
  /*
  * Function: tagsSplit
  *
  * Description: Enter was typed: the browser gave the new paragraph the
  *              attributes of the old one, its tags too. As in OneNote a list of
  *              check boxes goes on with an open one, and any other tag stays
  *              with the text it was put on - also when that text is now the
  *              second of the two paragraphs (Enter at a paragraph's start): the
  *              paragraph without the text gets the open check boxes and nothing
  *              else.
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
  function tagsSplit() {
    var sel = window.getSelection(), p = sel && sel.rangeCount ? paraOf(sel.anchorNode) : null, was, list, on = [], k;
    was = p ? p.previousSibling : null;
    if (!p || p.getAttribute('data-tg') === null || !was || was.nodeType !== 1 || !was.getAttribute('data-tg')) return;
    list = tagsOf(p);
    for (k = 0; k < list.length; k++)
      if (tagTicks(list[k].s)) on.push({ d: list[k].d, s: list[k].s, done: 0, made: 0, at: 0 });
    tagsPut(runsOf(was).length || !runsOf(p).length ? p : was, on);
  }
  document.addEventListener('input', function (e) {
    if (e.inputType === 'insertParagraph' && editableOf(e.target)) tagsSplit();
  });
  document.addEventListener('keydown', function (e) {
    var sel = window.getSelection();
    if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey && e.keyCode === 49 && editableOf(document.activeElement)) {
      e.preventDefault();
      if (sel && sel.rangeCount) savedRange = sel.getRangeAt(0).cloneRange();
      setTag(tagBuiltin(0));
    }
  });
  /*
  * Function: showLook
  *
  * Description: Makes the ribbon show the text at the caret: its font and size -
  *              an empty field where it is none of the list's -, whether it is
  *              bold, italic, underlined, struck through, raised or lowered, its
  *              paragraph's style and alignment, and whether it is a link's.
  *              Nothing before the Home tab is built or a selection was seen.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes controls.
  *               Sets the controls of the ribbon.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       The font by the box's list, in any case of its letters (fontNamed)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function showLook() {
    var n = savedRange && savedRange.startContainer, el, cs, p, k;
    if (!n || !controls.font) return;
    el = n.nodeType === 1 ? n : n.parentNode;
    cs = window.getComputedStyle(el);
    controls.font.value = fontNamed(family(cs));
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
    for (k = 0; k < controls.align.oneItems.length; k++)
      mark(controls.align.oneItems[k].b, para !== null && controls.align.oneItems[k].v === alignOf(para));
    mark(controls.link, elOf(el, isLink) !== null);
  }
  /*
  * Function: mark
  *
  * Description: Shows a button of the ribbon as on or off (the class on,
  *              aria-pressed). Nothing for no button: a tab that is not built.
  *
  * Parameters:
  *
  *       Parameter  Datatype                      Input/Output/Both
  *       b          Element or null or undefined  IN/OUT
  *       on         boolean                       IN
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
  function mark(b, on) {
    if (b) {
      b.className = b.className.replace(/ on\b/g, '') + (on ? ' on' : '');
      b.setAttribute('aria-pressed', on ? 'true' : 'false');
    }
  }

  /* ---- an outline's paragraphs, and their look ------------------------- */
  /*
  * Function: paras
  *
  * Description: The paragraphs and pictures of the outline box - or of a table's
  *              cell - in their order: its children that are p, div or img.
  *              Without its tables; blocks has them too.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN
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
  function paras(box) {
    var out = [], c;
    for (c = box.firstChild; c; c = c.nextSibling)
      if (c.nodeType === 1 && (c.nodeName === 'P' || c.nodeName === 'DIV' || c.nodeName === 'IMG')) out.push(c);
    return out;
  }
  /*
  * Function: blocks
  *
  * Description: What the outline box - or a table's cell - holds, in its order:
  *              its paragraphs, pictures and tables.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN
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
  function blocks(box) {
    var out = [], c;
    for (c = box.firstChild; c; c = c.nextSibling)
      if (c.nodeType === 1 && /^(P|DIV|IMG|TABLE)$/.test(c.nodeName)) out.push(c);
    return out;
  }
  /*
  * Function: isPic
  *
  * Description: True if p is a picture of an outline: the view's paragraph around
  *              one (its identity data-c: onehtml.c, items), a new one on its way
  *              (data-np: insertPicture) - or, as the view wrote it before, the
  *              img itself.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN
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
  function isPic(p) {
    return p.nodeName === 'IMG' ||
           (p.nodeName === 'P' && (p.getAttribute('data-c') !== null || p.getAttribute('data-np') !== null));
  }
  /*
  * Function: cellsOf
  *
  * Description: The cells of the table t, row by row (onehtml.c, table_html).
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       t          HTMLTableElement  IN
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
  function cellsOf(t) {
    var out = [], r, c;
    for (r = 0; r < t.rows.length; r++) for (c = 0; c < t.rows[r].cells.length; c++) out.push(t.rows[r].cells[c]);
    return out;
  }
  /*
  * Function: paraOf
  *
  * Description: The paragraph el is in: the nearest p or div from el upwards that
  *              is a child of an outline or of a table's cell; null where there
  *              is none.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       el         Node      IN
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
  function paraOf(el) {
    return elOf(el, function (a) {
      return (a.nodeName === 'P' || a.nodeName === 'DIV') && a.parentNode &&
             (a.parentNode.nodeName === 'TD' || /(^| )el\b/.test(a.parentNode.className));
    });
  }
  /*
  * Function: boxOfPara
  *
  * Description: The outline the paragraph p is in - also one in a table's cell;
  *              null for no paragraph or none.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       p          Node or null  IN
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
  function boxOfPara(p) { return p ? elOf(p, function (a) { return /(^| )el\b/.test(a.className || ''); }) : null; }
  /*
  * Function: levelOf
  *
  * Description: The level of the paragraph p (data-l), 1 to 9; 1 where it says
  *              none or nothing of the kind.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN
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
  function levelOf(p) {
    var l = parseInt(p.getAttribute('data-l') || '1', 10);
    return l >= 1 && l <= 9 ? l : 1;
  }
  /*
  * Function: renumber
  *
  * Description: Gives each paragraph of the outline box its indent, and the items
  *              of its lists their markers: a number counts on while the items of
  *              a number list follow each other at one level, and begins anew
  *              after anything else at that level or above; a bullet keeps the
  *              marker the view gave it. A table's cells are counted each by
  *              itself, from level 1.
  *
  *              A paragraph may stand several levels below the one before it, as
  *              in OneNote: up to 1.0.1620 it was brought up to the next one
  *              here, and so moved in the section when anything of its outline
  *              changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       box        Element or null  IN
  *
  * Side effects: Sets the paragraphs' indent and markers.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function renumber(box) {
    var ps = box ? blocks(box) : [], count = [], k, l, li, cs, j;
    if (!box) return;
    for (k = 0; k < ps.length; k++) {
      /* a table: its cells' paragraphs from level 1, each cell by itself */
      for (cs = ps[k].nodeName === 'TABLE' ? cellsOf(ps[k]) : [], j = 0; j < cs.length; j++) renumber(cs[j]);
      l = levelOf(ps[k]);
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
    }
  }
  /*
  * Function: hex
  *
  * Description: A colour as the browser computes it (rgb(...) or rgba(...)) as
  *              rrggbb; null for one that is fully transparent or no such colour.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       c          string    IN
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
  function hex(c) {
    var m = /rgba?\(\s*([0-9]+)\s*,\s*([0-9]+)\s*,\s*([0-9]+)(?:\s*,\s*([0-9.]+))?/.exec(String(c));
    if (!m || (m[4] !== undefined && parseFloat(m[4]) === 0)) return null;
    return [m[1], m[2], m[3]].map(function (v) {
      var h = (+v).toString(16);
      return h.length < 2 ? '0' + h : h;
    }).join('');
  }
  /*
  * Function: family
  *
  * Description: The first font of the computed style's list, without its quotes.
  *
  * Parameters:
  *
  *       Parameter  Datatype             Input/Output/Both
  *       cs         CSSStyleDeclaration  IN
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
  function family(cs) {
    return String(cs.fontFamily).split(',')[0].replace(/["']/g, '').replace(/^\s+|\s+$/g, '');
  }
  /*
  * Function: lookOf
  *
  * Description: How the text in the element el looks where it differs from its
  *              paragraph p, as the writer takes it: {flags, size, colour,
  *              highlight, font} - the flags bold 1, italic 2, underline 4,
  *              strike 8, superscript 16, subscript 32; the size in half-points,
  *              0 for the paragraph's; the colour and the highlight as rrggbb and
  *              the font by its name, "-" for the paragraph's. Measured as the
  *              browser draws it (computed styles), whatever markup made it so.
  *              Without a paragraph the look is none.
  *
  *              link is the link el is in, null for none: the text is then a link
  *              run (128; onepkg.h, ONE_FMT_LINK), or one of an address typed as
  *              text (256 too, ONE_FMT_ADDRESS) where the link has no field code.
  *              Its blue and its underline are the link's (app.c: ".el a") and no
  *              look of its own; its colour is one only where it differs from the
  *              link's. Raised or lowered text is smaller by itself, which is no
  *              size of its own.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       el         Element          IN
  *       p          Element or null  IN
  *       link       Element or null  IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       The font names a run carries by their one rule (FONT_NAME)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function lookOf(el, p, link) {
    var f = { flags: 0, size: 0, colour: '-', highlight: '-', font: '-' }, a, cs, pcs, d, v, raised = false;
    if (!p) return f;
    cs = window.getComputedStyle(el);
    pcs = window.getComputedStyle(p);
    /* text of a link (runsOf): a link run (128; onepkg.h, ONE_FMT_LINK),
     * of an address typed as text (256, ONE_FMT_ADDRESS) where the link has
     * no field code; its blue and underline are the link's (app.c: ".el
     * a"), not a look of its own - its colour is one only where it differs
     * from the link's */
    if (link) f.flags |= linkField(link) ? 128 : 384;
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
    if (family(cs) !== family(pcs) && FONT_NAME.test(family(cs))) f.font = family(cs);
    d = link ? window.getComputedStyle(link) : pcs;
    if (hex(cs.color) && hex(cs.color) !== hex(d.color)) f.colour = hex(cs.color);
    return f;
  }
  /*
  * Function: linkField
  *
  * Description: The field code of the link a as the view keeps it (onehtml.c,
  *              link_open: data-f, the field code that follows U+FDDF in the
  *              text; a line break in it a blank, as in any text of a change,
  *              whose lines end with one); '' for an element that is no link with
  *              one.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       a          Element   IN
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
  function linkField(a) {
    var f = a.nodeName === 'A' ? (a.getAttribute('data-f') || '').replace(/[\r\n]+/g, ' ') : '';
    return /^HYPERLINK /.test(f) ? f : '';
  }
  /*
  * Function: isLink
  *
  * Description: True if a is a link of a page: one with a field code, or an
  *              address typed as text, which OneNote makes a link of by itself
  *              (data-u).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       a          Element   IN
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
  function isLink(a) {
    return a.nodeName === 'A' && (linkField(a) !== '' || a.getAttribute('data-u') !== null);
  }
  /*
  * Function: linkOpens
  *
  * Description: The address a click on the link a opens; '' for one the browser
  *              may not open (onehtml.c, link_open). Of an address typed as text
  *              it is the text as it is now - it may have been changed since the
  *              view wrote it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       a          Element   IN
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
  function linkOpens(a) {
    return addressOpens(linkField(a) ? a.getAttribute('href') || '' : a.textContent || '');
  }
  /*
  * Function: addressOpens
  *
  * Description: The address t as the browser may open it from a page - http,
  *              https, ftp or mailto, and www. typed without its http:// too; ''
  *              for anything else (javascript: above all).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       t          string    IN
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
  function addressOpens(t) {
    var to = /^www\./i.test(t) ? 'http://' + t : t;
    return /^(https?:\/\/|ftp:\/\/|mailto:)/i.test(to) ? to : '';
  }
  /*
  * Function: fmtLine
  *
  * Description: The look f as a line of a change, as the server reads it: fmt,
  *              the flags, the size, the colour, the highlight and the font.
  *
  * Parameters:
  *
  *       Parameter  Datatype       Input/Output/Both
  *       f          object (look)  IN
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
  function fmtLine(f) {
    return 'fmt ' + f.flags + ' ' + f.size + ' ' + f.colour + ' ' + f.highlight + ' ' + f.font;
  }
  /*
  * Function: runsOf
  *
  * Description: The runs of the paragraph p, as an array of {f, t}: its text - a
  *              line break (br) as a vertical tab - cut where the look changes,
  *              each piece with its look as a line of a change (fmtLine);
  *              neighbours of one look are one run; blanks and line breaks at the
  *              end are left out, as the view leaves them out (onehtml.c,
  *              shown_len).
  *
  *              A link of the view's goes as OneNote writes one (onepkg.h,
  *              ONE_FMT_LINK): its field code as a hidden run (64 | 128) where it
  *              has one, then its text as link runs. One with no text left - the
  *              browser keeps an empty a now and then - is no link any more and
  *              goes. A link whose text has several looks may stand in several a
  *              right after each other (the browser makes them so: linkMake):
  *              that is one link, whose field code comes once.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN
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
  function runsOf(p) {
    var out = [], field = '';
    /*
    * Function: walk
    *
    * Description: Adds the runs of what is below the node n to out, in the order of
    *              the document; link is the link n is in, null for none. Calls
    *              itself for the elements below it - for a link with itself as the
    *              link.
    *
    * Parameters:
    *
    *       Parameter  Datatype         Input/Output/Both
    *       n          Node             IN
    *       link       Element or null  IN
    *
    * Side effects: Changes field and out.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    (function walk(n, link) {
      var c, t, f, last;
      for (c = n.firstChild; c; c = c.nextSibling) {
        if (c.nodeType === 3 || (c.nodeType === 1 && c.nodeName === 'BR')) {
          t = c.nodeType === 3 ? String(c.nodeValue).replace(/[\r\n]+/g, ' ') : '\u000b';
          if (!t) continue;
          if (!link) field = '';
          f = fmtLine(lookOf(c.nodeType === 3 ? c.parentNode : n, p, link));
          last = out[out.length - 1];
          if (last && last.f === f) last.t += t;
          else out.push({ f: f, t: t });
        } else if (c.nodeType === 1 && !link && isLink(c) && c.textContent.length) {
          if (linkField(c) && linkField(c) !== field)
            out.push({ f: fmtLine({ flags: 192, size: 0, colour: '-', highlight: '-', font: '-' }),
                       t: '\ufddf' + linkField(c) });
          field = linkField(c);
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
  /*
  * Function: spaceOf
  *
  * Description: The room around the lines of the paragraph p as the view wrote it
  *              (onehtml.c, gap_attr: data-sp - the space before it, the space
  *              after it and the height of a line, each the 32 bits of the
  *              section's float as a decimal number, or "-" for none), in the
  *              form a change takes it; '' where the paragraph has none, or the
  *              attribute is not of that form.
  *
  *              The page does not change it and has no control for it: it is sent
  *              back so that a paragraph whose text changed keeps the room it had
  *              - the server writes a changed paragraph anew - and the paragraph
  *              Enter makes of it has it too, as in OneNote: the browser gives
  *              the new one the old one's attributes.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       New (the room around a paragraph's lines)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function spaceOf(p) {
    var s = p.getAttribute('data-sp') || '';
    return /^(\d{1,10}|-)( (\d{1,10}|-)){2}$/.test(s) && /\d/.test(s) ? s : '';
  }
  /*
  * Function: contentOf
  *
  * Description: What the paragraph p holds, as one string: its style, its
  *              alignment, its tags and its runs. It decides whether a paragraph
  *              is as it was shown - and is then kept by its identity - or goes
  *              as new text.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN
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
  function contentOf(p) {
    var r = runsOf(p), s = (p.getAttribute('data-s') || '0') + ' ' + alignOf(p) + tagsHeld(p), k;
    for (k = 0; k < r.length; k++) s += '\n' + r[k].f + '\n' + r[k].t;
    return s;
  }

  /* ---- who changed a paragraph last ------------------------------------- */
  /*
  * Function: authorTime
  *
  * Description: Writes when the paragraph p was changed (data-at, seconds since
  *              1970) in the reader's own clock and language (data-ad), which the
  *              style sheet shows with the name over the paragraph.
  *
  *              The view marks each paragraph of an outline as OneNote does
  *              (onehtml.c, para_open): data-an the name, data-ai the initials,
  *              data-ac the colour of the bar, data-au the initials where a group
  *              of one person's paragraphs begins, and data-at; the style sheet
  *              draws them beside the paragraph.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       p          Element   IN/OUT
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
  function authorTime(p) {
    var at = parseInt(p.getAttribute('data-at') || '', 10);
    if (at > 0) {
      try { p.setAttribute('data-ad', new Date(at * 1000).toLocaleString()); } catch (e) { /* no date then */ }
    }
  }
  var timed = document.querySelectorAll('.el [data-at]'), t0;
  for (t0 = 0; t0 < timed.length; t0++) authorTime(timed[t0]);
  /*
  * Function: whoOk
  *
  * Description: True if w is "who" as the server sends it (app.c,
  *              onechange_answer): a name, initials and a colour of the style
  *              sheet's (0 to 7). It goes into attributes of the page, so it is
  *              checked, whoever sent it.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       w          object or null  IN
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
  function whoOk(w) {
    return !!w && typeof w.n === 'string' && w.n.length > 0 && w.n.length <= 512 && typeof w.i === 'string' &&
           w.i.length > 0 && w.i.length <= 8 && typeof w.c === 'number' && w.c >= 0 && w.c <= 7 &&
           Math.floor(w.c) === w.c;
  }
  /*
  * Function: authorMark
  *
  * Description: Marks the paragraph p as written by w - the user, as the server
  *              names him - at the time when (seconds since 1970, the server's;
  *              now by this machine's clock where none is given), as the view
  *              would have marked it: after a change the page shows who changed
  *              what without being read again.
  *
  * Parameters:
  *
  *       Parameter  Datatype            Input/Output/Both
  *       p          Element             IN/OUT
  *       w          object ({n, i, c})  IN
  *       when       number              IN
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
  function authorMark(p, w, when) {
    p.setAttribute('data-an', w.n);
    p.setAttribute('data-ai', w.i);
    p.setAttribute('data-ac', String(w.c));
    p.setAttribute('data-at', String(when || Math.floor(new Date().getTime() / 1000)));
    authorTime(p);
  }
  /*
  * Function: authorGroups
  *
  * Description: Makes the groups of the outline box anew: the initials (data-au)
  *              stand at a marked paragraph or table whose author is not the one
  *              of the marked one before it, and nowhere else.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN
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
  /*
  * Function: authorsHidden
  *
  * Description: True if this browser was told to hide the authors' marks (View,
  *              Hide Authors), as it remembers it - false where the browser lets
  *              the page remember nothing.
  *
  *              (The key is a literal here and in authorsShow: the ribbon, built
  *              further up, asks before this part of the script has run, and only
  *              the functions are there then.)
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
  function authorsHidden() {
    try { return window.localStorage.getItem('oos.one.noauthors') === '1'; } catch (e) { return false; }
  }
  /*
  * Function: authorsShow
  *
  * Description: Hides the marks of who changed a paragraph (hide), or shows them
  *              again - a class of the body, by which the style sheet leaves them
  *              out - and has the browser remember it for the next page too, as
  *              OneNote keeps it; where the browser lets the page keep nothing it
  *              holds for this page.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       hide       boolean   IN
  *
  * Side effects: Changes body and window.
  *               Writes the browser's storage (localStorage).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function authorsShow(hide) {
    if (hide && !/(^| )noauthors\b/.test(body.className)) body.className += ' noauthors';
    if (!hide) body.className = body.className.replace(/(^| )noauthors\b/g, '');
    try { window.localStorage.setItem('oos.one.noauthors', hide ? '1' : '0'); } catch (e) { /* this page only */ }
  }
  if (authorsHidden()) authorsShow(true);

  /* ---- the outlines the page rebuilds ----------------------------------- */
  /* the outlines changed and not yet sent, the moves not yet sent (an
   * outline's text before its place: both are made on the section as the
   * host has it, one request after the other), the requests that wait for
   * the one under way (sendChange), and whether the page is to be read
   * again once nothing of it waits any more (settle) */
  var dirty = [];         /* the outlines changed and not yet sent           */
  var moves = [];         /* the moves and removals not yet sent: {box, was,
                           * gone, text}                                     */
  var later = [];         /* the arguments of the calls of sendChange that
                           * wait for the request underway                   */
  var sending = false;    /* a change is underway                            */
  var timer = null;       /* the timer that sends after the typing stopped   */
  var stale = false;      /* the page is to be read again once nothing of
                           * it waits (settle)                               */
  /*
  * Function: outlinesPending
  *
  * Description: True while a change of an outline, a move or a change of ink
  *              waits or is underway.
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
  function outlinesPending() {
    return dirty.length > 0 || moves.length > 0 || later.length > 0 || sending || inkPending();
  }
  /*
  * Function: unsaved
  *
  * Description: True while the page holds what the section does not: a change
  *              that waits or is underway; one that could not be saved - an
  *              outline, a paragraph, ink -, which Save sends again; a new
  *              outline that is not sent yet; a paragraph that is being written.
  *              Asked before the page is left, by the browser (beforeunload) and
  *              by this script (settle).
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
  function unsaved() {
    var k, any = outlinesPending() || inkUnsaved() || busy || queue.length > 0 ||
                 document.querySelector('.el.unsaved') !== null || (openBox !== null && holdsSome(openBox));
    for (k = 0; !any && k < runs.length; k++)
      any = typeof runs[k].oneSaved === 'string' && textOf(runs[k]) !== runs[k].oneSaved;
    return any;
  }
  /*
  * Function: prepare
  *
  * Description: Makes the outline box one the user edits: it can be typed in, and
  *              what it holds now is noted as what the section has (shown).
  *              Typing marks it as changed (touched), and leaving it sends the
  *              change. Tab and Shift+Tab are the outline's (tabKey).
  *
  *              Pasted text goes in as text, its lines as the paragraphs the
  *              browser makes. Text dropped into it from elsewhere goes in as
  *              text too, where it is let go: the browser would put in the other
  *              page's markup, pictures and all. Text of the page itself dragged
  *              to another place stays the browser's: it keeps its look and goes
  *              from where it was.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN/OUT
  *
  * Side effects: Adds listeners to the outline.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
    /* text dropped into it from elsewhere as text too, where it is let go:
     * the browser would put in the other page's markup, pictures and all.
     * Text of the outline itself dragged to another place stays the
     * browser's: it keeps its look and goes from where it was */
    box.addEventListener('drop', function (e) {
      var dt = e.dataTransfer, t = dt && !dragged ? String(dt.getData('text/plain') || dt.getData('Text') || '') : '';
      if (t) {
        e.preventDefault();
        box.focus();
        caretFrom(e.clientX, e.clientY);
        document.execCommand('insertText', false, t.replace(/\r\n?/g, '\n'));
      }
    });
  }
  /* text of this page being dragged */
  var dragged = false;
  document.addEventListener('dragstart', function (e) { dragged = !!editableOf(e.target); });
  document.addEventListener('dragend', function () { dragged = false; });
  /*
  * Function: caretFrom
  *
  * Description: Puts the caret at the point x, y of the window. Each browser has
  *              one of the two ways to ask what is there (caretPositionFromPoint,
  *              caretRangeFromPoint); where it has neither, or nothing is there,
  *              the selection stays as it is.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       x          number    IN
  *       y          number    IN
  *
  * Side effects: Moves the selection.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function caretFrom(x, y) {
    var r = null, c, sel = window.getSelection();
    if (document.caretPositionFromPoint) {
      c = document.caretPositionFromPoint(x, y);
      if (c) {
        r = document.createRange();
        r.setStart(c.offsetNode, c.offset);
      }
    } else if (document.caretRangeFromPoint) {
      r = document.caretRangeFromPoint(x, y);
    }
    if (r) {
      r.collapse(true);
      sel.removeAllRanges();
      sel.addRange(r);
    }
  }
  var k0;
  try { document.execCommand('defaultParagraphSeparator', false, 'p'); } catch (e) { /* older browsers */ }
  for (k0 = 0; k0 < boxes.length; k0++) prepare(boxes[k0]);
  /*
  * Function: tabKey
  *
  * Description: Gives the outline box its keys - an outline of the page and a new
  *              one (newBox) alike. Tab moves the paragraphs selected a level in
  *              and Shift+Tab a level out, as in OneNote; in a table's cell Tab
  *              goes to the next cell - from the last one to a new row - and
  *              Shift+Tab to the one before. Delete and Backspace with tables
  *              selected whole take them away as tables (tablesGone), which the
  *              browser's own deleting does not do.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN/OUT
  *
  * Side effects: Changes savedRange.
  *               Adds a listener to the outline.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: shown
  *
  * Description: Notes what b - a paragraph, a picture or a table of an outline -
  *              holds as the page shows it (oneShown), to tell later whether it
  *              changed: a text's content (contentOf); a table's size, its
  *              borders, its tags and each cell's paragraphs with their levels
  *              and lists (tableShown), and the same for the paragraphs in its
  *              cells. A table that changed is written anew, one that did not is
  *              kept by its identity (describeParas). A picture is made
  *              untypable, and holds nothing to note.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       b          Element   IN/OUT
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
  function shown(b) {
    var cs, k, ps, j;
    if (isPic(b)) b.setAttribute('contenteditable', 'false');
    else if (b.nodeName === 'TABLE') {
      b.oneShown = tableShown(b);
      for (cs = cellsOf(b), k = 0; k < cs.length; k++)
        for (ps = paras(cs[k]), j = 0; j < ps.length; j++) shown(ps[j]);
    } else if (b.getAttribute('data-k')) b.oneShown = contentOf(b);
  }
  /*
  * Function: tableShown
  *
  * Description: What the table t holds, as one string: its rows and cells,
  *              whether its borders are hidden, its tags, and each cell's
  *              paragraphs - their kind, level and list, and what they hold (a
  *              picture its identity). Two tables with the same string are the
  *              same to the section.
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       t          HTMLTableElement  IN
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
  function tableShown(t) {
    var cs = cellsOf(t), out = [t.rows.length, cs.length, / nb\b/.test(' ' + t.className), tagsHeld(t)], k, ps, j;
    for (k = 0; k < cs.length; k++)
      for (ps = paras(cs[k]), j = 0; j < ps.length; j++)
        out.push(k + '|' + ps[j].nodeName + '|' + levelOf(ps[j]) + '|' + (ps[j].getAttribute('data-li') || '') + '|' +
                 (isPic(ps[j]) ? ps[j].getAttribute('data-c') : contentOf(ps[j])));
    return out.join('\n');
  }
  /*
  * Function: emptyPara
  *
  * Description: An empty paragraph of the style Normal at level 1, as a new cell
  *              holds one: with a line break in it, without which the browser
  *              gives an empty paragraph no height and no place for the caret.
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
  function emptyPara() {
    var p = document.createElement('p');
    p.setAttribute('data-l', '1');
    p.setAttribute('data-s', '0');
    styleParagraph(p, 0);
    p.appendChild(document.createElement('br'));
    return p;
  }
  /*
  * Function: caretIn
  *
  * Description: Puts the caret at the start of el, and takes that as the
  *              selection last seen.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       el         Node      IN
  *
  * Side effects: Changes savedRange.
  *               Moves the selection.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function caretIn(el) {
    var r = document.createRange(), sel = window.getSelection();
    r.setStart(el, 0);
    r.collapse(true);
    sel.removeAllRanges();
    sel.addRange(r);
    savedRange = r.cloneRange();
  }
  /*
  * Function: cellStep
  *
  * Description: Tab in the cell cell of a table of the outline box: the caret
  *              goes to the next cell (step 1) or the one before (-1). Past the
  *              last cell a new row of empty cells is added, as OneNote adds one,
  *              and the outline is marked as changed; before the first there is
  *              nowhere to go.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN
  *       cell       Element   IN
  *       step       number    IN
  *
  * Side effects: Adds a row to the table and moves the selection.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: touched
  *
  * Description: Notes that the outline box holds something the section does not,
  *              and has it sent a second and a half after the last such note -
  *              while its user types the timer is set anew with every key, so
  *              that a change goes when the typing stops (flush; leaving the
  *              outline sends it at once). Nothing for a box that is no outline
  *              of the section yet: a new one is sent when it is left (newBox).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       box        Element or null  IN
  *
  * Side effects: Changes dirty and timer.
  *               Starts the timer that sends, in place of the one before.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function touched(box) {
    if (!box || !box.getAttribute('data-o')) return;
    if (dirty.indexOf(box) < 0) dirty.push(box);
    if (timer) clearTimeout(timer);
    timer = setTimeout(flush, 1500);
  }
  /*
  * Function: describe
  *
  * Description: The change of the outline box as the server reads it
  *              (lokworker.c, run_onechange): a line that names the page and the
  *              outline, then the formats its runs use, the definitions of the
  *              tags it names, and its paragraphs (describeParas, which says what
  *              used and sent are given).
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       box        Element                   IN/OUT
  *       used       Array of Element          IN
  *       sent       Array of object (record)  IN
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
  function describe(box, used, sent) {
    var g = pageKey(elOf(box, function (a) { return a.nodeName === 'ARTICLE'; }));
    var lines = ['outline ' + g + ' ' + box.getAttribute('data-o') + ' 0 0 0'];
    return describeParas(box, lines, used, sent);
  }
  /*
  * Function: normalize
  *
  * Description: Makes every line of the outline box - or of a table's cell - a
  *              paragraph. Text the browser put straight into it - after all of
  *              it was deleted and typed anew - is gathered into paragraphs of
  *              its own, of the style Normal. The line breaks between the view's
  *              paragraphs (onehtml.c writes each on a line) are no text of the
  *              outline: they go.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN/OUT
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
  /*
  * Function: describeParas
  *
  * Description: The lines of an outline's change, as one text: lines - the
  *              change's head, which the caller gives - then the formats, the
  *              tags' definitions and the paragraphs of box. The outline is made
  *              lines of paragraphs and its numbers are counted first (normalize,
  *              renumber).
  *
  *              used is given the paragraphs that go with their text, and sent -
  *              where the caller wants it - a record for every paragraph line
  *              written, in the order of the lines, which is the order of the
  *              identities the server answers with (applyKeys): {p, c} - the
  *              element, and what it held as it was sent (null for a picture and
  *              a kept table; a table written anew has what it held as t). What
  *              the lines gather as they are written is one record c: the
  *              paragraphs' lines, the formats and definitions they name by their
  *              place, and the identities kept already.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       box        Element                   IN/OUT
  *       lines      Array of string           IN
  *       used       Array of Element          IN
  *       sent       Array of object (record)  IN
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
  function describeParas(box, lines, used, sent) {
    var ps, c = { paras: [], fmts: [], defs: [], kept: {}, used: used, sent: sent || [] }, k;
    normalize(box);
    renumber(box);
    ps = blocks(box);
    for (k = 0; k < ps.length; k++) {
      if (ps[k].nodeName === 'TABLE') describeTable(ps[k], c);
      else describePara(ps[k], c);
    }
    return lines.concat(c.fmts, c.defs, c.paras).join('\n') + '\n';
  }
  /*
  * Function: describePara
  *
  * Description: Writes the line of the paragraph or picture p - of the outline or
  *              of a table's cell - into c (describeParas). A new picture goes
  *              with its level and what insertPicture noted of it. A picture, and
  *              a paragraph that is as it was shown, go by their identity, which
  *              keeps them as they are. Any other paragraph goes with its level,
  *              style and list, its alignment, the room around its lines
  *              (spaceOf), its tags and its runs, whose formats are added to c's.
  *
  *              A changed paragraph that had an identity names it (was): the
  *              writer then keeps who wrote it first and when - also for the
  *              second half of a paragraph split in two, which the browser gives
  *              the first half's attributes. An identity is kept by one paragraph
  *              only; a second one that shows it goes as changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       p          Element          IN
  *       c          object (record)  IN/OUT
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       The room around a paragraph's lines goes back (space)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function describePara(p, c) {
    var li = p.getAttribute('data-li') === 'b' ? 1 : p.getAttribute('data-li') === 'n' ? 2 : 0;
    var head = 'para ' + levelOf(p) + ' ' + (parseInt(p.getAttribute('data-s') || '0', 10) || 0) + ' ' + li;
    var key = p.getAttribute(isPic(p) ? 'data-c' : 'data-k'), r, j, idx;
    if (p.getAttribute('data-np') !== null) {
      /* a new picture (insertPicture): its level, sizes, extension and
       * file's size, the files uploaded before */
      c.sent.push({ p: p, c: null });
      c.used.push(p);
      c.paras.push('picture ' + levelOf(p) + ' ' + p.getAttribute('data-np'));
    } else if (isPic(p)) {
      if (key) {
        c.sent.push({ p: p, c: null });
        c.paras.push('para ' + levelOf(p) + ' 0 0 ' + key);
      }
    } else if (key && !c.kept[key] && typeof p.oneShown === 'string' && contentOf(p) === p.oneShown) {
      c.sent.push({ p: p, c: contentOf(p) });
      c.kept[key] = 1;
      c.paras.push(head + ' ' + key);
    } else {
      c.sent.push({ p: p, c: contentOf(p) });
      c.used.push(p);
      /* changed: the identity it was shown with says which paragraph it
       * was - also for the second half of a paragraph split in two, which
       * the browser gives the first half's attributes */
      c.paras.push(key ? head + ' was ' + key : head);
      if (alignOf(p)) c.paras.push('align ' + alignOf(p));
      if (spaceOf(p)) c.paras.push('space ' + spaceOf(p));
      describeTags(p, c);
      r = runsOf(p);
      for (j = 0; j < r.length; j++) {
        idx = c.fmts.indexOf(r[j].f);
        if (idx < 0) {
          c.fmts.push(r[j].f);
          idx = c.fmts.length - 1;
        }
        c.paras.push('run ' + idx + ' ' + r[j].t);
      }
    }
  }
  /*
  * Function: describeTags
  *
  * Description: Writes the tags of the paragraph or table p into c, a line each
  *              (tag: the definition by its place among the change's, whether
  *              done, when put there and when done), and the definitions they
  *              name, each once (tagdef): one of the page's by its identity, one
  *              put there here ("new...") by what it is - shape, number, colour
  *              and label.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       p          Element          IN
  *       c          object (record)  IN/OUT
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
  function describeTags(p, c) {
    var list = tagsOf(p), defs = tagDefs(tagArticle(p)), k, d, line, idx;
    for (k = 0; k < list.length; k++) {
      d = defs[list[k].d];
      line = /^new/.test(list[k].d) && d ? 'tagdef new ' + d.s + ' ' + d.ty + ' ' + (d.hl || '-') + ' ' + d.lb
                                         : 'tagdef ' + list[k].d;
      idx = c.defs.indexOf(line);
      if (idx < 0) {
        c.defs.push(line);
        idx = c.defs.length - 1;
      }
      c.paras.push('tag ' + idx + ' ' + list[k].done + ' ' + list[k].made + ' ' + list[k].at);
    }
  }
  /*
  * Function: describeTable
  *
  * Description: Writes the table t into c (lokworker.c, run_onechange: "table",
  *              "cell", "endtable"). It is kept by its identity where nothing of
  *              it changed since it was shown (tableShown); else it is written
  *              anew - its size, its borders and its columns' widths, its tags,
  *              then each cell's paragraphs.
  *
  *              A column is as wide as the file had it or a new table made it
  *              (data-w, the width of what its cells hold), where it is shown
  *              within two pixels of the width it was given, and as wide as it is
  *              shown less a cell's frame (TABLE_CELL_FRAME) otherwise: OneNote
  *              widens a column for what it holds. Rows with fewer cells than the
  *              longest get empty ones, and a cell without a paragraph an empty
  *              one: the server takes only whole tables.
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       t          HTMLTableElement  IN/OUT
  *       c          object (record)   IN/OUT
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A column's width is its cells' own: the frame of a cell is taken off
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function describeTable(t, c) {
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
      c.sent.push({ p: t, c: null });
      c.paras.push('para ' + levelOf(t) + ' 0 0 ' + key);
    } else {
      for (k = 0; k < cols; k++) {
        /* no width where another page is shown meanwhile: the column's
         * own then, not the least one there is */
        px = t.rows[0].cells[k].offsetWidth;
        w.push(cg[k] && (!px || Math.abs(parseFloat(cg[k].style.width) - px) <= 2)
               ? cg[k].getAttribute('data-w') ||
                 (Math.max(12, parseFloat(cg[k].style.width) - TABLE_CELL_FRAME) / HALF_INCH).toFixed(3)
               : (Math.max(12, px - TABLE_CELL_FRAME) / HALF_INCH).toFixed(3));
      }
      c.sent.push({ p: t, c: null, t: now });
      c.used.push(t);
      c.paras.push('table ' + levelOf(t) + ' ' + rows + ' ' + cols + ' ' + (/ nb\b/.test(' ' + t.className) ? 0 : 1) +
                  ' ' + w.join(' '));
      describeTags(t, c);
      for (k = 0; k < cs.length; k++) {
        c.paras.push('cell');
        for (ps = paras(cs[k]), j = 0; j < ps.length; j++) describePara(ps[j], c);
      }
      c.paras.push('endtable');
    }
  }
  /*
  * Function: blank
  *
  * Description: True if the outline box holds nothing any more - no text, no
  *              picture, no table: all of it was deleted, and the outline goes
  *              from the section (sendOutline).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN/OUT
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
  function blank(box) {
    var ps, k, any = false;
    normalize(box);
    ps = blocks(box);
    for (k = 0; k < ps.length; k++) any = any || isPic(ps[k]) || ps[k].nodeName === 'TABLE' || runsOf(ps[k]).length > 0;
    return !any;
  }

  /*
  * Function: applyKeys
  *
  * Description: Takes the identities the server answered a change with (a.keys;
  *              app.c, onechange_answer: one for each paragraph line, in their
  *              order) as the paragraphs' own; sent is describeParas' list of
  *              what the lines were written for. True if they were taken; false -
  *              and nothing taken - where the answer has none, not as many as
  *              lines went, or one that is no identity: the caller then treats
  *              what went as new text as new.
  *
  *              A text paragraph gets its identity, and what it held as it was
  *              sent as what the section has under it - not what it holds now:
  *              text typed while the change was on its way is then still a
  *              change, and goes with the next one. A picture and a kept table
  *              keep their own, which the server hands back unchanged; a table
  *              written anew takes its new one, and so does a new picture, which
  *              is a picture like any other from then on and is not put in again
  *              with the next change.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       a          object or null            IN
  *       sent       Array of object (record)  IN/OUT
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
  function applyKeys(a, sent) {
    var keys = a && a.keys, k, ok;
    ok = Object.prototype.toString.call(keys) === '[object Array]' && keys.length === sent.length;
    for (k = 0; ok && k < keys.length; k++) ok = typeof keys[k] === 'string' && /^[0-9a-f]{32}\.[0-9]{1,10}$/.test(keys[k]);
    for (k = 0; ok && k < sent.length; k++) {
      if (sent[k].t) {
        /* a table written anew: its new identity, and what it held then */
        sent[k].p.setAttribute('data-t', keys[k]);
        sent[k].p.oneShown = sent[k].t;
      } else if (sent[k].p.getAttribute('data-np') !== null) {
        sent[k].p.setAttribute('data-c', keys[k]);
        sent[k].p.removeAttribute('data-np');
      } else if (sent[k].c !== null) {
        sent[k].p.setAttribute('data-k', keys[k]);
        sent[k].p.oneShown = sent[k].c;
      }
    }
    return ok;
  }
  /*
  * Function: flush
  *
  * Description: Sends what waits, one request after another: a request that
  *              waited for the last one, then the outlines that changed, the
  *              moves, the ink - an outline's text before its place: both are
  *              made on the section as the host has it. With nothing left a page
  *              that is to go is taken out of the section (pageOutNow: last, as a
  *              change of that page sent after it would be refused), and then the
  *              page is read again where it has to be (settle). Each request's
  *              end calls it again; while one is underway it does nothing but
  *              stop the timer of the typing.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes dirty, later, moves and timer.
  *               Sends a request.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A page that is to go is taken out last (pageOutNow)
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function flush() {
    if (timer) { clearTimeout(timer); timer = null; }
    if (!sending) {
      if (later.length) sendChange.apply(null, later.shift());
      else if (dirty.length) sendOutline(dirty.shift());
      else if (moves.length) sendMove(moves.shift());
      else if (inkQ.length && !inkTimer) sendInk();
      else if (pageOut) pageOutNow();
      else settle();
    }
  }
  /*
  * Function: settle
  *
  * Description: Reads the page again after a change that needs it - a new outline
  *              or picture, whose identity only the section has (stale) - but not
  *              while the page holds something the section does not, which would
  *              be gone: then after that is saved.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Loads the page anew.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function settle() {
    if (stale && !unsaved()) location.reload();
  }
  /*
  * Function: sendOutline
  *
  * Description: Sends the change of the outline box: what it holds now (describe)
  *              - or, where all of it was deleted, its removal. Saved, the
  *              paragraphs take their identities (outlineSaved), and a removed
  *              outline goes from the page. Not saved, the outline is marked (the
  *              class unsaved) - unless it has changed again meanwhile and is on
  *              its way anyhow - and Save sends it again.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN/OUT
  *
  * Side effects: Sends the request (sendChange).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A page without identity: the server refuses, nothing is dropped unsaid
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sendOutline(box) {
    var text, used = [], sent = [], g = pageKey(elOf(box, function (a) { return a.nodeName === 'ARTICLE'; }));
    if (blank(box)) {
      text = 'remove ' + g + ' ' + box.getAttribute('data-o') + '\n';
    } else {
      text = describe(box, used, sent);
    }
    sendChange(text, function (ok, a) {
      if (ok && /^remove /.test(text)) {
        if (box.parentNode) box.parentNode.removeChild(box);
      } else if (ok) {
        outlineSaved(box, a, used, sent);
      } else if (dirty.indexOf(box) < 0 && !/ unsaved\b/.test(box.className)) {
        box.className += ' unsaved';
      }
    });
  }
  /*
  * Function: outlineSaved
  *
  * Description: An outline's change was made; a is the server's answer, used and
  *              sent are describeParas'. Each paragraph takes its identity after
  *              the change (applyKeys); without identities - an answer the page
  *              does not trust - what went as new text loses the identity it
  *              shows, which the section no longer gives it.
  *
  *              What went as new text was written by the user now: it is marked
  *              so, where the server names him (who), and the outline's groups of
  *              authors are made anew. The tags the change wrote were put there,
  *              or done, at the server's time, and take it (tagsStamp). The
  *              outline is no longer marked as unsaved.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       box        Element                   IN/OUT
  *       a          object or null            IN
  *       used       Array of Element          IN/OUT
  *       sent       Array of object (record)  IN/OUT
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
  function outlineSaved(box, a, used, sent) {
    var k, when = changedAt(a);
    if (!applyKeys(a, sent)) {
      for (k = 0; k < used.length; k++) {
        used[k].removeAttribute('data-k');
        used[k].oneShown = undefined;
      }
    }
    if (a && whoOk(a.who)) {
      for (k = 0; k < used.length; k++) authorMark(used[k], a.who, when);
      authorGroups(box);
    }
    /* the tags the change wrote were put there, or done, at the server's
     * time: the page takes it, so that the next change of the paragraph
     * sends the times the section has - without it a tag would be "put
     * there" anew with every change until the page is read again */
    for (k = 0; when && k < used.length; k++) tagsStamp(used[k], when - TIME32_EPOCH);
    box.className = box.className.replace(/ unsaved\b/g, '');
  }
  /*
  * Function: changedAt
  *
  * Description: When the server made the change that a answers for (app.c,
  *              onechange_answer: "t", seconds since 1970-01-01 UTC); 0 where the
  *              answer does not say, or says a time before the times of a section
  *              begin.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       a          object or null  IN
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
  function changedAt(a) {
    return a && typeof a.t === 'number' && isFinite(a.t) && a.t > TIME32_EPOCH ? Math.floor(a.t) : 0;
  }
  /*
  * Function: sendChange
  *
  * Description: Sends a change of the section (POST onechange: app.c,
  *              h_onenote_change), one at a time: while one is underway the next
  *              waits (later) and goes when flush comes to it.
  *
  *              what is the change's text, or a function that gives it - asked
  *              when it goes, as the change before it may have given the
  *              paragraphs it names new identities (applyKeys). done(true,
  *              answer) is called when it was made, done(false) when not; why not
  *              is said where a save's outcome is. With reload the page is to be
  *              read again once nothing of it waits any more (settle). A text of
  *              more than 65535 bytes of UTF-8, which is what the server takes,
  *              is not sent, and said.
  *
  * Parameters:
  *
  *       Parameter  Datatype            Input/Output/Both
  *       what       string or function  IN
  *       done       function            IN
  *       reload     boolean             IN
  *
  * Side effects: Changes later, sending, sentNo and stale.
  *               Sends the request. Says how it went (say). Then sends what waits
  *               (flush).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       Counts what it sends (sentNo): a move asks whether anything was
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sendChange(what, done, reload) {
    var x = new XMLHttpRequest(), text;
    if (sending) {
      later.push([what, done, reload]);
      return;
    }
    text = typeof what === 'function' ? what() : what;
    if (unescape(encodeURIComponent(text)).length > 65535) {
      say(T('js.one.chgbig'), true);
      done(false);
      flush();
      return;
    }
    sending = true;
    sentNo++;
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
        stale = stale || !!reload;
        done(true, a);
      } else {
        say(whyText(x, a, CHGWHY), true);
        done(false);
      }
      flush();
    };
    x.send(text);
  }

  /* ---- a new outline: a click on an empty place, text dropped --------- */
  /*
  * Function: placeOf
  *
  * Description: Where the event e is on the canvas cv: {x, y} in pixels from its
  *              corner - never left of or above it - and {hx, hy} the same in
  *              half-inches with two decimals, as a change names a place.
  *
  * Parameters:
  *
  *       Parameter  Datatype                 Input/Output/Both
  *       cv         Element                  IN
  *       e          MouseEvent or DragEvent  IN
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
  function placeOf(cv, e) {
    var r = cv.getBoundingClientRect();
    var x = Math.max(0, e.clientX - r.left), y = Math.max(0, e.clientY - r.top);
    return { x: x, y: y, hx: (x / HALF_INCH).toFixed(2), hy: (y / HALF_INCH).toFixed(2) };
  }
  /* the new outline being written in, or null */
  var openBox = null;
  /*
  * Function: newBox
  *
  * Description: Opens a new outline on the canvas cv at the place at, on top of
  *              what lies there, and returns it. With text - text dropped on the
  *              page - it holds the text's lines as paragraphs and is sent at
  *              once; without, it is empty, has the caret, and is the one being
  *              written in (openBox) until it is left.
  *
  *              It is twelve half-inches wide, as OneNote makes one, and has an
  *              outline's keys (tabKey). How it is sent is its oneSend.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       cv         Element         IN/OUT
  *       at         object (place)  IN
  *       text       string          IN
  *
  * Side effects: Changes openBox.
  *               Adds the outline to the page. Moves the focus, or sends the
  *               request.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function newBox(cv, at, text) {
    var box = document.createElement('div'), lines = String(text || '').split('\n'), k, p, g;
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
    /*
    * Function: oneSend
    *
    * Description: Sends the new outline - or takes it off the page where nothing
    *              was written in it. Once: it may be left more than once before the
    *              answer (each time the focus goes out of it), and a second send
    *              would put the outline on the page twice - as it did with a new
    *              table.
    *
    *              Sent, it can no longer be written in: the page is read again when
    *              the change is made, for the identities only the section has. Not
    *              saved, it can be written in again and is sent again - when it is
    *              left the next time, or by Save (saveNow).
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes box and openBox.
    *               Sends the request (sendChange), or removes the outline.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    box.oneSend = function () {
      if (box.oneSent) {
        /* on its way, or saved and waiting for the page to be read again */
      } else if (!holdsSome(box)) {
        box.oneSent = true;
        if (box.parentNode) box.parentNode.removeChild(box);
      } else {
        box.oneSent = true;
        box.removeAttribute('contenteditable');
        box.className = box.className.replace(/ unsaved\b/g, '');
        sendChange(function () {
          return describeParas(box, ['outline ' + g + ' new ' + at.hx + ' ' + at.hy + ' 12'], []);
        }, function (ok) {
          if (!ok) {
            box.oneSent = false;
            box.setAttribute('contenteditable', 'true');
            box.className += ' unsaved';
          }
        }, true);
      }
      if (box.oneSent && openBox === box) openBox = null;
    };
    if (text) {
      box.oneSend();
    } else {
      openBox = box;
      box.focus();
    }
    return box;
  }
  /*
  * Function: holdsSome
  *
  * Description: True if something was written in the outline box, or put there:
  *              text, a picture, a table.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN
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
  function holdsSome(box) {
    return /\S/.test(box.textContent || '') || box.querySelector('img,table') !== null;
  }
  /*
  * Function: leaveNew
  *
  * Description: Sends the new outline that is being written in when the focus has
  *              gone out of it - but not to the ribbon: a list there (Font, Font
  *              Size) takes the focus, and what is chosen in it is for the text
  *              being written; nor with the whole window, which leaves the focus
  *              where it is. Called a turn after the focus went, when the browser
  *              knows where it has gone.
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
  function leaveNew() {
    var a = document.activeElement;
    if (openBox && !openBox.contains(a) && !rib.contains(a)) openBox.oneSend();
  }
  document.addEventListener('focusin', function (e) {
    var box = elOf(e.target, function (x) { return typeof x.oneSend === 'function'; });
    if (box && !box.oneSent) openBox = box;
  });
  document.addEventListener('focusout', function () { setTimeout(leaveNew, 0); });
  /* ---- a new table: Insert, Table ---------------------------------------
   * As OneNote inserts one: rows of empty cells, each column as wide as
   * OneNote makes a new one (1.031 half-inches, which it widens for what a
   * cell holds), its borders shown; after the paragraph the caret is in -
   * at its level - where that is in an outline the page rewrites, else in
   * a new outline below what the page shows, where its title begins; the
   * caret in its first cell. It goes to the section as the outline's other
   * changes do (describeTable).
   * A column's width is the width of what its cells hold. On the page a
   * column is a cell's frame wider - the grid line and the cell's margins
   * at the left and the right, as OneNote draws a cell (onehtml.c,
   * CELL_FRAME_PX; the stylesheet, ".el table.tb td"): TABLE_CELL_FRAME
   * pixels, added where a column is made and taken off where the page says
   * how wide one is shown. */
  var TABLE_COL_HALF = '1.031';
  var TABLE_CELL_FRAME = 6.5;
  /*
  * Function: newTable
  *
  * Description: A new table of rows by cols empty cells, as OneNote inserts one:
  *              each column as wide as OneNote makes a new one (TABLE_COL_HALF
  *              half-inches, which it widens for what a cell holds), its borders
  *              shown, an empty paragraph in every cell. Returns the table, not
  *              yet on the page.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       rows       number    IN
  *       cols       number    IN
  *
  * Side effects: None.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *   2026-12-22  Bruli       Claude       A column is drawn a cell's frame wider than its width
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function newTable(rows, cols) {
    var t = document.createElement('table'), cg = document.createElement('colgroup'), tb = document.createElement('tbody');
    var r, c, tr, td, col;
    t.className = 'tb';
    for (c = 0; c < cols; c++) {
      col = document.createElement('col');
      col.style.width = Math.round(parseFloat(TABLE_COL_HALF) * HALF_INCH + TABLE_CELL_FRAME) + 'px';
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
  /*
  * Function: insertTable
  *
  * Description: Insert, Table: puts a new table of rows by cols on the page, as
  *              OneNote inserts one, and the caret in its first cell. Where the
  *              caret is in an outline the page rewrites it goes after the block
  *              the caret is in - a table's too: tables do not nest - at that
  *              block's level, and the outline is marked as changed. Else it goes
  *              into a new outline below what the page shows, where the page's
  *              title begins; nothing on a page that cannot be changed. It goes
  *              to the section as the outline's other changes do (describeTable).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       rows       number    IN
  *       cols       number    IN
  *
  * Side effects: Puts the table on the page (newBox, touched) and moves the
  *               selection (caretIn).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /* ---- a link: Insert, Link (Ctrl+K) -------------------------------------
   * As OneNote has it: the text the link shows and the address it leads to;
   * for the text chosen, or at the caret as new text. In a link already
   * there - reached with the arrow keys or the right mouse button, as a
   * click opens it - the same two changed, or the link removed, its text
   * staying. Written as OneNote writes one (onepkg.h, ONE_FMT_LINK): the
   * field code HYPERLINK "<address>" in data-f, which runsOf sends. */
  /*
  * Function: linkAddress
  *
  * Description: The address a link's field code is to hold, of what was typed:
  *              one with a scheme OneNote leads to - the web, ftp, mail, a file,
  *              a share's folder, a place in a notebook - as it is; a mail
  *              address with mailto: and anything without a scheme as one of the
  *              web, as OneNote completes them. '' for nothing and for any other
  *              scheme (javascript: and the like): a colon after a first word is
  *              a scheme's, unless a port follows.
  *
  *              Control characters become blanks, and a quotation mark %22: it
  *              would end the address in the field code.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       typed      string    IN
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
  function linkAddress(typed) {
    var t = String(typed).replace(/[\u0000-\u001f]+/g, ' ').replace(/^\s+|\s+$/g, '').replace(/"/g, '%22');
    if (/^(https?:\/\/|ftp:\/\/|mailto:|file:|onenote:|\\\\)[^\s]/i.test(t)) return t;
    if (/^[^\s@\/:]+@[^\s@\/:]+$/.test(t)) return 'mailto:' + t;
    /* a colon after a first word is a scheme's, unless a port follows */
    if (!t || /^[a-z][a-z0-9+.\-]*:(?![0-9])/i.test(t)) return '';
    return 'http://' + t;
  }
  /*
  * Function: linkClose
  *
  * Description: Closes the Link dialog; true if it was open.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Removes the dialog from the ribbon.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function linkClose() {
    var d = document.querySelector('.linkdlg');
    if (d) d.parentNode.removeChild(d);
    return d !== null;
  }
  /*
  * Function: linkDialog
  *
  * Description: Insert, Link (Ctrl+K), as OneNote has it: asks for the text the
  *              link shows and the address it leads to - for the text chosen, or
  *              at the caret as new text. In a link that is there already -
  *              reached with the arrow keys or the right mouse button, as a click
  *              opens it - the same two are changed, or the link removed, its
  *              text staying. Text chosen across paragraphs becomes a link in
  *              each of them and stays what it is: there is no one text to ask
  *              for.
  *
  *              OK and Enter make the link (done), Cancel and Escape leave the
  *              selection as it was. The dialog is under its button - at the
  *              ribbon's start where another tab is shown. Called while it is
  *              open it closes it; where no text is chosen that could be a link,
  *              that is said (textParas).
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes rib.
  *               Adds the dialog to the ribbon and moves the focus into it.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function linkDialog() {
    var open = linkClose(), ps = open ? [] : textParas(), dlg, r, a, was, text = null, addr, bad, btns, first;
    /*
    * Function: field
    *
    * Description: Adds a labelled field to the dialog and returns the field: the
    *              label is the text of key, value what it holds, max how many
    *              characters it takes.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       key        string    IN
    *       value      string    IN
    *       max        number    IN
    *
    * Side effects: Changes dlg.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function field(key, value, max) {
      var l = document.createElement('label'), i = document.createElement('input');
      l.appendChild(document.createTextNode(T(key)));
      i.type = 'text';
      i.value = value;
      i.maxLength = max;
      i.spellcheck = false;
      l.appendChild(i);
      dlg.appendChild(l);
      return i;
    }
    /*
    * Function: act
    *
    * Description: Adds a button to the dialog's row of buttons: the text of key,
    *              and f what a click does.
    *
    * Parameters:
    *
    *       Parameter  Datatype  Input/Output/Both
    *       key        string    IN
    *       f          function  IN
    *
    * Side effects: Changes btns.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function act(key, f) {
      var b = document.createElement('button');
      b.type = 'button';
      b.textContent = T(key);
      b.addEventListener('click', f);
      btns.appendChild(b);
    }
    /*
    * Function: done
    *
    * Description: OK of the Link dialog: makes the link, if the address is one a
    *              link may lead to (linkAddress) - else says so in the dialog and
    *              leaves it open. With no text for it the link shows the address as
    *              it was typed, as OneNote shows one then; text that was not
    *              changed stays as it is, looks and all.
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes addr and bad.
    *               Closes the dialog and changes the page (linkMake).
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function done() {
      var to = linkAddress(addr.value), shows = text ? text.value.replace(/^\s+|\s+$/g, '') : null;
      /* no text for it: the address as it was typed, as OneNote shows one
       * then; the text that was there stays as it is, looks and all */
      if (shows === '') shows = addr.value.replace(/^\s+|\s+$/g, '');
      else if (shows === was) shows = null;
      if (!to) {
        bad.textContent = T('js.one.link.bad');
        addr.focus();
      } else {
        linkClose();
        linkMake(ps, r, a, shows, to);
      }
    }
    if (!ps.length) return;
    closeMenus(null);
    r = savedRange.cloneRange();
    a = elOf(r.startContainer, isLink);
    was = (a ? a.textContent : ps.length === 1 ? r.toString() : '').replace(/^\s+|\s+$/g, '');
    if (a) ps = [paraOf(a)];
    dlg = document.createElement('div');
    dlg.className = 'rmenu rdlg linkdlg';
    dlg.style.display = 'block';
    dlg.setAttribute('role', 'dialog');
    dlg.setAttribute('aria-label', T('js.one.rib.link'));
    /* text chosen across paragraphs becomes a link in each of them and
     * stays what it is: there is no one text to ask for */
    if (ps.length === 1) text = field('js.one.link.text', was, 1000);
    addr = field('js.one.link.addr', a ? linkWhere(a) : addressOpens(was), 2000);
    bad = document.createElement('div');
    bad.className = 'linkbad';
    bad.setAttribute('role', 'alert');
    dlg.appendChild(bad);
    btns = document.createElement('div');
    btns.className = 'rrow inkbtns';
    if (a) {
      act('js.one.link.remove', function () {
        linkClose();
        linkRemove(a);
      });
    }
    act('js.one.ink.ok', done);
    act('js.one.ink.cancel', function () {
      linkClose();
      restoreRange();
    });
    dlg.appendChild(btns);
    dlg.addEventListener('keydown', function (e) {
      if (e.keyCode === 13 && e.target.nodeName === 'INPUT') {
        e.preventDefault();
        done();
      } else if (e.keyCode === 27) {
        e.preventDefault();
        linkClose();
        restoreRange();
      }
    });
    /* under its button, or - with another tab shown, for Ctrl+K - at the
     * ribbon's start */
    dlg.style.left = (controls.link.offsetParent ? controls.link.offsetLeft : 12) + 'px';
    rib.appendChild(dlg);
    first = text && !was ? text : addr;
    first.focus();
    first.select();
  }
  /*
  * Function: linkWhere
  *
  * Description: The address of the link a for the dialog: as its field code has
  *              it - or, of an address typed as text, the text.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       a          Element   IN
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
  function linkWhere(a) {
    var m = /^HYPERLINK\s+"([^"]*)"/.exec(linkField(a));
    return m ? m[1] : a.textContent;
  }
  /*
  * Function: selectRange
  *
  * Description: Makes r the selection.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       r          Range     IN
  *
  * Side effects: Moves the selection.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function selectRange(r) {
    var sel = window.getSelection();
    sel.removeAllRanges();
    sel.addRange(r);
  }
  /* the text of paragraphs ps that is in r - or all of the link a - made a
   * link to the address to, showing text where that is not null: through
   * the browser's own commands, so that Undo takes it back. The browser's
   * link is found by a mark and then given what a link of the view has
   * (onehtml.c, link_open) */
  var LINK_MARK = '#oos-link';
  /*
  * Function: linkMake
  *
  * Description: Makes the text of the paragraphs ps that is in the range r - or
  *              all of the link a, where one is given - a link to the address to,
  *              showing text where that is not null.
  *
  *              Through the browser's own commands, so that Undo takes it back:
  *              the text is put in by insertText, the link made by createLink
  *              with a mark for an address (LINK_MARK), by which the browser's
  *              links are then found and given what a link of the view has
  *              (onehtml.c, link_open) - the field code HYPERLINK "<address>" in
  *              data-f, which runsOf sends, and the address to open where the
  *              browser may open it. The caret is behind the link afterwards, for
  *              what is written next, and the outline is marked as changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       ps         Array of Element  IN
  *       r          Range             IN
  *       a          Element or null   IN
  *       text       string or null    IN
  *       to         string            IN
  *
  * Side effects: Edits the page's text and moves the selection. Marks the change
  *               (touched).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function linkMake(ps, r, a, text, to) {
    var box = boxOfPara(ps[0]), sel = window.getSelection(), parts = [], q, k, as;
    box.focus();
    if (a) {
      q = document.createRange();
      q.selectNodeContents(a);
      selectRange(q);
      document.execCommand('unlink', false, null);
      parts.push(sel.getRangeAt(0).cloneRange());
    } else {
      /* what is chosen of each paragraph, all of it for one between the
       * first and the last */
      for (k = 0; k < ps.length; k++) {
        q = document.createRange();
        q.selectNodeContents(ps[k]);
        if (q.compareBoundaryPoints(Range.START_TO_START, r) < 0) q.setStart(r.startContainer, r.startOffset);
        if (q.compareBoundaryPoints(Range.END_TO_END, r) > 0) q.setEnd(r.endContainer, r.endOffset);
        parts.push(q);
      }
    }
    for (k = 0; k < parts.length; k++) {
      selectRange(parts[k]);
      if (text !== null) {
        document.execCommand('insertText', false, text);
        /* the text put in, before the caret it left */
        q = sel.getRangeAt(0).cloneRange();
        if (q.startContainer.nodeType === 3 && q.startOffset >= text.length) {
          q.setStart(q.startContainer, q.startOffset - text.length);
          selectRange(q);
        }
      }
      if (!sel.isCollapsed) document.execCommand('createLink', false, LINK_MARK);
    }
    as = box.querySelectorAll('a[href="' + LINK_MARK + '"]');
    for (k = 0; k < as.length; k++) {
      as[k].setAttribute('data-f', 'HYPERLINK "' + to + '"');
      as[k].title = to;
      if (addressOpens(to)) {
        as[k].setAttribute('href', to);
        as[k].target = '_blank';
        as[k].rel = 'noopener noreferrer';
      } else {
        as[k].removeAttribute('href');
      }
    }
    if (as.length) {
      /* the caret after it, for what is written next */
      q = document.createRange();
      q.setStartAfter(as[as.length - 1]);
      q.collapse(true);
      selectRange(q);
    }
    touched(box);
  }
  /*
  * Function: linkRemove
  *
  * Description: Takes the link a away, its text staying, by the browser's own
  *              command - Undo takes it back -, and marks its outline as changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       a          Element   IN
  *
  * Side effects: Edits the page and moves the selection.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function linkRemove(a) {
    var box = boxOfPara(paraOf(a)), q = document.createRange();
    box.focus();
    q.selectNodeContents(a);
    selectRange(q);
    document.execCommand('unlink', false, null);
    window.getSelection().collapseToEnd();
    touched(box);
  }
  document.addEventListener('keydown', function (e) {
    var sel = window.getSelection();
    if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey && e.keyCode === 75 && editableOf(document.activeElement)) {
      e.preventDefault();
      if (sel && sel.rangeCount) savedRange = sel.getRangeAt(0).cloneRange();
      linkDialog();
    }
  });
  /* a press beside the dialog lets go of it, as Cancel does; on its own
   * button the click closes it */
  document.addEventListener('mousedown', function (e) {
    var d = document.querySelector('.linkdlg');
    if (d && !d.contains(e.target) && !controls.link.contains(e.target)) linkClose();
  });
  /*
  * Function: emptyPlace
  *
  * Description: True if the event e is on an empty place of the page whose canvas
  *              is cv: on the canvas itself, or on the page around it - and not
  *              on something that lies on it.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       e          MouseEvent  IN
  *       cv         Element     IN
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
  /*
  * Function: hasFiles
  *
  * Description: True if what is dragged (dt) is files from the user's machine.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       dt         DataTransfer  IN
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
  function hasFiles(dt) {
    var k;
    if (!dt.types) return false;
    for (k = 0; k < dt.types.length; k++) if (dt.types[k] === 'Files') return true;
    return false;
  }

  /* ---- pictures -------------------------------------------------------- */
  /* the field a picture's file is chosen with (Insert, Pictures):
   * hidden, and clicked by the button */
  var chooser = document.createElement('input');
  chooser.type = 'file';
  chooser.accept = 'image/png,image/jpeg';
  chooser.style.display = 'none';
  body.appendChild(chooser);
  /*
  * Function: choosePicture
  *
  * Description: Insert, Pictures: opens the browser's choice of a file. What is
  *              chosen comes to the chooser's listener, which puts the picture
  *              after the caret's paragraph or below what the page has.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes chooser.
  *               Opens the file chooser.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: addPicture
  *
  * Description: Adds the picture file to the page whose canvas is cv: its bytes
  *              and its size are read, a web version is made where it is larger
  *              than WEB_MAX pixels - as [MS-ONE] asks -, both are uploaded in
  *              parts (upload), and then the change is sent.
  *
  *              With to - the outline the caret is in - the picture becomes a
  *              paragraph of that outline after the caret's (insertPicture).
  *              Without, it is put on the page at the place at, in a new outline,
  *              as OneNote puts a picture dropped on the page ("picture":
  *              lokworker.c), and the page is read again with it. A file of more
  *              than PIC_MAX bytes, one that cannot be read and one that is no
  *              picture are said and not sent; nothing on a page that cannot be
  *              changed.
  *
  * Parameters:
  *
  *       Parameter  Datatype                                  Input/Output/Both
  *       cv         Element                                   IN
  *       at         object (place) or null                    IN
  *       file       File                                      IN
  *       to         object ({box, into, after}) or undefined  IN/OUT
  *
  * Side effects: Reads the file. Sends requests (upload, sendChange). Says how it
  *               goes (say).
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
        /*
        * Function: hi
        *
        * Description: px pixels as half-inches with two decimals, at least a tenth of
        *              one (5 pixels): the writer takes no smaller size (onepkg.c,
        *              PIC_SIZE_MIN).
        *
        * Parameters:
        *
        *       Parameter  Datatype  Input/Output/Both
        *       px         number    IN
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
    /* a file that cannot be read - moved or deleted after it was chosen:
     * said, or the page would go on saying that it is adding the picture */
    rd.onerror = function () { say(T('js.one.picread'), true); };
    rd.readAsDataURL(file);
  }
  /*
  * Function: insertPicture
  *
  * Description: Puts the uploaded picture into the outline to.box, after the
  *              caret's paragraph (to.after, in to.into: the outline or a cell)
  *              and at its level: it is shown at once - url its data, sw by sh
  *              pixels - as a picture's paragraph that carries the words of its
  *              line of the change (data-np), and the outline's change is sent
  *              with it, together with whatever else of the outline is not sent
  *              yet.
  *
  *              Saved, it is one of the outline's pictures (applyKeys). Not
  *              saved, the picture goes from the page again - the page says why -
  *              and the outline's other changes wait for the next change.
  *
  * Parameters:
  *
  *       Parameter  Datatype                     Input/Output/Both
  *       to         object ({box, into, after})  IN/OUT
  *       url        string                       IN
  *       sw         number                       IN
  *       sh         number                       IN
  *       words      string                       IN
  *
  * Side effects: Changes dirty.
  *               Puts the picture on the page. Sends the request (sendChange).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function insertPicture(to, url, sw, sh, words) {
    var p = document.createElement('p'), img = document.createElement('img'), box = to.box, used = [], sent = [];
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
    sendChange(function () {
      var d = dirty.indexOf(box);
      if (d >= 0) dirty.splice(d, 1);
      return describe(box, used, sent);
    }, function (ok, a) {
      if (ok) {
        outlineSaved(box, a, used, sent);
      } else {
        if (p.parentNode) p.parentNode.removeChild(p);
        touched(box);
      }
    });
  }
  /*
  * Function: dataBytes
  *
  * Description: The bytes a data URL holds in base64, as a Uint8Array.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       url        string    IN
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
  function dataBytes(url) {
    var b = atob(url.slice(url.indexOf(',') + 1)), out = new Uint8Array(b.length), k;
    for (k = 0; k < b.length; k++) out[k] = b.charCodeAt(k);
    return out;
  }
  /*
  * Function: concat
  *
  * Description: The bytes of a followed by those of b, as one Uint8Array.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       a          Uint8Array  IN
  *       b          Uint8Array  IN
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
  function concat(a, b) {
    var out = new Uint8Array(a.length + b.length);
    out.set(a, 0);
    out.set(b, a.length);
    return out;
  }
  /*
  * Function: upload
  *
  * Description: Uploads a picture's bytes in parts of PART bytes, one after the
  *              other (POST oneup, n the part's number). A part is taken when the
  *              server says so ({"ok":true}); then the next goes. done(true, '')
  *              is called after the last, done(false, why) - why in the user's
  *              words - as soon as one is not taken.
  *
  * Parameters:
  *
  *       Parameter  Datatype    Input/Output/Both
  *       bytes      Uint8Array  IN
  *       done       function    IN
  *
  * Side effects: Sends the requests.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function upload(bytes, done) {
    var n = 0;
    /*
    * Function: next
    *
    * Description: Sends the next part of the bytes, or ends the upload where there
    *              is none left.
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes n.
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
  /* ---- a picture OneNote does not show --------------------------------- */
  /*
  * Function: repairBar
  *
  * Description: Puts a bar over the page art that says how many of its pictures
  *              OneNote for Windows cannot show, and offers to repair them.
  *
  *              From 1.0.1220 to 1.0.1540 this server wrote a picture's file so
  *              that its own view found it and OneNote for Windows did not: there
  *              it is a red cross. The view marks such a picture with its
  *              identity (data-r: onehtml.c, items). Repair has the picture's
  *              file written anew ("repair": lokworker.c, run_onechange) - the
  *              picture itself stays as it is, its place, its size and who put it
  *              there -, one request a picture; the bar goes with the last one.
  *              Not by itself, as the page is opened: a notebook others write in
  *              is changed by someone, not by looking at it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       art        Element   IN/OUT
  *
  * Side effects: Adds the bar to the page.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function repairBar(art) {
    var bar = document.createElement('div'), what = document.createElement('span'), b = document.createElement('button');
    /*
    * Function: lost
    *
    * Description: The pictures of the page that are still marked as ones OneNote
    *              for Windows cannot show.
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
    function lost() { return art.querySelectorAll('img[data-r]'); }
    /*
    * Function: told
    *
    * Description: Says in the bar how many pictures are left to repair, and hides
    *              the bar when none is.
    *
    * Parameters:
    *
    *       None
    *
    * Side effects: Changes bar and what.
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function told() {
      var n = lost().length;
      what.textContent = T(n === 1 ? 'js.one.lost_one' : 'js.one.lost_many').replace('{1}', String(n));
      bar.style.display = n ? '' : 'none';
    }
    /*
    * Function: repair
    *
    * Description: Has the file of the picture img written anew; repaired, the
    *              picture loses its mark. The Repair button can be used again when
    *              the answer is in.
    *
    * Parameters:
    *
    *       Parameter  Datatype          Input/Output/Both
    *       img        HTMLImageElement  IN/OUT
    *
    * Side effects: Changes b.
    *               Sends the request (sendChange).
    *
    * Change history:
    *
    *   Date        Designer    Coder        What was changed
    *   2026-12-22  Bruli       Claude       Header added
    *
    * Copyright: (C) Bruli, 2026
    *
    */
    function repair(img) {
      sendChange('repair ' + pageKey(art) + ' ' + img.getAttribute('data-r') + '\n', function (ok) {
        if (ok) img.removeAttribute('data-r');
        b.disabled = false;
        told();
      });
    }
    bar.className = 'lost';
    b.type = 'button';
    b.textContent = T('js.one.repair');
    b.addEventListener('click', function () {
      var imgs = lost(), k;
      b.disabled = true;
      for (k = 0; k < imgs.length; k++) repair(imgs[k]);
    });
    bar.appendChild(what);
    bar.appendChild(b);
    told();
    art.insertBefore(bar, art.firstChild);
  }
  (function () {
    var ps = document.querySelectorAll('.page[data-g]'), k;
    for (k = 0; k < ps.length; k++) if (ps[k].querySelector('img[data-r]')) repairBar(ps[k]);
  })();

  /* ---- moving an outline or a picture --------------------------------- */
  /* As in OneNote Online: an outline is moved by the bar that appears above
   * it while the pointer is over it or the cursor is in it, a picture on
   * the page by dragging the picture itself. The element follows the
   * pointer on the page, never above or left of its corner, and where it
   * is let go is sent in half-inches from the page's corner - as a new
   * outline's place is - after any change of the outline's text not yet
   * sent ("move <page> <element> <x> <y>": lokworker.c, run_onechange). If
   * the move is not made, the element goes back to where it was. */
  var grip = document.createElement('div');  /* the bar above an outline     */
  var gripFor = null;     /* the outline it is shown for; null: hidden       */
  var gripHide = null;    /* the timer that hides it                         */
  var drag = null;        /* the press underway: {box, was, x, y, moved}     */
  var over = null;        /* the outline or picture the pointer is over      */
  grip.className = 'grip';
  grip.setAttribute('title', T('js.one.move'));
  grip.setAttribute('aria-hidden', 'true');
  /*
  * Function: movable
  *
  * Description: The outline or picture node is in that the page can move: one the
  *              view marked (data-o, data-p), on a page that can be changed; null
  *              where node is in none.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       node       Node      IN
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
  function movable(node) {
    return elOf(node, function (a) {
      return a.className.indexOf && /(^| )el\b/.test(a.className) &&
             (a.getAttribute('data-o') || a.getAttribute('data-p')) &&
             !!pageKey(elOf(a, function (b) { return b.nodeName === 'ARTICLE'; }));
    });
  }
  /*
  * Function: placeOfBox
  *
  * Description: Where the outline or picture box is on its canvas, {x, y} in
  *              pixels from the page's corner - its margins, which is how the
  *              view places it (onehtml.c, place).
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN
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
  function placeOfBox(box) {
    return { x: parseFloat(box.style.marginLeft) || 0, y: parseFloat(box.style.marginTop) || 0 };
  }
  /*
  * Function: setPlace
  *
  * Description: Puts the outline or picture box at the place at (pixels from the
  *              page's corner, rounded).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       box        Element          IN/OUT
  *       at         object ({x, y})  IN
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
  function setPlace(box, at) {
    box.style.marginTop = Math.round(at.y) + 'px';
    box.style.marginLeft = Math.round(at.x) + 'px';
  }
  /*
  * Function: showGrip
  *
  * Description: Shows the bar above the outline box, by which the outline is
  *              moved: on the outline's canvas, in the same grid cell, just above
  *              the box and as wide as it. Nothing for no outline, for a picture
  *              - which is dragged by itself - or during a drag. A bar that was
  *              about to go stays.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       box        Element or null  IN/OUT
  *
  * Side effects: Changes grip, gripFor and gripHide.
  *               Stops the timer that hides the bar. Adds the bar to the canvas.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: hideGrip
  *
  * Description: Hides the bar a moment (400 ms) after the pointer and the cursor
  *              have left its outline - the moment it takes to reach the bar -
  *              but not if either is there again by then, nor during a drag.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes grip, gripFor and gripHide.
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
  /*
  * Function: dragStart
  *
  * Description: A press that may become a move of box: on the bar of an outline,
  *              or on a picture of the page. It is noted where the element and
  *              the pointer are; it is a move only once the pointer has gone 3
  *              pixels (dragMove) - less is a click, which chooses. Only the left
  *              button, or a finger.
  *
  *              The default of a press on a picture is kept: it takes the focus
  *              from an outline, so that Delete takes the picture away, not the
  *              outline's text.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       e          MouseEvent or TouchEvent  IN
  *       box        Element or null           IN
  *
  * Side effects: Changes drag.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function dragStart(e, box) {
    var ev = e.touches ? e.touches[0] : e;
    if (!box || (e.button !== undefined && e.button !== 0)) return;
    drag = { box: box, was: placeOfBox(box), x: ev.clientX, y: ev.clientY, moved: false };
  }
  /*
  * Function: dragMove
  *
  * Description: While a press that began on a bar or a picture lasts: once the
  *              pointer has gone 3 pixels the element follows it on the page,
  *              never above or left of the page's corner, and the bar with it.
  *              While it is moved nothing of the page is selected (the class
  *              moving), and a page that would scroll under a finger does not.
  *
  * Parameters:
  *
  *       Parameter  Datatype                  Input/Output/Both
  *       e          MouseEvent or TouchEvent  IN/OUT
  *
  * Side effects: Changes body, drag and grip.
  *               Moves the element (setPlace).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: queueMove
  *
  * Description: Queues the move of box to where it is now, if that is not where
  *              it was (was), and says whether it did. The place goes in
  *              half-inches from the page's corner, as a new outline's does
  *              ("move": lokworker.c, run_onechange). The caller sends (flush:
  *              the outlines' texts first, then the moves, one by one). For a
  *              drag here and for what the Draw tab moves (Lasso Select, Insert
  *              Space).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       box        Element          IN
  *       was        object ({x, y})  IN
  *
  * Side effects: Changes moves.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function queueMove(box, was) {
    var at = placeOfBox(box), g;
    if (at.x === was.x && at.y === was.y) return false;
    g = pageKey(elOf(box, function (a) { return a.nodeName === 'ARTICLE'; }));
    moves.push({ box: box, was: was, gone: false,
                 text: 'move ' + g + ' ' + (box.getAttribute('data-o') || box.getAttribute('data-p')) + ' ' +
                       (at.x / HALF_INCH).toFixed(2) + ' ' + (at.y / HALF_INCH).toFixed(2) + '\n' });
    return true;
  }
  /*
  * Function: dragEnd
  *
  * Description: The press ends. An element that was moved is where it is to stay,
  *              and the move goes to the section. A bar pressed and let go where
  *              it was is a click, which chooses its outline (pick) - as a click
  *              on the bar of a container does in OneNote.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes body and drag.
  *               Sends what waits (flush).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: sendMove
  *
  * Description: Sends a move or a removal (m: {box, was, gone, text}). An element
  *              that was moved goes back where it was if the move was not made;
  *              one taken away goes from the page once it is taken away, and is
  *              shown again if not. The bar follows its outline.
  *
  * Parameters:
  *
  *       Parameter  Datatype       Input/Output/Both
  *       m          object (move)  IN/OUT
  *
  * Side effects: Sends the request (sendChange).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function sendMove(m) {
    sendChange(m.text, function (ok) {
      if (m.gone && ok && m.box.parentNode) m.box.parentNode.removeChild(m.box);
      if (m.gone && !ok) m.box.style.display = '';
      if (!m.gone && !ok) setPlace(m.box, m.was);
      if (gripFor === m.box && !m.gone) showGrip(m.box);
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
  /*
  * Function: pickable
  *
  * Description: What a click on node chooses: a picture of the page (data-p), or
  *              a picture of an outline the page rewrites (its paragraph) - not a
  *              new one still on its way (data-np: it has no identity to keep or
  *              drop yet). Null for anything else; on a page that cannot be
  *              changed (movable); and while a tool of the Draw tab is chosen,
  *              whose pad takes the pointer.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       node       Node      IN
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
  function pickable(node) {
    var box = inkState.tool ? null : movable(node), p = null;
    if (box && !box.getAttribute('data-p') && box.getAttribute('contenteditable') === 'true') {
      p = elOf(node, function (a) { return a.nodeName === 'P' && /(^| )pic\b/.test(a.className); });
      p = p && box.contains(p) && p.getAttribute('data-c') !== null ? p : null;
    }
    return box && box.getAttribute('data-p') ? box : p;
  }
  /*
  * Function: pick
  *
  * Description: Chooses x - nothing for null - in place of what was chosen: it is
  *              framed, and the cursor is taken out of the text - the keys are
  *              for what is chosen now, not for the outline the cursor was in,
  *              whose change goes as it is left. The Draw tab's Delete is offered
  *              for it (inkEditUi).
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       x          Element or null  IN
  *
  * Side effects: Changes document, picked and window.
  *               Moves the focus and clears the selection.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function pick(x) {
    var a = document.activeElement, sel = window.getSelection && window.getSelection();
    if (picked && picked !== x) picked.className = picked.className.replace(/ picked\b/g, '');
    picked = x || null;
    if (picked && !/ picked\b/.test(picked.className)) picked.className += ' picked';
    if (picked && a && a !== body && editableOf(a) && a.blur) a.blur();
    if (picked && sel) sel.removeAllRanges();
    inkEditUi();
  }
  /*
  * Function: deletePicked
  *
  * Description: Takes away what is chosen. An outline or a picture of the page
  *              goes as a removal (boxesGone). A picture of an outline is taken
  *              out of its paragraphs - the cell it was in keeps an empty
  *              paragraph, as OneNote leaves one - and the outline's change is
  *              sent as for any change of its text (touched; an outline left with
  *              nothing goes as a whole: sendOutline); the cursor goes where the
  *              picture was.
  *
  *              Taken out here rather than by the browser's Delete, which may
  *              join the paragraphs on either side of it into one.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes picked.
  *               Edits the page and moves the selection.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: textBlockFrom
  *
  * Description: The first paragraph of text from n on, going by way
  *              ('nextSibling' or 'previousSibling'): where the cursor may stand
  *              - not a picture, not a table. Null where there is none.
  *
  * Parameters:
  *
  *       Parameter  Datatype      Input/Output/Both
  *       n          Node or null  IN
  *       way        string        IN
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
  function textBlockFrom(n, way) {
    var c = n;
    while (c && !(c.nodeType === 1 && (c.nodeName === 'P' || c.nodeName === 'DIV') && !isPic(c))) c = c[way];
    return c;
  }
  /*
  * Function: caretAt
  *
  * Description: Puts the cursor at the start of el, or - atEnd - at its end.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       el         Node      IN
  *       atEnd      boolean   IN
  *
  * Side effects: Moves the selection.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /* a link of a page (isLink) with an address the browser may open
   * (linkOpens) opens at a click in a page of its own, as
   * OneNote opens one - not while text is being chosen, nor with a tool of
   * the Draw tab; the cursor goes into its text with the arrow keys, as in
   * OneNote. The page learns neither where it was opened from nor the
   * view's address, which names its session (noopener, noreferrer). Only
   * such a link: the tabs and the page list are links too, which go to a
   * section or a page in this tab (1.0.1570 opened them in a new one) */
  document.addEventListener('click', function (e) {
    var a = elOf(e.target, isLink), sel = window.getSelection(), to = a ? linkOpens(a) : '';
    if (to && !inkState.tool && (!sel || sel.isCollapsed)) {
      e.preventDefault();
      window.open(to, '_blank', 'noopener,noreferrer');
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
  /*
  * Function: tablesIn
  *
  * Description: The tables of the outline box whose cells the selection r holds
  *              whole - not one inside another such table, which goes with it.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       box        Element   IN
  *       r          Range     IN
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
  /*
  * Function: holds
  *
  * Description: True if the selection r holds the table t whole: from before the
  *              first cell's first character (or empty paragraph) to past the
  *              last cell's last one. The browser's selection may stand at the
  *              text's own first and last place rather than at the cell's edge,
  *              so that is where it is held against.
  *
  * Parameters:
  *
  *       Parameter  Datatype          Input/Output/Both
  *       r          Range             IN
  *       t          HTMLTableElement  IN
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
  function holds(r, t) {
    var cs = cellsOf(t), a = document.createRange(), z = document.createRange(), f = cs[0], l = cs[cs.length - 1];
    while (f.firstChild) f = f.firstChild;
    while (l.lastChild) l = l.lastChild;
    a.setStart(f, 0);
    z.setStart(l, l.nodeType === 3 ? l.length : 0);
    return r.compareBoundaryPoints(Range.START_TO_START, a) <= 0 && r.compareBoundaryPoints(Range.END_TO_END, z) >= 0;
  }
  /*
  * Function: tablesGone
  *
  * Description: Delete or Backspace with a table's cells selected whole: the
  *              tables ts are taken out of the outline box, as OneNote takes away
  *              a table selected whole - the browser would only empty its cells
  *              -, then what else is selected around them, as the browser deletes
  *              text. A table that stood alone in a cell leaves an empty
  *              paragraph there. The outline's change goes as for any change of
  *              its text.
  *
  *              Where the selection was the tables alone, the cursor goes where
  *              the first one was, into the paragraph after it (or before it):
  *              left between the outline's paragraphs, what is typed next would
  *              stand outside any of them.
  *
  * Parameters:
  *
  *       Parameter  Datatype                   Input/Output/Both
  *       box        Element                    IN
  *       ts         Array of HTMLTableElement  IN/OUT
  *
  * Side effects: Edits the page and moves the selection. Marks the change
  *               (touched).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  var findHits = [];      /* the places found, each a range of the page      */
  var findMarks = [];     /* their marks: for each place the boxes over it   */
  var findAt = -1;        /* the place shown; -1: none                       */
  var findLayer = null;   /* the layer of the marks on the page's canvas     */
  var findTimer = null;   /* the timer of a search to come                   */
  var findObs = null;     /* what watches the page for changes               */
  var findPage = null;    /* the page it watches; null: none                 */
  var findNew = false;    /* the search to come is of another text           */
  /*
  * Function: lowerOf
  *
  * Description: s in lower case, character by character, every space (a tab, a
  *              no-break space) a plain one. A character whose lower case is
  *              longer (as U+0130 is) is kept as it is, so that a place in the
  *              lower case text is the same place in the text.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       s          string    IN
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
  function lowerOf(s) {
    var out = '', k, c;
    for (k = 0; k < s.length; k++) {
      c = /\s/.test(s.charAt(k)) ? ' ' : s.charAt(k).toLowerCase();
      out += c.length === 1 ? c : s.charAt(k);
    }
    return out;
  }
  /*
  * Function: findText
  *
  * Description: What is looked for, of what was typed into the search box (q):
  *              the text as one, in lower case, without the spaces at either end,
  *              a run of spaces in it as one, and without quotes around it; ''
  *              for a box without text.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       q          string    IN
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
  function findText(q) {
    var t = lowerOf(q).replace(/ +/g, ' ').replace(/^ | $/g, '');
    return t.length > 1 && t.charAt(0) === '"' && t.charAt(t.length - 1) === '"' ? t.slice(1, -1) : t;
  }
  /*
  * Function: findBlockOf
  *
  * Description: The paragraph the text node n belongs to - a paragraph, a cell, a
  *              title: what is found stays within one.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       n          Node      IN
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
  function findBlockOf(n) {
    return elOf(n.parentNode, function (a) { return /^(P|DIV|TD|TH|LI|H[1-6])$/.test(a.nodeName); });
  }
  /*
  * Function: findPoint
  *
  * Description: The place x of a paragraph's text g ({nodes, at, text}: its text
  *              nodes, where each begins, and all of its text) as {n, o}, a node
  *              and an offset in it. Where x is between two nodes a start belongs
  *              to the node that begins there and an end (end) to the one that
  *              ends there, so that a range has no empty node at its edge.
  *
  * Parameters:
  *
  *       Parameter  Datatype                      Input/Output/Both
  *       g          object (text of a paragraph)  IN
  *       x          number                        IN
  *       end        boolean                       IN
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
  function findPoint(g, x, end) {
    var j = 0;
    while (j + 1 < g.nodes.length && (end ? g.at[j + 1] < x : g.at[j + 1] <= x)) j++;
    return { n: g.nodes[j], o: x - g.at[j] };
  }
  /*
  * Function: findIn
  *
  * Description: Adds to hits each place of what (findText) in the paragraph's
  *              text g, in its order, as a range of the page. One that overlaps
  *              the one before it is none: "aa" is found in "aaa" once, as a
  *              reader counts it.
  *
  * Parameters:
  *
  *       Parameter  Datatype                      Input/Output/Both
  *       g          object (text of a paragraph)  IN
  *       what       string                        IN
  *       hits       Array of Range                IN/OUT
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
  function findIn(g, what, hits) {
    var low = lowerOf(g.text), i, a, z, r;
    for (i = low.indexOf(what); i >= 0; i = low.indexOf(what, i + what.length)) {
      a = findPoint(g, i, false);
      z = findPoint(g, i + what.length, true);
      r = document.createRange();
      r.setStart(a.n, a.o);
      r.setEnd(z.n, z.o);
      hits.push(r);
    }
  }
  /*
  * Function: findRun
  *
  * Description: Makes the search on the page shown: finds every place of what the
  *              box holds in its text - title, outlines, tables -, paragraph by
  *              paragraph, and draws their marks. What is not shown - an outline
  *              hidden as it is taken away - is not found. With keep the place
  *              shown stays the one of the same number, where there still is one;
  *              else it is the first. With show it is brought into view. The box
  *              says which of how many.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       keep       boolean   IN
  *       show       boolean   IN
  *
  * Side effects: Changes findAt, findHits, findNew and findTimer.
  *               Stops the timer of a search to come. Watches the page for
  *               changes (findWatch).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function findRun(keep, show) {
    var pg = shownPage(), what = findText(findBox.value), hits = [], groups = [], g = null, w, n, blk, k;
    if (findTimer) {
      clearTimeout(findTimer);
      findTimer = null;
    }
    findNew = false;
    if (pg && what) {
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
      for (k = 0; k < groups.length; k++) findIn(groups[k], what, hits);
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
  /*
  * Function: findDraw
  *
  * Description: Draws the marks: a layer over the page's canvas with a box over
  *              each line of each place found, the place shown in a colour of its
  *              own. The marks lie over the text, never in it: the text of an
  *              outline is what goes to the server when it changes
  *              (describeParas), and a search must not add a single element to
  *              it. The layer takes no pointer - the page under it does.
  *
  *              It is written first among the canvas' children: the last is the
  *              Draw tab's pad while a tool is chosen (inkPadOf), and the layer
  *              lies over the page by its z-index wherever it is written.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes findLayer and findMarks.
  *               Replaces the layer on the page.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function findDraw() {
    var pg = shownPage(), cv = pg ? pg.querySelector('.cv') : null, base, k, j, rs, r, i, list;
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
  /*
  * Function: findSay
  *
  * Description: Says beside the box which place of how many is shown, or that
  *              nothing was found; nothing while the box is empty.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes findCnt.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function findSay() {
    var q = findText(findBox.value);
    findCnt.textContent = !q ? '' : findHits.length ? T('js.one.findof').replace('{1}', String(findAt + 1))
                                                        .replace('{2}', String(findHits.length))
                                                    : T('js.one.findnone');
  }
  /*
  * Function: findShow
  *
  * Description: Brings the place shown into view, in the middle of the page where
  *              the browser can do that.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes findMarks.
  *               Scrolls the page.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function findShow() {
    var m = findAt >= 0 && findMarks[findAt] ? findMarks[findAt][0] : null;
    if (m) {
      try { m.scrollIntoView({ block: 'center', inline: 'nearest' }); } catch (e) { m.scrollIntoView(true); }
    }
  }
  /*
  * Function: findGo
  *
  * Description: Goes to the next place found (step 1) or the one before (-1),
  *              round the end.
  *
  *              Asked before the search of a text just typed has run, the search
  *              runs now and shows the first place (findNew). Asked before a
  *              search that is to be made again because the page changed, that
  *              one runs, and the step is taken from the place it keeps.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       step       number    IN
  *
  * Side effects: Changes findAt and findMarks.
  *               Marks the place and scrolls to it.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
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
  /*
  * Function: findSoon
  *
  * Description: Has the search made a moment from now: 150 ms after a key in the
  *              box (keep false: another text, the first place shown), 300 ms
  *              after the page changed under it (keep: the place shown kept).
  *              Several calls before it runs make one search, and a new text
  *              among them counts.
  *
  * Parameters:
  *
  *       Parameter  Datatype  Input/Output/Both
  *       keep       boolean   IN
  *       show       boolean   IN
  *
  * Side effects: Changes findNew and findTimer.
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
  function findSoon(keep, show) {
    if (findTimer) clearTimeout(findTimer);
    findNew = findNew || !keep;
    findTimer = setTimeout(function () { findRun(keep && !findNew, show || findNew); }, keep ? 300 : 150);
  }
  /*
  * Function: findOurs
  *
  * Description: True if the change m of the page is the search's own - the layer
  *              of marks put on or taken away - and no change of the page under
  *              it.
  *
  * Parameters:
  *
  *       Parameter  Datatype        Input/Output/Both
  *       m          MutationRecord  IN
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
  function findOurs(m) {
    var k, ours = m.target === findLayer || (findLayer && findLayer.contains(m.target));
    for (k = 0; !ours && m.addedNodes && k < m.addedNodes.length; k++) ours = m.addedNodes[k] === findLayer;
    for (k = 0; !ours && m.removedNodes && k < m.removedNodes.length; k++)
      ours = m.removedNodes[k].className === 'findhl';
    return ours;
  }
  /*
  * Function: findWatch
  *
  * Description: Watches the page pg for changes while something is looked for on
  *              it - text typed, an outline moved or taken away - and has the
  *              search made again after each (findSoon), the marks' own comings
  *              and goings aside. Another page, or an empty box, ends the
  *              watching of the page before.
  *
  * Parameters:
  *
  *       Parameter  Datatype         Input/Output/Both
  *       pg         Element or null  IN
  *
  * Side effects: Changes findObs and findPage.
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function findWatch(pg) {
    var want = findText(findBox.value) && pg ? pg : null;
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
      if (findText(findBox.value)) findGo(1);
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
    window.addEventListener('hashchange', function () { if (findText(findBox.value)) findSoon(false, true); });
    window.addEventListener('resize', function () { if (findText(findBox.value)) findSoon(true, false); });
  }

  /* ---- saving now: Save, File, Save, Ctrl+S ---------------------------- */
  /*
  * Function: saveNow
  *
  * Description: Save, File - Save and Ctrl+S: what is not sent yet goes at once,
  *              and the cursor stays where it is. The new outline being written
  *              in is sent; the run the cursor is in, as if it were left
  *              (onLeave); the outlines changed, their timer cut short, then the
  *              moves and the ink (flush). And what did not save before - an
  *              outline, a new one too, a run or ink marked as unsaved - is sent
  *              again.
  *
  *              With nothing to send, nothing underway and nothing left unsaved,
  *              the page says that every change is saved.
  *
  * Parameters:
  *
  *       None
  *
  * Side effects: Changes dirty and inkTimer.
  *               Sends requests. Says so (say).
  *
  * Change history:
  *
  *   Date        Designer    Coder        What was changed
  *   2026-12-22  Bruli       Claude       Header added
  *
  * Copyright: (C) Bruli, 2026
  *
  */
  function saveNow() {
    var a = document.activeElement, k, bs;
    if (openBox) openBox.oneSend();
    if (a && a.getAttribute && a.getAttribute('data-k') && a.getAttribute('contenteditable') === 'true') {
      onLeave.call(a);
    }
    bs = document.querySelectorAll('.el.unsaved');
    for (k = 0; k < bs.length; k++) {
      if (typeof bs[k].oneSend === 'function') bs[k].oneSend();
      else if (bs[k].getAttribute('data-o') && dirty.indexOf(bs[k]) < 0) dirty.push(bs[k]);
    }
    for (k = 0; k < runs.length; k++)
      if (/(^| )unsaved\b/.test(runs[k].className) && runs[k] !== a) onLeave.call(runs[k]);
    /* the ink: what waits goes now, what could not be saved again */
    inkResend();
    if (inkTimer) {
      clearTimeout(inkTimer);
      inkTimer = null;
    }
    flush();
    if (!unsaved()) say(T('js.one.allsaved'), false);
  }
  document.addEventListener('keydown', function (e) {
    if ((e.ctrlKey || e.metaKey) && !e.altKey && !e.shiftKey && (e.keyCode === 83 || e.key === 's' || e.key === 'S')) {
      e.preventDefault();
      saveNow();
    }
  });

  /* leaving the page with something the section does not have: the browser
   * asks */
  window.addEventListener('beforeunload', function (e) {
    if (unsaved()) {
      e.preventDefault();
      e.returnValue = '';
    }
  });
})();
