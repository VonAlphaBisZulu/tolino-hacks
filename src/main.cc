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

static void add_entry(void *container, void *layout, QWidget *view,
                      const FakeQString *label, const char *icon, void **shim) {
    typedef void (*spacing_t)(void *, int);
    typedef void (*frameCtor_t)(void *, void *, int);
    typedef void (*pixmapCtor_t)(void *, const void *, const char *, int);
    static spacing_t addSpacing = (spacing_t)dlsym(RTLD_DEFAULT, "_ZN10QBoxLayout10addSpacingEi");
    static frameCtor_t frameCtor = (frameCtor_t)dlsym(RTLD_DEFAULT, "_ZN6QFrameC1EP7QWidget6QFlagsIN2Qt10WindowTypeEE");
    static spacing_t setShape = (spacing_t)dlsym(RTLD_DEFAULT, "_ZN6QFrame13setFrameShapeENS_5ShapeE");
    static spacing_t setShadow = (spacing_t)dlsym(RTLD_DEFAULT, "_ZN6QFrame14setFrameShadowENS_6ShadowE");
    static spacing_t setLineWidth = (spacing_t)dlsym(RTLD_DEFAULT, "_ZN6QFrame12setLineWidthEi");
    static pixmapCtor_t pixmapCtor = (pixmapCtor_t)dlsym(RTLD_DEFAULT, "_ZN7QPixmapC1ERK7QStringPKc6QFlagsIN2Qt19ImageConversionFlagEE");
    static setQS_t setIcon = (setQS_t)dlsym(RTLD_DEFAULT, "_ZN12MenuTextItem16setLeftIconImageERK7QPixmap");

    void *item = fn_new(32768);
    fn_miCtor(item, container, false, false);
    fn_miSetText(item, label);
    if (pixmapCtor && setIcon) {
        void *pixmap = fn_new(64);   // larger than a QPixmap; kept for good
        memset(pixmap, 0, 64);
        QStr path(icon);
        pixmapCtor(pixmap, path.get(), nullptr, 0);
        setIcon(item, pixmap);
    }
    if (fn_miRegGest) fn_miRegGest(item);
    STACK_QS(css, u"*{font-style:normal;font-weight:normal;}");
    fn_setSS(item, &css);

    if (addSpacing) addSpacing(layout, 18);
    fn_addWidget(layout, item, 0, 0);
    if (addSpacing) addSpacing(layout, 18);
    if (frameCtor && setShape) {
        void *line = fn_new(2048);
        frameCtor(line, container, 0);
        setShape(line, 4);                       // horizontal line
        if (setShadow) setShadow(line, 16);      // plain
        if (setLineWidth) setLineWidth(line, 2);
        STACK_QS(lineCss, u"QFrame{color:#888;margin:0 24px;}");
        fn_setSS(line, &lineCss);
        fn_addWidget(layout, line, 0, 0);
    }

    // We cannot define Qt slots without moc. A hidden check box turns the tap
    // into the betaFeatures() signal, which we hook below.
    STACK_QS(empty, u"");
    *shim = fn_new(32768);
    fn_btnCtor(*shim, &empty, view);
    fn_setCheckable(*shim, true);
    qt_connect(item, "2tapped(bool)", *shim, "1toggle()");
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
    if (take(g_panelShim)) show_panel(view);
    else if (take(g_appsShim)) show_apps_launcher(view);
    else orig_betaFeatures(view);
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

// --- library rescan ----------------------------------------------------------

void library_sync_later() {
    typedef void *(*instance_t)();
    static instance_t instance = (instance_t)dlsym(RTLD_DEFAULT,
        "_ZN19PlugWorkflowManager14sharedInstanceEv");
    if (instance) qt_call_later(instance(), "1sync()");
}

static void *poll_thread(void *) {
    for (;;) {
        usleep(150000);
        // th.py and scripts create this file to request a rescan.
        if (unlink("/tmp/tolinom-sync-request") == 0) library_sync_later();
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
    HOOK("_ZN12PowerManager10canSuspendEv", "nm_hook_canSuspend", orig_canSuspend),
    HOOK("_ZN12PowerManager7suspendEv", "nm_hook_suspend", orig_suspend),
    HOOK("_ZN12PowerManager13suspendDeviceERK7QString", "nm_hook_suspendDevice", orig_suspendDevice),
    HOOK("_ZN12PowerManager22suspendDeviceWithAlarmERK7QString", "nm_hook_suspendAlarm", orig_suspendAlarm),
    HOOK("_ZN11DevSettings11forceWifiOnEv", "nm_hook_forceWifiOn", orig_forceWifiOn),
    {},
};

NickelHook(.init = &init, .info = &info, .hook = hooks, )
