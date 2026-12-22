/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * ui: the editor's page. Views for the station, the vocoder, servers,
 * channels, contacts, the problems found and the file as it will be saved.
 * Fields take their kind, limits, default and help from the schemas, write
 * into the loaded code plug as they are typed in, and show the problems
 * found at their path. The one request to the network is a public host
 * list, fetched when Add from a public list is opened (hostlists.js).
 */
(function (root) {
  'use strict';
  var CPE = root.CPE;
  var doc = root.document;

  var state = {
    cp: null,
    dirty: false,
    view: 'station',
    server: 0,              /* the selected server's index */
    channel: null,          /* the selected channel: { mode, index } */
    zone: null,             /* the zone open for editing, by index */
    contactMode: 'dmr',
    picker: null,           /* Add from a public list, when open: { mode, network, text } */
    notice: null,           /* a line for the server form: { index, text } */
    problems: [],
    storage: null,
    file: null,             /* on the phone: the computer's files too, for Open file and Download */
    phone: false,           /* framed by the phone's web setup page: the storage is RadioHead's code plug */
    phoneMissing: false,    /* and the phone has none yet */
    after: null,            /* what the view redraws after an edit, beside the fields */
    closeModal: null,       /* the open window's Dismiss */
    problemsPopup: null,    /* the problems window, when open: { save, as } */
    usbOther: false,        /* the vocoder's USB ids shown, though they are the known sticks' */
    codecModule: {},        /* codecs set to A module, before its id is typed */
    dirCustom: false,       /* the receiver list set to Custom, before its URL is typed */
    proxyCustom: null       /* the server whose EchoLink proxy is set to Your own, before its host is typed */
  };

  var VIEWS = [
    ['station', 'Station'],
    ['modes', 'Modes'],
    ['vocoder', 'Vocoders'],
    ['servers', 'Servers'],
    ['contacts', 'Contacts'],
    ['channels', 'Channels'],
    ['zones', 'Zones']
  ];

  var LABELS = {
    callsign: 'Callsign', tx_timeout: 'Transmit time-out', tx_audio: 'Transmit audio', volume: 'Volume',
    channel: 'Last channel', host: 'Host', port: 'Port', password: 'Password', options: 'Options',
    designator: 'Designator', protocol: 'Protocol', login: 'Login', proxy_host: 'Proxy host',
    proxy_port: 'Proxy port', proxy_password: 'Proxy password', auth: 'Authentication', iax_user: 'IAX user',
    url: 'URL', slot: 'Time slot', contact: 'Contact', dg_id: 'DG-ID', reflector_module: 'Module',
    ur: 'UR (to)', can: 'CAN', frequency: 'Frequency', demod: 'Demodulator', bandwidth: 'Bandwidth',
    span: 'Waterfall span', call: 'Call', number: 'Number', node: 'Node', id: 'Id', name: 'Name',
    server: 'Server', radio_id: 'DMR id', location: 'Location', accept_calls: 'Accept calls',
    message: 'Message', suffix: 'Suffix', directory: 'Public receiver list', module: 'Kind',
    vid: 'USB vendor ID', pid: 'USB product ID', product: 'USB product name', type: 'Connection'
  };
  var UNITS = { tx_timeout: 's', frequency: 'MHz', bandwidth: 'Hz', span: 'Hz' };
  var SECRET = { password: true, proxy_password: true };

  /* each field's help, short; by the field's path where a key means different things */
  var HELP = {
    callsign: 'Your callsign.', tx_timeout: 'Longest transmission.', tx_audio: 'Microphone, or a test tone.',
    volume: '0 to 15. Set by the app.', channel: 'Set by the app.',
    radio_id: 'Your DMR ID.',
message: 'Sent with your calls. Up to 20 characters.', suffix: 'Up to 4 characters.',
    location: 'Shown to other EchoLink users.', accept_calls: 'Let other stations call you.',
    name: 'Shown on the phone.', id: 'Must differ from every other one.', module: 'The kind of server.',
    host: 'Name or IP address.', port: 'Blank: the usual port.', password: 'Kept in the file as plain text.',
    options: 'Login options, e.g. TS2=2350;', designator: 'The reflector\'s name, e.g. XLX123 or M17-XYZ.',
    protocol: 'Blank: chosen from the name.', login: 'Leave blank.', proxy_host: 'Your proxy\'s address.',
    proxy_port: 'Blank: 8100.', proxy_password: 'Blank: PUBLIC.', auth: 'Blank: app login.', iax_user: 'Blank: allstar-public.',
    url: 'The receiver\'s web address.', server: 'Blank: the active server.', slot: 'DMR time slot.',
    contact: 'Who the channel calls.', dg_id: 'Blank: 0.', reflector_module: 'A to Z.', ur: 'Blank: CQCQCQ.', can: 'Blank: 0.',
    frequency: '', demod: '', bandwidth: 'Filter width.', span: 'Waterfall width.',
    type: 'A USB stick, or an AMBEserver.', vid: 'In decimal.', pid: 'In decimal.',
    product: 'Optional: part of the USB name.', call: 'Group or private.', node: 'The node\'s number.'
  };
  var HELP_AT = {
    'modes.echolink.name': 'Your name, sent to other stations.',
    'channel.number': 'Typed on the keypad to choose it.',
    'contact.number': 'Talkgroup or DMR ID.', 'contact.callsign': 'A callsign, or ALL.',
    'contact.host': 'Only for a node not in the directory.', 'contact.port': 'Blank: 4569.'
  };
  function helpFor(path, key, s) {
    var at = path[0] === 'modes' && path[2] === 'channels' ? 'channel.' + key :
      path[0] === 'modes' && path[2] === 'contacts' ? 'contact.' + key : path.join('.');
    if (HELP_AT[at] !== undefined) return HELP_AT[at];
    if (HELP[key] !== undefined) return HELP[key];
    var d = (s && s.description) || '';
    return d.split(/(?<=\.) /)[0];   /* the schema's first sentence */
  }

  function isObj(x) { return x && typeof x === 'object' && !Array.isArray(x); }
  function list(x) { return Array.isArray(x) ? x : []; }
  function same(a, b) { return JSON.stringify(a) === JSON.stringify(b); }

  /* an element: h('div', { class: 'x', onclick: f }, child, 'text', [more]) */
  function h(tag, attrs) {
    var el = doc.createElement(tag);
    Object.keys(attrs || {}).forEach(function (k) {
      var v = attrs[k];
      if (v === null || v === undefined || v === false) return;
      if (k === 'class') el.className = v;
      else if (k === 'text') el.textContent = v;
      else if (k.slice(0, 2) === 'on') el.addEventListener(k.slice(2), v);
      else el.setAttribute(k, v === true ? '' : v);
    });
    (function add(kids) {
      kids.forEach(function (c) {
        if (c === null || c === undefined || c === false) return;
        if (Array.isArray(c)) add(c);
        else el.appendChild(typeof c === 'string' || typeof c === 'number' ? doc.createTextNode(String(c)) : c);
      });
    })(Array.prototype.slice.call(arguments, 2));
    return el;
  }

  /* an object that is made the first time something is written to it */
  function lazy(parent, key) {
    return function (make) {
      if (!isObj(parent[key])) {
        if (!make) return null;
        parent[key] = {};
      }
      return parent[key];
    };
  }

  /* One field: obj (or lazy(...)) [key], at path in the code plug.
   * o: label, kind (text, int, number, select, bool, mhz), options [[value, label]],
   *    none (the label of no value), required, rename (old, new), after (value), help. */
  function field(obj, key, path, o) {
    o = o || {};
    var get = typeof obj === 'function' ? obj : function () { return obj; };
    var s = CPE.schemaAt(path) || {};
    var kind = o.kind || (o.options || s.enum ? 'select' : s.type === 'integer' ? 'int' :
      s.type === 'number' ? 'number' : s.type === 'boolean' ? 'bool' : 'text');
    var holder = get(false);
    var cur = holder ? holder[key] : undefined;
    var input;

    if (kind === 'select' || kind === 'bool') {
      var opts = o.options || (kind === 'bool' ? [[true, 'Yes'], [false, 'No']] :
        s.enum.map(function (v) { return [v, String(v)]; }));
      input = h('select', { class: 'form-select form-select-sm' });
      var none = o.none || (s.default !== undefined ? 'Default (' + (s.default === true ? 'Yes' : s.default === false ? 'No' : s.default) + ')' : '—');
      if (!o.required || cur === undefined) input.appendChild(h('option', { value: '' }, none));
      var found = false;
      opts.forEach(function (p) {
        input.appendChild(h('option', { value: JSON.stringify(p[0]) }, p[1]));
        if (same(p[0], cur)) found = true;
      });
      if (cur !== undefined && !found) input.appendChild(h('option', { value: JSON.stringify(cur) }, JSON.stringify(cur) + ' (not known here)'));
      input.value = cur === undefined ? '' : JSON.stringify(cur);
    } else {
      var ph = o.placeholder;
      if (ph === undefined && s.default !== undefined) ph = kind === 'mhz' ? CPE.mhz(s.default) : String(s.default);
      input = h('input', {
        class: 'form-control form-control-sm',
        type: SECRET[key] ? 'password' : 'text',
        inputmode: kind === 'int' ? 'numeric' : kind === 'number' || kind === 'mhz' ? 'decimal' : null,
        placeholder: ph || null,
        spellcheck: 'false',
        autocomplete: 'off'
      });
      input.value = cur === undefined ? '' :
        kind === 'mhz' && typeof cur === 'number' ? CPE.mhz(cur) :
        typeof cur === 'object' ? JSON.stringify(cur) : String(cur);
      if (SECRET[key]) {
        input.addEventListener('focus', function () { input.type = 'text'; });
        input.addEventListener('blur', function () { input.type = 'password'; });
      }
    }

    function parse() {
      if (input.tagName === 'SELECT') return input.value === '' ? undefined : JSON.parse(input.value);
      var t = input.value;
      if (kind === 'int' || kind === 'number' || kind === 'mhz') {
        t = t.trim();
        if (t === '') return undefined;
        if (kind === 'mhz') { var hz = CPE.hz(t); return hz === undefined ? t : hz; }
        if (kind === 'int' ? /^-?\d+$/.test(t) : /^-?\d+(\.\d+)?$/.test(t)) return Number(t);
        return t;          /* kept as typed: the problems say what is wrong */
      }
      return t === '' ? undefined : t;
    }

    var event = (input.tagName === 'SELECT' || o.rename) ? 'change' : 'input';
    input.addEventListener(event, function () {
      var target = get(true);
      var old = target[key];
      var v = parse();
      CPE.set(target, key, v);
      if (o.rename && old !== v && typeof old === 'string' && typeof v === 'string') o.rename(old, v);
      if (o.after) o.after(v);
      edited(path);
    });

    var help = o.help !== undefined ? o.help : helpFor(path, key, s);
    return h('label', { class: 'field' + (o.wide ? ' wide' : ''), 'data-path': JSON.stringify(path) },
      h('span', { class: 'name' }, o.label || LABELS[key] || key),
      h('span', { class: 'control' }, input, (o.unit || UNITS[key]) ? h('span', { class: 'unit' }, o.unit || UNITS[key]) : null),
      h('span', { class: 'err' }),
      help ? h('span', { class: 'help' }, help) : null);
  }

  /* the keys of obj that the form does not show, so the owner knows they are kept */
  function extras(obj, shown) {
    var keys = Object.keys(isObj(obj) ? obj : {}).filter(function (k) { return shown.indexOf(k) < 0; });
    if (!keys.length) return null;
    return h('p', { class: 'extras' }, 'Also kept: ',
      keys.map(function (k, i) { return [i ? ', ' : '', h('code', null, k)]; }));
  }

  function put(el, child) { if (child) el.appendChild(child); }


  /* a button, as the phone's web setup page has them: primary inverse, danger red type, quiet bare */
  function button(label, f, cls) {
    var c = 'btn btn-sm cbi-button' + (cls ? ' ' + cls : '');
    var has = function (k) { return (' ' + (cls || '') + ' ').indexOf(' ' + k + ' ') >= 0; };
    if (/^Add\b/.test(label) && !has('quiet')) c += ' cbi-button-add';
    else if (has('primary')) c += ' cbi-button-apply';
    if (has('danger')) c += ' cbi-button-remove';
    if (has('quiet')) c += ' cbi-button-link';
    return h('button', { type: 'button', class: c, onclick: f }, label);
  }

  /* a form in a window over the page, as LuCI edits a section: Dismiss (or Escape) closes it */
  function modal(el, close, wide) {
    el.classList.add('cbi-modal');
    if (wide) el.classList.add('wide');
    var actions = el.querySelector(':scope > .modal-actions');
    if (!actions) { actions = h('p', { class: 'modal-actions' }); el.appendChild(actions); }
    if (!actions.querySelector('.done')) actions.appendChild(button('Dismiss', function () { close(); render(); }, 'dismiss'));
    state.closeModal = close;
    return h('div', { class: 'cbi-modal-wrap' }, el);
  }

  /* ---- the code plug as a whole ---- */

  function load(cp, name) {
    state.cp = cp;
    state.view = 'station';
    state.dirty = false;
    state.server = -1;
    state.picker = null;
    state.usbOther = false;
    state.codecModule = {};
    state.dirCustom = false;
    state.proxyCustom = null;
    state.channel = null;
    state.zone = null;
    doc.getElementById('filename').textContent = name;
    state.json = null;
    state.showCodecs = false;
    /* what was opened is the saved state; the ids given below are an edit, to undo */
    state.saved = CPE.serialise(cp);
    state.hist = [state.saved];
    state.hpos = 0;
    state.hlast = null;
    var fixed = CPE.repairIds(cp);
    state.problemsPopup = CPE.problems(cp).length ? { save: false } : null;
    render();
    if (fixed) { edited(); status(fixed + ' record' + (fixed === 1 ? '' : 's') + ' given an id of its own'); }
  }

  /* after every edit: a step to undo (typing in one field is one step), then the marks */
  function edited(path) {
    var t = CPE.serialise(state.cp), key = path ? JSON.stringify(path) : null, now = Date.now();
    if (t !== state.hist[state.hpos]) {
      var same = key && state.hlast && state.hlast.key === key && now - state.hlast.at < 2000 && state.hpos > 0;
      if (same) state.hist[state.hpos] = t;
      else {
        state.hist = state.hist.slice(0, state.hpos + 1);
        state.hist.push(t);
        if (state.hist.length > 200) state.hist.shift();
        state.hpos = state.hist.length - 1;
      }
    }
    state.hlast = key ? { key: key, at: now } : null;
    state.dirty = t !== state.saved;
    refresh();
  }

  function undoRedo(step) {
    var to = state.hpos + step;
    if (!state.cp || to < 0 || to >= state.hist.length) return;
    state.hpos = to;
    state.hlast = null;
    state.cp = JSON.parse(state.hist[to]);
    state.dirty = state.hist[to] !== state.saved;
    status(step < 0 ? 'Undone' : 'Redone');
    render();
  }

  function confirmDiscard() {
    return !state.dirty || root.confirm('Discard unsaved changes?');
  }

  /* on the phone, a code plug from anywhere else is not saved until Save puts it there */
  function notOnPhone() {
    if (!state.phone) return;
    state.saved = null;
    state.dirty = true;
    doc.getElementById('filename').textContent += ', not on the phone yet';
    refresh();
  }

  function fileNew() {
    if (!confirmDiscard()) return;
    state.storage.reset();
    load(CPE.blank(), 'codeplug.json (new)');
    notOnPhone();
  }

  function fileExample() {
    if (!confirmDiscard()) return;
    state.storage.reset();
    load(CPE.parse(CPE.exampleText), 'example.json');
    notOnPhone();
  }

  function fileOpen(first) {
    if (first !== true && !confirmDiscard()) return;
    state.storage.open().then(function (f) {
      if (!f) return;
      var cp;
      try { cp = CPE.parse(f.text); } catch (e) { root.alert(f.name + ' cannot be opened: ' + e.message); return; }
      state.phoneMissing = false;
      load(cp, f.name);
    }, function (e) {
      if (e.missing) { state.phoneMissing = true; doc.getElementById('filename').textContent = 'none on the phone'; render(); return; }
      root.alert('Could not open ' + (state.phone ? 'the phone\'s code plug: ' : 'the file: ') + e.message);
    });
  }

  /* on the phone: a file from the computer, to save to the phone */
  function fileImport() {
    if (!confirmDiscard()) return;
    state.file.open().then(function (f) {
      if (!f) return;
      var cp;
      try { cp = CPE.parse(f.text); } catch (e) { root.alert(f.name + ' cannot be opened: ' + e.message); return; }
      load(cp, f.name);
      notOnPhone();
    }, function (e) { root.alert('Could not open the file: ' + e.message); });
  }

  function fileSave(as, anyway) {
    /* problems first, in a window: Save anyway, or Cancel and put them right */
    if (state.problems.length && !anyway) { state.problemsPopup = { save: true, as: as }; render(); return; }
    /* on the phone, Download keeps a copy on the computer: what is on the phone is unchanged */
    if (state.phone && as) {
      state.file.save(CPE.serialise(state.cp), true).then(function (name) {
        if (name) status('Downloaded as ' + name);
      }, function (e) { root.alert('Could not download: ' + e.message); });
      return;
    }
    state.storage.save(CPE.serialise(state.cp), as).then(function (name) {
      if (!name) return;
      state.saved = CPE.serialise(state.cp);
      state.dirty = false;
      doc.getElementById('filename').textContent = name;
      refresh();
      status(state.storage.writesBack() ? 'Saved to ' + name : 'Downloaded as ' + name);
    }, function (e) { root.alert('Could not save: ' + e.message); });
  }

  function status(text) {
    var s = doc.getElementById('status');
    s.textContent = text;
    clearTimeout(status.t);
    status.t = setTimeout(function () { s.textContent = ''; }, 4000);
  }

  /* ---- problems ---- */

  /* the view (and selection) a path belongs to */
  function placeOf(path) {
    var cp = state.cp;
    if (path[0] === 'settings' && path[1] === 'codecs') return { view: 'vocoder' };
    if (path[0] === 'zones' && typeof path[1] === 'number') return { view: 'zones', zone: path[1] };
    if (path[0] === 'zones' || (path[0] === 'settings' && path[1] === 'zone')) return { view: 'zones' };
    if (path[0] === 'servers' && typeof path[1] === 'number') return { view: 'servers', server: path[1] };
    if (path[0] === 'modes' && path[2] === 'channels' && typeof path[3] === 'number') return { view: 'channels', channel: { mode: path[1], index: path[3] } };
    if (path[0] === 'modes' && path[2] === 'contacts') return { view: 'contacts', contactMode: path[1] };
    if (path[0] === 'devices' && typeof path[1] === 'number') {
      var d = list(cp.devices)[path[1]];
      return { view: isObj(d) && d.module === 'ambe' ? 'vocoder' : 'modes' };
    }
    if (path[0] === 'servers' || path[0] === 'devices') return { view: path[0] === 'servers' ? 'servers' : 'modes' };
    if (path[0] === 'modes') return { view: 'modes' };
    return { view: 'station' };
  }

  function where(path) {
    var cp = state.cp;
    var p = path, out = [];
    if (p[0] === 'modes' && (p[2] === 'channels' || p[2] === 'contacts') && typeof p[3] === 'number') {
      var m = CPE.mode(p[1]);
      var rec = list(isObj(cp.modes[p[1]]) ? cp.modes[p[1]][p[2]] : null)[p[3]];
      out.push((m ? m.label : p[1]) + (p[2] === 'channels' ? ' channel ' : ' contact ') +
        (isObj(rec) ? (p[2] === 'channels' ? (rec.number || '') + ' ' + (rec.name || rec.id || '') : (rec.name || rec.id || p[3])) : p[3]));
      p = p.slice(4);
    } else if (p[0] === 'servers' && typeof p[1] === 'number') {
      var s = list(cp.servers)[p[1]];
      out.push('Server ' + (isObj(s) ? (s.name || s.id) : p[1]));
      p = p.slice(2);
    } else if (p[0] === 'zones' && typeof p[1] === 'number') {
      var z = list(cp.zones)[p[1]];
      out.push('Zone ' + (isObj(z) ? (z.name || z.id) : p[1]));
      p = p.slice(p[2] === 'channels' ? 4 : 2);
    } else if (p[0] === 'devices' && typeof p[1] === 'number') {
      var d = list(cp.devices)[p[1]];
      out.push('Device ' + (isObj(d) ? (d.name || d.id) : p[1]));
      p = p.slice(2);
    }
    if (p.length) out.push(p.map(function (x) { return LABELS[x] || x; }).join(' › '));
    return out.join(': ') || 'The file';
  }

  function go(path) {
    var place = placeOf(path);
    Object.keys(place).forEach(function (k) { state[k] = place[k]; });
    render();
    for (var n = path.length; n > 0; n--) {
      var el = doc.querySelector('#main [data-path="' + CSS.escape(JSON.stringify(path.slice(0, n))) + '"]');
      if (el) {
        el.scrollIntoView({ block: 'center' });
        var input = el.querySelector('input, select, button');
        if (input) input.focus();
        break;
      }
    }
  }

  /* after every edit: the problems, their marks, the counts and what the view shows beside the fields */
  function refresh() {
    state.problems = CPE.problems(state.cp);
    if (state.after) state.after();
    var main = doc.getElementById('main');
    var els = {};
    main.querySelectorAll('[data-path]').forEach(function (el) {
      el.classList.remove('bad');
      var err = el.querySelector(':scope > .err');
      if (err) err.textContent = '';
      (els[el.getAttribute('data-path')] = els[el.getAttribute('data-path')] || []).push(el);
    });
    var counts = {};
    state.problems.forEach(function (pr) {
      var v = placeOf(pr.path).view;
      counts[v] = (counts[v] || 0) + 1;
      var told = false;
      for (var n = pr.path.length; n > 0; n--) {
        (els[JSON.stringify(pr.path.slice(0, n))] || []).forEach(function (el) {
          el.classList.add('bad');
          var err = el.querySelector(':scope > .err');
          if (err && !told) { err.textContent += (err.textContent ? '; ' : '') + (n < pr.path.length ? where(pr.path.slice(n)) + ' ' : '') + pr.message; told = true; }
        });
      }
    });
    doc.getElementById('undo').disabled = !(state.hpos > 0);
    doc.getElementById('redo').disabled = !(state.hist && state.hpos < state.hist.length - 1);
    var probs = doc.getElementById('probs'), n = state.problems.length;
    probs.hidden = !state.cp || !n;
    probs.textContent = n + ' problem' + (n === 1 ? '' : 's');
    VIEWS.forEach(function (v) {
      var b = doc.querySelector('#nav [data-view="' + v[0] + '"] .count');
      if (b) { b.textContent = counts[v[0]] ? counts[v[0]] : ''; b.classList.toggle('none', !counts[v[0]]); }
    });
    doc.getElementById('dirty').classList.toggle('on', state.dirty);
    doc.title = (state.dirty ? '● ' : '') + doc.getElementById('filename').textContent + ' · RadioHead code plug editor';
  }

  /* ---- views ---- */

  function render() {
    var main = doc.getElementById('main');
    main.textContent = '';
    state.after = null;
    doc.querySelectorAll('#nav [data-view]').forEach(function (b) {
      b.classList.toggle('on', b.getAttribute('data-view') === state.view);
    });
    /* the menu and Save only once there is a code plug: before that they would do nothing */
    doc.getElementById('nav').hidden = !state.cp;
    ['save', 'saveas', 'undo', 'redo', 'json'].forEach(function (id) { doc.getElementById(id).hidden = !state.cp; });
    if (!state.cp) { main.appendChild(viewWelcome()); return; }
    state.closeModal = null;
    main.appendChild(VIEW_FN[state.view]());
    if (state.json) main.appendChild(jsonPopup());
    if (state.problemsPopup) {
      state.problems = CPE.problems(state.cp);
      var old = main.querySelector('.cbi-modal-wrap');
      if (old) old.remove();   /* over any other window */
      main.appendChild(problemsPopup());
    }
    doc.body.classList.toggle('modal-open', !!main.querySelector('.cbi-modal-wrap'));
    refresh();
  }

  function viewWelcome() {
    return h('section', { class: 'welcome' },
      h('h2', null, 'RadioHead App Code Plug Editor'),
      h('p', null, !state.phone ? 'Edit the RadioHead app\'s Code Plug. To get started, create a new code plug or load an example.' :
        state.phoneMissing ? 'The phone has no code plug yet. Create a new one, load the example or open a file, then Save to phone.' :
          'Opening the phone\'s code plug.'));
  }

  function viewStation() {
    var cp = state.cp;
    var out = h('section', null, h('h2', null, 'Station'));
    var st = lazy(cp, 'station'), se = lazy(cp, 'settings');
    out.appendChild(h('div', { class: 'card' },
      h('div', { class: 'grid' },
        field(st, 'callsign', ['station', 'callsign']),
        field(se, 'tx_timeout', ['settings', 'tx_timeout']),
        field(se, 'tx_audio', ['settings', 'tx_audio'], { options: [['mic', 'Microphone'], ['tone', 'Test tone']] })),
      extras(cp.station, ['callsign']), extras(cp.settings, ['tx_timeout', 'tx_audio', 'volume', 'channel', 'zone', 'codecs'])));
    return out;
  }

  /* each mode's section: its own settings, or Add to use it */
  function viewModes() {
    var cp = state.cp;
    var out = h('section', null, h('h2', null, 'Modes'),
      h('p', { class: 'lead' }, 'Each mode\'s own settings. Add a mode to use it.'));
    CPE.MODES.forEach(function (m) {
      var sec = CPE.section(cp, m.id, false);
      var card = h('div', { class: 'card mode' }, h('h3', null, m.label));
      out.appendChild(card);
      if (!sec) {
        card.appendChild(h('p', { class: 'muted' }, 'Not in this code plug. ',
          button('Add ' + m.label, function () { CPE.section(cp, m.id, true); edited(); render(); })));
        return;
      }
      if (CPE.newer(cp, m.id)) {
        card.appendChild(h('p', { class: 'muted' }, 'Made by a newer app: kept as it is.'));
        return;
      }
      var grid = h('div', { class: 'grid' });
      m.section.forEach(function (k) {
        if (k === 'directory') { directoryChoice(sec, m.id).forEach(function (el) { grid.appendChild(el); }); return; }
        grid.appendChild(field(sec, k, ['modes', m.id, k], k === 'accept_calls' ? { kind: 'bool' } : null));
      });
      /* the last channel, the volume and each mode's server in use are the app's to remember:
       * kept in the file, not shown */
      card.appendChild(grid);
      var n = list(sec.channels).length;
      card.appendChild(h('p', { class: 'muted' }, n + ' channel' + (n === 1 ? '' : 's') +
        (m.contacts ? ', ' + list(sec.contacts).length + ' contacts' : '') + '. ',
        button('Remove ' + m.label, function () {
          if (n && !root.confirm('Remove ' + m.label + ' and its ' + n + ' channels?')) return;
          list(sec.channels).forEach(function (ch) {
            if (isObj(cp.settings) && isObj(ch) && cp.settings.channel === ch.id) delete cp.settings.channel;
          });
          delete cp.modes[m.id];
          edited(); render();
        }, 'quiet')));
      put(card, extras(sec, ['version', 'channels', 'contacts'].concat(m.section)));
    });
    Object.keys(isObj(cp.modes) ? cp.modes : {}).forEach(function (k) {
      if (!CPE.mode(k)) out.appendChild(h('div', { class: 'card mode' }, h('h3', null, k),
        h('p', { class: 'muted' }, 'Unknown mode: kept as it is.')));
    });
    return out;
  }

  function viewVocoder() {
    var cp = state.cp;
    var out = h('section', null, h('h2', null, 'Vocoders'),
      h('p', { class: 'lead' }, 'Vocoders translate the digital audio found on the networks into a format the phone can play, and vice versa.'));
    var v = CPE.vocoder(cp, false);
    if (!v) {
      out.appendChild(h('div', { class: 'card' }, h('h3', null, 'AMBE hardware'),
        h('p', null, 'None. ', button('Add AMBE hardware', function () { CPE.vocoder(cp, true); edited(); render(); }))));
      out.appendChild(codecsCard());
      return out;
    }
    var i = cp.devices.indexOf(v);
    var base = ['devices', i];
    var conn = lazy(v, 'connection');
    var type = (conn(false) || {}).type || 'usb';
    var grid = h('div', { class: 'grid' },
      field(v, 'name', base.concat('name')),
      field(conn, 'type', base.concat('connection', 'type'), {
        required: true,
        options: [['usb', 'USB stick'], ['udp', 'AMBEserver (UDP)']],
        after: function (t) {
          var c = conn(true);
          if (t === 'usb') { delete c.host; delete c.port; if (c.vid === undefined) { c.vid = 1027; c.pid = 24597; } }
          else { delete c.vid; delete c.pid; delete c.product; if (c.host === undefined) c.host = ''; }
          setTimeout(render);
        }
      }));
    if (type === 'usb') {
      /* every AMBE stick the app knows is FTDI's 0403:6015: the USB ids only for another */
      var c0 = conn(false) || {};
      var known = c0.vid === 1027 && c0.pid === 24597 && !c0.product;
      var stick = h('select', { class: 'form-select form-select-sm' },
        h('option', { value: 'ftdi' }, 'DVstick 30, DVstick 33 or ThumbDV'), h('option', { value: 'other' }, 'Other'));
      stick.value = known && !state.usbOther ? 'ftdi' : 'other';
      stick.addEventListener('change', function () {
        var c = conn(true);
        state.usbOther = stick.value === 'other';
        if (!state.usbOther) { c.vid = 1027; c.pid = 24597; delete c.product; edited(); }
        render();
      });
      grid.appendChild(h('label', { class: 'field', 'data-path': JSON.stringify(base.concat('connection', 'stick')) },
        h('span', { class: 'name' }, 'USB stick'), h('span', { class: 'control' }, stick), h('span', { class: 'err' })));
      if (stick.value === 'other') {
        grid.appendChild(field(conn, 'vid', base.concat('connection', 'vid')));
        grid.appendChild(field(conn, 'pid', base.concat('connection', 'pid')));
        grid.appendChild(field(conn, 'product', base.concat('connection', 'product')));
      }
    } else {
      grid.appendChild(field(conn, 'host', base.concat('connection', 'host')));
      grid.appendChild(field(conn, 'port', base.concat('connection', 'port')));
    }
    out.appendChild(h('div', { class: 'card', 'data-path': JSON.stringify(base) }, h('h3', null, 'AMBE hardware'), grid,
      extras(v, ['id', 'name', 'module', 'connection']), extras(conn(false), ['type', 'vid', 'pid', 'product', 'host', 'port'])));
    out.appendChild(codecsCard());
    return out;
  }

  /* settings.codecs, under Advanced unless something is chosen: almost everyone wants Auto */
  function codecsCard() {
    var se = state.cp.settings, set = isObj(se) && isObj(se.codecs) && Object.keys(se.codecs).length;
    if (!set && !state.showCodecs)
      return h('p', null, button('Advanced: which vocoder each mode uses', function () { state.showCodecs = true; render(); }, 'quiet advanced'));
    return codecsChoice();
  }

  /* the SDR's public receiver list: Auto (missing: the list the app ships with), None (empty), or a URL */
  function directoryChoice(sec, mode) {
    var path = ['modes', mode, 'directory'], cur = sec.directory;
    var use = cur === undefined ? (state.dirCustom ? 'custom' : 'auto') : cur === '' ? 'none' : 'custom';
    var sel = h('select', { class: 'form-select form-select-sm' }, h('option', { value: 'auto' }, 'Auto'),
      h('option', { value: 'none' }, 'None'), h('option', { value: 'custom' }, 'Custom'));
    sel.value = use;
    sel.addEventListener('change', function () {
      state.dirCustom = sel.value === 'custom';
      if (sel.value === 'auto') delete sec.directory;
      else if (sel.value === 'none') sec.directory = '';
      else if (sec.directory === '') delete sec.directory;
      edited(path); render();
    });
    var out = [h('label', { class: 'field', 'data-path': JSON.stringify(path.concat('use')) },
      h('span', { class: 'name' }, LABELS.directory), h('span', { class: 'control' }, sel), h('span', { class: 'err' }),
      h('span', { class: 'help' }, use === 'auto' ? 'The list RadioHead comes with.' : use === 'none' ? 'Only the code plug\'s own receivers.' : ''))];
    if (use === 'custom') out.push(field(sec, 'directory', path, { label: 'List URL', placeholder: 'https://', help: '' }));
    return out;
  }

  /* EchoLink's proxy: Automatic (no proxy_host: a public one the app chooses), None (empty: direct), or your own */
  function proxyChoice(s, i) {
    var base = ['servers', i];
    var use = s.proxy_host === undefined ? (state.proxyCustom === i ? 'own' : 'auto') : s.proxy_host === '' ? 'none' : 'own';
    var sel = h('select', { class: 'form-select form-select-sm' }, h('option', { value: 'auto' }, 'Automatic'),
      h('option', { value: 'none' }, 'None'), h('option', { value: 'own' }, 'Your own'));
    sel.value = use;
    sel.addEventListener('change', function () {
      state.proxyCustom = sel.value === 'own' ? i : null;
      if (sel.value !== 'own' || s.proxy_host === '') { delete s.proxy_host; delete s.proxy_port; delete s.proxy_password; }
      if (sel.value === 'none') s.proxy_host = '';
      edited(base.concat('proxy_host')); render();
    });
    var out = [h('label', { class: 'field', 'data-path': JSON.stringify(base.concat('proxy')) },
      h('span', { class: 'name' }, 'Proxy'), h('span', { class: 'control' }, sel), h('span', { class: 'err' }),
      h('span', { class: 'help' }, use === 'auto' ? 'A public EchoLink proxy near you, chosen by the phone.' :
        use === 'none' ? 'Direct: UDP ports 5198 and 5199 must reach the phone.' : ''))];
    if (use === 'own') ['proxy_host', 'proxy_port', 'proxy_password'].forEach(function (k) { out.push(field(s, k, base.concat(k))); });
    return out;
  }

  /* settings.codecs: which vocoder each codec uses */
  function codecsChoice() {
    var cp = state.cp;
    var codecs = function (make) {
      var se = lazy(cp, 'settings')(make);
      return se ? lazy(se, 'codecs')(make) : null;
    };
    var grid = h('div', { class: 'grid' });
    [['dmr-ambe', 'DMR and YSF', true], ['dstar-ambe', 'D-STAR', true], ['codec2-3200', 'M17', false]].forEach(function (c) {
      var key = c[0], cur = (codecs(false) || {})[key];
      var use = cur === undefined || cur === 'auto' ? (state.codecModule[key] ? 'module' : 'auto') : cur === 'device' && c[2] ? 'device' : 'module';
      var sel = h('select', { class: 'form-select form-select-sm' }, h('option', { value: 'auto' }, 'Auto'),
        c[2] ? h('option', { value: 'device' }, 'AMBE hardware') : null, h('option', { value: 'module' }, 'A module'));
      sel.value = use;
      sel.addEventListener('change', function () {
        var holder = codecs(true);
        state.codecModule[key] = sel.value === 'module';
        if (sel.value === 'auto') delete holder[key];
        else if (sel.value === 'device') holder[key] = 'device';
        else if (holder[key] === 'device' || holder[key] === 'auto') delete holder[key];
        if (!Object.keys(holder).length) delete cp.settings.codecs;   /* all auto: nothing to say */
        edited(); render();
      });
      grid.appendChild(h('label', { class: 'field', 'data-path': JSON.stringify(['settings', 'codecs', key, 'use']) },
        h('span', { class: 'name' }, c[1]), h('span', { class: 'control' }, sel), h('span', { class: 'err' }),
        h('span', { class: 'help' }, use === 'auto' ? (c[2] ? 'The hardware if there is one, else a module.' : 'Any Codec2 module.') : '')));
      if (use === 'module') grid.appendChild(field(codecs, key, ['settings', 'codecs', key], { label: 'Module ID', placeholder: c[2] ? 'The module\'s ID' : 'e.g. radiohead.codec2', help: '' }));
    });
    return h('div', { class: 'card', 'data-path': JSON.stringify(['settings', 'codecs']) }, h('h3', null, 'Which to use'), grid,
      extras(codecs(false), ['dmr-ambe', 'dstar-ambe', 'codec2-3200']));
  }

  function viewServers() {
    var cp = state.cp;
    var servers = list(cp.servers);
    if (state.server >= servers.length) state.server = servers.length - 1;
    var add = h('select', { class: 'form-select form-select-sm' }, CPE.SERVERS.map(function (k) { return h('option', { value: k.module }, k.label); }));
    var table = h('table', { class: 'list table table-striped table-hover' });
    function rows() {
      table.textContent = '';
      table.appendChild(h('tr', null, h('th', null, 'Name'), h('th', { class: 'opt' }, 'Kind'), h('th', { class: 'opt-s' }, 'Address'), h('th', { class: 'num opt' }, 'Used by'), h('th')));
      servers.forEach(function (s, i) {
        if (!isObj(s)) return;
        var kind = CPE.serverKind(s.module);
        table.appendChild(h('tr', { class: i === state.server ? 'sel' : null, 'data-path': JSON.stringify(['servers', i]), onclick: function () { state.server = i; state.picker = null; render(); } },
          h('td', null, s.name || s.id || '?'), h('td', { class: 'opt' }, kind ? kind.label : s.module || '?'),
          h('td', { class: 'mono opt-s' }, s.url || ((s.host || '') + (s.port ? ':' + s.port : ''))),
          h('td', { class: 'num opt' }, String(CPE.serverUsers(cp, s.id).filter(function (u) { return !/^device /.test(u); }).length)),
          h('td', { class: 'num' }, button('Edit', null))));
      });
    }
    rows();
    var out = h('section', null, h('h2', null, 'Servers'),
      h('p', { class: 'lead' }, 'What your channels connect to.'),
      h('div', { class: 'split' },
        h('div', { class: 'side' }, h('p', { class: 'add' }, add, button('Add server', function () {
          /* from the public list where there is one, with Custom server there; else a blank one */
          var k = CPE.HOSTLISTS.filter(function (l) { return l.module === add.value; })[0];
          if (k) { state.picker = { mode: k.mode, network: '', text: '' }; render(); return; }
          state.server = CPE.addServer(cp, add.value); state.picker = null; edited(); render();
        })), table),
        state.picker ? modal(picker(rows), function () { state.picker = null; }, true) :
          isObj(servers[state.server]) ? modal(formServer(servers[state.server], state.server), function () { state.server = -1; }) : null));
    state.after = rows;
    return out;
  }

  /* Add from a public list: dv-lists' hosts for a mode, narrowed by network and words */
  var PICKS_SHOWN = 100;
  function picker(serverRows) {
    var cp = state.cp, pk = state.picker;
    var entries = null;
    var mode = h('select', { class: 'form-select form-select-sm', 'aria-label': 'List' }, CPE.HOSTLISTS.map(function (l) { return h('option', { value: l.mode }, l.label); }));
    mode.value = pk.mode;
    mode.addEventListener('change', function () { state.picker = { mode: mode.value, network: '', text: search.value }; render(); });
    var network = h('select', { class: 'form-select form-select-sm', 'aria-label': 'Network', disabled: true }, h('option', { value: '' }, 'Every network'));
    network.addEventListener('change', function () { pk.network = network.value; rows(); });
    var search = h('input', { class: 'form-control form-control-sm', type: 'search', placeholder: 'Search', 'aria-label': 'Search', spellcheck: 'false', autocomplete: 'off' });
    search.value = pk.text;
    search.addEventListener('input', function () { pk.text = search.value; rows(); });
    var info = h('p', { class: 'muted small' }, 'Loading the list…');
    var table = h('table', { class: 'list picks table table-striped table-hover' });
    var more = h('p', { class: 'muted small' });

    function add(e) {
      var i = CPE.addListedServer(cp, e);
      edited();
      if (CPE.ownPassword(e.network)) {
        /* nothing works until the station's own password is in: go to it */
        state.picker = null;
        state.server = i;
        state.notice = { index: i, text: e.network + ' needs your own hotspot password.' };
        render();
        return;
      }
      status('Added ' + e.name);
      if (serverRows) serverRows();
      rows();
    }
    function rows() {
      table.textContent = '';
      more.textContent = '';
      if (!entries) return;
      var found = CPE.hostMatches(entries, pk.network, pk.text);
      table.appendChild(h('tr', null, h('th', null, 'Name'), h('th', null, mode.value === 'dstar' ? 'Protocol' : mode.value === 'ysf' ? 'Description' : mode.value === 'dmr' ? 'Network' : ''),
        h('th', null, 'Address'), h('th', null, '')));
      found.slice(0, PICKS_SHOWN).forEach(function (e) {
        var added = CPE.hostAdded(cp, e);
        table.appendChild(h('tr', null, h('td', null, e.name), h('td', null, e.detail),
          h('td', { class: 'mono' }, e.server.host + (e.server.port ? ':' + e.server.port : '')),
          h('td', { class: 'num' }, added ? h('span', { class: 'muted small' }, 'Added') : button('Add', function () { add(e); }))));
      });
      if (!found.length) more.textContent = 'Nothing matches.';
      else if (found.length > PICKS_SHOWN) more.textContent = PICKS_SHOWN + ' of ' + found.length + ' shown. Search to narrow it down.';
      else more.textContent = found.length + ' shown.';
    }

    CPE.fetchHosts(pk.mode).then(function (r) {
      if (state.picker !== pk) return;   /* closed, or another list chosen, while it came */
      entries = r.entries;
      var nets = CPE.hostNetworks(entries);
      nets.forEach(function (n) { network.appendChild(h('option', { value: n }, n)); });
      network.disabled = nets.length < 2;
      network.value = pk.network;
      var when = r.generated ? ' Updated ' + r.generated.slice(0, 10) + '.' : '';
      info.textContent = entries.length + ' servers, from Pi-Star\'s lists.' + when +
        (pk.mode === 'dstar' ? ' DPlus isn\'t supported, so it\'s left out.' : '');
      rows();
    }, function (e) {
      if (state.picker !== pk) return;
      info.textContent = 'The list could not be loaded (' + e.message + '). Add servers by hand instead.';
    });

    return h('div', { class: 'form card picker' },
      h('h3', null, 'Add a server'),
      h('div', { class: 'picker-filters' }, mode, network, search),
      info, h('div', { class: 'picks-wrap' }, table), more,
      h('p', { class: 'modal-actions' }, h('span', { class: 'left' }, button('Custom server', function () {
        state.picker = null;
        state.server = CPE.addServer(cp, CPE.hostList(pk.mode).module);
        edited(); render();
      }, 'custom')), button('Done', function () { state.picker = null; render(); }, 'done primary')));
  }

  function formServer(s, i) {
    var cp = state.cp;
    if (!isObj(s)) return h('div', { class: 'form' }, h('p', { class: 'muted' }, 'No server chosen.'));
    var base = ['servers', i];
    var kind = CPE.serverKind(s.module);
    var grid = h('div', { class: 'grid' },
      field(s, 'name', base.concat('name')),
      field(s, 'module', base.concat('module'), {
        required: true,
        options: CPE.SERVERS.map(function (k) { return [k.module, k.label]; }),
        after: function () { setTimeout(render); }
      }));
    var shown = ['id', 'name', 'module'];
    (kind ? kind.fields : []).forEach(function (k) {
      shown.push(k);
      if (k === 'proxy_port' || k === 'proxy_password') return;   /* with the proxy's host, below */
      if (k === 'proxy_host') { proxyChoice(s, i).forEach(function (el) { grid.appendChild(el); }); return; }
      grid.appendChild(field(s, k, base.concat(k)));
    });
    var users = CPE.serverUsers(cp, s.id).filter(function (u) { return !/^device /.test(u); });   /* channels: a mode's server in use is the app's */
    var notice = state.notice && state.notice.index === i ? state.notice.text : null;
    state.notice = null;
    return h('div', { class: 'form card' }, h('h3', null, s.name || s.id || 'Server'),
      notice ? h('p', { class: 'notice' }, notice) : null, grid,
      extras(s, shown),
      h('p', { class: 'muted' }, users.length ? 'Used by ' + users.join(', ') + '.' : 'Not used.'),
      h('p', { class: 'modal-actions' }, h('span', { class: 'left' }, button('Remove server', function () {
        if (users.length && !root.confirm('Remove ' + (s.name || s.id) + '? It is in use.')) return;
        CPE.removeServer(cp, i); state.server = -1; edited(); render();
      }, 'danger'))));
  }

  function viewChannels() {
    var cp = state.cp;
    var all = CPE.channels(cp);
    var sel = state.channel;
    var cur = sel && isObj(cp.modes) && isObj(cp.modes[sel.mode]) && list(cp.modes[sel.mode].channels)[sel.index];
    if (!isObj(cur)) { cur = null; state.channel = null; }
    var table = h('table', { class: 'list table table-striped table-hover' });
    /* which to show (a mode, or all), and in what order (a column, either way) */
    var sort = state.chSort || (state.chSort = { key: 'number', dir: 1 });
    function serverName(c) {
      var srv = list(cp.servers).filter(function (s) { return isObj(s) && s.id === c.ch.server; })[0];
      return srv ? String(srv.name || srv.id) : (c.ch.server ? '? ' + c.ch.server : '');
    }
    var KEYS = {
      number: function (c) { return typeof c.ch.number === 'number' ? c.ch.number : 1e9; },
      name: function (c) { return String(c.ch.name || c.ch.id || ''); },
      mode: function (c) { var m = CPE.mode(c.mode); return m ? m.label : c.mode; },
      server: serverName,
      to: function (c) { return c.known ? CPE.describe(cp, c.mode, c.ch)[0] : ''; }
    };
    function head(key, label, cls) {
      var on = sort.key === key;
      return h('th', { class: 'sortable' + (cls ? ' ' + cls : '') + (on ? ' on' : ''), 'data-sort': key, onclick: function () {
        if (sort.key === key) sort.dir = -sort.dir; else { sort.key = key; sort.dir = 1; }
        rows();
      } }, label, on ? (sort.dir > 0 ? ' ▲' : ' ▼') : '');
    }
    function rows() {
      table.textContent = '';
      table.appendChild(h('tr', null, head('number', 'No.', 'num'), head('name', 'Name'), head('mode', 'Mode', 'opt'), head('server', 'Server', 'opt'),
        head('to', 'To'), h('th', { class: 'opt' }, 'Detail'), h('th')));
      var shown = CPE.channels(cp).filter(function (c) { return !state.chMode || c.mode === state.chMode; });
      shown.sort(function (a, b) {
        var x = KEYS[sort.key](a), y = KEYS[sort.key](b);
        var d = typeof x === 'number' && typeof y === 'number' ? x - y : String(x).localeCompare(String(y), 'en', { numeric: true, sensitivity: 'base' });
        return (d || KEYS.number(a) - KEYS.number(b)) * sort.dir;
      });
      shown.forEach(function (c) {
        var m = CPE.mode(c.mode);
        var on = sel && sel.mode === c.mode && sel.index === c.index;
        table.appendChild(h('tr', {
          class: (on ? 'sel' : '') + (c.known ? '' : ' kept'),
          'data-path': JSON.stringify(['modes', c.mode, 'channels', c.index]),
          onclick: function () { state.channel = { mode: c.mode, index: c.index }; render(); }
        },
          h('td', { class: 'num' }, String(c.ch.number === undefined ? '?' : c.ch.number)),
          h('td', null, c.ch.name || c.ch.id || '?'),
          h('td', { class: 'opt' }, m ? m.label : c.mode),
          h('td', { class: 'opt' }, serverName(c)),
          c.known ? h('td', null, CPE.describe(cp, c.mode, c.ch)[0]) : h('td', { class: 'muted' }, 'Kept as it is'),
          h('td', { class: 'muted opt' }, c.known ? CPE.describe(cp, c.mode, c.ch)[1] : ''),
          h('td', { class: 'num' }, button('Edit', null))));
      });
    }
    rows();
    var add = h('select', { class: 'form-select form-select-sm' }, CPE.MODES.filter(function (m) { return !CPE.newer(cp, m.id); })
      .map(function (m) { return h('option', { value: m.id }, m.label); }));
    if (sel) add.value = sel.mode; else if (state.chMode && CPE.mode(state.chMode)) add.value = state.chMode;
    var present = CPE.MODES.filter(function (m) { return all.some(function (c) { return c.mode === m.id; }); });
    var show = h('select', { class: 'form-select form-select-sm show-mode', 'aria-label': 'Show' },
      h('option', { value: '' }, 'All modes'), present.map(function (m) { return h('option', { value: m.id }, m.label); }));
    show.value = state.chMode || '';
    show.addEventListener('change', function () { state.chMode = show.value; render(); });
    var out = h('section', null, h('h2', null, 'Channels'),
      h('p', { class: 'lead' }, all.length + ' of up to 100.'),
      h('div', { class: 'split' },
        h('div', { class: 'side' }, h('p', { class: 'add' }, add, button('Add channel', function () {
          var c = CPE.addChannel(cp, add.value);
          state.channel = { mode: c.mode, index: c.index };
          edited(); render();
        }), h('span', { class: 'show' }, 'Show', show)), table),
        cur ? modal(formChannel(sel.mode, sel.index, cur), function () { state.channel = null; }) : null));
    state.after = rows;
    return out;
  }

  function formChannel(mode, i, ch) {
    var cp = state.cp;
    var m = CPE.mode(mode);
    var base = ['modes', mode, 'channels', i];
    var card = h('div', { class: 'form card' }, h('h3', null, (m ? m.label : mode) + ' channel'));
    if (!m || CPE.newer(cp, mode) || ch.rf) {
      card.appendChild(h('p', { class: 'muted' }, ch.rf ? 'Over-the-air channel: kept as it is.' : 'Unknown kind of channel: kept as it is.'));
      card.appendChild(h('pre', null, JSON.stringify(ch, null, 2)));
      return card;
    }
    var sec = cp.modes[mode];
    var contacts = list(sec.contacts).filter(isObj).map(function (c) {
      return [c.id, (c.name || c.id) + (c.number !== undefined ? ' (' + c.number + ')' : c.callsign ? ' (' + c.callsign + ')' : c.node ? ' (' + c.node + ')' : '')];
    });
    var grid = h('div', { class: 'grid' },
      field(ch, 'number', base.concat('number')),
      field(ch, 'name', base.concat('name')),
      field(ch, 'server', base.concat('server'), {
        options: CPE.serversFor(cp, mode).map(function (s) { return [s.id, s.name || s.id]; }),
        none: 'The last one used',
        help: CPE.serversFor(cp, mode).length ? null : 'None yet: add one under Servers.'
      }));
    m.channel.forEach(function (k) {
      var o = null;
      if (k === 'contact') o = { options: contacts, none: '—', help: contacts.length ? null : 'None yet: add one under Contacts.' };
      if (k === 'frequency') o = { kind: 'mhz' };
      if (k === 'slot') o = { options: [[1, 'Slot 1'], [2, 'Slot 2']] };
      grid.appendChild(field(ch, k, base.concat(k), o));
    });
    card.appendChild(grid);
    put(card, extras(ch, ['id', 'number', 'name', 'server'].concat(m.channel)));
    card.appendChild(h('p', { class: 'modal-actions' }, h('span', { class: 'left' },
      button('Duplicate', function () {
        var c = CPE.addChannel(cp, mode);
        var keep = { id: c.ch.id, number: c.ch.number };
        Object.keys(c.ch).forEach(function (k) { delete c.ch[k]; });
        Object.assign(c.ch, JSON.parse(JSON.stringify(ch)), keep);
        c.ch.name = (ch.name || '') + ' (copy)';
        state.channel = { mode: mode, index: c.index };
        edited(); render();
      }),
      ' ',
      button('Remove channel', function () {
        CPE.removeChannel(cp, mode, i);
        state.channel = null;
        edited(); render();
      }, 'danger'))));
    return card;
  }

  function viewContacts() {
    var cp = state.cp;
    var modes = CPE.MODES.filter(function (m) { return m.contacts; });
    if (!CPE.mode(state.contactMode) || !CPE.mode(state.contactMode).contacts) state.contactMode = 'dmr';
    var m = CPE.mode(state.contactMode);
    var tabs = h('p', { class: 'tabs' }, modes.map(function (x) {
      var sec = CPE.section(cp, x.id, false);
      return button(x.label + (sec ? ' (' + list(sec.contacts).length + ')' : ''), function () { state.contactMode = x.id; render(); }, x.id === m.id ? 'on' : null);
    }));
    var out = h('section', null, h('h2', null, 'Contacts'),
      h('p', { class: 'lead' }, 'Who your channels call. Calls heard are named from these.'),
      tabs);
    var sec = CPE.section(cp, m.id, false);
    if (!sec) {
      out.appendChild(h('p', { class: 'muted' }, m.label + ' is not in this code plug. ',
        button('Add ' + m.label, function () { CPE.section(cp, m.id, true); edited(); render(); })));
      return out;
    }
    if (CPE.newer(cp, m.id)) {
      out.appendChild(h('p', { class: 'muted' }, 'Made by a newer app: kept as it is.'));
      return out;
    }
    var cols = ['name'].concat(m.contact);   /* the id is the editor's: made when a contact is added, followed by its channels */
    var table = h('table', { class: 'grid-table table table-striped' },
      h('tr', null, cols.map(function (k) { return h('th', null, LABELS[k] || k); }), h('th', null, 'Used by'), h('th')));
    list(sec.contacts).forEach(function (c, i) {
      if (!isObj(c)) return;
      var base = ['modes', m.id, 'contacts', i];
      var used = CPE.contactUsers(cp, m.id, c.id).length;
      table.appendChild(h('tr', { 'data-path': JSON.stringify(base) },
        cols.map(function (k) {
          var o = { help: '' };
          if (k === 'id') o.rename = function (a, b) { CPE.renameContact(cp, m.id, a, b); };
          if (k === 'call') o.options = [['group', 'Group'], ['private', 'Private']];
          return h('td', null, field(c, k, base.concat(k), o));
        }),
        h('td', { class: 'num' }, String(used)),
        h('td', null, button('Remove', function () {
          if (used && !root.confirm('Remove ' + (c.name || c.id) + '? It is in use.')) return;
          CPE.removeContact(cp, m.id, i); edited(); render();
        }, 'danger'))));
    });
    out.appendChild(h('p', { class: 'add' }, button('Add contact', function () { CPE.addContact(cp, m.id); edited(); render(); })));
    out.appendChild(h('div', { class: 'grid-table-wrap' }, table));   /* scrolls sideways on a phone */
    var help = h('dl', { class: 'help-list' });
    cols.forEach(function (k) {
      var t = helpFor(['modes', m.id, 'contacts', 0, k], k, CPE.schemaAt(['modes', m.id, 'contacts', 0, k]));
      if (t) help.appendChild(h('div', null, h('dt', null, LABELS[k] || k), h('dd', null, t)));
    });
    out.appendChild(help);
    return out;
  }

  /* Zones: named groups of channels, of any mode; a channel may be in several */
  function viewZones() {
    var cp = state.cp;
    var zones = list(cp.zones);
    if (typeof state.zone !== 'number' || !isObj(zones[state.zone])) state.zone = null;
    var table = h('table', { class: 'list table table-striped table-hover' },
      h('tr', null, h('th', null, 'Name'), h('th', null, 'Channels'), h('th', { class: 'opt' }, 'Modes'), h('th')));
    zones.forEach(function (z, i) {
      if (!isObj(z)) return;
      var chans = CPE.channels(cp).filter(function (c) { return list(z.channels).indexOf(c.ch.id) >= 0; });
      var modes = [];
      chans.forEach(function (c) { var m = CPE.mode(c.mode); var l = m ? m.label : c.mode; if (modes.indexOf(l) < 0) modes.push(l); });
      table.appendChild(h('tr', {
        class: state.zone === i ? 'sel' : '',
        'data-path': JSON.stringify(['zones', i]),
        onclick: function () { state.zone = i; render(); }
      },
        h('td', null, z.name || z.id || '?'),
        h('td', { class: 'num' }, String(chans.length)),
        h('td', { class: 'opt muted' }, modes.join(', ')),
        h('td', { class: 'num' }, button('Edit', null))));
    });
    var out = h('section', null, h('h2', null, 'Zones'),
      h('p', { class: 'lead' }, 'Groups of channels, of any mode. A channel can be in more than one. On the phone, left and right change zone, and up and down go through its channels in the zone\'s order, whatever their mode.'),
      h('p', { class: 'add' }, button('Add zone', function () { state.zone = CPE.addZone(cp); edited(); render(); })),
      zones.length ? table : h('p', { class: 'muted' }, 'None yet. Without zones, the phone shows every channel.'));
    if (state.zone !== null) out.appendChild(modal(formZone(state.zone, zones[state.zone]), function () { state.zone = null; }));
    return out;
  }

  function formZone(i, z) {
    var cp = state.cp;
    var base = ['zones', i];
    var card = h('div', { class: 'form card' }, h('h3', null, 'Zone'),
      h('div', { class: 'grid' }, field(z, 'name', base.concat('name'))));
    function label(c) {
      var m = CPE.mode(c.mode);
      return [h('span', { class: 'num' }, String(c.ch.number === undefined ? '?' : c.ch.number)), ' ', c.ch.name || c.ch.id || '?', ' ',
        h('span', { class: 'muted' }, m ? m.label : c.mode)];
    }
    /* the zone's channels, in its order, the phone's: each to move up or down, or take out */
    var inZone = h('ul', { class: 'zone-channels' });
    /* Add a channel: a search, its matches to click (Enter takes the first) */
    var search = h('input', { class: 'form-control form-control-sm', type: 'search', placeholder: 'Name, number or mode',
      spellcheck: 'false', autocomplete: 'off', 'aria-label': 'Add a channel' });
    var found = h('ul', { class: 'zone-found' });
    var MAX = 8;
    function byId() {
      var o = {};
      CPE.channels(cp).forEach(function (c) { if (!(c.ch.id in o)) o[c.ch.id] = c; });
      return o;
    }
    function draw() {
      var all = byId(), ids = list(z.channels);
      inZone.textContent = '';
      ids.forEach(function (id, j) {
        var c = all[id];
        function move(to) { return function () { if (CPE.zoneMove(z, j, to)) { edited(); draw(); } }; }
        var up = button('▲', move(j - 1), 'quiet move'), down = button('▼', move(j + 1), 'quiet move');
        up.title = 'Earlier: before ' + (j ? nameOf(ids[j - 1]) : '');
        down.title = 'Later: after ' + (j + 1 < ids.length ? nameOf(ids[j + 1]) : '');
        up.setAttribute('aria-label', 'Move up');
        down.setAttribute('aria-label', 'Move down');
        up.disabled = j === 0;
        down.disabled = j === ids.length - 1;
        var out = button('Remove', function () { CPE.zoneSet(z, id, false); edited(); draw(); }, 'quiet');
        var acts = h('span', { class: 'zone-acts' }, up, down, out);
        inZone.appendChild(c ? h('li', null, label(c), acts) :
          h('li', { 'data-path': JSON.stringify(base.concat('channels', j)) },
            h('span', { class: 'muted' }, 'No channel ' + JSON.stringify(id)), acts, h('span', { class: 'err' })));
      });
      function nameOf(id) { return all[id] ? all[id].ch.name || id : id; }
      if (!ids.length) inZone.appendChild(h('li', { class: 'muted' }, 'None yet.'));
      count.textContent = ids.length + ' channel' + (ids.length === 1 ? '' : 's') + (ids.length > 1 ? ', in the order the phone goes through them' : '');
      sort.hidden = ids.length < 2;
      find();
    }
    function find() {
      var words = search.value.toLowerCase().split(/\s+/).filter(Boolean);
      found.textContent = '';
      if (!words.length) return;
      var have = {};
      list(z.channels).forEach(function (id) { have[id] = true; });
      var hits = CPE.channels(cp).filter(function (c) {
        if (have[c.ch.id]) return false;
        var m = CPE.mode(c.mode);
        var text = (String(c.ch.number) + ' ' + (c.ch.name || '') + ' ' + c.mode + ' ' + (m ? m.label : '')).toLowerCase();
        return words.every(function (w) { return text.indexOf(w) >= 0; });
      });
      hits.slice(0, MAX).forEach(function (c) {
        found.appendChild(h('li', null, h('a', { href: '#', onclick: function (ev) { ev.preventDefault(); add(c); } }, label(c))));
      });
      if (!hits.length) found.appendChild(h('li', { class: 'muted' }, 'No channel matches, or it is in the zone already.'));
      else if (hits.length > MAX) found.appendChild(h('li', { class: 'muted' }, (hits.length - MAX) + ' more: type more to narrow them down.'));
      found.first = hits[0] || null;
    }
    function add(c) {
      CPE.zoneSet(z, c.ch.id, true);
      edited();
      draw();
      search.focus();
    }
    search.addEventListener('input', find);
    search.addEventListener('keydown', function (ev) {
      if (ev.key === 'Enter' && found.first) { ev.preventDefault(); add(found.first); }
    });
    var count = h('span', { class: 'muted' });
    var sort = button('Sort by number', function () { CPE.zoneSort(cp, z); edited(); draw(); }, 'quiet');
    sort.classList.add('zone-sort');
    card.appendChild(h('div', { class: 'field wide', 'data-path': JSON.stringify(base.concat('channels')) },
      h('span', { class: 'name' }, 'Channels'),
      h('div', { class: 'control zone-edit' }, h('div', { class: 'zone-head' }, count, sort), inZone,
        CPE.channels(cp).length ? h('div', { class: 'zone-add' }, h('label', null, 'Add a channel', search), found) :
          h('p', { class: 'muted' }, 'No channels yet: add them under Channels.')),
      h('span', { class: 'err' })));
    draw();
    put(card, extras(z, ['id', 'name', 'channels']));
    card.appendChild(h('p', { class: 'modal-actions' }, h('span', { class: 'left' },
      button('Remove zone', function () { CPE.removeZone(cp, i); state.zone = null; edited(); render(); }, 'danger'))));
    return card;
  }

  /* the problems, in a window: when a file opens with some, on Save, and from the badge */
  function problemsPopup() {
    var pp = state.problemsPopup, n = state.problems.length;
    var ul = h('ul', { class: 'problems' });
    if (!n) ul.appendChild(h('li', { class: 'ok' }, 'None: the app will take this code plug as it is.'));
    state.problems.forEach(function (p) {
      ul.appendChild(h('li', null, h('a', { href: '#', onclick: function (e) {
        e.preventDefault(); state.problemsPopup = null; go(p.path);
      } }, where(p.path)), ' ', p.message));
    });
    var box = h('div', { class: 'form card problems-box' },
      h('h3', null, n ? n + ' problem' + (n === 1 ? '' : 's') : 'No problems'),
      n ? h('p', { class: 'lead' }, (pp.save ? 'The app may refuse the file or leave parts out. ' : '') + 'Click one to go to it.') : null,
      ul,
      h('p', { class: 'modal-actions' }, pp.save && n ? [
        button('Cancel', function () { state.problemsPopup = null; render(); }, 'cancel'),
        button('Save anyway', function () { var as = pp.as; state.problemsPopup = null; render(); fileSave(as, true); }, 'done primary anyway')
      ] : button('Close', function () { state.problemsPopup = null; render(); }, 'done primary')));
    return modal(box, function () { state.problemsPopup = null; });
  }

  /* View JSON: the file as it will be saved, in a window */
  function jsonPopup() {
    return modal(h('div', { class: 'form card json-box' }, h('h3', null, 'codeplug.json'),
      h('p', { class: 'lead' }, 'What will be saved. Passwords are in plain text.'),
      h('pre', { class: 'file' }, CPE.serialise(state.cp))), function () { state.json = null; }, true);
  }

  var VIEW_FN = {
    station: viewStation, modes: viewModes, vocoder: viewVocoder, servers: viewServers, channels: viewChannels,
    contacts: viewContacts, zones: viewZones
  };

  /* ---- the page ---- */

  function start() {
    state.storage = CPE.fileStorage(doc);
    var nav = doc.getElementById('nav');
    VIEWS.forEach(function (v) {
      nav.appendChild(h('button', { type: 'button', 'data-view': v[0], onclick: function () {
        if (!state.cp) return;
        state.view = v[0]; render();
      } }, v[1], h('span', { class: 'count none' })));
    });
    doc.getElementById('probs').addEventListener('click', function (e) {
      e.preventDefault();
      if (state.cp) { state.problemsPopup = { save: false }; render(); }
    });
    doc.getElementById('new').addEventListener('click', fileNew);
    doc.getElementById('open').addEventListener('click', fileOpen);
    doc.getElementById('example').addEventListener('click', fileExample);
    doc.getElementById('import').addEventListener('click', fileImport);
    doc.getElementById('save').addEventListener('click', function () { if (state.cp) fileSave(false); });
    doc.getElementById('saveas').addEventListener('click', function () { if (state.cp) fileSave(true); });
    doc.getElementById('version').textContent = 'Schemas ' + CPE.schemaSource.split(' ')[0];
    doc.addEventListener('keydown', function (e) {
      if ((e.ctrlKey || e.metaKey) && e.key === 's') { e.preventDefault(); if (state.cp) fileSave(e.shiftKey); }
      if (e.key === 'Escape' && state.closeModal) { state.closeModal(); render(); }
      /* Ctrl+Z and Ctrl+Y (or Ctrl+Shift+Z), outside a text box, which has its own */
      var inText = e.target && /^(INPUT|TEXTAREA)$/.test(e.target.tagName);
      if ((e.ctrlKey || e.metaKey) && !inText && (e.key === 'z' || e.key === 'Z' || e.key === 'y')) {
        e.preventDefault();
        undoRedo(e.key === 'y' || e.shiftKey ? 1 : -1);
      }
    });
    doc.getElementById('undo').addEventListener('click', function () { undoRedo(-1); });
    doc.getElementById('redo').addEventListener('click', function () { undoRedo(1); });
    doc.getElementById('json').addEventListener('click', function () { if (state.cp) { state.json = true; render(); } });
    root.addEventListener('beforeunload', function (e) { if (state.dirty) { e.preventDefault(); e.returnValue = ''; } });
    /* #example or #example/channels opens the example at once: for trying it out, and for pictures of it */
    var hash = (root.location.hash || '').slice(1).split('/');
    if (hash[0] === 'example') {
      load(CPE.parse(CPE.exampleText), 'example.json');
      if (VIEW_FN[hash[1]]) { state.view = hash[1]; if (hash[1] === 'channels') state.channel = { mode: 'dmr', index: 0 }; render(); }
    } else render();
    /* framed by the phone's web setup page: open and save the phone's own code plug, and wear
     * the phone's theme (its /theme.css); shown once that has come, so it does not change colour */
    var framed = root.parent && root.parent !== root;
    var shown = function () { doc.documentElement.classList.remove('theming'); };
    if (framed) { doc.documentElement.classList.add('theming'); setTimeout(shown, 3000); }
    CPE.phoneStorage(root).then(function (phone) {
      if (!phone) return shown();
      if (phone.theme) {
        doc.documentElement.setAttribute('data-theme', phone.theme);
        var sheet = doc.createElement('link');
        sheet.rel = 'stylesheet';
        sheet.href = '/theme.css';
        sheet.onload = sheet.onerror = shown;
        doc.head.appendChild(sheet);
      } else shown();
      state.file = state.storage;
      state.storage = phone;
      state.phone = true;
      doc.body.classList.add('on-phone');
      doc.getElementById('open').textContent = 'Open from phone';
      doc.getElementById('save').textContent = 'Save to phone';
      doc.getElementById('saveas').textContent = 'Download';
      doc.getElementById('saveas').title = 'A copy on this computer';
      doc.getElementById('import').hidden = false;
      doc.getElementById('filename').textContent = 'codeplug.json on the phone';
      if (!state.cp) fileOpen(true);
    });
  }

  CPE.ui = { state: state, go: go, render: render };
  if (doc.readyState === 'loading') doc.addEventListener('DOMContentLoaded', start);
  else start();
})(window);
