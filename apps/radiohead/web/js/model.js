/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * model: what the editor knows of a code plug beyond its schemas: the modes,
 * the kinds of server, the devices, which fields each shows, and the edits.
 * Every edit changes the loaded object in place, so whatever the editor does
 * not know (keys, sections of a newer app, zones, channels over the air) is
 * written back as it came: the code plug's first rule for a tool
 * (schema/README.md in the RadioHead app). A field left empty is taken out of
 * the file, as the app takes a missing value for its default.
 */
(function (root) {
  'use strict';
  var CPE = root.CPE = root.CPE || {};

  /* the modes, in the order the app offers them */
  CPE.MODES = [
    { id: 'dmr', label: 'DMR', server: 'mmdvm-net', device: 'dmr-net', contacts: true,
      section: ['radio_id'], channel: ['slot', 'contact'], contact: ['call', 'number'] },
    { id: 'ysf', label: 'YSF', server: 'ysf-net', device: 'ysf-net',
      section: [], channel: ['dg_id'] },
    { id: 'dstar', label: 'D-STAR', server: 'dstar-net', device: 'dstar-net',
      section: ['message', 'suffix'], channel: ['reflector_module', 'ur'] },
    { id: 'm17', label: 'M17', server: 'm17-net', device: 'm17-net', contacts: true,
      section: [], channel: ['reflector_module', 'can', 'contact'], contact: ['callsign'] },
    { id: 'echolink', label: 'EchoLink', server: 'echolink-net', device: 'echolink-net', contacts: true,
      section: ['name', 'location', 'accept_calls'], channel: ['contact'], contact: ['callsign', 'node'] },
    { id: 'allstar', label: 'AllStarLink', server: 'allstar-net', device: 'allstar-net', contacts: true,
      section: [], channel: ['contact'], contact: ['node', 'host', 'port'] },
    { id: 'sdr', label: 'SDR receiver', server: 'ubersdr', device: 'sdr',
      section: ['directory'], channel: ['frequency', 'demod', 'bandwidth', 'span'] }
  ];
  CPE.mode = function (id) { return CPE.MODES.filter(function (m) { return m.id === id; })[0] || null; };

  /* the kinds of server, and what each needs besides an id and a name */
  CPE.SERVERS = [
    { module: 'mmdvm-net', label: 'DMR master', fields: ['host', 'port', 'password', 'options'] },
    { module: 'ysf-net', label: 'YSF reflector', fields: ['host', 'port'] },
    { module: 'dstar-net', label: 'D-STAR reflector', fields: ['host', 'port', 'designator', 'protocol'] },
    { module: 'm17-net', label: 'M17 reflector', fields: ['host', 'port', 'designator'] },
    { module: 'echolink-net', label: 'EchoLink addressing server', fields: ['host', 'port', 'password', 'login', 'proxy_host', 'proxy_port', 'proxy_password'] },
    { module: 'allstar-net', label: 'AllStarLink', fields: ['host', 'port', 'password', 'auth', 'iax_user'] },
    { module: 'ubersdr', label: 'UberSDR receiver', fields: ['url', 'password'] }
  ];
  CPE.serverKind = function (module) { return CPE.SERVERS.filter(function (k) { return k.module === module; })[0] || null; };
  /* what a new server of a kind starts with */
  var SERVER_START = {
    'mmdvm-net': { host: '', port: 62031, password: '' },
    'ysf-net': { host: '', port: 42000 },
    'dstar-net': { host: '', port: 30001, designator: '', protocol: 'dextra' },
    'm17-net': { host: '', port: 17000 },
    'echolink-net': { host: 'servers.echolink.org', port: 5200, password: '' },
    'allstar-net': { host: 'api.allstarlink.org', password: '' },
    ubersdr: { url: 'https://' }
  };
  /* what a new channel of a mode starts with, besides id, number, name and server */
  var CHANNEL_START = {
    dmr: { slot: 2 },
    ysf: {},
    dstar: { reflector_module: 'A' },
    m17: { reflector_module: 'A', can: 0 },
    echolink: {},
    allstar: {},
    sdr: { frequency: 7074000, demod: 'usb', bandwidth: 2700 }
  };
  var CONTACT_START = {
    dmr: { call: 'group', number: 9 },
    m17: { callsign: 'ALL' },
    echolink: { callsign: '*ECHOTEST*' },
    allstar: { node: '' }
  };

  function isObj(x) { return x && typeof x === 'object' && !Array.isArray(x); }
  function list(x) { return Array.isArray(x) ? x : []; }

  /* a new code plug: the station, a DVstick, and nothing else yet */
  CPE.blank = function () {
    return {
      format: 'radio-codeplug',
      version: 2,
      station: { callsign: 'N0CALL' },
      settings: { tx_timeout: 180 },
      devices: [{ id: 'codec', name: 'Vocoder', module: 'ambe', connection: { type: 'usb', vid: 1027, pid: 24597 } }],
      servers: [],
      modes: {}
    };
  };

  /* read a file's text: strict JSON, as the app reads it (no NaN, no comments) */
  CPE.parse = function (text) {
    var cp = JSON.parse(text);
    if (!isObj(cp)) throw new Error('not a JSON object');
    if (cp.format !== 'radio-codeplug') throw new Error('not a RadioHead code plug (no "format": "radio-codeplug")');
    if (cp.version !== 2) throw new Error('format version ' + cp.version + ': this editor knows version 2');
    return cp;
  };

  /* the file's text: two spaces a level, UTF-8 as it is (the app turns \u escapes beyond ASCII into ?) */
  CPE.serialise = function (cp) { return JSON.stringify(cp, null, 2) + '\n'; };

  /* a mode's section, made if it is not there; null if a newer app wrote it */
  CPE.section = function (cp, mode, make) {
    if (!isObj(cp.modes)) { if (!make) return null; cp.modes = {}; }
    var s = cp.modes[mode];
    if (!isObj(s)) {
      if (!make) return null;
      s = cp.modes[mode] = { version: 1 };
      if (CPE.mode(mode).contacts) s.contacts = [];
      s.channels = [];
    }
    return s;
  };
  /* a section from a newer app: kept whole and not edited */
  CPE.newer = function (cp, mode) {
    var s = cp.modes && cp.modes[mode];
    return isObj(s) && typeof s.version === 'number' && s.version > 1;
  };

  /* every channel in the file, of every mode, with where it is */
  CPE.channels = function (cp) {
    var out = [];
    Object.keys(isObj(cp.modes) ? cp.modes : {}).forEach(function (mode) {
      var s = cp.modes[mode];
      list(isObj(s) ? s.channels : null).forEach(function (ch, i) {
        if (isObj(ch)) out.push({ mode: mode, index: i, ch: ch, known: !!CPE.mode(mode) && !CPE.newer(cp, mode) && !ch.rf });
      });
    });
    out.sort(function (a, b) { return (a.ch.number || 0) - (b.ch.number || 0); });
    return out;
  };

  CPE.nextNumber = function (cp) {
    var used = {};
    CPE.channels(cp).forEach(function (c) { used[c.ch.number] = true; });
    for (var n = 1; ; n++) if (!used[n]) return n;
  };

  function uniqueId(base, taken) {
    var id = base.slice(0, 23);
    for (var k = 2; taken[id]; k++) id = (base.slice(0, 20) + '-' + k).slice(0, 23);
    return id;
  }
  function channelIds(cp) {
    var t = {};
    CPE.channels(cp).forEach(function (c) { t[c.ch.id] = true; });
    return t;
  }
  function slug(text) {
    return String(text || '').toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '') || 'x';
  }

  /* servers of the kind a mode's channels need */
  CPE.serversFor = function (cp, mode) {
    var m = CPE.mode(mode);
    return list(cp.servers).filter(function (s) { return isObj(s) && m && s.module === m.server; });
  };

  CPE.addChannel = function (cp, mode) {
    var s = CPE.section(cp, mode, true);
    var n = CPE.nextNumber(cp);
    var ch = { id: uniqueId('ch-' + n, channelIds(cp)), number: n, name: CPE.mode(mode).label + ' ' + n };
    var srv = CPE.serversFor(cp, mode)[0];
    if (srv) ch.server = srv.id;
    Object.assign(ch, JSON.parse(JSON.stringify(CHANNEL_START[mode] || {})));
    var contacts = list(s.contacts).filter(isObj);
    if (CPE.mode(mode).contacts && contacts.length) ch.contact = contacts[0].id;
    s.channels.push(ch);
    return { mode: mode, index: s.channels.length - 1, ch: ch };
  };

  CPE.removeChannel = function (cp, mode, index) {
    var s = cp.modes[mode];
    var ch = s.channels[index];
    s.channels.splice(index, 1);
    if (cp.settings && cp.settings.channel === ch.id) delete cp.settings.channel;
    /* out of its zones too, unless another channel still has its id */
    if (channelIds(cp)[ch.id]) return;
    list(cp.zones).forEach(function (z) {
      if (isObj(z) && Array.isArray(z.channels)) z.channels = z.channels.filter(function (c) { return c !== ch.id; });
    });
  };

  /* zones: named groups of channels, of any mode, a channel in as many as the owner likes */
  CPE.addZone = function (cp) {
    if (!Array.isArray(cp.zones)) cp.zones = [];
    var taken = {};
    cp.zones.forEach(function (z) { if (isObj(z)) taken[z.id] = true; });
    var n = cp.zones.length + 1;
    cp.zones.push({ id: uniqueId('zone-' + n, taken), name: 'Zone ' + n, channels: [] });
    return cp.zones.length - 1;
  };
  CPE.removeZone = function (cp, index) {
    var z = cp.zones[index];
    cp.zones.splice(index, 1);
    if (isObj(z) && isObj(cp.settings) && cp.settings.zone === z.id) delete cp.settings.zone;
    if (!cp.zones.length) delete cp.zones;
  };
  /* a channel, by id, into a zone or out of it */
  CPE.zoneSet = function (z, id, on) {
    if (!Array.isArray(z.channels)) z.channels = [];
    var at = z.channels.indexOf(id);
    if (on && at < 0) z.channels.push(id);
    if (!on) z.channels = z.channels.filter(function (c) { return c !== id; });
  };
  /* a zone's channel moved, from one place in its order to another: the phone goes through them in it */
  CPE.zoneMove = function (z, from, to) {
    var ids = list(z.channels);
    if (from < 0 || from >= ids.length || to < 0 || to >= ids.length || from === to) return false;
    var id = ids.splice(from, 1)[0];
    ids.splice(to, 0, id);
    z.channels = ids;
    return true;
  };
  /* a zone's channels put in number order; ids of no channel go last, as they were */
  CPE.zoneSort = function (cp, z) {
    var num = {};
    CPE.channels(cp).forEach(function (c) { if (!(c.ch.id in num)) num[c.ch.id] = typeof c.ch.number === 'number' ? c.ch.number : 1e9; });
    z.channels = list(z.channels).map(function (id, j) { return { id: id, j: j, n: id in num ? num[id] : 2e9 }; })
      .sort(function (a, b) { return a.n - b.n || a.j - b.j; })
      .map(function (x) { return x.id; });
  };
  /* the zones a channel is in */
  CPE.zonesOf = function (cp, id) {
    return list(cp.zones).filter(function (z) { return isObj(z) && list(z.channels).indexOf(id) >= 0; });
  };

  CPE.addContact = function (cp, mode) {
    var s = CPE.section(cp, mode, true);
    if (!s.contacts) s.contacts = [];
    var taken = {};
    s.contacts.forEach(function (c) { if (isObj(c)) taken[c.id] = true; });
    var start = JSON.parse(JSON.stringify(CONTACT_START[mode] || {}));
    var c = Object.assign({ id: uniqueId(mode + '-' + (start.number || start.callsign || start.node || 'new'), taken), name: '' }, start);
    c.id = uniqueId(slug(c.id), taken);
    s.contacts.push(c);
    return s.contacts.length - 1;
  };

  /* who refers to a contact: channels of its mode */
  CPE.contactUsers = function (cp, mode, id) {
    var s = cp.modes[mode];
    return list(s && s.channels).filter(function (ch) { return isObj(ch) && ch.contact === id; });
  };
  CPE.removeContact = function (cp, mode, index) { cp.modes[mode].contacts.splice(index, 1); };

  /* Ids are the editor's to keep: never shown. A record with none, or with one another
   * already has, is given one of its own. What refers to a repeated id stays with the
   * first, which is the one the app uses. Servers' ids are unique among servers,
   * channels' across every mode, contacts' within their mode. How many were given. */
  CPE.repairIds = function (cp) {
    var fixed = 0;
    function each(records, base, taken) {
      records.forEach(function (r) {
        if (!isObj(r)) return;
        if (typeof r.id === 'string' && r.id && !taken[r.id]) { taken[r.id] = true; return; }
        r.id = uniqueId(base, taken);
        taken[r.id] = true;
        fixed++;
      });
    }
    each(list(cp.servers), 'server', {});
    var chans = {};
    Object.keys(isObj(cp.modes) ? cp.modes : {}).forEach(function (mode) {
      var s = cp.modes[mode];
      if (!isObj(s) || CPE.newer(cp, mode)) return;
      each(list(s.channels), 'ch', chans);
      each(list(s.contacts), mode + '-contact', {});
    });
    each(list(cp.zones), 'zone', {});
    return fixed;
  };

  CPE.addServer = function (cp, module) {
    if (!Array.isArray(cp.servers)) cp.servers = [];
    var taken = {};
    cp.servers.forEach(function (s) { if (isObj(s)) taken[s.id] = true; });
    var kind = CPE.serverKind(module);
    var s = Object.assign({ id: uniqueId(slug(module.replace(/-net$/, '')), taken), name: kind ? kind.label : module, module: module },
      JSON.parse(JSON.stringify(SERVER_START[module] || {})));
    cp.servers.push(s);
    return cp.servers.length - 1;
  };
  /* who refers to a server: channels, and devices that have it active */
  CPE.serverUsers = function (cp, id) {
    var users = CPE.channels(cp).filter(function (c) { return c.ch.server === id; }).map(function (c) { return 'channel ' + c.ch.number; });
    list(cp.devices).forEach(function (d) { if (isObj(d) && d.server === id) users.push('device ' + (d.name || d.id)); });
    return users;
  };
  CPE.removeServer = function (cp, index) {
    var id = cp.servers[index].id;
    cp.servers.splice(index, 1);
    list(cp.devices).forEach(function (d) { if (isObj(d) && d.server === id) delete d.server; });
  };

  /* an id changed: whatever referred to it follows */
  CPE.renameServer = function (cp, from, to) {
    CPE.channels(cp).forEach(function (c) { if (c.ch.server === from) c.ch.server = to; });
    list(cp.devices).forEach(function (d) { if (isObj(d) && d.server === from) d.server = to; });
  };
  CPE.renameContact = function (cp, mode, from, to) {
    CPE.contactUsers(cp, mode, from).forEach(function (ch) { ch.contact = to; });
  };
  CPE.renameChannel = function (cp, from, to) {
    if (isObj(cp.settings) && cp.settings.channel === from) cp.settings.channel = to;
    list(cp.zones).forEach(function (z) {
      if (isObj(z) && Array.isArray(z.channels)) z.channels = z.channels.map(function (c) { return c === from ? to : c; });
    });
  };

  /* the device that holds a mode's active server; made when it is needed */
  CPE.device = function (cp, mode, make) {
    var m = CPE.mode(mode);
    if (!Array.isArray(cp.devices)) { if (!make) return null; cp.devices = []; }
    var d = cp.devices.filter(function (x) { return isObj(x) && x.id === m.device; })[0];
    if (!d && make) {
      d = { id: m.device, name: m.label + (m.id === 'sdr' ? '' : ' network'), module: m.id === 'sdr' ? 'sdr' : m.server };
      cp.devices.push(d);
    }
    return d || null;
  };
  /* the vocoder: the device whose module is ambe (the app uses the last) */
  CPE.vocoder = function (cp, make) {
    var all = list(cp.devices).filter(function (d) { return isObj(d) && d.module === 'ambe'; });
    var v = all[all.length - 1];
    if (!v && make) {
      if (!Array.isArray(cp.devices)) cp.devices = [];
      v = { id: 'codec', name: 'Vocoder', module: 'ambe', connection: { type: 'usb', vid: 1027, pid: 24597 } };
      cp.devices.push(v);
    }
    return v || null;
  };

  /* set a value; empty (or undefined) takes the key out */
  CPE.set = function (obj, key, value) {
    if (value === undefined || value === '' || value === null) delete obj[key];
    else obj[key] = value;
  };

  /* a frequency in Hz as people write it in MHz, and back */
  CPE.mhz = function (hz) { return typeof hz === 'number' ? (hz / 1e6).toFixed(6).replace(/0{1,3}$/, '') : ''; };
  CPE.hz = function (text) {
    var v = parseFloat(String(text).replace(',', '.'));
    return isFinite(v) ? Math.round(v * 1e6) : undefined;
  };

  /* who a channel calls, and the rest of where it goes, for the channel list: [to, detail] */
  CPE.describe = function (cp, mode, ch) {
    function contact() {
      var s = cp.modes[mode];
      var c = list(s && s.contacts).filter(function (x) { return isObj(x) && x.id === ch.contact; })[0];
      return c ? String(c.name || c.callsign || c.node || c.number || c.id) : (ch.contact ? '? ' + ch.contact : '-');
    }
    var mod = ch.reflector_module ? 'Module ' + ch.reflector_module : '';
    switch (mode) {
      case 'dmr': return [contact(), 'Slot ' + (ch.slot || 1)];
      case 'ysf': return ['ALL', ch.dg_id ? 'DG-ID ' + ch.dg_id : ''];
      case 'dstar': return [ch.ur || 'CQCQCQ', mod];
      case 'm17': return [contact(), mod];
      case 'echolink': case 'allstar': return [contact(), ''];
      case 'sdr': return [CPE.mhz(ch.frequency) + ' MHz', String(ch.demod || '').toUpperCase() +
        (ch.bandwidth ? ' ' + (ch.bandwidth >= 1000 ? ch.bandwidth / 1000 + ' kHz' : ch.bandwidth + ' Hz') : '')];
      default: return ['', ''];
    }
  };
})(typeof window !== 'undefined' ? window : globalThis);
