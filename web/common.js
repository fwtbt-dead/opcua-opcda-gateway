/* OPC DA Gateway common UI helpers - ES5 / IE6-8 compatible (XHR + ActiveX fallback) */
(function (global) {
  if (typeof global.JSON === 'undefined') global.JSON = {};
  if (typeof global.JSON.parse !== 'function') {
    global.JSON.parse = function (text) { return eval('(' + text + ')'); };
  }
  function jsonStringify(value) {
    if (value === null || typeof value === 'undefined' || typeof value === 'function') return 'null';
    var t = typeof value;
    if (t === 'number') return isFinite(value) ? String(value) : 'null';
    if (t === 'boolean') return value ? 'true' : 'false';
    if (t === 'string') {
      return '"' + value.replace(/\\/g, '\\\\').replace(/"/g, '\\"')
        .replace(/\r/g, '\\r').replace(/\n/g, '\\n').replace(/\t/g, '\\t')
        .replace(/\u0008/g, '\\b').replace(/\f/g, '\\f') + '"';
    }
    if (Object.prototype.toString.call(value) === '[object Array]') {
      var arr = [];
      for (var i = 0; i < value.length; i++) arr.push(jsonStringify(value[i]));
      return '[' + arr.join(',') + ']';
    }
    var parts = [];
    for (var k in value) {
      if (Object.prototype.hasOwnProperty.call(value, k)) {
        parts.push(jsonStringify(k) + ':' + jsonStringify(value[k]));
      }
    }
    return '{' + parts.join(',') + '}';
  }
  if (typeof global.JSON.stringify !== 'function') global.JSON.stringify = jsonStringify;

  function newXhr() {
    try {
      if (typeof XMLHttpRequest !== 'undefined') return new XMLHttpRequest();
    } catch (e) {}
    try { return new ActiveXObject('Msxml2.XMLHTTP'); } catch (e2) {}
    return new ActiveXObject('Microsoft.XMLHTTP');
  }

  function $(id) { return document.getElementById(id); }

  function xhr(method, url, body, cb) {
    var req;
    try { req = newXhr(); } catch (e) { cb(0, null, ''); return; }
    if (method === 'GET') {
      url += (url.indexOf('?') >= 0 ? '&' : '?') + '_=' + (new Date()).getTime();
    }
    req.open(method, url, true);
    if (method === 'POST') req.setRequestHeader('Content-Type', 'application/json');
    req.onreadystatechange = function () {
      if (req.readyState !== 4) return;
      var status = 0;
      var text = '';
      try { status = req.status; text = req.responseText || ''; } catch (e) {}
      var data = null;
      try { data = JSON.parse(text); } catch (e2) { data = null; }
      cb(status, data, text);
    };
    try { req.send(body ? JSON.stringify(body) : null); } catch (e3) { cb(0, null, ''); }
  }

  function getJson(url, cb) {
    xhr('GET', url, null, function (st, data) { cb(st === 200 ? data : null, st, data); });
  }

  function postJson(url, obj, cb) {
    xhr('POST', url, obj, function (st, data) { cb(st === 200 ? data : null, st, data); });
  }

  function setMsg(id, text, cls) {
    var el = $(id);
    if (!el) return;
    el.className = 'msg' + (cls ? ' ' + cls : '');
    el.innerHTML = '';
    el.appendChild(document.createTextNode(text || ''));
  }

  function esc(s) {
    return String(s == null ? '' : s)
      .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;');
  }

  function trim(s) {
    return String(s == null ? '' : s).replace(/^\s+|\s+$/g, '');
  }

  function fmtVal(v) {
    if (v === null || v === undefined) return '';
    if (typeof v === 'object') { try { return JSON.stringify(v); } catch (e) { return String(v); } }
    return String(v);
  }

  function pad2(n) { return n < 10 ? '0' + n : '' + n; }

  function fmtTs(ms) {
    if (!ms) return '';
    var d = new Date(ms);
    return d.getFullYear() + '-' + pad2(d.getMonth() + 1) + '-' + pad2(d.getDate()) + ' ' +
      pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds());
  }

  function fmtUptime(sec) {
    if (!sec && sec !== 0) return '';
    sec = Math.floor(sec);
    var d = Math.floor(sec / 86400); sec -= d * 86400;
    var h = Math.floor(sec / 3600); sec -= h * 3600;
    var m = Math.floor(sec / 60); var s = sec - m * 60;
    return (d ? d + 'д ' : '') + pad2(h) + ':' + pad2(m) + ':' + pad2(s);
  }

  function byId(list, id) {
    for (var i = 0; i < list.length; i++) if (list[i].id === id) return list[i];
    return null;
  }

  global.GW = {
    $: $,
    xhr: xhr,
    getJson: getJson,
    postJson: postJson,
    setMsg: setMsg,
    esc: esc,
    trim: trim,
    fmtVal: fmtVal,
    fmtTs: fmtTs,
    fmtUptime: fmtUptime,
    byId: byId
  };
})(window);
