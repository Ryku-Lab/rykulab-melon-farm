/* Lapisan cloud: Firebase Auth + RTDB terstruktur.
   Tidak memakai satu blob besar. Setiap bagian disimpan di node sendiri,
   sehingga HP dan laptop tidak saling menimpa. */
(function () {
  'use strict';

  const CFG = window.RYKU_FIREBASE || {};
  const FARM = CFG.farmPath || 'farms/kebun01';

  // node RTDB -> field appState
  const SECTIONS = {
    config: ['farmProfile', 'instalasiSpec', 'cycle', 'varietas', 'pipaRows',
             'abMixConfig', 'abMixRecipe', 'sprayConfig', 'sprayProtocol', 'bgSettings'],
    tasks: ['calendarEntries'],
    finance: ['transaksi'],
    logs: ['logSemprot']
  };

  let app = null, auth = null, db = null;
  let user = null, role = null, configured = false, started = false;
  let loaded = false;
  let saveTimer = null;
  let pendingState = null;
  const hashes = {};
  const handlers = { auth: null, remote: null, live: null, status: null };
  const activeRefs = [];

  function detach() {
    activeRefs.forEach(r => { try { r.off(); } catch (e) {} });
    activeRefs.length = 0;
  }

  const has = (v) => v !== undefined && v !== null;

  function isConfigured() {
    return !!(CFG.apiKey && CFG.databaseURL && CFG.apiKey.length > 20);
  }

  function emitStatus(state, text) {
    if (handlers.status) handlers.status(state, text || '');
  }

  function clean(value) {
    // RTDB menolak undefined; JSON round-trip juga menormalkan objek Firebase.
    return JSON.parse(JSON.stringify(value === undefined ? null : value));
  }

  function roleRef(uid) {
    return db.ref('users/' + uid + '/role');
  }

  async function resolveRole(uid) {
    try {
      const snap = await roleRef(uid).get();
      return snap.exists() ? String(snap.val()) : null;
    } catch (e) {
      return null;
    }
  }

  function init(opts) {
    handlers.auth = opts && opts.onAuth;
    handlers.remote = opts && opts.onRemote;
    handlers.live = opts && opts.onLive;
    handlers.status = opts && opts.onStatus;

    configured = isConfigured();
    if (!configured) {
      emitStatus('error', 'Firebase belum dikonfigurasi (apiKey kosong)');
      if (handlers.auth) handlers.auth({ user: null, role: null, configured: false });
      return false;
    }
    if (typeof firebase === 'undefined') {
      emitStatus('error', 'SDK Firebase gagal dimuat');
      return false;
    }

    app = firebase.apps && firebase.apps.length ? firebase.app() : firebase.initializeApp(CFG);
    auth = firebase.auth(app);
    db = firebase.database(app);

    emitStatus('connecting', 'Memeriksa sesi...');

    auth.onAuthStateChanged(async (u) => {
      user = u || null;
      role = null;
      loaded = false;
      started = false;
      detach();
      Object.keys(hashes).forEach(k => delete hashes[k]);

      if (!user) {
        emitStatus('offline', 'Belum login');
        if (handlers.auth) handlers.auth({ user: null, role: null, configured: true });
        return;
      }

      role = await resolveRole(user.uid);
      if (handlers.auth) handlers.auth({ user: user, role: role, configured: true });

      if (!role) {
        emitStatus('error', 'Akun belum punya role di /users');
        return;
      }

      try {
        await loadAll();
        subscribe();
        emitStatus('connected', 'Tersinkron • ' + user.email);
      } catch (e) {
        emitStatus('error', 'Gagal baca database: ' + (e && e.code ? e.code : 'error'));
      }
    });

    return true;
  }

  async function loadAll() {
    const nodes = Object.keys(SECTIONS);
    const results = await Promise.all(nodes.map(n => db.ref(FARM + '/' + n).get()));
    const out = {};
    nodes.forEach((node, i) => {
      const snap = results[i];
      const val = snap.exists() ? snap.val() : null;
      out[node] = val;
      hashes[node] = val ? JSON.stringify(val) : '';
    });
    loaded = true;
    started = true;
    if (handlers.remote) handlers.remote(out);
    subscribeLive();
    return out;
  }

  function subscribe() {
    Object.keys(SECTIONS).forEach(node => {
      const r = db.ref(FARM + '/' + node);
      activeRefs.push(r);
      r.on('value', (snap) => {
        const val = snap.exists() ? snap.val() : null;
        const h = val ? JSON.stringify(val) : '';
        if (h === hashes[node]) return;
        hashes[node] = h;
        if (handlers.remote) handlers.remote({ [node]: val });
      });
    });
  }

  function subscribeLive() {
    const r = db.ref(FARM + '/live');
    activeRefs.push(r);
    r.on('value', (snap) => {
      if (snap.exists() && handlers.live) handlers.live(snap.val());
    });
  }

  /* Simpan hanya bagian yang berubah. */
  function queueSave(state) {
    if (!started || !user || !loaded) return;
    pendingState = state;
    clearTimeout(saveTimer);
    saveTimer = setTimeout(() => flushSave(pendingState), 800);
  }

  function flushSave(state) {
    if (!state || !started) return;
    const writes = [];
    Object.keys(SECTIONS).forEach(node => {
      const payload = {};
      SECTIONS[node].forEach(key => {
        if (has(state[key])) payload[key] = state[key];
      });
      const json = JSON.stringify(payload);
      if (hashes[node] === json) return;
      hashes[node] = json;
      writes.push([node, payload]);
    });
    if (!writes.length) return;

    emitStatus('connecting', 'Menyimpan...');
    Promise.all(writes.map(([node, payload]) =>
      db.ref(FARM + '/' + node).set(clean(payload))
    )).then(() => {
      emitStatus('connected', 'Tersimpan • ' + new Date().toLocaleTimeString('id-ID'));
    }).catch((e) => {
      writes.forEach(([node]) => { delete hashes[node]; });
      emitStatus('error', 'Gagal simpan: ' + (e && e.code ? e.code : 'error'));
    });
  }

  function signIn(email, password) {
    if (!configured) return Promise.reject(new Error('Firebase belum dikonfigurasi'));
    return auth.signInWithEmailAndPassword(email.trim(), password);
  }

  function signOut() {
    if (!auth) return Promise.resolve();
    clearTimeout(saveTimer);
    return auth.signOut();
  }

  async function sendCommand(cmd) {
    if (!user) throw new Error('Belum login');
    return db.ref(FARM + '/commands').push({
      cmd: cmd,
      ts: Date.now(),
      status: 'pending',
      by: user.email || user.uid
    });
  }

  async function recentReadings(limit) {
    const snap = await db.ref(FARM + '/readings').limitToLast(limit || 40).get();
    const rows = [];
    snap.forEach(child => { rows.push({ key: child.key, value: child.val() }); });
    return rows;
  }

  function ref(path) {
    if (!db) throw new Error('Database belum siap');
    return db.ref(path);
  }

  const api = {
    FARM,
    SECTIONS,
    init,
    signIn,
    signOut,
    sendCommand,
    recentReadings,
    ref,
    queueSave,
    flushSave,
    isConfigured,
    farmRef: (suffix) => FARM + (suffix ? '/' + suffix : ''),
    getUser: () => user,
    getRole: () => role,
    isAdmin: () => role === 'admin',
    canEdit: () => role === 'admin' || role === 'worker'
  };
  window.RykuCloud = api;
})();
