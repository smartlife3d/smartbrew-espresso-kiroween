'use strict';
// SmartBrew dashboard shell: live shot view, controls, fault/pre-brew display, shot record.
(function () {
  const $ = (id) => document.getElementById(id);
  const TOKEN_KEY = 'smartbrew.token';

  let ws = null;
  let retryMs = 500;
  let snap = null;
  let liveSamples = [];
  let lastShotsCompleted = null;
  let noticeTimer = null;

  // ---------- helpers ----------
  const f1 = (v) => (Number.isFinite(v) ? v : 0).toFixed(1);

  function notice(msg, ms) {
    const el = $('notice');
    el.textContent = msg;
    el.hidden = !msg;
    clearTimeout(noticeTimer);
    if (msg) noticeTimer = setTimeout(() => { el.hidden = true; }, ms || 5000);
  }

  function token() { return localStorage.getItem(TOKEN_KEY) || ''; }

  // raw=true sends `body` (a string) as-is, so imported files reach the Controller unmodified.
  async function api(method, path, body, raw) {
    const headers = {};
    if (token()) headers['Authorization'] = 'Bearer ' + token();
    if (body !== undefined) headers['Content-Type'] = 'application/json';
    const res = await fetch(path, {
      method, headers,
      body: body === undefined ? undefined : (raw ? body : JSON.stringify(body)),
    });
    let data = null;
    try { data = await res.json(); } catch (e) { /* empty body */ }
    if (!res.ok) {
      if (res.status === 401 && path !== '/api/login') {
        localStorage.removeItem(TOKEN_KEY);
        updateAuth();
        const err = new Error('please log in first (enter the password and press Log in)');
        err.status = 401;
        $('password').focus();
        throw err;
      }
      const err = new Error((data && data.error) || ('HTTP ' + res.status));
      err.status = res.status;
      throw err;
    }
    return data;
  }

  async function command(label, method, path, body) {
    try {
      await api(method, path, body);
      notice(label + ': ok', 2000);
      return true;
    } catch (e) {
      notice(label + ' failed: ' + e.message, 6000);
      return false;
    }
  }

  // ---------- WebSocket with resync ----------
  function connect() {
    const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
    ws = new WebSocket(proto + location.host + '/ws');
    ws.onopen = () => {
      retryMs = 500;
      setConn(true);
      // The server sends a snapshot on connect; also pull /api/state in case that frame is lost.
      resync();
    };
    ws.onmessage = (ev) => {
      let m;
      try { m = JSON.parse(ev.data); } catch (e) { return; }
      if (m.type === 'snapshot') onSnapshot(m);
      else if (m.type === 'event') onEvent(m);
    };
    ws.onclose = () => {
      setConn(false);
      setTimeout(connect, retryMs);
      retryMs = Math.min(retryMs * 2, 5000);
    };
    ws.onerror = () => { try { ws.close(); } catch (e) { /* ignore */ } };
  }

  async function resync() {
    checkSession();
    refreshWifi();
    try {
      const s = await api('GET', '/api/state');
      onSnapshot(s);
    } catch (e) { /* the WebSocket snapshot will cover it */ }
    refreshProfiles();
    refreshHistory();
  }

  // Reconnect also when the tab returns to the foreground (mobile browsers suspend sockets).
  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState !== 'visible') return;
    if (!ws || ws.readyState === WebSocket.CLOSED) connect();
    else if (ws.readyState === WebSocket.OPEN) resync();
  });

  function setConn(on) {
    const el = $('conn');
    el.textContent = on ? 'connected' : 'offline';
    el.className = 'badge ' + (on ? 'ok' : 'bad');
  }

  // ---------- snapshot / events ----------
  function onSnapshot(s) {
    const prev = snap;
    snap = s;

    const active = s.state !== 'idle';
    const wasActive = prev && prev.state !== 'idle';
    if (active && (!wasActive || s.elapsedMs < (liveSamples.length ? liveSamples[liveSamples.length - 1].t : 0))) {
      liveSamples = []; // new shot (or first snapshot after reconnect: graph starts from now)
    }
    if (active) {
      liveSamples.push({ t: s.elapsedMs, p: s.pressureBar, f: s.flowMlS, w: s.weightG });
      if (liveSamples.length > 1500) liveSamples.shift();
    }

    $('state').textContent = s.state;
    $('state').className = 'badge' + (active ? ' run' : '');
    $('phase').textContent = active ? 'Phase ' + (s.phaseIndex + 1) : 'Phase –';
    $('elapsed').textContent = (s.elapsedMs / 1000).toFixed(1) + ' s';
    $('pressure').textContent = f1(s.pressureBar);
    $('flow').textContent = f1(s.flowMlS);
    $('weight').textContent = f1(s.weightG);
    $('pump').textContent = Math.round(s.pumpPercent || 0);

    const sc = $('scale');
    sc.textContent = 'scale: ' + (s.scaleConnected ? 'connected' : 'not connected');
    sc.className = 'badge' + (s.scaleConnected ? ' ok' : '');

    $('sim').hidden = !s.simulated;
    renderFault(s);
    renderPrebrew(s);
    updateButtons(s);
    drawGraph($('liveGraph'), liveSamples.map((x) => ({ t: x.t, p: x.p, f: x.f, w: x.w })));

    if (lastShotsCompleted !== null && s.shotsCompleted !== lastShotsCompleted) loadLastShot();
    lastShotsCompleted = s.shotsCompleted;
    if (!prev || prev.profileId !== s.profileId) markActiveProfile();
  }

  const FAULT_TEXT = {
    over_pressure: 'Over-pressure',
    sensor_out_of_range: 'Pressure sensor out of range',
    zero_cross_lost: 'Mains zero-cross signal lost',
    max_shot_time: 'Maximum shot time exceeded',
    watchdog: 'Control loop watchdog',
  };

  function renderFault(s) {
    const el = $('fault');
    if (s.faultState === 'none') { el.hidden = true; return; }
    const name = FAULT_TEXT[s.faultCode] || s.faultCode;
    el.hidden = false;
    el.textContent = s.faultState === 'latched'
      ? 'FAULT LATCHED: ' + name + '. Shots are blocked until cleared.'
      : 'Fault cleared, re-checking: ' + name + '.';
  }

  function renderPrebrew(s) {
    const el = $('prebrew');
    let msg = '';
    if (s.lastRejection === 'prebrew_failed') {
      msg = 'Pre-brew check failed' + (s.prebrewFailedItem && s.prebrewFailedItem !== 'none'
        ? ': ' + String(s.prebrewFailedItem).replace(/_/g, ' ') : '');
    } else if (s.lastRejection === 'fault_latched') msg = 'Start refused: fault latched';
    else if (s.lastRejection === 'invalid_profile') msg = 'Start refused: invalid profile';
    else if (s.lastRejection === 'busy') msg = 'Start refused: controller busy';
    if (s.profileLoadFailed) msg += (msg ? '. ' : '') + 'Active profile failed to load.';
    el.hidden = !msg;
    el.textContent = msg;
  }

  function onEvent(m) {
    if (m.event === 'shot_end') {
      notice('Shot ended (' + String(m.endReason).replace(/_/g, ' ') + '), yield ' + f1(m.finalYieldG) + ' g' +
        (m.persisted === false ? ' (record not saved)' : ''), 6000);
      loadLastShot();
    } else if (m.event === 'fault' && m.state === 'latched') {
      notice('Fault: ' + (FAULT_TEXT[m.code] || m.code), 8000);
    } else if (m.event === 'prebrew' && m.rejection === 'prebrew_failed') {
      notice('Pre-brew check failed: ' + String(m.failedItem).replace(/_/g, ' '), 8000);
    } else if (m.event === 'profile_load_failed') {
      notice('Active profile failed to load', 8000);
    }
  }

  function updateButtons(s) {
    const idle = s.state === 'idle';
    $('btnStart').disabled = !idle || s.faultState === 'latched';
    $('btnStop').disabled = idle;
    $('btnTare').disabled = !idle;
    $('btnReset').disabled = !idle;
    $('btnSelect').disabled = !idle;
    $('profileSelect').disabled = !idle;
    $('btnClear').disabled = s.faultState !== 'latched';
    setEditorLocked(!idle);
  }

  // ---------- controls ----------
  $('btnStart').onclick = () => command('Start', 'POST', '/api/shot/start');
  $('btnStop').onclick = () => command('Stop', 'POST', '/api/shot/stop');
  $('btnTare').onclick = () => command('Tare', 'POST', '/api/tare');
  $('btnClear').onclick = () => command('Clear fault', 'POST', '/api/fault/clear');
  $('btnReset').onclick = () => {
    if (confirm('Reset pump and flow calibration to defaults?')) command('Reset calibration', 'POST', '/api/calibration/reset');
  };
  $('btnSelect').onclick = async () => {
    const id = $('profileSelect').value;
    if (id && await command('Select profile', 'POST', '/api/profiles/' + encodeURIComponent(id) + '/select')) {
      activeProfile = id;
    }
  };

  $('btnLogin').onclick = async () => {
    try {
      const r = await api('POST', '/api/login', { password: $('password').value });
      localStorage.setItem(TOKEN_KEY, r.token);
      $('password').value = '';
      updateAuth();
      notice('Logged in', 2000);
    } catch (e) { notice('Login failed: ' + e.message, 5000); }
  };

  function updateAuth() {
    const on = !!token();
    $('authState').textContent = on ? 'logged in' : 'not logged in';
    $('authRow').classList.toggle('needlogin', !on);
  }
  // The token is issued per boot, so a stored one goes stale after a restart or reflash.
  async function checkSession() {
    if (!token()) return updateAuth();
    try {
      const r = await api('GET', '/api/login');
      if (!r.loggedIn) { localStorage.removeItem(TOKEN_KEY); }
    } catch (e) { /* offline: keep the token */ }
    updateAuth();
  }
  $('password').addEventListener('keydown', (e) => { if (e.key === 'Enter') $('btnLogin').click(); });

  // ---------- profiles ----------
  let activeProfile = '';
  async function refreshProfiles() {
    try {
      const r = await api('GET', '/api/profiles');
      activeProfile = r.active || '';
      const sel = $('profileSelect');
      sel.innerHTML = '';
      for (const p of r.profiles) {
        const o = document.createElement('option');
        o.value = p.id;
        o.textContent = p.name || p.id;
        sel.appendChild(o);
      }
      markActiveProfile();
      editorProfilesChanged(r.profiles);
    } catch (e) { /* 409 while a shot runs: keep the old list */ }
  }

  function markActiveProfile() {
    const id = (snap && snap.profileId) || activeProfile;
    if (id) $('profileSelect').value = id;
  }

  // ---------- profile editor ----------
  const PHASE_TYPES = ['pressure', 'flow', 'power', 'pause'];
  const RAMP_SHAPES = ['step', 'linear', 'ease-in', 'ease-out', 'ease-in-out'];
  const TRIGGER_TYPES = ['time', 'pressure', 'flow', 'weight'];
  const MAX_PHASES = 16;
  const HOLD_MS = 3000; // preview length of a phase that has no time trigger
  const PHASE_COLOR = { pressure: '#4fc3f7', flow: '#81c784', power: '#ff8a65', pause: '#a89888' };

  let ed = null;            // { id: string|null (null = not saved yet), profile }
  let edLocked = false;
  let edProfiles = [];

  // Same shapes as ramp.cpp shapeRamp().
  function ease(shape, f) {
    switch (shape) {
      case 'ease-in': return f * f;
      case 'ease-out': return 1 - (1 - f) * (1 - f);
      case 'ease-in-out': return f < 0.5 ? 2 * f * f : 1 - 2 * (1 - f) * (1 - f);
      default: return f;
    }
  }

  function shapeRamp(shape, start, end, elapsed, duration) {
    if (duration === 0 || elapsed >= duration) return end;
    if (elapsed === 0 || shape === 'step') return start;
    const v = start + (end - start) * ease(shape, elapsed / duration);
    return Math.min(Math.max(v, Math.min(start, end)), Math.max(start, end));
  }

  function phaseDurationMs(ph) {
    let t = null;
    for (const tr of ph.exitTriggers) {
      if (tr.type === 'time' && tr.comparison === '>=' && Number.isFinite(tr.value)) {
        t = t === null ? tr.value : Math.min(t, tr.value);
      }
    }
    if (t !== null) return Math.max(0, t);
    return Math.max(0, ph.rampDurationMs || 0) + HOLD_MS;
  }

  function drawPreview() {
    const canvas = $('previewGraph');
    const ctx = canvas.getContext('2d');
    const W = canvas.width, H = canvas.height, pad = 24, yMax = 12;
    ctx.clearRect(0, 0, W, H);
    ctx.font = '11px sans-serif';
    ctx.lineWidth = 1;
    const phases = ed ? ed.profile.phases : [];
    const total = Math.max(1000, phases.reduce((a, ph) => a + phaseDurationMs(ph), 0));
    const X = (t) => pad + (t / total) * (W - pad - 4);
    const Y = (v) => H - pad - (Math.min(yMax, Math.max(0, v)) / yMax) * (H - 2 * pad);
    ctx.strokeStyle = '#3a2e26';
    ctx.fillStyle = '#a89888';
    for (let y = 0; y <= yMax; y += 3) {
      ctx.beginPath(); ctx.moveTo(pad, Y(y)); ctx.lineTo(W - 4, Y(y)); ctx.stroke();
      ctx.fillText(String(y), 4, Y(y) + 4);
    }
    const stepS = Math.max(1, Math.ceil(total / 1000 / 8));
    for (let s = 0; s * 1000 <= total; s += stepS) ctx.fillText(s + 's', X(s * 1000) - 6, H - 6);

    let t0 = 0;
    ctx.lineWidth = 2;
    for (const ph of phases) {
      const dur = phaseDurationMs(ph);
      const pause = ph.type === 'pause';
      const scale = ph.type === 'power' ? 0.1 : 1;
      ctx.strokeStyle = PHASE_COLOR[ph.type] || '#fff';
      ctx.beginPath();
      const steps = Math.max(1, Math.min(120, Math.round(dur / 100)));
      for (let i = 0; i <= steps; i++) {
        const el = (dur * i) / steps;
        const v = pause ? 0 : shapeRamp(ph.rampShape, ph.targetStart, ph.targetEnd, el, ph.rampDurationMs) * scale;
        if (i === 0) ctx.moveTo(X(t0 + el), Y(v)); else ctx.lineTo(X(t0 + el), Y(v));
      }
      ctx.stroke();
      t0 += dur;
      ctx.strokeStyle = '#5a4a3e';
      ctx.lineWidth = 1;
      ctx.beginPath(); ctx.moveTo(X(t0), Y(0)); ctx.lineTo(X(t0), Y(yMax)); ctx.stroke();
      ctx.lineWidth = 2;
    }
  }

  function newPhase() {
    return {
      name: '', type: 'pressure', targetStart: 6, targetEnd: 6, rampShape: 'linear', rampDurationMs: 0,
      exitTriggers: [{ type: 'time', comparison: '>=', value: 30000 }],
    };
  }

  function normalizeProfile(p) {
    return {
      id: p.id || '',
      name: p.name || '',
      targetYieldGrams: Number.isFinite(p.targetYieldGrams) ? p.targetYieldGrams : 0,
      dripLagOverrideSeconds: Number.isFinite(p.dripLagOverrideSeconds) && p.dripLagOverrideSeconds >= 0
        ? p.dripLagOverrideSeconds : null,
      phases: (p.phases || []).map((ph) => ({
        name: ph.name || '',
        type: ph.type || 'pressure',
        targetStart: Number.isFinite(ph.targetStart) ? ph.targetStart : 0,
        targetEnd: Number.isFinite(ph.targetEnd) ? ph.targetEnd : 0,
        rampShape: ph.rampShape || 'linear',
        rampDurationMs: ph.rampDurationMs || 0,
        exitTriggers: (ph.exitTriggers || []).map((t) => ({
          type: t.type, comparison: t.comparison || '>=', value: Number.isFinite(t.value) ? t.value : 0,
        })),
      })),
    };
  }

  function setEditorLocked(locked) {
    edLocked = locked;
    $('edLock').hidden = !locked;
    for (const id of ['edSelect', 'edNew', 'edDup', 'edDel', 'edExport', 'edImport', 'edFormat', 'edAddPhase', 'edSave']) {
      $(id).disabled = locked;
    }
    for (const el of $('editor').querySelectorAll('#edForm input, #edForm select, #edPhases button')) el.disabled = locked;
    if (!locked) updateEditorButtons();
  }

  function updateEditorButtons() {
    if (edLocked) return;
    const saved = !!(ed && ed.id);
    $('edDup').disabled = !saved;
    $('edDel').disabled = !saved;
    $('edExport').disabled = !saved;
    $('edAddPhase').disabled = !ed || ed.profile.phases.length >= MAX_PHASES;
  }

  function editorProfilesChanged(list) {
    edProfiles = list;
    const sel = $('edSelect');
    const keep = ed && ed.id ? ed.id : sel.value;
    sel.innerHTML = '';
    for (const p of list) {
      const o = document.createElement('option');
      o.value = p.id;
      o.textContent = p.name || p.id;
      sel.appendChild(o);
    }
    if (keep && list.some((p) => p.id === keep)) sel.value = keep;
    else sel.selectedIndex = -1;
    if (!ed && list.length) loadForEdit(sel.value || list[0].id);
  }

  async function loadForEdit(id) {
    try {
      const p = await api('GET', '/api/profiles/' + encodeURIComponent(id));
      ed = { id, profile: normalizeProfile(p) };
      $('edSelect').value = id;
      renderEditor();
    } catch (e) { notice('Could not load profile: ' + e.message, 5000); }
  }

  function showEditError(msg) {
    $('edError').textContent = msg || '';
    $('edError').hidden = !msg;
  }

  function field(label, input, cls) {
    const l = document.createElement('label');
    l.className = 'fld' + (cls ? ' ' + cls : '');
    l.appendChild(document.createTextNode(label));
    l.appendChild(input);
    return l;
  }

  function selectEl(options, value, onChange) {
    const s = document.createElement('select');
    for (const o of options) {
      const opt = document.createElement('option');
      opt.value = o; opt.textContent = o;
      s.appendChild(opt);
    }
    s.value = value;
    s.onchange = () => onChange(s.value);
    return s;
  }

  function numEl(value, onChange, min) {
    const i = document.createElement('input');
    i.type = 'number'; i.step = 'any';
    if (min !== undefined) i.min = min;
    i.value = Number.isFinite(value) ? value : '';
    i.oninput = () => { onChange(i.value === '' ? NaN : parseFloat(i.value)); drawPreview(); };
    return i;
  }

  function btn(text, onClick, disabled, cls) {
    const b = document.createElement('button');
    b.textContent = text;
    if (cls) b.className = cls;
    b.disabled = !!disabled;
    b.onclick = onClick;
    return b;
  }

  function movePhase(i, d) {
    const a = ed.profile.phases;
    const j = i + d;
    if (j < 0 || j >= a.length) return;
    [a[i], a[j]] = [a[j], a[i]];
    renderEditor();
  }

  function renderPhases() {
    const box = $('edPhases');
    box.innerHTML = '';
    const phases = ed.profile.phases;
    phases.forEach((ph, i) => {
      const card = document.createElement('div');
      card.className = 'phase';
      const head = document.createElement('div');
      head.className = 'phase-head';
      const title = document.createElement('b');
      title.textContent = 'Phase ' + (i + 1);
      head.appendChild(title);
      head.appendChild(btn('↑', () => movePhase(i, -1), i === 0));
      head.appendChild(btn('↓', () => movePhase(i, 1), i === phases.length - 1));
      head.appendChild(btn('Copy', () => {
        if (phases.length >= MAX_PHASES) return;
        phases.splice(i + 1, 0, JSON.parse(JSON.stringify(ph)));
        renderEditor();
      }, phases.length >= MAX_PHASES));
      head.appendChild(btn('Remove', () => {
        if (phases.length <= 1) { showEditError('A profile needs at least one phase.'); return; }
        phases.splice(i, 1);
        renderEditor();
      }, false, 'danger-outline'));
      card.appendChild(head);

      const row = document.createElement('div');
      row.className = 'row';
      const name = document.createElement('input');
      name.type = 'text'; name.value = ph.name;
      name.oninput = () => { ph.name = name.value; };
      row.appendChild(field('Name', name, 'grow'));
      row.appendChild(field('Type', selectEl(PHASE_TYPES, ph.type, (v) => { ph.type = v; renderEditor(); })));
      card.appendChild(row);

      if (ph.type !== 'pause') {
        const unit = { pressure: 'bar', flow: 'ml/s', power: '%' }[ph.type];
        const r2 = document.createElement('div');
        r2.className = 'row';
        r2.appendChild(field('Start (' + unit + ')', numEl(ph.targetStart, (v) => { ph.targetStart = v; }, 0)));
        r2.appendChild(field('End (' + unit + ')', numEl(ph.targetEnd, (v) => { ph.targetEnd = v; }, 0)));
        r2.appendChild(field('Ramp', selectEl(RAMP_SHAPES, ph.rampShape, (v) => { ph.rampShape = v; drawPreview(); })));
        r2.appendChild(field('Ramp time (s)', numEl(ph.rampDurationMs / 1000, (v) => { ph.rampDurationMs = Math.round(v * 1000); }, 0)));
        card.appendChild(r2);
      }

      const tl = document.createElement('div');
      ph.exitTriggers.forEach((tr, k) => {
        const t = document.createElement('div');
        t.className = 'trig';
        t.appendChild(document.createTextNode('Exit when'));
        t.appendChild(selectEl(TRIGGER_TYPES, tr.type, (v) => { tr.type = v; renderEditor(); }));
        t.appendChild(selectEl(['>=', '<='], tr.comparison, (v) => { tr.comparison = v; drawPreview(); }));
        const isTime = tr.type === 'time';
        t.appendChild(numEl(isTime ? tr.value / 1000 : tr.value, (v) => { tr.value = isTime ? Math.round(v * 1000) : v; }));
        t.appendChild(document.createTextNode({ time: 's', pressure: 'bar', flow: 'ml/s', weight: 'g' }[tr.type]));
        t.appendChild(btn('✕', () => { ph.exitTriggers.splice(k, 1); renderEditor(); }));
        tl.appendChild(t);
      });
      card.appendChild(tl);
      card.appendChild(btn('Add exit trigger', () => {
        ph.exitTriggers.push({ type: 'time', comparison: '>=', value: 10000 });
        renderEditor();
      }));
      box.appendChild(card);
    });
  }

  function renderEditor() {
    $('edForm').hidden = !ed;
    if (!ed) return;
    const p = ed.profile;
    $('edName').value = p.name;
    $('edYield').value = p.targetYieldGrams || '';
    $('edLag').value = p.dripLagOverrideSeconds === null ? '' : p.dripLagOverrideSeconds;
    showEditError('');
    renderPhases();
    drawPreview();
    setEditorLocked(edLocked);
    updateEditorButtons();
  }

  // Builds the native-format body. Omitting `id` for an unsaved Profile lets the Controller assign one.
  function profileBody(withId) {
    const p = ed.profile;
    const body = {
      name: p.name,
      targetYieldGrams: p.targetYieldGrams || 0,
      dripLagOverrideSeconds: p.dripLagOverrideSeconds,
      phases: p.phases,
    };
    if (withId) body.id = ed.id;
    return body;
  }

  $('edName').oninput = () => { if (ed) ed.profile.name = $('edName').value; };
  $('edYield').oninput = () => { if (ed) { const v = parseFloat($('edYield').value); ed.profile.targetYieldGrams = Number.isFinite(v) ? v : 0; } };
  $('edLag').oninput = () => { if (ed) { const v = parseFloat($('edLag').value); ed.profile.dripLagOverrideSeconds = Number.isFinite(v) ? v : null; } };
  $('edSelect').onchange = () => { if ($('edSelect').value) loadForEdit($('edSelect').value); };

  $('edNew').onclick = () => {
    ed = { id: null, profile: normalizeProfile({ name: 'New profile', phases: [newPhase()] }) };
    $('edSelect').selectedIndex = -1;
    renderEditor();
  };

  $('edDup').onclick = () => {
    if (!ed || !ed.id) return;
    const copy = JSON.parse(JSON.stringify(ed.profile));
    copy.name = (copy.name || ed.id) + ' copy';
    ed = { id: null, profile: copy };
    $('edSelect').selectedIndex = -1;
    renderEditor();
    notice('Duplicate not saved yet: press Save profile', 4000);
  };

  $('edAddPhase').onclick = () => {
    if (!ed || ed.profile.phases.length >= MAX_PHASES) return;
    ed.profile.phases.push(newPhase());
    renderEditor();
  };

  $('edSave').onclick = async () => {
    if (!ed) return;
    showEditError('');
    for (const [i, ph] of ed.profile.phases.entries()) {
      if (ph.type !== 'pause' && !(Number.isFinite(ph.targetStart) && Number.isFinite(ph.targetEnd))) {
        showEditError('Phase ' + (i + 1) + ': enter a start and end target.');
        return;
      }
      if (ph.exitTriggers.some((t) => !Number.isFinite(t.value))) {
        showEditError('Phase ' + (i + 1) + ': enter a value for every exit trigger.');
        return;
      }
    }
    try {
      const r = ed.id
        ? await api('PUT', '/api/profiles/' + encodeURIComponent(ed.id), profileBody(true))
        : await api('POST', '/api/profiles', profileBody(false));
      ed.id = r.id || ed.id;
      notice('Profile saved', 2000);
      await refreshProfiles();
      if (ed.id) $('edSelect').value = ed.id;
      updateEditorButtons();
    } catch (e) {
      // The Controller names the offending Phase or limit; the editor state is kept.
      showEditError(e.message);
    }
  };

  $('edDel').onclick = async () => {
    if (!ed || !ed.id) return;
    if (!confirm('Delete profile "' + (ed.profile.name || ed.id) + '"?')) return;
    if (await command('Delete profile', 'DELETE', '/api/profiles/' + encodeURIComponent(ed.id))) {
      ed = null;
      $('edForm').hidden = true;
      await refreshProfiles();
    }
  };

  $('edExport').onclick = async () => {
    if (!ed || !ed.id) return;
    const fmt = $('edFormat').value;
    try {
      const data = await api('GET', '/api/profiles/' + encodeURIComponent(ed.id) + '?format=' + fmt);
      const blob = new Blob([JSON.stringify(data, null, 2)], { type: 'application/json' });
      const a = document.createElement('a');
      a.href = URL.createObjectURL(blob);
      a.download = ed.id + (fmt === 'native' ? '' : '.' + fmt) + '.json';
      document.body.appendChild(a);
      a.click();
      a.remove();
      setTimeout(() => URL.revokeObjectURL(a.href), 1000);
    } catch (e) { notice('Export failed: ' + e.message, 6000); }
  };

  $('edImport').onclick = () => $('edFile').click();
  $('edFile').onchange = async () => {
    const file = $('edFile').files[0];
    $('edFile').value = '';
    if (!file) return;
    const info = $('edImportInfo');
    try {
      const text = await file.text();
      const r = await api('POST', '/api/profiles?format=' + $('edFormat').value, text, true);
      let msg = 'Imported "' + file.name + '".';
      const ignored = r.ignoredFields || r.ignored || [];
      if (ignored.length) msg += ' Ignored fields: ' + ignored.join(', ') + '.';
      info.textContent = msg;
      info.hidden = false;
      await refreshProfiles();
      if (r.id) loadForEdit(r.id);
    } catch (e) {
      info.textContent = 'Import failed: ' + e.message;
      info.hidden = false;
    }
  };

  // ---------- shot record ----------
  async function refreshHistory() {
    try {
      const r = await api('GET', '/api/shots');
      const ul = $('history');
      ul.innerHTML = '';
      for (const s of r.shots) {
        const li = document.createElement('li');
        li.textContent = (s.profileName || s.profileId) + ': ' + f1(s.finalYieldGrams) + ' g in ' +
          (s.durationMs / 1000).toFixed(1) + ' s';
        li.onclick = () => showRecord(s.id);
        ul.appendChild(li);
      }
      return r.shots;
    } catch (e) { return null; }
  }

  // Records can only be read while idle, so retry briefly while the shot settles.
  async function loadLastShot(attempt) {
    attempt = attempt || 0;
    const shots = await refreshHistory();
    if (shots && shots.length) { showRecord(shots[0].id); return; }
    if (shots === null && attempt < 10) setTimeout(() => loadLastShot(attempt + 1), 1000);
  }

  async function showRecord(id) {
    try {
      const r = await api('GET', '/api/shots/' + encodeURIComponent(id));
      const reason = String(r.endReason).replace(/_/g, ' ');
      $('recordInfo').textContent = (r.profileName || r.profileId) + ' | Final yield ' + f1(r.finalYieldGrams) +
        ' g' + (r.hadWeightData ? '' : ' (no scale data)') + ' | ' + (r.durationMs / 1000).toFixed(1) +
        ' s | ended: ' + reason + (r.faultCode ? ' | fault: ' + r.faultCode : '');
      drawGraph($('recordGraph'), (r.samples || []).map((x) => ({ t: x.tMs, p: x.pressureBar, f: x.flowMlS, w: x.weightG })));
    } catch (e) { notice('Could not load shot record: ' + e.message, 5000); }
  }

  // ---------- graph ----------
  function drawGraph(canvas, pts) {
    const ctx = canvas.getContext('2d');
    const W = canvas.width, H = canvas.height, pad = 24;
    ctx.clearRect(0, 0, W, H);
    ctx.strokeStyle = '#3a2e26';
    ctx.fillStyle = '#a89888';
    ctx.font = '11px sans-serif';
    ctx.lineWidth = 1;
    const tMax = Math.max(30000, pts.length ? pts[pts.length - 1].t : 0);
    const yMax = 12; // bar, ml/s and g/10 share one axis
    for (let y = 0; y <= yMax; y += 3) {
      const py = H - pad - (y / yMax) * (H - 2 * pad);
      ctx.beginPath(); ctx.moveTo(pad, py); ctx.lineTo(W - 4, py); ctx.stroke();
      ctx.fillText(String(y), 4, py + 4);
    }
    for (let s = 0; s * 1000 <= tMax; s += 10) {
      const px = pad + (s * 1000 / tMax) * (W - pad - 4);
      ctx.fillText(s + 's', px - 6, H - 6);
    }
    const series = [['p', '#4fc3f7', 1], ['f', '#81c784', 1], ['w', '#ffb74d', 0.1]];
    for (const [key, color, scale] of series) {
      ctx.strokeStyle = color;
      ctx.lineWidth = 2;
      ctx.beginPath();
      pts.forEach((p, i) => {
        const x = pad + (p.t / tMax) * (W - pad - 4);
        const v = Math.min(yMax, Math.max(0, (p[key] || 0) * scale));
        const y = H - pad - (v / yMax) * (H - 2 * pad);
        if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
      });
      ctx.stroke();
    }
  }

  // ---------- Wi-Fi setup ----------
  async function refreshWifi() {
    try {
      const w = await api('GET', '/api/wifi');
      let text;
      if (w.connected) text = 'Connected to ' + w.ssid + ' (' + w.ip + ', ' + w.rssi + ' dBm). Also at http://' + w.hostname + '/';
      else if (w.mode === 'access_point') text = 'Setup hotspot (' + w.ip + ')' + (w.storedSsid ? '. Could not join "' + w.storedSsid + '".' : '. No home network stored.');
      else text = 'Wi-Fi ' + w.mode;
      $('wifiStatus').textContent = text;
      if (w.storedSsid && !$('wifiSsid').value) $('wifiSsid').value = w.storedSsid;
    } catch (e) { $('wifiStatus').textContent = 'Wi-Fi status unavailable: ' + e.message; }
  }
  async function scanWifi() {
    const btn = $('wifiScan');
    btn.disabled = true; btn.textContent = 'Scanning…';
    try {
      for (let i = 0; i < 20; i++) {
        const r = await api('GET', '/api/wifi/scan');
        if (r && r.networks) {
          const sel = $('wifiSsidList');
          sel.innerHTML = '';
          const first = document.createElement('option');
          first.value = ''; first.textContent = r.networks.length + ' networks found';
          sel.appendChild(first);
          r.networks.sort((a, b) => b.rssi - a.rssi).forEach((n) => {
            const o = document.createElement('option');
            o.value = n.ssid;
            o.textContent = n.ssid + '  (' + n.rssi + ' dBm' + (n.secure ? ', secured' : ', open') + ')';
            sel.appendChild(o);
          });
          return;
        }
        await new Promise((res) => setTimeout(res, 700));
      }
      notice('Wi-Fi scan timed out', 4000);
    } catch (e) {
      notice('Wi-Fi scan failed: ' + e.message, 5000);
    } finally { btn.disabled = false; btn.textContent = 'Scan'; }
  }
  $('wifiSsidList').addEventListener('change', (e) => { if (e.target.value) $('wifiSsid').value = e.target.value; });
  $('wifiScan').addEventListener('click', scanWifi);
  $('wifiSave').addEventListener('click', async () => {
    const ssid = $('wifiSsid').value.trim();
    if (!ssid) return notice('Enter or pick a network name', 3000);
    if (!token()) return notice('Log in first (password field above)', 4000);
    if (await command('Save Wi-Fi', 'POST', '/api/wifi', { ssid, password: $('wifiPass').value })) {
      $('wifiStatus').textContent = 'Restarting and joining "' + ssid + '". Switch your phone to that network and open http://smartbrew.local/';
    }
  });
  $('wifiForget').addEventListener('click', async () => {
    if (!token()) return notice('Log in first (password field above)', 4000);
    if (!confirm('Forget the stored network and restart into the setup hotspot?')) return;
    if (await command('Forget Wi-Fi', 'POST', '/api/wifi/forget')) {
      $('wifiStatus').textContent = 'Restarting into the SmartBrew-Setup hotspot.';
    }
  });

  // ---------- start ----------
  if ('serviceWorker' in navigator) {
    navigator.serviceWorker.register('sw.js').catch(() => { /* PWA is optional */ });
  }
  updateAuth();
  drawGraph($('liveGraph'), []);
  drawGraph($('recordGraph'), []);
  drawPreview();
  connect();
  checkSession();
  refreshWifi();
})();
