/* OPC DA Gateway bundle UI - ES5/IE6-8 compatible; lazy expandable tag tree */
(function () {
  var $ = GW.$;
  var postJson = GW.postJson;
  var getJson = GW.getJson;
  var esc = GW.esc;
  var trim = GW.trim;
  var fmtVal = GW.fmtVal;
  var fmtTs = GW.fmtTs;
  var setMsg = GW.setMsg;

  // ---------------- config / bundle info ----------------
  var serverCfg = null;

  function fillBundleInfo(c) {
    var title = (c.name || c.id || '') + '';
    $('bundleTitle').innerHTML = c.id ? ('— ' + esc(title) + ' [' + esc(c.id) + ']') : '';
    var parts = [];
    if (c.da) {
      parts.push('DA: ' + (c.da.displayName || '') + ' [' + (c.da.progId || '') + '] ' + (c.da.clsid || ''));
    }
    if (c.serviceName) parts.push('служба: ' + c.serviceName);
    if (c.pipeName) parts.push('pipe: ' + c.pipeName);
    if (c.webPort) parts.push('web: ' + c.webPort);
    if (c.legacy) parts.push('legacy config.json');
    $('bundleInfo').innerHTML = esc(parts.join('  |  '));
    if (c.managerUrl) $('managerLink').href = c.managerUrl;
  }

  function fillConfig(c) {
    serverCfg = c;
    $('endpoint').value = c.endpoint || '';
    $('username').value = c.username || '';
    $('password').value = c.password || '';
    $('reconnectMs').value = c.reconnectMs || 5000;
    $('webPort').value = c.webPort || '';
    fillBundleInfo(c);
  }

  function readConfig() {
    var tags = [];
    if (serverCfg && serverCfg.tags) tags = serverCfg.tags;
    return {
      endpoint: trim($('endpoint').value),
      username: trim($('username').value),
      password: $('password').value,
      reconnectMs: parseInt($('reconnectMs').value, 10) || 5000,
      webPort: serverCfg && serverCfg.webPort ? serverCfg.webPort : 8082,
      tags: tags
    };
  }

  function loadConfig() {
    getJson('/api/config', function (data) {
      if (data) {
        fillConfig(data);
        renderTags(data.tags || []);
      } else {
        setMsg('tagMsg', 'Не удалось загрузить конфигурацию', 'err');
      }
    });
  }

  function saveConfig(cfg, cb) {
    postJson('/api/config', cfg, function (data) {
      if (data && data.ok) {
        serverCfg = cfg;
        if (cb) cb(true, data);
      } else {
        if (cb) cb(false, data);
      }
    });
  }

  // ---------------- status polling ----------------
  function pollStatus() {
    getJson('/api/status', function (data) {
      if (!data) return;
      var b = $('connBadge');
      var ua = data.uaState || 'unknown';
      var cls = 'badge ';
      var txt = 'UA: ' + ua;
      if (ua === 'connected') cls += 'ok';
      else if (ua === 'connecting') cls += 'warn';
      else cls += 'bad';
      if (data.daConnected === false) { cls = 'badge bad'; txt += ' / DA: offline'; }
      else if (data.daConnected) txt += ' / DA: ok';
      b.className = cls;
      b.innerHTML = esc(txt);
      setMsg('uaMsg', (data.uaMessage || '') + (data.uaConnected ? ' [connected]' : ''),
        ua === 'error' ? 'err' : '');
      if (data.bundle && data.bundle.id && serverCfg && serverCfg.id !== data.bundle.id) {
        fillBundleInfo({
          id: data.bundle.id, name: data.bundle.name, da: data.bundle.da,
          serviceName: data.bundle.serviceName, pipeName: data.bundle.pipeName,
          webPort: data.bundle.webPort, managerUrl: data.managerUrl
        });
      } else if (data.managerUrl) {
        $('managerLink').href = data.managerUrl;
      }
      updateValues(data.tags || []);
    });
  }

  // ---------------- discover ----------------
  function doDiscover() {
    var box = $('discoverBox');
    box.innerHTML = '<div class="small">Поиск...</div>';
    $('btnDiscover').disabled = true;
    postJson('/api/discover', { url: $('endpoint').value }, function (data) {
      $('btnDiscover').disabled = false;
      box.innerHTML = '';
      if (!data) { box.innerHTML = '<div class="msg err">Ошибка discover</div>'; return; }
      var html = '';
      var eps = data.endpoints || [];
      html += '<div class="small">Endpoints [' + esc(data.endpointsStatusName || '') + ']: ' + eps.length + '</div>';
      for (var i = 0; i < eps.length; i++) {
        var e = eps[i];
        html += '<div class="discoverItem"><span class="mono">' + esc(e.endpointUrl) + '</span> ' +
          '<span class="small">' + esc(e.serverName) + ' | ' + esc(e.securityPolicyUri) + '</span> ' +
          '<button class="useEp" rel="' + esc(e.endpointUrl) + '">Use</button></div>';
      }
      var srvs = data.servers || [];
      html += '<div class="small" style="margin-top:6px">Servers [' + esc(data.findServersStatusName || '') + ']: ' + srvs.length + '</div>';
      for (var k = 0; k < srvs.length; k++) {
        var s = srvs[k];
        html += '<div class="discoverItem">' + esc(s.applicationName) + ' <span class="small mono">' + esc(s.applicationUri) + '</span></div>';
      }
      box.innerHTML = html;
      var btns = box.getElementsByTagName('button');
      for (var j = 0; j < btns.length; j++) {
        if (btns[j].className === 'useEp') {
          btns[j].onclick = (function (btn) {
            return function () { $('endpoint').value = btn.getAttribute('rel') || ''; };
          })(btns[j]);
        }
      }
    });
  }

  // ---------------- lazy expandable UA tree ----------------
  var TREE_PAGE = 200;
  var treeNodes = {}; // nodeId -> node
  var treeRoot = [];  // top-level node objects

  function makeNode(ref, parentId) {
    var node = {
      nodeId: ref.nodeId || '',
      name: ref.displayName || ref.browseName || ref.nodeId || '(?)',
      nodeClass: ref.nodeClass || 0,
      parentId: parentId || '',
      expandable: ref.nodeClass !== 2, // Variables are leaves; everything else can be expanded
      children: null,
      loaded: false,
      loading: false,
      expanded: false,
      error: '',
      shown: 0,
      row: null,
      childBox: null,
      toggle: null,
      moreRow: null
    };
    return node;
  }

  function nodeClassLabel(node) {
    if (node.nodeClass === 1) return 'Object';
    if (node.nodeClass === 2) return 'Variable';
    return 'class=' + node.nodeClass;
  }

  function pickNode(node) {
    $('newNodeId').value = node.nodeId;
    var nm = $('newDaName');
    if (nm && !trim(nm.value)) {
      // pre-fill DA tag name with the browse name; user can edit
      nm.value = node.name;
    }
    if (nm) { try { nm.focus(); } catch (e) {} }
  }

  function buildNodeElement(node, depth) {
    var row = document.createElement('div');
    row.className = 'tRow';
    row.style.paddingLeft = (depth * 12) + 'px';
    node.row = row;

    var toggle = document.createElement('span');
    toggle.className = node.expandable ? 'tToggle' : 'tToggleEmpty';
    toggle.appendChild(document.createTextNode(node.expandable ? '+' : ''));
    if (node.expandable) {
      toggle.onclick = function () { toggleNode(node, depth); };
    }
    row.appendChild(toggle);
    node.toggle = toggle;

    var nm = document.createElement('span');
    nm.className = node.expandable ? 'tObjName' : 'tVarName';
    nm.appendChild(document.createTextNode(node.name));
    nm.onclick = function () {
      if (node.expandable) toggleNode(node, depth);
      else pickNode(node);
    };
    row.appendChild(nm);

    var cls = document.createElement('span');
    cls.className = 'tClass';
    cls.appendChild(document.createTextNode(nodeClassLabel(node)));
    row.appendChild(cls);

    var nid = document.createElement('span');
    nid.className = 'tNodeId mono';
    nid.appendChild(document.createTextNode(node.nodeId));
    row.appendChild(nid);

    if (!node.expandable) {
      var pick = document.createElement('button');
      pick.className = 'tPick';
      pick.appendChild(document.createTextNode('\u2192 \u0442\u0435\u0433'));
      pick.onclick = function () { pickNode(node); };
      row.appendChild(pick);
    }

    var box = document.createElement('div');
    box.style.display = 'none';
    node.childBox = box;

    var wrap = document.createElement('div');
    wrap.appendChild(row);
    wrap.appendChild(box);
    node.wrap = wrap;
    return wrap;
  }

  function appendBatch(node, depth, start) {
    var end = Math.min(node.children.length, start + TREE_PAGE);
    for (var i = start; i < end; i++) {
      var child = node.children[i];
      node.childBox.appendChild(buildNodeElement(child, depth + 1));
    }
    node.shown = end;
    if (node.moreRow && node.moreRow.parentNode) {
      node.moreRow.parentNode.removeChild(node.moreRow);
      node.moreRow = null;
    }
    if (end < node.children.length) {
      var more = document.createElement('div');
      more.className = 'tMore';
      more.style.paddingLeft = ((depth + 1) * 12 + 13) + 'px';
      more.appendChild(document.createTextNode(
        '\u041f\u043e\u043a\u0430\u0437\u0430\u0442\u044c \u0435\u0449\u0451 (' +
        (node.children.length - end) + ')'));
      more.onclick = function () { appendBatch(node, depth, node.shown); applyFilter(); };
      node.childBox.appendChild(more);
      node.moreRow = more;
    }
    applyFilter();
  }

  function loadChildren(node, depth) {
    node.loading = true;
    node.childBox.innerHTML = '';
    var ld = document.createElement('div');
    ld.className = 'tLoading';
    ld.style.paddingLeft = ((depth + 1) * 12 + 13) + 'px';
    ld.appendChild(document.createTextNode('\u0437\u0430\u0433\u0440\u0443\u0437\u043a\u0430...'));
    node.childBox.appendChild(ld);
    postJson('/api/browse', { nodeId: node.nodeId }, function (data) {
      node.loading = false;
      node.childBox.innerHTML = '';
      if (!data || !data.ok) {
        node.loaded = false;
        node.error = (data && data.error) ? data.error : 'browse failed';
        var er = document.createElement('div');
        er.className = 'tErr';
        er.style.paddingLeft = ((depth + 1) * 12 + 13) + 'px';
        er.appendChild(document.createTextNode('\u041e\u0448\u0438\u0431\u043a\u0430: ' + node.error));
        node.childBox.appendChild(er);
        return;
      }
      var refs = data.references || [];
      node.children = [];
      for (var i = 0; i < refs.length; i++) {
        var c = makeNode(refs[i], node.nodeId);
        node.children.push(c);
        if (c.nodeId) treeNodes[c.nodeId] = c;
      }
      node.loaded = true;
      node.error = '';
      if (!node.children.length) {
        var none = document.createElement('div');
        none.className = 'small';
        none.style.paddingLeft = ((depth + 1) * 12 + 13) + 'px';
        none.appendChild(document.createTextNode('(\u043d\u0435\u0442 \u0434\u043e\u0447\u0435\u0440\u043d\u0438\u0445 \u0443\u0437\u043b\u043e\u0432)'));
        node.childBox.appendChild(none);
        return;
      }
      appendBatch(node, depth, 0);
    });
  }

  function toggleNode(node, depth) {
    if (!node.expandable) { pickNode(node); return; }
    if (node.expanded) {
      node.expanded = false;
      node.childBox.style.display = 'none';
      if (node.toggle) node.toggle.innerHTML = '+';
      return;
    }
    node.expanded = true;
    node.childBox.style.display = '';
    if (node.toggle) node.toggle.innerHTML = '-';
    if (!node.loaded && !node.loading) {
      loadChildren(node, depth);
    }
  }

  function loadRoot() {
    treeNodes = {};
    treeRoot = [];
    var box = $('browseBox');
    box.innerHTML = '<div class="small">Загрузка корня...</div>';
    $('browsePath').innerHTML = 'root';
    postJson('/api/browse', { nodeId: '' }, function (data) {
      box.innerHTML = '';
      if (!data || !data.ok) {
        box.innerHTML = '<div class="msg err">' + esc((data && data.error) || 'browse failed') + '</div>';
        return;
      }
      var refs = data.references || [];
      if (!refs.length) {
        box.innerHTML = '<div class="small">(\u043d\u0435\u0442 \u0434\u043e\u0447\u0435\u0440\u043d\u0438\u0445 \u0443\u0437\u043b\u043e\u0432)</div>';
        return;
      }
      for (var i = 0; i < refs.length; i++) {
        var node = makeNode(refs[i], '');
        treeRoot.push(node);
        if (node.nodeId) treeNodes[node.nodeId] = node;
        box.appendChild(buildNodeElement(node, 0));
      }
      applyFilter();
    });
  }

  function collapseAll() {
    for (var id in treeNodes) {
      if (!Object.prototype.hasOwnProperty.call(treeNodes, id)) continue;
      var node = treeNodes[id];
      if (node.expanded) {
        node.expanded = false;
        if (node.childBox) node.childBox.style.display = 'none';
        if (node.toggle) node.toggle.innerHTML = '+';
      }
    }
    applyFilter();
  }

  function applyFilter() {
    var f = '';
    try { f = trim($('treeFilter').value).toLowerCase(); } catch (e) {}
    for (var id in treeNodes) {
      if (!Object.prototype.hasOwnProperty.call(treeNodes, id)) continue;
      var node = treeNodes[id];
      if (!node.row) continue;
      if (!f) {
        node.row.style.display = '';
      } else {
        var hay = (node.name + ' ' + node.nodeId).toLowerCase();
        node.row.style.display = hay.indexOf(f) >= 0 ? '' : 'none';
      }
    }
  }

  // ---------------- tags editing ----------------
  var uiTags = [];
  var DA_TYPES = ['auto', 'bool', 'int8', 'uint8', 'int16', 'uint16', 'int32', 'uint32',
    'int64', 'uint64', 'float', 'double', 'string', 'datetime'];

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

  function renderTags(tags) {
    uiTags = [];
    for (var i = 0; i < tags.length; i++) {
      uiTags.push({
        daName: tags[i].daName || '',
        uaNodeId: tags[i].uaNodeId || '',
        daType: tags[i].daType || 'auto',
        access: tags[i].access || 'RO'
      });
    }
    renderTagRows();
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
      del.className = 'delBtn smallBtn';
      del.appendChild(document.createTextNode('X'));
      td.appendChild(del);
    }
    syncUiTagsFromDom();
    // hook direct on created inputs (no need to scan all rows)
    for (var r = 0; r < tb.rows.length; r++) {
      (function (row) {
        var inputs = row.getElementsByTagName('input');
        var selects = row.getElementsByTagName('select');
        for (var k = 0; k < inputs.length; k++) inputs[k].onchange = syncUiTagsFromDom;
        for (var s = 0; s < selects.length; s++) selects[s].onchange = syncUiTagsFromDom;
        var del = row.getElementsByTagName('button')[0];
        if (del) {
          del.onclick = function () {
            var idx = row._idx;
            if (idx >= 0 && idx < uiTags.length) {
              uiTags.splice(idx, 1);
              renderTagRows();
            }
          };
        }
      })(tb.rows[r]);
    }
  }

  function syncUiTagsFromDom() {
    var rows = $('tagRows').getElementsByTagName('tr');
    for (var r = 0; r < rows.length; r++) {
      var idx = rows[r]._idx;
      if (typeof idx !== 'number' || !uiTags[idx]) continue;
      var ins = rows[r].getElementsByTagName('input');
      var sels = rows[r].getElementsByTagName('select');
      if (ins.length >= 2) {
        uiTags[idx].daName = ins[0].value;
        uiTags[idx].uaNodeId = ins[1].value;
      }
      if (sels.length >= 2) {
        uiTags[idx].daType = sels[0].value;
        uiTags[idx].access = sels[1].value;
      }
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
      if (!found) {
        cVal.innerHTML = '-';
        cQual.innerHTML = '-';
        cSt.innerHTML = '';
        continue;
      }
      cVal.innerHTML = esc(found.hasValue ? fmtVal(found.value) : '') +
        (found.vtype ? ' <span class="small">(' + esc(found.vtype) + ')</span>' : '');
      var qn = found.quality >= 192 ? 'good' : found.quality >= 64 ? 'uncertain' : 'bad';
      cQual.innerHTML = '<span class="q' + qn + '">' + esc(found.qualityName || qn) +
        ' (' + esc(found.quality) + ')</span>';
      cSt.innerHTML = esc(found.status || '') + ' <span class="small">' + esc(fmtTs(found.ts)) + '</span>';
    }
  }

  function addTag() {
    syncUiTagsFromDom();
    var nid = trim($('newNodeId').value);
    var name = trim($('newDaName').value);
    if (!nid || !name) { setMsg('tagMsg', 'Укажите NodeId и имя DA тега', 'err'); return; }
    for (var i = 0; i < uiTags.length; i++) {
      if (uiTags[i].daName === name) { setMsg('tagMsg', 'Тег с таким именем уже есть', 'err'); return; }
    }
    uiTags.push({
      daName: name, uaNodeId: nid,
      daType: $('newDaType').value, access: $('newAccess').value
    });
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
      if (!trim(cfg.tags[i].daName) || !trim(cfg.tags[i].uaNodeId)) {
        setMsg('tagMsg', 'Заполните имя и NodeId для всех тегов', 'err');
        return;
      }
    }
    setMsg('tagMsg', 'Сохранение...', '');
    saveConfig(cfg, function (ok, data) {
      if (ok) setMsg('tagMsg', 'Маппинг сохранён (' + cfg.tags.length + ' тегов), подключение UA...', 'ok');
      else setMsg('tagMsg', 'Ошибка сохранения' + (data && data.error ? ': ' + data.error : ''), 'err');
    });
  }

  // ---------------- wire up ----------------
  $('btnDiscover').onclick = doDiscover;
  $('btnSave').onclick = function () {
    syncUiTagsFromDom();
    var cfg = readConfig();
    cfg.tags = uiTags;
    setMsg('uaMsg', 'Сохранение...', '');
    saveConfig(cfg, function (ok, data) {
      if (ok) setMsg('uaMsg', 'Сохранено. Подключение...', 'ok');
      else setMsg('uaMsg', 'Ошибка сохранения' + (data && data.error ? ': ' + data.error : ''), 'err');
    });
  };
  $('btnReconnect').onclick = function () { postJson('/api/reconnect', {}, function () {}); };
  $('btnBrowseRoot').onclick = loadRoot;
  $('btnCollapseAll').onclick = collapseAll;
  $('btnAddTag').onclick = addTag;
  $('btnSaveTags').onclick = saveTags;
  $('treeFilter').onkeyup = applyFilter;
  $('treeFilter').onchange = applyFilter;

  loadConfig();
  loadRoot();
  pollStatus();
  setInterval(pollStatus, 1000);
})();
