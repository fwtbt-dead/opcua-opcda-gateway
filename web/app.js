/* OPC DA Gateway UI - ES5 compatible (XHR, no external deps) */
(function () {
  'use strict';

  // --- IE6/7 compatibility: JSON and XMLHttpRequest ---
  if (typeof window.JSON === 'undefined') window.JSON = {};
  if (typeof window.JSON.parse !== 'function') {
    window.JSON.parse = function (text) { return eval('(' + text + ')'); };
  }
  if (typeof window.JSON.stringify !== 'function') {
    window.JSON.stringify = function (value) { return jsonStringify(value); };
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
    req.send(body ? JSON.stringify(body) : null);
  }

  function setMsg(id, text, cls) {
    var el = $(id);
    el.className = 'msg' + (cls ? ' ' + cls : '');
    el.innerHTML = '';
    el.appendChild(document.createTextNode(text || ''));
  }

  function esc(s) {
    return String(s == null ? '' : s)
      .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;');
  }

  function fmtVal(v) {
    if (v === null || v === undefined) return '';
    if (typeof v === 'object') { try { return JSON.stringify(v); } catch (e) { return String(v); } }
    return String(v);
  }

  function fmtTs(ms) {
    if (!ms) return '';
    var d = new Date(ms);
    function p(n) { return n < 10 ? '0' + n : '' + n; }
    return d.getFullYear() + '-' + p(d.getMonth() + 1) + '-' + p(d.getDate()) + ' ' +
      p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds());
  }

  // ------------- config -------------
  var serverCfg = null; // last config loaded from server
  var cfgDirty = false;

  function fillConfig(c) {
    serverCfg = c;
    $('endpoint').value = c.endpoint || '';
    $('username').value = c.username || '';
    $('password').value = c.password || '';
    $('reconnectMs').value = c.reconnectMs || 5000;
    $('webPort').value = c.webPort || 8081;
  }

  function readConfig() {
    var tags = [];
    if (serverCfg && serverCfg.tags) tags = serverCfg.tags;
    return {
      endpoint: $('endpoint').value,
      username: $('username').value,
      password: $('password').value,
      reconnectMs: parseInt($('reconnectMs').value, 10) || 5000,
      webPort: serverCfg && serverCfg.webPort ? serverCfg.webPort : 8081,
      tags: tags
    };
  }

  function loadConfig() {
    xhr('GET', '/api/config', null, function (st, data) {
      if (st === 200 && data) {
        fillConfig(data);
        cfgDirty = false;
        renderTags(data.tags || []);
      } else {
        setMsg('tagMsg', 'Не удалось загрузить конфигурацию', 'err');
      }
    });
  }

  function saveConfig(cfg, cb) {
    xhr('POST', '/api/config', cfg, function (st, data) {
      if (st === 200 && data && data.ok) {
        serverCfg = cfg;
        if (cb) cb(true);
      } else {
        if (cb) cb(false);
      }
    });
  }

  // ------------- status polling -------------
  var lastStatus = null;
  function pollStatus() {
    xhr('GET', '/api/status', null, function (st, data) {
      if (st !== 200 || !data) return;
      lastStatus = data;
      var b = $('connBadge');
      var ua = data.uaState || 'unknown';
      if (ua === 'connected') { b.className = 'badge ok'; b.innerHTML = 'UA: connected'; }
      else if (ua === 'connecting') { b.className = 'badge warn'; b.innerHTML = 'UA: connecting'; }
      else if (ua === 'error') { b.className = 'badge bad'; b.innerHTML = 'UA: error'; }
      else { b.className = 'badge bad'; b.innerHTML = 'UA: ' + esc(ua); }
      if (data.daConnected === false) { b.className = 'badge bad'; b.innerHTML += ' / DA: offline'; }
      setMsg('uaMsg', (data.uaMessage || '') + (data.uaConnected ? ' [connected]' : ''), data.uaState === 'error' ? 'err' : '');
      updateValues(data.tags || []);
    });
  }

  // ------------- discover -------------
  function doDiscover() {
    var box = $('discoverBox');
    box.innerHTML = '<div class="small">Поиск...</div>';
    $('btnDiscover').disabled = true;
    xhr('POST', '/api/discover', { url: $('endpoint').value }, function (st, data) {
      $('btnDiscover').disabled = false;
      box.innerHTML = '';
      if (st !== 200 || !data) { box.innerHTML = '<div class="msg err">Ошибка discover</div>'; return; }
      var html = '';
      var eps = data.endpoints || [];
      html += '<div class="small">Endpoints [' + esc(data.endpointsStatusName || '') + ']: ' + eps.length + '</div>';
      for (var i = 0; i < eps.length; i++) {
        var e = eps[i];
        html += '<div class="discoverItem"><span class="mono">' + esc(e.endpointUrl) + '</span> ' +
          '<span class="small">' + esc(e.serverName) + ' | ' + esc(e.securityPolicyUri) + '</span> ' +
          '<button class="useEp">Use</button></div>';
      }
      var srvs = data.servers || [];
      html += '<div class="small" style="margin-top:6px">Servers [' + esc(data.findServersStatusName || '') + ']: ' + srvs.length + '</div>';
      for (var k = 0; k < srvs.length; k++) {
        var s = srvs[k];
        html += '<div class="discoverItem">' + esc(s.applicationName) + ' <span class="small mono">' + esc(s.applicationUri) + '</span></div>';
      }
      box.innerHTML = html;
      var btns = box.getElementsByTagName('button');
      var epIndex = 0;
      for (var j = 0; j < btns.length; j++) {
        if (btns[j].className === 'useEp') {
          (function (btn, url) {
            btn.onclick = function () { $('endpoint').value = url; cfgDirty = true; };
          })(btns[j], eps[epIndex].endpointUrl);
          epIndex++;
        }
      }
    });
  }

  // ------------- browse -------------
  var browsePath = []; // array of {nodeId, name}

  function browseNode(nodeId) {
    var box = $('browseBox');
    box.innerHTML = '<div class="small">Загрузка...</div>';
    xhr('POST', '/api/browse', { nodeId: nodeId || '' }, function (st, data) {
      box.innerHTML = '';
      if (st !== 200 || !data || !data.ok) {
        box.innerHTML = '<div class="msg err">' + esc((data && data.error) || 'browse failed') + '</div>';
        return;
      }
      var refs = data.references || [];
      if (!refs.length) { box.innerHTML = '<div class="small">(нет дочерних узлов)</div>'; return; }
      for (var i = 0; i < refs.length; i++) {
        var r = refs[i];
        var row = document.createElement('div');
        row.className = 'nodeRow';
        var isObj = r.nodeClass === 1; // OBJECT
        var isVar = r.nodeClass === 2; // VARIABLE
        var nm = document.createElement('span');
        nm.className = 'nm';
        nm.appendChild(document.createTextNode((isObj ? '[+] ' : '') + (r.displayName || r.browseName || r.nodeId)));
        var cls = document.createElement('span');
        cls.className = 'cls';
        cls.appendChild(document.createTextNode(isObj ? 'Object' : isVar ? 'Variable' : 'class=' + r.nodeClass + ' ' + r.nodeId));
        var use = document.createElement('button');
        use.className = 'use';
        use.appendChild(document.createTextNode('→ тег'));
        use.onclick = (function (nodeIdStr) {
          return function () { $('newNodeId').value = nodeIdStr; };
        })(r.nodeId);
        nm.onclick = (function (nodeIdStr, isObj) {
          return function () { if (isObj) browseNode(nodeIdStr); else $('newNodeId').value = nodeIdStr; };
        })(r.nodeId, isObj);
        row.appendChild(nm);
        row.appendChild(cls);
        row.appendChild(use);
        box.appendChild(row);
      }
      $('browsePath').innerHTML = nodeId ? esc(nodeId) : 'root';
    });
  }

  // ------------- tags editing -------------
  var uiTags = []; // editing model

  function renderTags(tags) {
    uiTags = [];
    for (var i = 0; i < tags.length; i++) {
      uiTags.push({ daName: tags[i].daName, uaNodeId: tags[i].uaNodeId, daType: tags[i].daType || 'auto', access: tags[i].access || 'RO' });
    }
    renderTagRows();
  }

  var DA_TYPES = ['auto', 'bool', 'int8', 'uint8', 'int16', 'uint16', 'int32', 'uint32', 'int64', 'uint64', 'float', 'double', 'string', 'datetime'];

  function makeInput(cls, value) {
    var inp = document.createElement('input');
    inp.className = cls;
    inp.value = value == null ? '' : value;
    return inp;
  }

  function makeSelect(cls, values, current) {
    var sel = document.createElement('select');
    sel.className = cls;
    for (var i = 0; i < values.length; i++) {
      var o = document.createElement('option');
      o.value = values[i];
      o.text = values[i];
      if (values[i] === current) o.selected = true;
      sel.appendChild(o);
    }
    return sel;
  }

  function renderTagRows() {
    var tb = $('tagRows');
    while (tb.rows.length) tb.deleteRow(0);
    for (var i = 0; i < uiTags.length; i++) {
      var t = uiTags[i];
      var tr = tb.insertRow(-1);
      tr._idx = i;

      var td = tr.insertCell(-1);
      td.appendChild(makeInput('eDaName', t.daName));

      td = tr.insertCell(-1);
      td.appendChild(makeInput('eNodeId', t.uaNodeId));

      td = tr.insertCell(-1);
      td.appendChild(makeSelect('eDaType', DA_TYPES, t.daType));

      td = tr.insertCell(-1);
      td.appendChild(makeSelect('eAccess', ['RO', 'RW'], t.access));

      td = tr.insertCell(-1); td.className = 'cVal'; td.appendChild(document.createTextNode('-'));
      td = tr.insertCell(-1); td.className = 'cQual'; td.appendChild(document.createTextNode('-'));
      td = tr.insertCell(-1); td.className = 'cStatus'; td.appendChild(document.createTextNode('-'));

      td = tr.insertCell(-1);
      var del = document.createElement('button');
      del.className = 'delBtn';
      del.appendChild(document.createTextNode('X'));
      td.appendChild(del);
    }
    syncUiTagsFromDom();
    // hook events
    var rows = tb.getElementsByTagName('tr');
    for (var r = 0; r < rows.length; r++) {
      (function (row) {
        var inputs = row.getElementsByTagName('input');
        var selects = row.getElementsByTagName('select');
        for (var k = 0; k < inputs.length; k++) inputs[k].onchange = syncUiTagsFromDom;
        for (var s = 0; s < selects.length; s++) selects[s].onchange = syncUiTagsFromDom;
        var del = row.getElementsByTagName('button')[0];
        del.onclick = function () {
          var idx = row._idx;
          uiTags.splice(idx, 1);
          renderTagRows();
        };
      })(rows[r]);
    }
  }

  function syncUiTagsFromDom() {
    var rows = $('tagRows').getElementsByTagName('tr');
    for (var r = 0; r < rows.length; r++) {
      var idx = rows[r]._idx;
      if (typeof idx !== 'number' || !uiTags[idx]) continue;
      var ins = rows[r].getElementsByTagName('input');
      var sels = rows[r].getElementsByTagName('select');
      uiTags[idx].daName = ins[0].value;
      uiTags[idx].uaNodeId = ins[1].value;
      uiTags[idx].daType = sels[0].value;
      uiTags[idx].access = sels[1].value;
    }
  }

  function updateValues(tags) {
    var rows = $('tagRows').getElementsByTagName('tr');
    for (var r = 0; r < rows.length; r++) {
      var idx = rows[r]._idx;
      var t = uiTags[idx];
      if (!t) continue;
      var found = null;
      for (var i = 0; i < tags.length; i++) {
        if (tags[i].daName === t.daName) { found = tags[i]; break; }
      }
      var cells = rows[r].getElementsByTagName('td');
      if (!cells || cells.length < 8) continue;
      var cVal = cells[4], cQual = cells[5], cSt = cells[6];
      if (!found) { cVal.innerHTML = '-'; cQual.innerHTML = '-'; cSt.innerHTML = ''; continue; }
      cVal.innerHTML = esc(found.hasValue ? fmtVal(found.value) : '') + (found.vtype ? ' <span class="small">(' + esc(found.vtype) + ')</span>' : '');
      var qn = found.quality >= 192 ? 'good' : found.quality >= 64 ? 'uncertain' : 'bad';
      cQual.innerHTML = '<span class="q' + qn + '">' + esc(found.qualityName || qn) + ' (' + found.quality + ')</span>';
      cSt.innerHTML = esc(found.status || '') + ' <span class="small">' + esc(fmtTs(found.ts)) + '</span>';
    }
  }

  function addTag() {
    syncUiTagsFromDom();
    var nid = $('newNodeId').value.replace(/^\s+|\s+$/g, '');
    var name = $('newDaName').value.replace(/^\s+|\s+$/g, '');
    if (!nid || !name) { setMsg('tagMsg', 'Укажите NodeId и имя DA тега', 'err'); return; }
    for (var i = 0; i < uiTags.length; i++) {
      if (uiTags[i].daName === name) { setMsg('tagMsg', 'Тег с таким именем уже есть', 'err'); return; }
    }
    uiTags.push({ daName: name, uaNodeId: nid, daType: $('newDaType').value, access: $('newAccess').value });
    renderTagRows();
    $('newNodeId').value = '';
    $('newDaName').value = '';
    setMsg('tagMsg', 'Тег добавлен. Нажмите «Применить маппинг» для сохранения.', 'ok');
  }

  function saveTags() {
    syncUiTagsFromDom();
    var cfg = readConfig();
    cfg.tags = uiTags;
    for (var i = 0; i < cfg.tags.length; i++) {
      if (!cfg.tags[i].daName || !cfg.tags[i].uaNodeId) {
        setMsg('tagMsg', 'Заполните имя и NodeId для всех тегов', 'err');
        return;
      }
    }
    setMsg('tagMsg', 'Сохранение...', '');
    saveConfig(cfg, function (ok) {
      if (ok) setMsg('tagMsg', 'Маппинг сохранён (' + cfg.tags.length + ' тегов), переподключение UA...', 'ok');
      else setMsg('tagMsg', 'Ошибка сохранения', 'err');
    });
  }

  // ------------- wire up -------------
  $('endpoint').onchange = function () { cfgDirty = true; };
  $('username').onchange = function () { cfgDirty = true; };
  $('password').onchange = function () { cfgDirty = true; };
  $('reconnectMs').onchange = function () { cfgDirty = true; };

  $('btnDiscover').onclick = doDiscover;
  $('btnSave').onclick = function () {
    syncUiTagsFromDom();
    var cfg = readConfig();
    cfg.tags = uiTags;
    setMsg('uaMsg', 'Сохранение...', '');
    saveConfig(cfg, function (ok) {
      if (ok) setMsg('uaMsg', 'Сохранено. Подключение...', 'ok');
      else setMsg('uaMsg', 'Ошибка сохранения', 'err');
    });
  };
  $('btnReconnect').onclick = function () { xhr('POST', '/api/reconnect', {}, function () {}); };
  $('btnBrowseRoot').onclick = function () { browseNode(''); };
  $('btnAddTag').onclick = addTag;
  $('btnSaveTags').onclick = saveTags;

  loadConfig();
  browseNode('');
  pollStatus();
  setInterval(pollStatus, 1000);
})();
