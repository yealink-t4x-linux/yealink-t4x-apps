// SPDX-License-Identifier: AGPL-3.0-or-later
/* CCTV's page on the phone's web setup page (firmware API level 14). It runs in
 * a sandboxed frame and reaches nothing of the phone's but CCTV's two files,
 * by asking the page around it (docs/web.md#an-apps-page in the firmware):
 *
 *   cameras.json  the owner's: written here, read by the app and its agent
 *   found.json    CCTV's: read here; what discovery found (discover.c)
 *
 * Each camera's Addresses show what CCTV found; a box the owner changes is
 * saved as theirs, and CCTV's is used again when it is emptied. */
(function () {
  'use strict';
  var MAX = 8, TILES = 4;
  var KINDS = [['visitor', 'Visitor (the doorbell button)'], ['people', 'A person'], ['vehicle', 'A vehicle'],
               ['animal', 'An animal'], ['motion', 'Movement']];
  var ADDR = ['picture', 'stream', 'onvif'];

  var doc = { version: 1, scan: 0, cameras: [] };   /* cameras.json, keys it does not know kept */
  var found = { found: [], cameras: [] };            /* found.json */
  var dirty = false, polling = null;
  var $ = function (id) { return document.getElementById(id); };

  /* ---------- the files, through the page around this one ---------- */
  var seq = 0, waiting = {};
  window.addEventListener('message', function (ev) {
    var d = ev.data;
    if (ev.source !== window.parent || !d || typeof d !== 'object' || !waiting[d.seq]) return;
    waiting[d.seq](d);
    delete waiting[d.seq];
  });
  function ask(m) {
    return new Promise(function (resolve) {
      m.seq = ++seq;
      waiting[m.seq] = resolve;
      window.parent.postMessage(m, '*');
    });
  }
  function readJson(name) {
    return ask({ t48: 'read', name: name }).then(function (a) {
      if (!a.ok) { if (a.missing) return null; throw new Error(a.error || 'The phone did not answer.'); }
      try { return JSON.parse(a.text); } catch (e) { throw new Error(name + ' is not JSON: ' + e.message); }
    });
  }

  /* ---------- what CCTV found for a camera ---------- */
  function foundFor(c) {
    var list = Array.isArray(found.cameras) ? found.cameras : [];
    for (var i = 0; i < list.length; i++)
      if (list[i].address === (c.address || '').trim() && (list[i].username || '') === (c.username || '').trim()) return list[i];
    return null;
  }
  function tilesUsed(except) {
    return doc.cameras.filter(function (c) { return c !== except && c.tiles !== false; }).length;
  }

  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }
  function changed() {
    dirty = true;
    $('state').textContent = 'Not saved';
    $('save').disabled = false;
  }

  /* ---------- on the network ---------- */
  function renderFound() {
    var ul = $('found');
    ul.textContent = '';
    var list = Array.isArray(found.found) ? found.found : [];
    $('scanned').textContent = found.scanned
      ? 'Cameras that answered when CCTV last looked, ' + new Date(found.scanned * 1000).toLocaleString() + '.'
      : 'CCTV has not looked yet. It looks when it starts, and when you press Look again.';
    list.forEach(function (f) {
      var li = el('li');
      var what = el('span', 'what');
      what.appendChild(el('strong', null, f.name || f.model || 'A camera'));
      what.appendChild(document.createTextNode(' '));
      what.appendChild(el('span', 'host', [f.model && f.name ? f.model : '', f.host].filter(Boolean).join(', ')));
      li.appendChild(what);
      var have = doc.cameras.some(function (c) { return (c.address || '').split(':')[0] === f.host; });
      var b = el('button', null, have ? 'Added' : 'Add');
      b.type = 'button';
      b.disabled = have || doc.cameras.length >= MAX;
      b.onclick = function () { addCamera({ address: f.host }); };
      li.appendChild(b);
      ul.appendChild(li);
    });
    if (!list.length && found.scanned) ul.appendChild(el('li', 'dim', 'None answered. Cameras can still be added by their address.'));
  }

  /* ---------- the cameras ---------- */
  function addCamera(c) {
    if (doc.cameras.length >= MAX) return;
    /* the same login as the last camera with one: cameras of a house often share it */
    var last = doc.cameras.slice().reverse().find(function (x) { return x.username; });
    doc.cameras.push({
      name: '', address: c.address || '', username: last ? last.username : '', password: last ? last.password : '',
      tiles: tilesUsed() < TILES, alerts: [], urgent: [], picture: '', stream: '', onvif: ''
    });
    changed();
    render();
  }

  function statusOf(c) {
    if (!(c.address || '').trim()) {
      return c.picture || c.stream ? ['', 'Your own addresses, below.'] : ['bad', 'Give it an address.'];
    }
    var f = foundFor(c);
    if (!f) return ['', dirty ? 'Save, and CCTV will look for it.' : 'CCTV is looking for it.'];
    if (!f.ok) return ['bad', 'Not found: ' + (f.error || 'no answer')];
    var model = f.model || '', maker = f.maker || '';
    var what = (maker && model.toLowerCase().indexOf(maker.toLowerCase()) === 0 ? model : [maker, model].filter(Boolean).join(' ')) || 'an ONVIF camera';
    return ['good', 'Found: ' + what + (f.error ? '. ' + f.error : '')];
  }

  function renderCam(c, i) {
    var t = $('cam-t').content.firstElementChild.cloneNode(true);
    var q = function (s) { return t.querySelector(s); };
    var f = foundFor(c);
    q('.cam-title').textContent = c.name || (f && (f.name || f.model)) || 'Camera ' + (i + 1);
    var st = statusOf(c);
    q('.status').textContent = st[1];
    if (st[0]) q('.status').classList.add(st[0]);
    q('.name').placeholder = (f && (f.name || f.model)) || 'Camera ' + (i + 1);
    ['name', 'address', 'username', 'password'].forEach(function (k) {
      var inp = q('.' + k);
      inp.value = c[k] || '';
      inp.oninput = function () { c[k] = inp.value; changed(); if (k === 'name') q('.cam-title').textContent = inp.value || inp.placeholder; };
      if (k === 'address' || k === 'username') inp.onchange = function () { render(); };
    });
    q('.show').onclick = function () {
      var p = q('.password'), shown = p.type === 'text';
      p.type = shown ? 'password' : 'text';
      this.textContent = shown ? 'Show' : 'Hide';
    };
    var tiles = q('.tiles');
    tiles.checked = c.tiles !== false;
    tiles.disabled = !tiles.checked && tilesUsed(c) >= TILES;
    tiles.parentNode.title = tiles.disabled ? 'Four cameras are in the tiles already' : '';
    tiles.onchange = function () { c.tiles = tiles.checked; changed(); render(); };
    var tb = q('.alerts tbody');
    KINDS.forEach(function (k) {
      var tr = el('tr');
      tr.appendChild(el('td', null, k[1]));
      var on = (c.alerts || []).indexOf(k[0]) >= 0, urgent = (c.urgent || []).indexOf(k[0]) >= 0;
      var a = el('input'), u = el('input');
      a.type = u.type = 'checkbox';
      a.checked = on;
      u.checked = on && urgent;
      u.disabled = !on;
      a.setAttribute('aria-label', k[1] + ': alert');
      u.setAttribute('aria-label', k[1] + ': open CCTV');
      a.onchange = function () {
        c.alerts = (c.alerts || []).filter(function (x) { return x !== k[0]; });
        c.urgent = (c.urgent || []).filter(function (x) { return x !== k[0]; });
        if (a.checked) {
          c.alerts.push(k[0]);
          if (k[0] === 'visitor') c.urgent.push(k[0]);   /* the doorbell opens CCTV, unless they say not */
        }
        changed();
        render();
      };
      u.onchange = function () {
        c.urgent = (c.urgent || []).filter(function (x) { return x !== k[0]; });
        if (u.checked) c.urgent.push(k[0]);
        changed();
      };
      var td1 = el('td'), td2 = el('td');
      td1.appendChild(a);
      td2.appendChild(u);
      tr.appendChild(td1);
      tr.appendChild(td2);
      tb.appendChild(tr);
    });
    ADDR.forEach(function (k) {
      var inp = q('.' + k), mine = c[k] || '', theirs = (f && f[k]) || '';
      inp.value = mine || theirs;
      inp.placeholder = theirs ? '' : k === 'stream' ? 'rtsp://' : k === 'onvif' ? 'http://' : 'http:// or https://, a JPEG';
      inp.classList.toggle('mine', !!mine && mine !== theirs);
      inp.oninput = function () {
        c[k] = inp.value.trim() === theirs ? '' : inp.value.trim();
        inp.classList.toggle('mine', !!c[k]);
        changed();
      };
    });
    t.querySelectorAll('.reset').forEach(function (b) {
      b.onclick = function () { c[b.dataset.for] = ''; changed(); render(); };
    });
    if (c.picture || c.stream || c.onvif) q('.addresses').open = true;
    q('.up').disabled = i === 0;
    q('.down').disabled = i === doc.cameras.length - 1;
    q('.up').onclick = function () { move(i, -1); };
    q('.down').onclick = function () { move(i, 1); };
    q('.remove').onclick = function () { doc.cameras.splice(i, 1); changed(); render(); };
    return t;
  }

  function move(i, d) {
    var c = doc.cameras.splice(i, 1)[0];
    doc.cameras.splice(i + d, 0, c);
    changed();
    render();
  }

  function render() {
    var box = $('cams'), open = {};
    box.querySelectorAll('.cam').forEach(function (s, i) { open[i] = s.querySelector('.addresses').open; });
    box.textContent = '';
    doc.cameras.forEach(function (c, i) {
      var card = renderCam(c, i);
      if (open[i]) card.querySelector('.addresses').open = true;
      box.appendChild(card);
    });
    if (!doc.cameras.length) box.appendChild(el('p', 'note', 'No cameras yet. Add one found on the network, or by its address.'));
    $('add').disabled = doc.cameras.length >= MAX;
    renderFound();
  }

  /* ---------- saving, and seeing what CCTV made of it ---------- */
  function clean(c) {
    var o = {};
    Object.keys(c).forEach(function (k) { o[k] = typeof c[k] === 'string' && k !== 'password' ? c[k].trim() : c[k]; });
    return o;
  }

  function save() {
    doc.version = 1;
    var out = Object.assign({}, doc, { cameras: doc.cameras.map(clean) });
    $('save').disabled = true;
    $('state').textContent = 'Saving';
    return ask({ t48: 'write', name: 'cameras.json', text: JSON.stringify(out, null, 2) + '\n' }).then(function (a) {
      if (!a.ok) throw new Error(a.error || 'The phone did not answer.');
      dirty = false;
      $('state').textContent = 'Saved. CCTV is looking at the cameras';
      render();
      poll();
    }).catch(function (e) {
      $('save').disabled = false;
      $('state').textContent = 'Not saved: ' + e.message;
    });
  }

  /* found.json again every 2 s for a minute: discovery takes a few seconds a camera */
  function poll() {
    if (polling) clearInterval(polling);
    var until = Date.now() + 60000;
    polling = setInterval(function () {
      readJson('found.json').then(function (f) {
        if (f) found = f;
        if (!dirty) render();
        var waitingFor = doc.cameras.filter(function (c) { return c.address && !foundFor(c); }).length;
        var answered = (found.scan || 0) === (doc.scan || 0);
        if (!dirty) $('state').textContent = waitingFor || !answered ? 'Saved. CCTV is looking at the cameras' : 'Saved';
        if ((!waitingFor && answered) || Date.now() > until) {
          clearInterval(polling);
          polling = null;
          if (!dirty && (waitingFor || !answered))
            $('state').textContent = 'Saved. CCTV has not answered: it looks when it is open, or always if its agent may run (Settings, Apps)';
        }
      }).catch(function () {});
    }, 2000);
  }

  /* ---------- start ---------- */
  function start() {
    var framed = window.parent && window.parent !== window;
    if (!framed) { $('alone').hidden = false; return; }
    document.documentElement.classList.add('theming');
    var shown = function () { document.documentElement.classList.remove('theming'); };
    setTimeout(shown, 3000);
    var late = new Promise(function (resolve) { setTimeout(function () { resolve(null); }, 2000); });
    Promise.race([ask({ t48: 'hello' }), late]).then(function (hello) {
      if (!hello || !hello.ok) { shown(); $('alone').hidden = false; return; }
      if (typeof hello.theme === 'string' && /^[a-z]{1,20}$/.test(hello.theme)) {
        document.documentElement.setAttribute('data-theme', hello.theme);
        var sheet = document.createElement('link');
        sheet.rel = 'stylesheet';
        sheet.href = '/theme.css';
        sheet.onload = sheet.onerror = shown;
        document.head.appendChild(sheet);
      } else shown();
      return Promise.all([readJson('cameras.json'), readJson('found.json').catch(function () { return null; })]).then(function (r) {
        if (r[0] && Array.isArray(r[0].cameras)) doc = r[0];
        if (r[1]) found = r[1];
        doc.cameras = (doc.cameras || []).filter(function (c) { return c && typeof c === 'object'; }).slice(0, MAX);
        $('found-part').hidden = $('cams-part').hidden = $('bar').hidden = false;
        $('save').disabled = true;
        $('state').textContent = '';
        render();
        if (doc.cameras.some(function (c) { return c.address && !foundFor(c); })) poll();
      });
    }).catch(function (e) {
      shown();
      $('alone').hidden = false;
      $('alone').textContent = 'The cameras could not be read: ' + e.message;
    });
    $('add').onclick = function () { addCamera({}); };
    $('save').onclick = save;
    $('again').onclick = function () {
      doc.scan = (doc.scan || 0) + 1;   /* CCTV looks again when this differs from found.json's */
      dirty = true;
      save();
    };
    window.addEventListener('beforeunload', function (e) { if (dirty) { e.preventDefault(); e.returnValue = ''; } });
  }
  start();
})();
