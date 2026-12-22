/* OPC DA Gateway manager UI - ES5/IE6-8 compatible */
(function () {
  var $ = GW.$;
  var getJson = GW.getJson;
  var postJson = GW.postJson;
  var esc = GW.esc;
  var trim = GW.trim;
  var setMsg = GW.setMsg;

  var bundles = [];
  var editingId = '';
  var logIdsKey = '';
  var lastLogKey = '';
  var pollBusy = false;

  function fmt(t, c) { setMsg('globalMsg', t, c); }

  function badge(text, cls) {
    return '<span class="badge ' + cls + '">' + esc(text) + '</span> ';
  }

  function stateBadge(b) {
    var h = '';
    if (b.running) h += badge('\u0437\u0430\u043f\u0443\u0449\u0435\u043d\u0430', 'ok');
    else h += badge('\u043e\u0441\u0442\u0430\u043d\u043e\u0432\u043b\u0435\u043d\u0430', 'bad');
    if (b.running) {
      var ua = b.uaState || 'unknown';
      if (b.uaConnected) h += badge('UA: ' + ua, 'ok');
      else if (ua === 'connecting') h += badge('UA: ' + ua, 'warn');
      else h += badge('UA: ' + ua, 'bad');
      if (b.daConnected) h += badge('DA: ok', 'ok');
      else h += badge('DA: offline', 'bad');
    }
    if (b.serviceInstalled) {
      if (b.serviceRunning) h += badge('\u0441\u043b\u0443\u0436\u0431\u0430: ' + b.serviceState, 'ok');
      else h += badge('\u0441\u043b\u0443\u0436\u0431\u0430: ' + b.serviceState, 'warn');
    } else {
      h += badge('\u0441\u043b\u0443\u0436\u0431\u0430 \u043d\u0435 \u0443\u0441\u0442\u0430\u043d\u043e\u0432\u043b\u0435\u043d\u0430', 'warn');
    }
    if (b.comRegistered) h += badge('COM: HKLM', 'ok');
    else h += badge('COM: \u043d\u0435 \u0437\u0430\u0440\u0435\u0433\u0438\u0441\u0442\u0440\u0438\u0440\u043e\u0432\u0430\u043d\u0430', 'bad');
    return h;
  }

  function showGlobalFromResponse(res, action) {
    if (res && res.ok) {
      var m = res.message || res.output || ('\u0413\u043e\u0442\u043e\u0432\u043e: ' + action);
      m = String(m).replace(/\r?\n/g, ' | ');
      fmt(m, 'ok');
    } else {
      var e = res ? (res.error || res.output || '\u043e\u0448\u0438\u0431\u043a\u0430') : '\u043d\u0435\u0442 \u043e\u0442\u0432\u0435\u0442\u0430';
      fmt('\u041e\u0448\u0438\u0431\u043a\u0430 (' + action + '): ' + e, 'err');
    }
  }

  function doAction(id, action, extra, confirmText) {
    if (confirmText && !window.confirm(confirmText)) return;
    var body = { id: id, action: action };
    if (extra) for (var k in extra) if (Object.prototype.hasOwnProperty.call(extra, k)) body[k] = extra[k];
    fmt('\u0412\u044b\u043f\u043e\u043b\u043d\u044f\u0435\u0442\u0441\u044f: ' + action + ' ...', '');
    postJson('/api/manager/action', body, function (res) {
      showGlobalFromResponse(res, action);
      loadStatus();
    });
  }

  function doDelete(b) {
    if (!window.confirm('\u0423\u0434\u0430\u043b\u0438\u0442\u044c \u0441\u0432\u044f\u0437\u043a\u0443 "' + b.name + '" [' + b.id + ']? \u0424\u0430\u0439\u043b\u044b conf\\' + b.id + ' \u0431\u0443\u0434\u0443\u0442 \u0443\u0434\u0430\u043b\u0435\u043d\u044b.')) return;
    fmt('\u0423\u0434\u0430\u043b\u0435\u043d\u0438\u0435...', '');
    postJson('/api/manager/delete', { id: b.id }, function (res) {
      if (res && res.ok) {
        fmt('\u0421\u0432\u044f\u0437\u043a\u0430 \u0443\u0434\u0430\u043b\u0435\u043d\u0430: ' + b.id, 'ok');
        if (editingId === b.id) resetEditForm();
        loadStatus();
      } else {
        fmt('\u041e\u0448\u0438\u0431\u043a\u0430 \u0443\u0434\u0430\u043b\u0435\u043d\u0438\u044f: ' + ((res && res.error) || '?'), 'err');
      }
    });
  }

  function addBtn(parent, label, cls, onclick, title) {
    var b = document.createElement('button');
    b.className = (cls || '') + ' smallBtn';
    b.appendChild(document.createTextNode(label));
    if (title) b.title = title;
    b.onclick = onclick;
    parent.appendChild(b);
    return b;
  }

  function renderBundles() {
    var box = $('bundleList');
    box.innerHTML = '';
    if (!bundles.length) {
      box.innerHTML = '<div class="small">\u0421\u0432\u044f\u0437\u043e\u043a \u043f\u043e\u043a\u0430 \u043d\u0435\u0442. \u041d\u0430\u0436\u043c\u0438\u0442\u0435 \xab+ \u041d\u043e\u0432\u0430\u044f \u0441\u0432\u044f\u0437\u043a\u0430\xbb.</div>';
      return;
    }
    for (var i = 0; i < bundles.length; i++) {
      (function (b) {
        var card = document.createElement('div');
        card.className = 'bundleCard';
        var h = '';
        h += '<div class="bundleTitle">' + esc(b.name) + ' <span class="bundleSub">[' + esc(b.id) + ']</span> ' + stateBadge(b) + '</div>';
        h += '<div class="bundleLine">UA: <span class="mono">' + esc(b.endpoint) + '</span>' +
          (b.username ? ' (\u043b\u043e\u0433\u0438\u043d: ' + esc(b.username) + ')' : '') +
          ' | \u0442\u0435\u0433\u043e\u0432: ' + esc(b.tagsCount) +
          (b.running && typeof b.goodTags !== 'undefined' ? ' (\u0437\u043d\u0430\u0447\u0435\u043d\u0438\u0439 good: ' + esc(b.goodTags) + ', bad: ' + esc(b.badTags) + ')' : '') +
          '</div>';
        h += '<div class="bundleLine">OPC DA: <b>' + esc(b.da.displayName) + '</b> [' + esc(b.da.progId) + '] <span class="mono">' + esc(b.da.clsid) + '</span></div>';
        h += '<div class="bundleLine">\u0421\u043b\u0443\u0436\u0431\u0430: <span class="mono">' + esc(b.serviceName) + '</span> | pipe: <span class="mono">' + esc(b.pipeName) + '</span> | web-\u043f\u043e\u0440\u0442: <b>' + esc(b.webPort) + '</b>';
        if (b.running) {
          var url = 'http://127.0.0.1:' + b.webPort + '/';
          h += ' — <a href="' + esc(url) + '" target="_blank">\u043e\u0442\u043a\u0440\u044b\u0442\u044c \u0432\u0435\u0431-\u0438\u043d\u0442\u0435\u0440\u0444\u0435\u0439\u0441</a>';
        }
        h += '</div>';
        h += '<div class="bundleLine small mono">conf: ' + esc(b.configPath) + ' | logs: ' + esc(b.logsDir) + '</div>';
        if (b.running && b.uaMessage) h += '<div class="bundleLine small">UA: ' + esc(b.uaMessage) + '</div>';
        card.innerHTML = h;

        var acts = document.createElement('div');
        acts.className = 'bundleActions';

        if (b.serviceInstalled) {
          if (b.serviceRunning || b.running) {
            addBtn(acts, '\u041e\u0441\u0442\u0430\u043d\u043e\u0432\u0438\u0442\u044c \u0441\u043b\u0443\u0436\u0431\u0443', '', function () {
              doAction(b.id, 'stop', null, '\u041e\u0441\u0442\u0430\u043d\u043e\u0432\u0438\u0442\u044c \u0441\u043b\u0443\u0436\u0431\u0443 ' + b.serviceName + '?');
            });
          } else {
            addBtn(acts, '\u0417\u0430\u043f\u0443\u0441\u0442\u0438\u0442\u044c \u0441\u043b\u0443\u0436\u0431\u0443', '', function () { doAction(b.id, 'start'); });
          }
          addBtn(acts, '\u0423\u0434\u0430\u043b\u0438\u0442\u044c \u0441\u043b\u0443\u0436\u0431\u0443', '', function () {
            doAction(b.id, 'uninstall-service', null, '\u0423\u0434\u0430\u043b\u0438\u0442\u044c \u0441\u043b\u0443\u0436\u0431\u0443 ' + b.serviceName + '?');
          });
        } else {
          if (b.running) {
            addBtn(acts, '\u041e\u0441\u0442\u0430\u043d\u043e\u0432\u0438\u0442\u044c', '', function () { doAction(b.id, 'stop'); });
          } else {
            addBtn(acts, '\u0417\u0430\u043f\u0443\u0441\u0442\u0438\u0442\u044c', '', function () { doAction(b.id, 'start'); });
          }
          addBtn(acts, '\u0423\u0441\u0442\u0430\u043d\u043e\u0432\u0438\u0442\u044c \u0441\u043b\u0443\u0436\u0431\u0443 (\u0430\u0432\u0442\u043e)', '', function () {
            doAction(b.id, 'install-service', { startType: 'auto' });
          }, '\u0421\u043b\u0443\u0436\u0431\u0430 Windows \u0441 \u0430\u0432\u0442\u043e\u0437\u0430\u043f\u0443\u0441\u043a\u043e\u043c');
          addBtn(acts, '\u0423\u0441\u0442\u0430\u043d\u043e\u0432\u0438\u0442\u044c \u0441\u043b\u0443\u0436\u0431\u0443 (\u0432\u0440\u0443\u0447\u043d\u0443\u044e)', '', function () {
            doAction(b.id, 'install-service', { startType: 'demand' });
          }, '\u0421\u043b\u0443\u0436\u0431\u0430 Windows \u0441 \u0440\u0443\u0447\u043d\u044b\u043c \u0437\u0430\u043f\u0443\u0441\u043a\u043e\u043c');
        }

        if (b.comRegistered) {
          addBtn(acts, '\u0421\u043d\u044f\u0442\u044c COM', '', function () {
            doAction(b.id, 'unregister-com', null, '\u0421\u043d\u044f\u0442\u044c \u0440\u0435\u0433\u0438\u0441\u0442\u0440\u0430\u0446\u0438\u044e COM (' + b.da.progId + ')?');
          }, 'LocalDaServer.exe /unregserver --config ... (HKLM)');
        } else {
          addBtn(acts, '\u0420\u0435\u0433\u0438\u0441\u0442\u0440\u0430\u0446\u0438\u044f COM (HKLM)', '', function () {
            doAction(b.id, 'register-com');
          }, 'LocalDaServer.exe /regserver --config ...');
        }

        if (b.running) {
          var link = document.createElement('a');
          link.href = 'http://127.0.0.1:' + b.webPort + '/';
          link.target = '_blank';
          link.style.fontSize = '12px';
          link.style.marginLeft = '6px';
          link.appendChild(document.createTextNode('\u041e\u0442\u043a\u0440\u044b\u0442\u044c \u0432\u0435\u0431-\u0438\u043d\u0442\u0435\u0440\u0444\u0435\u0439\u0441'));
          acts.appendChild(link);
        }

        addBtn(acts, '\u0418\u0437\u043c\u0435\u043d\u0438\u0442\u044c', '', function () { editBundle(b); }, '\u0420\u0435\u0434\u0430\u043a\u0442\u0438\u0440\u043e\u0432\u0430\u0442\u044c \u0441\u0432\u044f\u0437\u043a\u0443');
        addBtn(acts, '\u0423\u0434\u0430\u043b\u0438\u0442\u044c', '', function () { doDelete(b); }, '\u0423\u0434\u0430\u043b\u0438\u0442\u044c \u0441\u0432\u044f\u0437\u043a\u0443');

        card.appendChild(acts);
        box.appendChild(card);
      })(bundles[i]);
    }
  }

  function updateLogBundleOptions() {
    var sel = $('logBundle');
    var key = '';
    for (var i = 0; i < bundles.length; i++) key += bundles[i].id + '|';
    if (key === logIdsKey) return;
    logIdsKey = key;
    var cur = sel.value;
    sel.innerHTML = '';
    var o = document.createElement('option');
    o.value = '';
    o.text = '\u043c\u0435\u043d\u0435\u0434\u0436\u0435\u0440 (manager.log)';
    sel.appendChild(o);
    for (var k = 0; k < bundles.length; k++) {
      var op = document.createElement('option');
      op.value = bundles[k].id;
      op.text = bundles[k].name + ' [' + bundles[k].id + ']';
      sel.appendChild(op);
    }
    var found = false;
    for (var j = 0; j < sel.options.length; j++) if (sel.options[j].value === cur) { found = true; break; }
    sel.value = found ? cur : (bundles.length ? bundles[0].id : '');
  }

  function loadLog() {
    var id = $('logBundle').value;
    var which = $('logWhich').value;
    var tail = parseInt($('logTail').value, 10) || 200;
    var url = '/api/manager/log?id=' + encodeURIComponent(id) + '&which=' + encodeURIComponent(which) + '&tail=' + tail;
    getJson(url, function (data) {
      var pre = $('logText');
      pre.innerHTML = '';
      if (!data || !data.ok) {
        pre.appendChild(document.createTextNode((data && data.error) || '\u041e\u0448\u0438\u0431\u043a\u0430 \u0447\u0442\u0435\u043d\u0438\u044f \u0436\u0443\u0440\u043d\u0430\u043b\u0430'));
        $('logPath').innerHTML = '';
        return;
      }
      $('logPath').innerHTML = esc(data.path || '');
      pre.appendChild(document.createTextNode(data.text || ''));
      var box = pre.parentNode;
      box.scrollTop = box.scrollHeight;
      lastLogKey = id + '|' + which + '|' + tail;
    });
  }

  function loadStatus() {
    if (pollBusy) return;
    pollBusy = true;
    getJson('/api/manager/status', function (data) {
      pollBusy = false;
      if (!data || !data.ok) return;
      bundles = data.bundles || [];
      var ab = $('adminBadge');
      if (data.isAdmin) { ab.className = 'badge ok'; ab.innerHTML = '\u0430\u0434\u043c\u0438\u043d\u0438\u0441\u0442\u0440\u0430\u0442\u043e\u0440'; }
      else { ab.className = 'badge warn'; ab.innerHTML = '\u043d\u0435 \u0430\u0434\u043c\u0438\u043d\u0438\u0441\u0442\u0440\u0430\u0442\u043e\u0440'; }
      $('adminHint').style.display = data.isAdmin ? 'none' : '';
      $('mgrInfo').innerHTML = 'conf: ' + esc(data.confDir || '') + ' | logs: ' + esc(data.logsDir || '') +
        ' | ' + esc(data.webUrl || '');
      renderBundles();
      updateLogBundleOptions();
      if (lastLogKey) loadLog(); // live refresh of selected log
    });
  }

  // ---------------- edit form ----------------
  function resetEditForm() {
    editingId = '';
    $('editTitle').innerHTML = '\u041d\u043e\u0432\u0430\u044f \u0441\u0432\u044f\u0437\u043a\u0430';
    $('fName').value = '';
    $('fEndpoint').value = 'opc.tcp://127.0.0.1:4840';
    $('fUsername').value = '';
    $('fPassword').value = '';
    $('fReconnectMs').value = '5000';
    $('fWebPort').value = '';
    $('fDaName').value = '';
    $('fVendor').value = 'OpcDaGateway';
    setMsg('editMsg', '', '');
  }

  function editBundle(b) {
    editingId = b.id;
    $('editTitle').innerHTML = '\u0420\u0435\u0434\u0430\u043a\u0442\u0438\u0440\u043e\u0432\u0430\u043d\u0438\u0435 \u0441\u0432\u044f\u0437\u043a\u0438: ' + esc(b.name) + ' [' + esc(b.id) + ']';
    $('fName').value = b.name || '';
    $('fEndpoint').value = b.endpoint || '';
    $('fUsername').value = b.username || '';
    $('fPassword').value = '';
    $('fReconnectMs').value = b.reconnectMs || 5000;
    $('fWebPort').value = b.webPort || '';
    $('fDaName').value = (b.da && b.da.displayName) || '';
    $('fVendor').value = (b.da && b.da.vendor) || 'OpcDaGateway';
    setMsg('editMsg', '\u0420\u0435\u0434\u0430\u043a\u0442\u0438\u0440\u043e\u0432\u0430\u043d\u0438\u0435 [' + b.id + ']' +
      (b.da ? '; CLSID ' + b.da.clsid + ', ProgID ' + b.da.progId + ' \u043d\u0435 \u0438\u0437\u043c\u0435\u043d\u044f\u044e\u0442\u0441\u044f' : ''), '');
    try { $('fName').focus(); } catch (e) {}
    try { window.scrollTo(0, 0); } catch (e2) {}
  }

  function saveBundle() {
    var name = trim($('fName').value);
    if (!name) { setMsg('editMsg', '\u0423\u043a\u0430\u0436\u0438\u0442\u0435 \u043d\u0430\u0437\u0432\u0430\u043d\u0438\u0435 \u0441\u0432\u044f\u0437\u043a\u0438', 'err'); return; }
    var body = {
      name: name,
      endpoint: trim($('fEndpoint').value),
      username: trim($('fUsername').value),
      reconnectMs: parseInt($('fReconnectMs').value, 10) || 5000,
      da: { displayName: trim($('fDaName').value), vendor: trim($('fVendor').value) || 'OpcDaGateway' }
    };
    if (editingId) body.id = editingId;
    var pw = $('fPassword').value;
    if (pw || !editingId) body.password = pw;
    var portStr = trim($('fWebPort').value);
    if (portStr) {
      var portNum = parseInt(portStr, 10);
      if (!portNum || portNum < 1 || portNum > 65535) { setMsg('editMsg', '\u041d\u0435\u043a\u043e\u0440\u0440\u0435\u043a\u0442\u043d\u044b\u0439 web-\u043f\u043e\u0440\u0442', 'err'); return; }
      body.webPort = portNum;
    }
    setMsg('editMsg', '\u0421\u043e\u0445\u0440\u0430\u043d\u0435\u043d\u0438\u0435...', '');
    postJson('/api/manager/bundles', body, function (res) {
      if (res && res.ok) {
        var b = res.bundle;
        var msg = (res.created ? '\u0421\u0432\u044f\u0437\u043a\u0430 \u0441\u043e\u0437\u0434\u0430\u043d\u0430: ' : '\u0421\u0432\u044f\u0437\u043a\u0430 \u0441\u043e\u0445\u0440\u0430\u043d\u0435\u043d\u0430: ') +
          b.id + ', web-\u043f\u043e\u0440\u0442 ' + b.webPort;
        if (b.da) msg += ', CLSID ' + b.da.clsid + ', ProgID ' + b.da.progId;
        setMsg('editMsg', msg, 'ok');
        fmt(msg, 'ok');
        editingId = b.id;
        $('editTitle').innerHTML = '\u0420\u0435\u0434\u0430\u043a\u0442\u0438\u0440\u043e\u0432\u0430\u043d\u0438\u0435 \u0441\u0432\u044f\u0437\u043a\u0438: ' + esc(b.name) + ' [' + esc(b.id) + ']';
        $('fWebPort').value = b.webPort || '';
        loadStatus();
      } else {
        var err = (res && res.error) || '\u043e\u0448\u0438\u0431\u043a\u0430 \u0441\u043e\u0445\u0440\u0430\u043d\u0435\u043d\u0438\u044f';
        setMsg('editMsg', err, 'err');
        fmt(err, 'err');
      }
    });
  }

  // ---------------- wire up ----------------
  $('btnRefresh').onclick = function () { loadStatus(); };
  $('btnNewBundle').onclick = resetEditForm;
  $('btnSaveBundle').onclick = saveBundle;
  $('btnCancelEdit').onclick = resetEditForm;
  $('btnLoadLog').onclick = loadLog;
  $('logBundle').onchange = loadLog;
  $('logWhich').onchange = loadLog;
  $('logTail').onchange = loadLog;

  resetEditForm();
  loadStatus();
  setInterval(loadStatus, 2000);
})();
