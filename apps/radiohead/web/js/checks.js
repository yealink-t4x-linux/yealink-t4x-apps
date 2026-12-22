/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * checks: what a schema cannot say about a code plug, as the RadioHead app's
 * tools/check-codeplug.py checks it (the same checks, in the same words):
 * channel ids and numbers unique across the whole file, the servers and
 * contacts channels refer to, each mode's channels on a server of its kind,
 * and a callsign each mode in the file can carry. Each problem has the path
 * of what to put right. Unlike the script, these run even when the schemas
 * have found something: they never trip over a value of the wrong kind.
 */
(function (root) {
  'use strict';
  var CPE = root.CPE = root.CPE || {};

  function list(x) { return Array.isArray(x) ? x : []; }
  function isObj(x) { return x && typeof x === 'object' && !Array.isArray(x); }
  function q(x) { return x === undefined ? 'None' : JSON.stringify(x); }

  /* the mode, the kind of server its channels need, and what the checker calls that kind */
  var SERVER_KIND = {
    m17: ['m17-net', 'an M17 reflector (m17-net)'],
    ysf: ['ysf-net', 'a YSF reflector (ysf-net)'],
    dstar: ['dstar-net', 'a D-STAR reflector (dstar-net)'],
    sdr: ['ubersdr', 'an SDR receiver (ubersdr)'],
    echolink: ['echolink-net', 'an EchoLink server (echolink-net)'],
    allstar: ['allstar-net', 'an AllStarLink one (allstar-net)']
  };
  var CONTACT_MODES = ['dmr', 'm17', 'echolink', 'allstar'];

  CPE.checks = function (cp) {
    var out = [];
    function add(path, message) { out.push({ path: path, message: message }); }
    if (!isObj(cp)) return out;
    var modes = isObj(cp.modes) ? cp.modes : {};
    var servers = list(cp.servers).filter(isObj);
    var serverIds = {};
    var kinds = {};
    servers.forEach(function (s) { serverIds[s.id] = true; kinds[s.id] = s.module; });
    /* the app takes the first server of an id: a second is never used */
    var seenServer = {};
    list(cp.servers).forEach(function (s, i) {
      if (!isObj(s) || typeof s.id !== 'string') return;
      if (seenServer[s.id]) add(['servers', i, 'id'], 'server id ' + q(s.id) + ' used twice');
      seenServer[s.id] = true;
    });
    var ids = {}, numbers = {};

    Object.keys(modes).forEach(function (mode) {
      var section = isObj(modes[mode]) ? modes[mode] : {};
      list(section.channels).forEach(function (ch, i) {
        if (!isObj(ch)) return;
        var path = ['modes', mode, 'channels', i];
        if (ch.id in ids) add(path.concat('id'), 'id also used by a channel in ' + ids[ch.id].mode + ' (channel ' + ids[ch.id].number + ')');
        else ids[ch.id] = { mode: mode, number: ch.number };
        if (ch.number in numbers) add(path.concat('number'), 'number ' + ch.number + ' also used in ' + numbers[ch.number]);
        else numbers[ch.number] = mode;
        if ('server' in ch && !serverIds[ch.server]) add(path.concat('server'), 'no server ' + q(ch.server));
      });
    });

    CONTACT_MODES.forEach(function (mode) {
      var sec = modes[mode];
      if (!isObj(sec) || sec.version !== 1) return;
      var contacts = list(sec.contacts).filter(isObj).map(function (c) { return c.id; });
      var seen = {};
      contacts.forEach(function (c, i) {
        if (seen[c]) add(['modes', mode, 'contacts', i, 'id'], 'contact id ' + q(c) + ' used twice');
        seen[c] = true;
      });
      list(sec.channels).forEach(function (ch, i) {
        if (isObj(ch) && contacts.indexOf(ch.contact) < 0) add(['modes', mode, 'channels', i, 'contact'], 'no contact ' + q(ch.contact));
      });
    });

    Object.keys(SERVER_KIND).forEach(function (mode) {
      var sec = modes[mode];
      if (!isObj(sec) || sec.version !== 1) return;
      list(sec.channels).forEach(function (ch, i) {
        if (isObj(ch) && ch.server in kinds && kinds[ch.server] !== SERVER_KIND[mode][0])
          add(['modes', mode, 'channels', i, 'server'], 'server ' + q(ch.server) + ' is not ' + SERVER_KIND[mode][1]);
      });
    });

    var call = (isObj(cp.station) && cp.station.callsign) || '';
    if (isObj(modes.m17) && modes.m17.version === 1 &&
        (!/^[A-Za-z0-9/.-][A-Za-z0-9 /.-]{0,8}$/.test(call) || ['ALL', '@ALL'].indexOf(call.toUpperCase()) >= 0))
      add(['station', 'callsign'], q(call) + ' cannot be an M17 source address (up to 9 of A-Z 0-9 - / .)');
    if (isObj(modes.ysf) && modes.ysf.version === 1 && !(call.length >= 1 && call.length <= 10))
      add(['station', 'callsign'], q(call) + " does not fit YSF's ten characters");
    if (isObj(modes.dstar) && modes.dstar.version === 1) {
      if (!(call.length >= 1 && call.length <= 7))
        add(['station', 'callsign'], q(call) + " does not fit D-STAR's seven characters (the eighth is the module)");
    }
    list(cp.servers).forEach(function (s, i) {
      if (!isObj(s)) return;
      if (s.module === 'dstar-net' && !s.designator && isObj(modes.dstar))
        add(['servers', i, 'designator'], 'a D-STAR reflector needs its callsign in designator, as XLX123');
      if (s.module === 'ubersdr' && !s.url && !s.host && isObj(modes.sdr))
        add(['servers', i, 'url'], 'an SDR receiver needs its url');
    });
    list(cp.devices).forEach(function (d, i) {
      if (isObj(d) && 'server' in d && !serverIds[d.server]) add(['devices', i, 'server'], 'no server ' + q(d.server));
    });
    var channel = isObj(cp.settings) ? cp.settings.channel : undefined;
    if (channel !== undefined && !(channel in ids)) add(['settings', 'channel'], 'no channel ' + q(channel));
    /* zones: ids of their own, each channel once and in the file */
    var zones = {};
    list(cp.zones).forEach(function (z, i) {
      if (!isObj(z)) return;
      if (z.id in zones) add(['zones', i, 'id'], 'zone id ' + q(z.id) + ' used twice');
      zones[z.id] = true;
      var seen = {};
      list(z.channels).forEach(function (c, j) {
        if (seen[c]) add(['zones', i, 'channels', j], 'channel ' + q(c) + ' twice');
        else if (!(c in ids)) add(['zones', i, 'channels', j], 'no channel ' + q(c));
        seen[c] = true;
      });
    });
    var zone = isObj(cp.settings) ? cp.settings.zone : undefined;
    if (zone !== undefined && !(zone in zones)) add(['settings', 'zone'], 'no zone ' + q(zone));
    return out;
  };

  /* everything the schemas and the checks find */
  CPE.problems = function (cp) {
    return CPE.validate(cp).concat(CPE.checks(cp));
  };
})(typeof window !== 'undefined' ? window : globalThis);
