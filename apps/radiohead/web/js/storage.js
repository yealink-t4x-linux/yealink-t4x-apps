/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * storage: where a code plug comes from and goes to. The editor asks only
 * for open() and save(); this one uses a file on the computer, through the
 * browser's file picker where it has one (save goes back to the same file)
 * and a download where it does not. On the phone, framed by its web setup
 * page, CPE.phoneStorage reads and writes the RadioHead app's own code plug with
 * the same two calls.
 *
 *   open()            -> Promise of { name, text }, or null if the person cancelled
 *   save(text, as)    -> Promise of the name saved to, or null if cancelled;
 *                        as = true asks for a new file even when one is open
 */
(function (root) {
  'use strict';
  var CPE = root.CPE = root.CPE || {};

  var TYPES = [{ description: 'RadioHead code plug', accept: { 'application/json': ['.json'] } }];

  CPE.fileStorage = function (doc) {
    var handle = null;          /* the open file, where the browser lets us write back to it */
    var name = 'codeplug.json';
    var picker = typeof root.showOpenFilePicker === 'function' && typeof root.showSaveFilePicker === 'function';

    function cancelled(e) { return e && e.name === 'AbortError'; }

    function openInput() {
      return new Promise(function (resolve, reject) {
        var input = doc.createElement('input');
        input.type = 'file';
        input.accept = '.json,application/json';
        input.addEventListener('change', function () {
          var f = input.files && input.files[0];
          if (!f) { resolve(null); return; }
          var r = new FileReader();
          r.onload = function () { name = f.name; handle = null; resolve({ name: f.name, text: String(r.result) }); };
          r.onerror = function () { reject(r.error); };
          r.readAsText(f);
        });
        input.click();
      });
    }

    function download(text) {
      var blob = new Blob([text], { type: 'application/json' });
      var a = doc.createElement('a');
      a.href = URL.createObjectURL(blob);
      a.download = name;
      doc.body.appendChild(a);
      a.click();
      setTimeout(function () { URL.revokeObjectURL(a.href); a.remove(); }, 1000);
      return Promise.resolve(name);
    }

    return {
      kind: 'file',
      /* whether save writes back to the file, or downloads a copy */
      writesBack: function () { return !!handle; },
      name: function () { return name; },
      reset: function () { handle = null; name = 'codeplug.json'; },
      open: function () {
        if (!picker) return openInput();
        return root.showOpenFilePicker({ types: TYPES }).then(function (hs) {
          handle = hs[0];
          return handle.getFile();
        }).then(function (f) {
          name = f.name;
          return f.text().then(function (text) { return { name: f.name, text: text }; });
        }, function (e) { if (cancelled(e)) return null; throw e; });
      },
      save: function (text, as) {
        if (!picker) return download(text);
        var h = (!as && handle) ? Promise.resolve(handle) :
          root.showSaveFilePicker({ suggestedName: name, types: TYPES });
        return h.then(function (fh) {
          handle = fh;
          name = fh.name;
          return fh.createWritable();
        }).then(function (w) {
          return w.write(text).then(function () { return w.close(); });
        }).then(function () { return name; }, function (e) { if (cancelled(e)) return null; throw e; });
      }
    };
  };

  /* The phone's web setup page shows this editor as RadioHead's page (firmware API level 14), in a
   * sandboxed frame. The frame cannot reach the phone itself: it asks the page around it, by
   * postMessage, for the files RadioHead's manifest offers (docs/web.md#an-apps-page there).
   * Resolves to a storage for codeplug.json on the phone, or null when not framed so, after
   * waiting up to ms for an answer. */
  var FILE = 'codeplug.json';
  CPE.phoneStorage = function (win, ms) {
    if (!win.parent || win.parent === win) return Promise.resolve(null);
    var seq = 0, waiting = {};
    win.addEventListener('message', function (ev) {
      var d = ev.data;
      if (ev.source !== win.parent || !d || typeof d !== 'object' || !waiting[d.seq]) return;
      waiting[d.seq](d);
      delete waiting[d.seq];
    });
    function ask(m) {
      return new Promise(function (resolve) {
        m.seq = ++seq;
        waiting[m.seq] = resolve;
        win.parent.postMessage(m, '*');
      });
    }
    var late = new Promise(function (resolve) { setTimeout(function () { resolve(null); }, ms || 1500); });
    return Promise.race([ask({ t48: 'hello' }), late]).then(function (hello) {
      var offered = hello && hello.ok && Array.isArray(hello.files) && hello.files.some(function (f) { return f.name === FILE; });
      if (!offered) return null;
      var where = FILE + ' on the phone';
      return {
        kind: 'phone',
        /* the phone's theme, for the page to wear: one of its names, or null */
        theme: typeof hello.theme === 'string' && /^[a-z]{1,20}$/.test(hello.theme) ? hello.theme : null,
        writesBack: function () { return true; },
        name: function () { return where; },
        reset: function () {},
        /* the phone's, or an Error saying why not; missing is set when it has none yet */
        open: function () {
          return ask({ t48: 'read', name: FILE }).then(function (a) {
            if (a.ok) return { name: where, text: a.text };
            var e = new Error(a.missing ? 'The phone has no code plug yet.' : (a.error || 'The phone did not answer.'));
            e.missing = !!a.missing;
            throw e;
          });
        },
        save: function (text) {
          return ask({ t48: 'write', name: FILE, text: text }).then(function (a) {
            if (a.ok) return where;
            throw new Error(a.error || 'The phone did not answer.');
          });
        }
      };
    });
  };
})(typeof window !== 'undefined' ? window : globalThis);
