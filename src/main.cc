// libtolinom: adds "Tolino Hacks" and "Apps" to nickel's More menu, and keeps
// the device awake and online while SSH or remote access is running.
#include "common.h"
#include "NickelHook.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EXPORT extern "C" __attribute__((visibility("default")))

static bool keep_awake() {
    return access("/tmp/tolinom-keepawake", F_OK) == 0;
}

// --- menu entries ------------------------------------------------------------

static void (*orig_setupUi)(void *, QWidget *);
static void (*orig_betaFeatures)(void *);
static void *g_panelShim, *g_appsShim;
static void * volatile g_exitShim;             // reader.js asked to close the browser
static struct { void *shim; std::string url, window; } g_websites[4];

static void add_entry(void *container, void *layout, QWidget *view,
                      const FakeQString *label, const char *icon, void **shim) {
    typedef void (*pixmapCtor_t)(void *, const void *, const char *, int);
    typedef void (*buttonCtor_t)(void *, void *);
    static pixmapCtor_t pixmapCtor = (pixmapCtor_t)dlsym(RTLD_DEFAULT, "_ZN7QPixmapC1ERK7QStringPKc6QFlagsIN2Qt19ImageConversionFlagEE");
    static buttonCtor_t buttonCtor = (buttonCtor_t)dlsym(RTLD_DEFAULT, "_ZN14IconLeftButtonC1EP7QWidget");
    static setQS_t setText = (setQS_t)dlsym(RTLD_DEFAULT, "_ZN14IconLeftButton7setTextERK7QString");
    static setQS_t setIcon = (setQS_t)dlsym(RTLD_DEFAULT, "_ZN14IconLeftButton9setPixmapERK7QPixmap");

    // The same element as nickel's own entries, or a plain one without it.
    void *item = fn_new(32768);
    bool native = buttonCtor && setText;
    if (native) {
        buttonCtor(item, container);
        setText(item, label);
        if (pixmapCtor && setIcon) {
            void *pixmap = fn_new(64);   // larger than a QPixmap; kept for good
            memset(pixmap, 0, 64);
            QStr path(icon);
            pixmapCtor(pixmap, path.get(), nullptr, 0);
            setIcon(item, pixmap);
        }
    } else {
        fn_miCtor(item, container, false, false);
        fn_miSetText(item, label);
        if (fn_miRegGest) fn_miRegGest(item);
    }
    fn_addWidget(layout, item, 0, 0);

    // We cannot define Qt slots without moc. A hidden check box turns the tap
    // into the betaFeatures() signal, which we hook below.
    STACK_QS(empty, u"");
    *shim = fn_new(32768);
    fn_btnCtor(*shim, &empty, view);
    fn_setCheckable(*shim, true);
    qt_connect(item, native ? "2tapped()" : "2tapped(bool)", *shim, "1toggle()");
    qt_connect(*shim, "2toggled(bool)", view, "2betaFeatures()");
}

EXPORT void nm_hook_setupUi(void *ui, QWidget *view) {
    orig_setupUi(ui, view);
    if (!qt_ready()) return;
    // Start of Ui_MoreView: moreViewLayout, moreContainer, moreContainerLayout
    void **fields = (void **)ui;
    if (!fields[1] || !fields[2]) return;
    STACK_QS(panel, u"Tolino Hacks");
    STACK_QS(apps, u"Apps");
    add_entry(fields[1], fields[2], view, &panel, ADDS "/icons/tolino-hacks.png", &g_panelShim);
    add_entry(fields[1], fields[2], view, &apps, ADDS "/icons/apps.png", &g_appsShim);
    for (auto &w : g_websites) w.shim = nullptr;
    int i = 0;
    for (const Website &w : find_websites()) {
        QStr *name = new QStr(w.name);   // kept: the entry refers to the text
        add_entry(fields[1], fields[2], view, name->get(), w.icon.c_str(), &g_websites[i].shim);
        g_websites[i].url = w.url;
        g_websites[i++].window = w.window;
    }
}

// True if this check box caused the signal; it is reset without a new signal.
static bool take(void *shim) {
    if (!shim || !fn_isChecked || !fn_isChecked(shim)) return false;
    typedef bool (*block_t)(void *, bool);
    static block_t block = (block_t)dlsym(RTLD_DEFAULT, "_ZN7QObject12blockSignalsEb");
    static setBool_t setChecked = (setBool_t)dlsym(RTLD_DEFAULT, "_ZN15QAbstractButton10setCheckedEb");
    if (!block || !setChecked) return false;
    bool before = block(shim, true);
    setChecked(shim, false);
    block(shim, before);
    return true;
}

