/* SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * validate: JSON Schema (2020-12) for the code plug's schemas, with nothing
 * else to load. Only what those schemas use: type, const, enum, required,
 * properties, additionalProperties, items, minimum, maximum, minLength,
 * maxLength, pattern, maxItems, allOf, anyOf and $ref, by $id (urn:...),
 * with a #/$defs/... part, or within one schema. "description", "default"
 * and the rest are words for people. Each problem comes with the path to
 * the value at fault, as ["modes", "dmr", "channels", 3, "slot"].
 */
(function (root) {
  'use strict';
  var CPE = root.CPE = root.CPE || {};

  function typeOf(v) {
    if (v === null) return 'null';
    if (Array.isArray(v)) return 'array';
    if (typeof v === 'number') return Number.isInteger(v) ? 'integer' : 'number';
    return typeof v;
  }

  function typeOk(v, t) {
    var vt = typeOf(v);
    if (Array.isArray(t)) return t.some(function (x) { return typeOk(v, x); });
    if (t === 'number') return vt === 'number' || vt === 'integer';
    return vt === t;
  }

  /* a $ref: "#/$defs/x" in the schema it is in, "urn:...", or "urn:...#/$defs/x" */
  function resolve(ref, base, schemas) {
    var hash = ref.indexOf('#');
    var id = hash < 0 ? ref : ref.slice(0, hash);
    var frag = hash < 0 ? '' : ref.slice(hash + 1);
    var doc = id ? schemas[id] : base;
    if (!doc) return { schema: null, base: base };
    var s = doc;
    frag.split('/').filter(Boolean).forEach(function (part) { s = s && s[part]; });
    return { schema: s || null, base: doc };
  }

  function same(a, b) { return JSON.stringify(a) === JSON.stringify(b); }

  function check(v, s, base, schemas, path, out) {
    if (!s || s === true) return;
    if (s === false) { out.push({ path: path, message: 'not allowed here' }); return; }
    if (s.$ref) {
      var r = resolve(s.$ref, base, schemas);
      if (!r.schema) out.push({ path: path, message: 'the schema has no ' + s.$ref });
      else check(v, r.schema, r.base, schemas, path, out);
    }
    if (s.allOf) s.allOf.forEach(function (x) { check(v, x, base, schemas, path, out); });
    if (s.anyOf) {
      var fits = s.anyOf.some(function (x) { var o = []; check(v, x, base, schemas, path, o); return !o.length; });
      if (!fits) {
        var wants = s.anyOf.map(function (x) { return x.required ? x.required.join(' and ') : 'another form'; });
        out.push({ path: path, message: 'needs ' + wants.join(', or ') });
      }
    }
    if ('const' in s && !same(v, s.const)) out.push({ path: path, message: 'must be ' + JSON.stringify(s.const) });
    if (s.enum && !s.enum.some(function (x) { return same(v, x); }))
      out.push({ path: path, message: 'must be one of ' + s.enum.map(function (x) { return JSON.stringify(x); }).join(', ') });
    if (s.type && !typeOk(v, s.type)) {
      out.push({ path: path, message: 'must be ' + (s.type === 'integer' ? 'a whole number' : s.type === 'object' ? 'an object' : s.type === 'array' ? 'a list' : 'a ' + s.type) });
      return;   /* nothing more makes sense of a value of the wrong kind */
    }
    var t = typeOf(v);
    if (t === 'integer' || t === 'number') {
      if (typeof s.minimum === 'number' && v < s.minimum) out.push({ path: path, message: 'must be at least ' + s.minimum });
      if (typeof s.maximum === 'number' && v > s.maximum) out.push({ path: path, message: 'must be at most ' + s.maximum });
    }
    if (t === 'string') {
      var len = Array.from(v).length;
      if (typeof s.minLength === 'number' && len < s.minLength) out.push({ path: path, message: s.minLength === 1 ? 'must not be empty' : 'must be at least ' + s.minLength + ' characters' });
      if (typeof s.maxLength === 'number' && len > s.maxLength) out.push({ path: path, message: 'must be at most ' + s.maxLength + ' characters' });
      if (s.pattern && !new RegExp(s.pattern, 'u').test(v)) out.push({ path: path, message: 'is not in the right form' + (s.description ? '' : ' (' + s.pattern + ')') });
    }
    if (t === 'array') {
      if (typeof s.maxItems === 'number' && v.length > s.maxItems) out.push({ path: path, message: 'the app uses the first ' + s.maxItems + ' only' });
      if (s.items) v.forEach(function (x, i) { check(x, s.items, base, schemas, path.concat(i), out); });
    }
    if (t === 'object') {
      (s.required || []).forEach(function (k) {
        if (!(k in v)) out.push({ path: path.concat(k), message: 'is needed' });
      });
      var props = s.properties || {};
      Object.keys(v).forEach(function (k) {
        if (k in props) check(v[k], props[k], base, schemas, path.concat(k), out);
        else if (s.additionalProperties !== undefined) check(v[k], s.additionalProperties, base, schemas, path.concat(k), out);
      });
    }
  }

  /* every problem the schemas see in a code plug */
  CPE.validate = function (cp, schemas) {
    schemas = schemas || CPE.schemas;
    var out = [];
    var top = schemas['urn:yealink-t48s:radio:codeplug:2'];
    check(cp, top, top, schemas, [], out);
    return out;
  };

  /* the schema that describes the value at path, for its words and limits */
  CPE.schemaAt = function (path, schemas) {
    schemas = schemas || CPE.schemas;
    var base = schemas['urn:yealink-t48s:radio:codeplug:2'], s = base;
    function deref(x) {
      var guard = 0;
      while (x && x.$ref && guard++ < 10) {
        var r = resolve(x.$ref, base, schemas);
        var merged = Object.assign({}, r.schema || {}, x);
        delete merged.$ref;
        base = r.base;
        x = merged;
      }
      /* a channel's own schema lists its mode's members; channel_base the rest */
      if (x && x.allOf) {
        var m = Object.assign({}, x);
        m.properties = Object.assign({}, x.properties || {});
        x.allOf.forEach(function (y) {
          var b = deref(y);
          if (b && b.properties) Object.keys(b.properties).forEach(function (k) { if (!(k in m.properties)) m.properties[k] = b.properties[k]; });
        });
        delete m.allOf;
        x = m;
      }
      return x;
    }
    s = deref(s);
    for (var i = 0; i < path.length && s; i++) {
      var p = path[i];
      if (typeof p === 'number') s = deref(s.items);
      else s = deref((s.properties && s.properties[p]) || (typeof s.additionalProperties === 'object' ? s.additionalProperties : null));
    }
    return s || null;
  };
})(typeof window !== 'undefined' ? window : globalThis);
