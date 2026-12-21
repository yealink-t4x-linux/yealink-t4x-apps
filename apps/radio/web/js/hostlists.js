/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * hostlists: the public lists of DMR masters and reflectors, YSF, D-STAR and
 * M17 reflectors, from dv-lists (collated from Pi-Star's host files), to pick
 * a server from instead of typing it in. The editor's one request to the
 * network: each list is fetched when it is first asked for, kept for as long
 * as the page is open, and nothing is sent but the list's address.
 */
(function (root) {
  'use strict';
  var CPE = root.CPE = root.CPE || {};

  CPE.HOSTLISTS_URL = 'https://dv-lists.big-cdn.com/v1/hosts/';

  /* the lists, by the kind of server they give */
  CPE.HOSTLISTS = [
    { mode: 'dmr', module: 'mmdvm-net', label: 'DMR masters' },
    { mode: 'ysf', module: 'ysf-net', label: 'YSF reflectors' },
    { mode: 'dstar', module: 'dstar-net', label: 'D-STAR reflectors' },
    { mode: 'm17', module: 'm17-net', label: 'M17 reflectors' }
  ];
  CPE.hostList = function (mode) { return CPE.HOSTLISTS.filter(function (l) { return l.mode === mode; })[0] || null; };

  /* networks whose masters each need the station's own password, not the list's */
  var OWN_PASSWORD = { BrandMeister: true };

  function isObj(x) { return x && typeof x === 'object' && !Array.isArray(x); }
  function str(x) { return typeof x === 'string' ? x : ''; }
  function port(x) { return typeof x === 'number' && x >= 1 && x <= 65535 && Math.floor(x) === x ? x : undefined; }
  function cut(s, n) { return s.length > n ? s.slice(0, n) : s; }

  /* An entry of a list as the app can use it: { name, detail, network, search, server },
   * server being what goes into the code plug, without its id. null for what the app
   * cannot reach (D-STAR's DPlus) or what will not fit in a code plug. */
  CPE.hostEntry = function (mode, e) {
    if (!isObj(e)) return null;
    var host = str(e.host), name = str(e.name);
    if (!host || host.length > 63 || !name) return null;
    var s = { name: '', module: CPE.hostList(mode).module, host: host }, detail = '', network = '';
    var p = port(e.port);
    switch (mode) {
      case 'dmr':
        network = str(e.network) || 'Other';
        s.name = cut(name.replace(/_/g, ' '), 39);
        if (p) s.port = p;
        /* the list's password is the network's default: BrandMeister wants the station's own hotspot password */
        s.password = OWN_PASSWORD[network] ? '' : cut(str(e.password), 63);
        detail = network + (e.network_id ? ' ' + e.network_id : '');
        break;
      case 'ysf':
        s.name = cut(name, 39);
        if (p) s.port = p;
        detail = str(e.description) + (e.id ? (e.description ? ', ' : '') + 'id ' + e.id : '');
        break;
      case 'dstar':
        if (e.protocol !== 'dextra' && e.protocol !== 'dcs') return null;   /* DPlus: not spoken by the app */
        if (!/^[A-Z0-9]{1,8}$/.test(name)) return null;
        s.name = name;
        s.designator = name;
        s.protocol = e.protocol;
        if (p) s.port = p;
        network = e.protocol === 'dcs' ? 'DCS' : 'DExtra';
        detail = network;
        break;
      case 'm17':
        s.name = cut(name, 39);
        if (/^[A-Z0-9/.-]{1,8}$/.test(name)) s.designator = name;
        if (p) s.port = p;
        break;
      default:
        return null;
    }
    return {
      name: s.name, detail: detail, network: network, server: s,
      search: (s.name + ' ' + name + ' ' + detail + ' ' + host).toLowerCase()
    };
  };

  /* a list's answer as entries, sorted by name */
  CPE.hostEntries = function (mode, data) {
    if (!isObj(data) || !Array.isArray(data.hosts)) throw new Error('not a host list');
    var out = [];
    data.hosts.forEach(function (e) { var x = CPE.hostEntry(mode, e); if (x) out.push(x); });
    out.sort(function (a, b) { return a.name.localeCompare(b.name, 'en', { numeric: true }); });
    return out;
  };

  /* the networks in a list, most entries first */
  CPE.hostNetworks = function (entries) {
    var n = {};
    entries.forEach(function (e) { if (e.network) n[e.network] = (n[e.network] || 0) + 1; });
    return Object.keys(n).sort(function (a, b) { return n[b] - n[a] || a.localeCompare(b); });
  };

  /* the entries that match: a network ('' for all) and words, each in the name, detail or host */
  CPE.hostMatches = function (entries, network, text) {
    var words = String(text || '').toLowerCase().split(/\s+/).filter(Boolean);
    return entries.filter(function (e) {
      if (network && e.network !== network) return false;
      return words.every(function (w) { return e.search.indexOf(w) >= 0; });
    });
  };

  /* is a listed server already in the code plug: the same kind, host and port */
  CPE.hostAdded = function (cp, entry) {
    var s = entry.server;
    return (Array.isArray(cp.servers) ? cp.servers : []).some(function (x) {
      return isObj(x) && x.module === s.module && x.host === s.host && (x.port || null) === (s.port || null) &&
        (x.designator || null) === (s.designator || null);
    });
  };

  /* the listed server into the code plug, with an id of its own: its index */
  CPE.addListedServer = function (cp, entry) {
    if (!Array.isArray(cp.servers)) cp.servers = [];
    var taken = {};
    cp.servers.forEach(function (s) { if (isObj(s)) taken[s.id] = true; });
    var base = String(entry.server.name).toLowerCase().replace(/[^a-z0-9]+/g, '-').replace(/^-+|-+$/g, '') || 'server';
    var id = base.slice(0, 23);
    for (var k = 2; taken[id]; k++) id = (base.slice(0, 20) + '-' + k).slice(0, 23);
    var s = Object.assign({ id: id }, JSON.parse(JSON.stringify(entry.server)));
    if (s.password === '') delete s.password;   /* none in the file until it is typed in */
    cp.servers.push(s);
    return cp.servers.length - 1;
  };

  /* Does a network want the station's own password: shown beside the server */
  CPE.ownPassword = function (network) { return !!OWN_PASSWORD[network]; };

  /* the list for a mode, fetched once a page: a promise of its entries */
  var cache = {};
  CPE.fetchHosts = function (mode, fetchFn) {
    if (cache[mode]) return cache[mode];
    var f = fetchFn || root.fetch;
    if (!f) return Promise.reject(new Error('this browser cannot fetch'));
    var p = f.call(root, CPE.HOSTLISTS_URL + mode + '.json', { credentials: 'omit', referrerPolicy: 'no-referrer' })
      .then(function (r) {
        if (!r.ok) throw new Error('the list answered ' + r.status);
        return r.json();
      })
      .then(function (data) {
        return { entries: CPE.hostEntries(mode, data), generated: str(data.generated), sources: Array.isArray(data.sources) ? data.sources : [] };
      });
    cache[mode] = p;
    p.catch(function () { delete cache[mode]; });   /* a failure is tried again next time */
    return p;
  };
})(typeof window !== 'undefined' ? window : globalThis);
