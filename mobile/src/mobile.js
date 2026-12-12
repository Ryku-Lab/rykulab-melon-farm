/* RykuLab Android shell: tombol Back, status jaringan, dan penanda platform. */
(function () {
  var cap = window.Capacitor;
  if (!cap || typeof cap.isNativePlatform !== 'function' || !cap.isNativePlatform()) return;

  document.documentElement.classList.add('native-app');

  var APP = cap.Plugins && cap.Plugins.App;
  var page = (location.pathname.split('/').pop() || 'index.html').toLowerCase();
  var isIndex = page === '' || page === 'index.html';
  var lastBackAt = 0;

  function openOverlay() {
    var modal = document.querySelector('[id^="modal-"]:not(.hidden)');
    if (modal) return { type: 'modal', el: modal, id: modal.id };
    var dlg = document.querySelector('dialog[open]');
    if (dlg) return { type: 'dialog', el: dlg };
    var sidebar = document.getElementById('sidebar');
    if (sidebar && window.innerWidth < 1024 && !sidebar.classList.contains('-translate-x-full')) {
      return { type: 'sidebar' };
    }
    return null;
  }

  function closeOverlay(overlay) {
    if (overlay.type === 'modal') {
      if (typeof window.closeModal === 'function') window.closeModal(overlay.id);
      else overlay.el.classList.add('hidden');
    } else if (overlay.type === 'dialog') {
      if (typeof overlay.el.close === 'function') overlay.el.close();
    } else if (overlay.type === 'sidebar' && typeof window.toggleSidebar === 'function') {
      window.toggleSidebar();
    }
  }

  function onBack() {
    var overlay = openOverlay();
    if (overlay) {
      closeOverlay(overlay);
      return;
    }

    if (!isIndex) {
      if (history.length > 1) history.back();
      else location.replace('index.html');
      return;
    }

    var tab = (history.state && history.state.tab) || 'dashboard';
    if (tab !== 'dashboard') {
      history.back();
      return;
    }

    var now = Date.now();
    if (now - lastBackAt < 2000) {
      if (APP && typeof APP.exitApp === 'function') APP.exitApp();
      return;
    }
    lastBackAt = now;
    if (typeof window.showToast === 'function') window.showToast('Tekan sekali lagi untuk keluar');
  }

  if (APP && typeof APP.addListener === 'function') {
    APP.addListener('backButton', onBack);
  } else {
    document.addEventListener('backbutton', onBack);
  }

  if (isIndex && typeof window.switchTab === 'function') {
    var nativeSwitchTab = window.switchTab;
    window.switchTab = function (tab) {
      if (history.state && history.state.tab !== tab) {
        try { history.pushState({ tab: tab }, ''); } catch (e) {}
      }
      return nativeSwitchTab.apply(this, arguments);
    };
    try {
      if (!history.state || !history.state.tab) history.replaceState({ tab: 'dashboard' }, '');
    } catch (e) {}

    window.addEventListener('popstate', function (event) {
      var tab = (event.state && event.state.tab) || 'dashboard';
      nativeSwitchTab(tab);
    });
  }

  window.addEventListener('offline', function () {
    var el = document.getElementById('header-fb-sub');
    if (el) el.textContent = 'Tidak ada internet';
  });
})();