EXPORT void nm_hook_betaFeatures(void *view) {
    for (auto &w : g_websites) {
        if (take(w.shim)) { open_website(w.url, w.window); return; }
    }
    if (take(g_panelShim)) show_panel(view);
    else if (take(g_appsShim)) show_apps_launcher(view);
    else orig_betaFeatures(view);
}

// --- regular browser ---------------------------------------------------------

// Constructors return the object on ARM.
static void *(*orig_browserPage)(void *, void *, void *);

EXPORT void *nm_hook_browserPage(void *page, void *profile, void *parent) {
    void *result = orig_browserPage(page, profile, parent);
    if (!qt_ready()) return result;
    add_reader_scripts(page);
    // window.print() is of no use here, so reader.js uses it for its exit
    // button. The poll thread sees the check mark, see below.
    if (!g_exitShim) {
        STACK_QS(empty, u"");
        void *shim = fn_new(32768);
        fn_btnCtor(shim, &empty, nullptr);
        fn_setCheckable(shim, true);
        g_exitShim = shim;
    }
    qt_connect(page, "2printRequested()", g_exitShim, "1toggle()");
    return result;
}

// --- staying awake and online ------------------------------------------------

static bool (*orig_canSuspend)(void *);
static void (*orig_suspend)(void *);
static void (*orig_suspendDevice)(void *, const void *);
static void (*orig_suspendAlarm)(void *, const void *);
static bool (*orig_forceWifiOn)(void *);

static void restart_idle_timer(void *pm) {
    static void_fn_t fn = (void_fn_t)dlsym(RTLD_DEFAULT, "_ZN12PowerManager14updateLastUsedEv");
    if (fn && pm) fn(pm);
}

// canSuspend() announces the sleep to all parts of nickel, and WirelessManager
// answers by switching WiFi off. So say no before that announcement; blocking
// only suspend() leaves the device awake but offline.
EXPORT bool nm_hook_canSuspend(void *pm) {
    if (!keep_awake()) return orig_canSuspend(pm);
    restart_idle_timer(pm);
    return false;
}

EXPORT void nm_hook_suspend(void *pm) {
    if (keep_awake()) restart_idle_timer(pm); else orig_suspend(pm);
}

EXPORT void nm_hook_suspendDevice(void *pm, const void *reason) {
    if (keep_awake()) restart_idle_timer(pm); else orig_suspendDevice(pm, reason);
}

EXPORT void nm_hook_suspendAlarm(void *pm, const void *reason) {
    if (keep_awake()) restart_idle_timer(pm); else orig_suspendAlarm(pm, reason);
}

// Nickel's own developer option: its WiFi watchdog leaves the radio on.
EXPORT bool nm_hook_forceWifiOn(void *settings) {
    return keep_awake() || orig_forceWifiOn(settings);
}

// --- requests from outside nickel's thread ------------------------------------

// Nickel's WiFi watchdog disconnects about a minute after the last touch. It
// does not see SSH or the tunnel, so tell it that WiFi is in use.
static void wifi_is_used() {
    typedef void *(*instance_t)();
    static instance_t instance = (instance_t)dlsym(RTLD_DEFAULT, "_ZN12WifiWatchdog14sharedInstanceEv");
    static void_fn_t touch = (void_fn_t)dlsym(RTLD_DEFAULT, "_ZN12WifiWatchdog23updateLastActivityToNowEv");
    void *watchdog = instance && touch ? instance() : nullptr;
    if (watchdog) touch(watchdog);
}

// Runs on nickel's own thread: a rescan request that is ours in disguise.
// Requests are bits, so that several can wait; g_disguised counts our calls.
enum Request { OPEN_WEBSITE = 1, CLOSE_WEBSITE = 2, CONNECT_WIFI = 4, KEEP_WIFI = 8 };
static volatile int g_requests = 0, g_disguised = 0;
static void (*orig_sync)(void *);

static bool request(Request what) {
    __sync_fetch_and_or(&g_requests, what);
    __sync_fetch_and_add(&g_disguised, 1);
    if (library_sync_later()) return true;
    __sync_fetch_and_sub(&g_disguised, 1);
    __sync_fetch_and_and(&g_requests, ~what);
    return false;
}

EXPORT void nm_hook_sync(void *manager) {
    if (g_disguised <= 0) { orig_sync(manager); return; }
    __sync_fetch_and_sub(&g_disguised, 1);
    int what = __sync_fetch_and_and(&g_requests, 0);
    if (!what || !qt_ready()) return;
    if (what & KEEP_WIFI) wifi_is_used();
    if (what & CONNECT_WIFI) connect_wifi();
    if (what & CLOSE_WEBSITE) {
        take(g_exitShim);
        close_website();
    }
    if (what & OPEN_WEBSITE) {
        std::vector<Website> all = find_websites();
        if (!all.empty()) open_website(all[0].url, all[0].window);
    }
}

// --- library rescan ----------------------------------------------------------

// Asking for the object ourselves could create it, on the wrong thread, where
// it would never react to anything again. So remember it when nickel's own
// thread asks for it.
static void * volatile g_syncManager = nullptr;
static void *(*orig_syncInstance)();

EXPORT void *nm_hook_syncInstance() {
    void *manager = orig_syncInstance();
    if (!g_syncManager && gettid() == getpid()) {
        g_syncManager = manager;
        dbglog("nickel is ready");
    }
    return manager;
}

bool library_sync_later() {
    if (g_syncManager) qt_call_later(g_syncManager, "1sync()");
    return g_syncManager != nullptr;
}

static void *poll_thread(void *) {
    for (;;) {
        usleep(150000);
        // th.py and scripts create this file to request a rescan.
        if (access("/tmp/tolinom-sync-request", F_OK) == 0 && library_sync_later())
            unlink("/tmp/tolinom-sync-request");
        // For measurements over SSH.
        if (access(ADDS "/web-debug", F_OK) == 0 && access("/tmp/tolinom-open-website", F_OK) == 0
                && request(OPEN_WEBSITE)) unlink("/tmp/tolinom-open-website");
        static int ticks = 0;
        if (++ticks >= 130) {              // every 20 seconds
            ticks = 0;
            if (keep_awake()) request(KEEP_WIFI);
        }
        // th.py: remote access is on, but WiFi has been gone for a while.
        if (access("/tmp/tolinom-connect-wifi", F_OK) == 0 && request(CONNECT_WIFI))
            unlink("/tmp/tolinom-connect-wifi");
        static bool closing = false;
        bool exit = g_exitShim && fn_isChecked(g_exitShim);
        if (exit && !closing) request(CLOSE_WEBSITE);
        closing = exit;
        epdc_check_view();
        panel_watch();
    }
    return nullptr;
}

// --- setup -------------------------------------------------------------------

static int init() {
    // Programs started by nickel must not load this library: NickelHook's crash
    // protection would run in each of them and rename the file.
    unsetenv("LD_PRELOAD");
    dbglog("tolino-hacks " TH_VERSION " loaded");
    // For development: Chromium's debugging port, reachable only from the
    // device itself. Anyone using it controls the web apps and their logins,
    // so it is off unless this file exists.
    if (access(ADDS "/web-debug", F_OK) == 0) {
        setenv("QTWEBENGINE_REMOTE_DEBUGGING", "127.0.0.1:9222", 1);
        dbglog("web debugging is on");
    }
    pthread_t thread;
    if (pthread_create(&thread, nullptr, poll_thread, nullptr) == 0) pthread_detach(thread);
    return 0;
}

static struct nh_info info = {
    .name = "tolinom", .desc = "tolino-hacks " TH_VERSION, .uninstall_flag = nullptr,
    .uninstall_xflag = nullptr, .failsafe_delay = 15,
};

#define HOOK(symbol, fn, original) \
    {.sym = symbol, .sym_new = fn, .lib = "libnickel.so.1.0.0", \
     .out = (void **)&original, .desc = nullptr, .optional = true}

static struct nh_hook hooks[] = {
    HOOK("_ZN11Ui_MoreView7setupUiEP7QWidget", "nm_hook_setupUi", orig_setupUi),
    HOOK("_ZN8MoreView12betaFeaturesEv", "nm_hook_betaFeatures", orig_betaFeatures),
    HOOK("_ZN14BrowserWebPageC1EP17QWebEngineProfileP7QObject", "nm_hook_browserPage", orig_browserPage),
    HOOK("_ZN12PowerManager10canSuspendEv", "nm_hook_canSuspend", orig_canSuspend),
    HOOK("_ZN12PowerManager7suspendEv", "nm_hook_suspend", orig_suspend),
    HOOK("_ZN12PowerManager13suspendDeviceERK7QString", "nm_hook_suspendDevice", orig_suspendDevice),
    HOOK("_ZN12PowerManager22suspendDeviceWithAlarmERK7QString", "nm_hook_suspendAlarm", orig_suspendAlarm),
    HOOK("_ZN19PlugWorkflowManager14sharedInstanceEv", "nm_hook_syncInstance", orig_syncInstance),
    HOOK("_ZN19PlugWorkflowManager4syncEv", "nm_hook_sync", orig_sync),
    HOOK("_ZN11DevSettings11forceWifiOnEv", "nm_hook_forceWifiOn", orig_forceWifiOn),
    {},
};

NickelHook(.init = &init, .info = &info, .hook = hooks, )
