// The "Apps" entry: HTML apps from .adds/apps in nickel's own web view.
#include "common.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// --- website apps ------------------------------------------------------------
//
// An app with a "url" in its manifest.json is a website. It gets its own entry
// in the More menu and opens in nickel's regular browser. If the manifest has a
// "reader" section, reader.js lays the site's pages out for e-paper there.

static std::string read_file(const std::string &path) {
    std::string out;
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && out.size() < 512 * 1024) out.append(buf, n);
    fclose(f);
    return out;
}

// First string value of a key. Enough for "name" and "url" near the top of a
// manifest; escapes are not supported.
static std::string json_string(const std::string &json, const char *key) {
    size_t at = json.find(std::string("\"") + key + "\"");
    if (at == std::string::npos) return "";
    at = json.find_first_not_of(" \t\r\n", at + strlen(key) + 2);
    if (at == std::string::npos || json[at] != ':') return "";
    at = json.find_first_not_of(" \t\r\n", at + 1);
    if (at == std::string::npos || json[at] != '"') return "";
    size_t end = json.find('"', at + 1);
    return end == std::string::npos ? "" : json.substr(at + 1, end - at - 1);
}

std::vector<Website> find_websites() {
    std::vector<Website> found;
    DIR *d = opendir(ADDS "/apps");
    if (!d) return found;
    while (struct dirent *de = readdir(d)) {
        if (de->d_name[0] == '.') continue;
        std::string dir = std::string(ADDS "/apps/") + de->d_name;
        Website w;
        w.manifest = read_file(dir + "/manifest.json");
        w.url = json_string(w.manifest, "url");
        if (w.url.compare(0, 8, "https://") != 0) continue;
        w.name = json_string(w.manifest, "name");
        w.window = json_string(w.manifest, "window");
        if (w.name.empty()) w.name = de->d_name;
        w.icon = access((dir + "/icon.png").c_str(), F_OK) == 0 ? dir + "/icon.png" : ADDS "/icons/website.png";
        found.push_back(w);
        if (found.size() == 4) break;
    }
    closedir(d);
    return found;
}

// Like the "Web browser" entry in nickel's settings; connects WiFi first if
// necessary. window: "page" (default) opens it like nickel's other pages,
// "full" as a window over the whole screen, "popup" as a window with a border.
void open_website(const std::string &address, const std::string &window) {
    typedef void (*urlCtor_t)(FakeQUrl *);
    typedef void (*setUrl_t)(FakeQUrl *, const void *, int);
    typedef void (*open_t)(void *, bool, const FakeQUrl *, const FakeQString *, bool);
    static urlCtor_t urlCtor = (urlCtor_t)dlsym(RTLD_DEFAULT, "_ZN4QUrlC1Ev");
    static setUrl_t setUrl = (setUrl_t)dlsym(RTLD_DEFAULT, "_ZN4QUrl6setUrlERK7QStringNS_11ParsingModeE");
    static addW_t managerCtor = (addW_t)dlsym(RTLD_DEFAULT, "_ZN22BrowserWorkflowManagerC1EP7QObject");
    static open_t openBrowser = (open_t)dlsym(RTLD_DEFAULT,
        "_ZN22BrowserWorkflowManager11openBrowserEbRK4QUrlRK7QStringb");
    static void *manager = nullptr;
    if (!urlCtor || !setUrl || !managerCtor || !openBrowser) {
        dbglog("websites: no browser on this firmware");
        return;
    }
    if (!manager) {
        manager = fn_new(256);
        memset(manager, 0, 256);
        managerCtor(manager, nullptr);
    }
    QStr text(address);
    FakeQUrl url = {nullptr};
    urlCtor(&url);
    setUrl(&url, text.get(), 0);
    STACK_QS(none, u"");
    bool full = window == "full", popup = window == "popup";
    dbglog("websites: opening %s (%s)", address.c_str(), full ? "full" : popup ? "popup" : "page");
    openBrowser(manager, full || popup, &url, &none, full);
}

// Leaves the browser page the way nickel does: take its controller off the stack.
void close_website() {
    typedef void *(*get_t)();
    typedef void *(*top_t)(void *);
    static get_t instance = (get_t)dlsym(RTLD_DEFAULT, "_ZN20MainWindowController14sharedInstanceEv");
    static top_t top = (top_t)dlsym(RTLD_DEFAULT, "_ZN20MainWindowController13topControllerEv");
    static addW_t pop = (addW_t)dlsym(RTLD_DEFAULT, "_ZN20MainWindowController3popEP18AbstractController");
    void *mwc = instance && top && pop ? instance() : nullptr;
    void *controller = mwc ? top(mwc) : nullptr;
    dbglog("websites: closing, controller=%p", controller);
    if (controller) pop(mwc, controller);
}

// Installs reader.js once per website app. Each copy only acts on its own site.
void add_reader_scripts(void *page) {
    typedef void *(*scripts_t)(void *);
    typedef void (*setInt_t)(void *, unsigned int);
    scripts_t scripts = (scripts_t)dlsym(RTLD_DEFAULT, "_ZN14QWebEnginePage7scriptsEv");
    void_fn_t ctor = (void_fn_t)dlsym(RTLD_DEFAULT, "_ZN16QWebEngineScriptC1Ev");
    setQS_t setSource = (setQS_t)dlsym(RTLD_DEFAULT, "_ZN16QWebEngineScript13setSourceCodeERK7QString");
    setInt_t setPoint = (setInt_t)dlsym(RTLD_DEFAULT, "_ZN16QWebEngineScript17setInjectionPointENS_14InjectionPointE");
    setInt_t setWorld = (setInt_t)dlsym(RTLD_DEFAULT, "_ZN16QWebEngineScript10setWorldIdEj");
    addW_t insert = (addW_t)dlsym(RTLD_DEFAULT, "_ZN26QWebEngineScriptCollection6insertERK16QWebEngineScript");
    if (!page || !scripts || !ctor || !setSource || !setPoint || !setWorld || !insert) return;
    std::string reader = read_file(ADDS "/apps/launcher/reader.js");
    if (reader.empty()) return;
    for (const Website &w : find_websites()) {
        if (w.manifest.find("\"reader\"") == std::string::npos) continue;
        QStr source("(() => {\nconst APP = " + w.manifest + ";\n" + reader + "\n})();");
        void *script[4] = {nullptr};   // one shared pointer; the rest is spare
        ctor(script);
        setSource(script, source.get());
        setPoint(script, 2);           // DocumentCreation
        setWorld(script, 1);           // ApplicationWorld: separate from the site's scripts
        insert(scripts(page), script);
        dbglog("websites: reader for %s", w.name.c_str());
    }
}

// Show a single web app full-screen in a frameless QDialog hosting a
// QWebEngineView. The HTML inside is responsible for its own chrome
// (header, X close, etc.). Closing happens when the page calls
// window.close() — we intercept windowCloseRequested and accept().
static void show_webapp(void *parent, const char *index_path,
                        const char *display_name) {
    // Resolve symbols lazily so that even devices without QtWebEngine in
    // memory degrade gracefully (the panel just won't open the app).
    typedef void (*viewCtor_t)(void*, void*);
    typedef void (*viewSetUrl_t)(void*, const FakeQUrl*);
    typedef void (*urlCtor_t)(FakeQUrl*);
    typedef void (*urlSetUrl_t)(FakeQUrl*, const void*, int);
    typedef void (*resizeFn_t)(void*, int, int);
    static viewCtor_t   fn_viewCtor   = nullptr;
    static viewSetUrl_t fn_viewSetUrl = nullptr;
    static urlCtor_t    fn_urlCtor    = nullptr;
    static urlSetUrl_t  fn_urlSetUrl  = nullptr;
    static resizeFn_t   fn_resize     = nullptr;
    if (!fn_viewCtor)   fn_viewCtor   = (viewCtor_t)  dlsym(RTLD_DEFAULT, "_ZN14QWebEngineViewC1EP7QWidget");
    if (!fn_viewSetUrl) fn_viewSetUrl = (viewSetUrl_t)dlsym(RTLD_DEFAULT, "_ZN14QWebEngineView6setUrlERK4QUrl");
    if (!fn_urlCtor)    fn_urlCtor    = (urlCtor_t)   dlsym(RTLD_DEFAULT, "_ZN4QUrlC1Ev");
    if (!fn_urlSetUrl)  fn_urlSetUrl  = (urlSetUrl_t) dlsym(RTLD_DEFAULT, "_ZN4QUrl6setUrlERK7QStringNS_11ParsingModeE");
    if (!fn_resize)     fn_resize     = (resizeFn_t)  dlsym(RTLD_DEFAULT, "_ZN7QWidget6resizeEii");
    if (!fn_viewCtor || !fn_viewSetUrl || !fn_urlCtor || !fn_urlSetUrl) {
        dbglog("apps: QtWebEngine symbols missing");
        return;
    }

    typedef int  (*exec_t)(void*);
    typedef void (*qDialogCtor_t)(void*, void*, int);
    typedef void (*qVBoxCtor_t)(void*, void*);
    typedef void (*layMargins_t)(void*, int, int, int, int);
    typedef void (*setGeo_t)(void*, const FakeQRect*);
    static exec_t        fn_exec_local = nullptr;
    static qDialogCtor_t fn_qDlgCtor   = nullptr;
    static qVBoxCtor_t   fn_vboxCtor   = nullptr;
    static layMargins_t  fn_layMargins = nullptr;
    static setGeo_t      fn_setGeo     = nullptr;
    if (!fn_exec_local) fn_exec_local = (exec_t)dlsym(RTLD_DEFAULT, "_ZN7QDialog4execEv");
    if (!fn_qDlgCtor)   fn_qDlgCtor   = (qDialogCtor_t)dlsym(RTLD_DEFAULT, "_ZN7QDialogC1EP7QWidget6QFlagsIN2Qt10WindowTypeEE");
    if (!fn_vboxCtor)   fn_vboxCtor   = (qVBoxCtor_t)dlsym(RTLD_DEFAULT, "_ZN11QVBoxLayoutC1EP7QWidget");
    // QBoxLayout::addWidget(QWidget*) (no stretch/align overload) — actually
    // we'll reuse the existing fn_addWidget which is the 4-arg overload.
    if (!fn_layMargins) fn_layMargins = (layMargins_t)dlsym(RTLD_DEFAULT, "_ZN7QLayout18setContentsMarginsEiiii");
    if (!fn_setGeo)     fn_setGeo     = (setGeo_t)dlsym(RTLD_DEFAULT, "_ZN7QWidget11setGeometryERK5QRect");
    if (!fn_qDlgCtor || !fn_vboxCtor || !fn_exec_local) {
        dbglog("apps: QDialog/QVBox symbols missing");
        return;
    }

    // Build the file:// URL
    char urlBuf[512];
    snprintf(urlBuf, sizeof(urlBuf), "file://%s", index_path);
    QStr urlText(urlBuf);

    FakeQUrl url = {nullptr};
    fn_urlCtor(&url);
    fn_urlSetUrl(&url, urlText.get(), 0);

    (void)display_name;

    // Frameless modal QDialog (no title bar, no chrome, no padding).
    // Qt::FramelessWindowHint = 0x00000800.
    void *dlg = fn_new(32768);
    if (!dlg) return;
    fn_qDlgCtor(dlg, parent, 0x00000800);

    // Force application-level modality so input is fully captured and the
    // very first tap inside the dialog reaches the WebView (without it,
    // the first event sometimes only activates the window).
    typedef void (*setMod_t)(void*, int);
    static setMod_t fn_setMod = nullptr;
    if (!fn_setMod) fn_setMod = (setMod_t)dlsym(RTLD_DEFAULT,
        "_ZN7QWidget17setWindowModalityEN2Qt15WindowModalityE");
    // NonModal (0): the dialog stays open via exec()'s event loop but
    // does NOT grab input, so taps in the status-bar gutter actually
    // reach nickel's status bar widgets (WiFi icon, etc.) instead of
    // being absorbed by our modal.
    if (fn_setMod) fn_setMod(dlg, 0); // Qt::NonModal

    // Make sure the view accepts touch events directly, not just synthetic
    // mouse events converted from touches (the conversion adds a focus-grab
    // hop). WidgetAttribute::WA_AcceptTouchEvents = 64 in Qt 6.
    typedef void (*setAttr_t)(void*, int, bool);
    static setAttr_t fn_setAttr = nullptr;
    if (!fn_setAttr) fn_setAttr = (setAttr_t)dlsym(RTLD_DEFAULT,
        "_ZN7QWidget12setAttributeEN2Qt15WidgetAttributeEb");

    // Try nickel's BaseDialogWebView for HTTPS-capable WebView. Skip the
    // QVBoxLayout entirely on this path — wrapper sets its own geometry
    // as a child of dlg. Survival logging at each step so we can see which
    // call crashes if this attempt also fails.
    typedef void  (*basedlgwv_ctor_t)(void*, void*);
    typedef void* (*getwv_t)(void*);
    static basedlgwv_ctor_t fn_bdwvCtor = nullptr;
    static getwv_t          fn_getwv    = nullptr;
    if (!fn_bdwvCtor) fn_bdwvCtor = (basedlgwv_ctor_t)dlsym(RTLD_DEFAULT, "_ZN17BaseDialogWebViewC1EP7QWidget");
    if (!fn_getwv)    fn_getwv    = (getwv_t)dlsym(RTLD_DEFAULT, "_ZN17BaseDialogWebView10getWebViewEv");

    void *layout  = nullptr;
    void *wrapper = nullptr;
    void *view    = nullptr;
    bool tryBdwv  = (fn_bdwvCtor && fn_getwv);
    // Opt-out file: if /mnt/onboard/.adds/tolinom-no-bdwv exists, skip and
    // use raw QWebEngineView. Lets you recover without re-flashing if a
    // nickel update breaks the BaseDialogWebView path.
    if (access(ADDS "/tolinom-no-bdwv", F_OK) == 0) tryBdwv = false;

    if (tryBdwv) {
        dbglog("apps: about to fn_new(262144) for BaseDialogWebView");
        wrapper = fn_new(262144);
        dbglog("apps: wrapper allocated at %p; calling ctor with dlg=%p", wrapper, dlg);
        if (wrapper) {
            fn_bdwvCtor(wrapper, (QWidget*)dlg);
            dbglog("apps: BaseDialogWebView ctor returned");
            // Inner view may be lazy-created on first show(). Show wrapper
            // first, then probe.
            typedef void (*show_t)(void*);
            static show_t fn_show2 = nullptr;
            if (!fn_show2) fn_show2 = (show_t)dlsym(RTLD_DEFAULT, "_ZN7QWidget4showEv");
            if (fn_show2) { fn_show2(wrapper); dbglog("apps: wrapper shown"); }
            view = fn_getwv(wrapper);
            dbglog("apps: getWebView returned %p", view);
        }
    }
    if (!view) {
        // Fallback: raw QWebEngineView with our own QVBoxLayout
        layout = fn_new(2048);
        if (layout) fn_vboxCtor(layout, dlg);
        if (layout && fn_layMargins) fn_layMargins(layout, 0, 0, 0, 0);
        view = fn_new(131072);
        if (!view) return;
        fn_viewCtor(view, nullptr);
            wrapper = view;
        dbglog("apps: fallback raw QWebEngineView=%p", view);
    }

    // Disable Chromium context menu — long-press on touch fires it,
    // and "Open in new window" creates orphan top-level windows.
    typedef void (*setCtxPolicy_t)(void*, int);
    static setCtxPolicy_t fn_setCtxPolicy = nullptr;
    if (!fn_setCtxPolicy) fn_setCtxPolicy = (setCtxPolicy_t)dlsym(RTLD_DEFAULT,
        "_ZN7QWidget20setContextMenuPolicyEN2Qt17ContextMenuPolicyE");
    if (fn_setCtxPolicy) fn_setCtxPolicy(view, 0); // Qt::NoContextMenu

    // Accept touches directly (avoids the touch->mouse synthetic conversion
    // that costs us the first tap). 64 = Qt::WA_AcceptTouchEvents in Qt 6.
    if (fn_setAttr) {
        fn_setAttr(view, 64, true);
        fn_setAttr(dlg,  64, true);
    }

    // Allow our file:// launcher (and apps) to load https:// content.
    // Chromium blocks this by default — file:// is treated as a unique
    // origin and remote URLs need an opt-in attribute on the page's
    // settings. The same attribute is set by nickel's beta browser.
    typedef void* (*pageSettings_t)(const void*);
    typedef void  (*setSettingsAttr_t)(void*, int, bool);
    static pageSettings_t    fn_pageSettings = nullptr;
    static setSettingsAttr_t fn_settingsAttr = nullptr;
    if (!fn_pageSettings) fn_pageSettings = (pageSettings_t)dlsym(RTLD_DEFAULT,
        "_ZNK14QWebEnginePage8settingsEv");
    if (!fn_settingsAttr) fn_settingsAttr = (setSettingsAttr_t)dlsym(RTLD_DEFAULT,
        "_ZN18QWebEngineSettings12setAttributeENS_12WebAttributeEb");
    typedef void* (*pageGetter2_t)(const void*);
    static pageGetter2_t fn_pageOf = nullptr;
    if (!fn_pageOf) fn_pageOf = (pageGetter2_t)dlsym(RTLD_DEFAULT,
        "_ZNK14QWebEngineView4pageEv");
    if (fn_pageOf && fn_pageSettings && fn_settingsAttr) {
        void *page = fn_pageOf(view);
        if (page) {
            void *settings = fn_pageSettings(page);
            if (settings) {
                // QWebEngineSettings::WebAttribute enum values (Qt 6.5):
                //   6 = LocalContentCanAccessRemoteUrls
                //   9 = LocalContentCanAccessFileUrls
                fn_settingsAttr(settings, 6,  true);
                fn_settingsAttr(settings, 9,  true);
                dbglog("apps: enabled remote/file access on page");
            }
        }
    }

    fn_viewSetUrl(view, &url);

    // Layout-managed: add wrapper. Bdwv path: set geometry directly.
    if (layout && fn_addWidget) {
        fn_addWidget(layout, wrapper, 1, 0);
    } else if (fn_setGeo && wrapper) {
        FakeQRect wgeo = {0, 0, 1071, 1447};
        fn_setGeo(wrapper, &wgeo);
        typedef void (*show_t)(void*);
        static show_t fn_show = nullptr;
        if (!fn_show) fn_show = (show_t)dlsym(RTLD_DEFAULT, "_ZN7QWidget4showEv");
        if (fn_show) fn_show(wrapper);
    }

    // Wire JS window.close() to dlg.accept() via QWebEnginePage signal.
    typedef void* (*pageGetter_t)(const void*);
    static pageGetter_t fn_page = nullptr;
    if (!fn_page) fn_page = (pageGetter_t)dlsym(RTLD_DEFAULT, "_ZNK14QWebEngineView4pageEv");
    if (fn_page) {
        void *page = fn_page(view);
        if (page) {
            qt_connect(page, "2windowCloseRequested()", dlg, "1accept()");
        }
    }

    // Native overlay close button — Chromium's window.close() is unreliable
    // for non-script-opened windows, so we provide a Qt-side X that always
    // works. Positioned absolute top-right above the WebView; raise()
    // pulls it on top of the layout-managed view.
    void *closeBtn = fn_new(8192);
    if (closeBtn && fn_btnCtor) {
        STACK_QS(xText, u"✕"); // ✕ multiplication X
        fn_btnCtor(closeBtn, &xText, (QWidget*)dlg);
        if (fn_setSS) {
            STACK_QS(xCss,
                u"QPushButton{background:#fff;border:2px solid #000;"
                 "border-radius:30px;font-size:36px;font-weight:300;"
                 "color:#000;}"
                 "QPushButton:pressed{background:#000;color:#fff;}");
            fn_setSS(closeBtn, &xCss);
        }
        if (fn_resize) fn_resize(closeBtn, 60, 60);
        // setGeometry on the button via QRect to position top-right
        FakeQRect btnGeo = {1072 - 76, 16, 1072 - 17, 75};
        if (fn_setGeo) fn_setGeo(closeBtn, &btnGeo);
        // Raise above the WebView so taps hit the button, not the page
        typedef void (*raise_t)(void*);
        static raise_t fn_raise = nullptr;
        if (!fn_raise) fn_raise = (raise_t)dlsym(RTLD_DEFAULT, "_ZN7QWidget5raiseEv");
        if (fn_raise) fn_raise(closeBtn);
        // Wire clicked → dlg.accept()
        qt_connect(closeBtn, "2clicked(bool)", dlg, "1accept()");
        dbglog("apps: native close button wired");
    }

    // Position and size: full e-paper display, top-left corner. QRect uses
    // inclusive (x1,y1,x2,y2) so right/bottom are size-1.
    // Leave a top gutter so nickel's status bar (battery, WiFi, time) stays
    // visible above our dialog. The user can tap the WiFi indicator to
    // troubleshoot connectivity without exiting the app and losing state.
    // Status-bar height is roughly 88 px on this firmware.
    const int SCREEN_W   = 1072;
    const int SCREEN_H   = 1448;
    const int TOP_GUTTER = 96;
    FakeQRect geo = {0, TOP_GUTTER, SCREEN_W - 1, SCREEN_H - 1};
    if (fn_setGeo) fn_setGeo(dlg, &geo);

    // Make sure the WebView has keyboard/touch focus the moment the dialog
    // opens — otherwise the first tap on a tile only activates the window
    // and doesn't reach the page. setFocus is a QWidget slot; queue it via
    // QTimer::singleShot so it fires once the event loop in exec() is
    // running.
    typedef void (*singleShot_t)(int, const void*, const char*);
    static singleShot_t fn_ss2 = nullptr;
    if (!fn_ss2) fn_ss2 = (singleShot_t)dlsym(RTLD_DEFAULT,
        "_ZN6QTimer10singleShotEiPK7QObjectPKc");
    typedef void (*activate_t)(void*);
    static activate_t fn_activate = nullptr;
    if (!fn_activate) fn_activate = (activate_t)dlsym(RTLD_DEFAULT,
        "_ZN7QWidget14activateWindowEv");
    if (fn_activate) fn_activate(dlg);
    if (fn_ss2) {
        fn_ss2(0, dlg,  "1activateWindow()");
        fn_ss2(0, view, "1setFocus()");
    }

    // Per-app refresh policy from manifest.json next to index.html.
    // Default fast/monochrome (no flash). Apps that genuinely need color
    // fidelity (e.g. photos, image-rich crosswords) declare
    // {"refresh":"color"} in their manifest. PARTIAL preserves existing
    // color pixels just fine for vivid hues; pastels fade either way
    // due to Kaleido 3's limited color depth.
    bool color = false;
    {
        const char *slash = strrchr(index_path, '/');
        if (slash) {
            int len = slash - index_path;
            char manifest[320];
            if (len < (int)sizeof(manifest) - 32) {
                memcpy(manifest, index_path, len);
                strcpy(manifest + len, "/manifest.json");
                FILE *mf = fopen(manifest, "r");
                if (mf) {
                    char buf[1024]; size_t n = fread(buf, 1, sizeof(buf)-1, mf); fclose(mf);
                    buf[n] = 0;
                    if (strstr(buf, "\"refresh\"") && strstr(buf, "\"color\"")) {
                        color = true;
                        dbglog("apps: manifest -> color refresh");
                    }
                }
            }
        }
    }

    dbglog("apps: launching %s -> %s color=%d", display_name, urlBuf, color);
    epdc_app_dialog(true, color);
    fn_exec_local(dlg);
    epdc_app_dialog(false, false);
    // Tell nickel to repaint the Mehr menu (the parent widget) so its
    // pixels are fresh in the framebuffer; then a GC16 cleanup refresh
    // pushes them out cleanly. Without the update() the EPDC refresh just
    // re-displays the stale ghost pixels Qt never overwrote.
    typedef void (*upd_t)(void*);
    static upd_t fn_update  = nullptr;
    static upd_t fn_repaint = nullptr;
    if (!fn_update)  fn_update  = (upd_t)dlsym(RTLD_DEFAULT, "_ZN7QWidget6updateEv");
    if (!fn_repaint) fn_repaint = (upd_t)dlsym(RTLD_DEFAULT, "_ZN7QWidget7repaintEv");
    if (fn_update && parent)  fn_update(parent);
    if (fn_repaint && parent) fn_repaint(parent);
    if (epdc_fast_mode()) epdc_full_refresh();
    dbglog("apps: closed %s", display_name);
}

// Embed-mode launch via nickel's MainWindowController::pushView. Returns
// true if the embed path succeeded (the view is now part of nickel's
// navigation stack and the status bar / nav footer stay visible). False
// means we should fall back to the floating QDialog launch.
//
// Opt-in via /mnt/onboard/.adds/tolinom-embed; when removed, the dialog
// path is used so a bad nickel update can't strand the launcher.
static bool try_show_launcher_embedded(const char *idx_path) {
    if (access(ADDS "/tolinom-embed", F_OK) != 0) return false;

    typedef void* (*mwcInst_t)();
    typedef void  (*pushView_t)(void*, void*);
    static mwcInst_t  fn_mwcInst  = nullptr;
    static pushView_t fn_pushView = nullptr;
    if (!fn_mwcInst)  fn_mwcInst  = (mwcInst_t) dlsym(RTLD_DEFAULT, "_ZN20MainWindowController14sharedInstanceEv");
    if (!fn_pushView) fn_pushView = (pushView_t)dlsym(RTLD_DEFAULT, "_ZN20MainWindowController8pushViewEP7QWidget");
    if (!fn_mwcInst || !fn_pushView) return false;

    void *mwc = fn_mwcInst();
    if (!mwc) return false;

    // QWebEngineView setup, same security flags as show_webapp.
    typedef void  (*viewCtor_t)(void*, void*);
    typedef void  (*viewSetUrl_t)(void*, const FakeQUrl*);
    typedef void  (*urlCtor_t)(FakeQUrl*);
    typedef void  (*urlSetUrl_t)(FakeQUrl*, const void*, int);
    static viewCtor_t   fn_vCtor  = nullptr;
    static viewSetUrl_t fn_vUrl   = nullptr;
    static urlCtor_t    fn_uCtor  = nullptr;
    static urlSetUrl_t  fn_uSetU  = nullptr;
    if (!fn_vCtor) fn_vCtor = (viewCtor_t)  dlsym(RTLD_DEFAULT, "_ZN14QWebEngineViewC1EP7QWidget");
    if (!fn_vUrl)  fn_vUrl  = (viewSetUrl_t)dlsym(RTLD_DEFAULT, "_ZN14QWebEngineView6setUrlERK4QUrl");
    if (!fn_uCtor) fn_uCtor = (urlCtor_t)   dlsym(RTLD_DEFAULT, "_ZN4QUrlC1Ev");
    if (!fn_uSetU) fn_uSetU = (urlSetUrl_t) dlsym(RTLD_DEFAULT, "_ZN4QUrl6setUrlERK7QStringNS_11ParsingModeE");
    if (!fn_vCtor || !fn_vUrl || !fn_uCtor || !fn_uSetU) return false;

    char urlBuf[512];
    snprintf(urlBuf, sizeof(urlBuf), "file://%s", idx_path);
    QStr urlText(urlBuf);
    FakeQUrl url = {nullptr};
    fn_uCtor(&url);
    fn_uSetU(&url, urlText.get(), 0);

    // Build the view fresh — overallocate, no parent (pushView reparents).
    void *view = fn_new(131072);
    if (!view) return false;
    fn_vCtor(view, nullptr);

    // Web settings: allow file:// to fetch https:// (the same fix that
    // unlocked the iframe to 20minutes / Keesing).
    typedef void* (*pageOf_t)(const void*);
    typedef void* (*settingsOf_t)(const void*);
    typedef void  (*setAttr_t)(void*, int, bool);
    static pageOf_t     fn_pageOf  = nullptr;
    static settingsOf_t fn_settsOf = nullptr;
    static setAttr_t    fn_settAtt = nullptr;
    if (!fn_pageOf)  fn_pageOf  = (pageOf_t)    dlsym(RTLD_DEFAULT, "_ZNK14QWebEngineView4pageEv");
    if (!fn_settsOf) fn_settsOf = (settingsOf_t)dlsym(RTLD_DEFAULT, "_ZNK14QWebEnginePage8settingsEv");
    if (!fn_settAtt) fn_settAtt = (setAttr_t)   dlsym(RTLD_DEFAULT, "_ZN18QWebEngineSettings12setAttributeENS_12WebAttributeEb");
    if (fn_pageOf && fn_settsOf && fn_settAtt) {
        void *page = fn_pageOf(view);
        if (page) {
            void *settings = fn_settsOf(page);
            if (settings) {
                fn_settAtt(settings, 6,  true);
                fn_settAtt(settings, 9,  true);
            }
        }
    }

    fn_vUrl(view, &url);

    // Disable Chromium context menu
    typedef void (*setCtx_t)(void*, int);
    static setCtx_t fn_setCtx = nullptr;
    if (!fn_setCtx) fn_setCtx = (setCtx_t)dlsym(RTLD_DEFAULT,
        "_ZN7QWidget20setContextMenuPolicyEN2Qt17ContextMenuPolicyE");
    if (fn_setCtx) fn_setCtx(view, 0);

    dbglog("apps: pushView(view=%p) on MWC=%p", view, mwc);
    fn_pushView(mwc, view);
    epdc_app_embedded(view);
    return true;
}

// Scan /mnt/onboard/.adds/apps/<name>/index.html, write a manifest
// to apps/launcher/apps.json, then open the launcher web app. The
// launcher renders an Android-style icon grid of the available apps.
// All UI logic lives in HTML/CSS/JS; this C++ side just feeds it data.
void show_apps_launcher(void *parent) {
    const char *appsDir = ADDS "/apps";
    const char *launcherIdx = ADDS "/apps/launcher/index.html";

    // Build apps.json next to the launcher so it can fetch it relative.
    // Each entry: {"name": "...", "path": "file://...", "icon": "..."}
    // The launcher links window.location to path on tap.
    FILE *jf = fopen(ADDS "/apps/launcher/apps.json", "w");
    if (!jf) {
        // Try to mkdir launcher first — if missing, we can't show anything
        mkdir(ADDS "/apps/launcher", 0755);
        jf = fopen(ADDS "/apps/launcher/apps.json", "w");
        if (!jf) { dbglog("apps: cannot write apps.json"); return; }
    }
    fputs("[", jf);
    int n = 0;
    DIR *d = opendir(appsDir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            if (strcmp(de->d_name, "launcher") == 0) continue;
            char idx[320];
            snprintf(idx, sizeof(idx), "%s/%s/index.html", appsDir, de->d_name);
            struct stat st;
            if (stat(idx, &st) != 0) continue;
            // Optional icon at apps/<name>/icon.png or icon.svg
            char iconRel[300] = "";
            char iconPath[320];
            snprintf(iconPath, sizeof(iconPath), "%s/%s/icon.svg", appsDir, de->d_name);
            if (stat(iconPath, &st) == 0) {
                snprintf(iconRel, sizeof(iconRel), "../%s/icon.svg", de->d_name);
            } else {
                snprintf(iconPath, sizeof(iconPath), "%s/%s/icon.png", appsDir, de->d_name);
                if (stat(iconPath, &st) == 0)
                    snprintf(iconRel, sizeof(iconRel), "../%s/icon.png", de->d_name);
            }
            if (n++) fputs(",", jf);
            // Note: app names with quotes/backslashes will break JSON. We
            // don't expect any in this controlled directory.
            fprintf(jf, "{\"name\":\"%s\",\"path\":\"file://%s\",\"icon\":\"%s\"}",
                    de->d_name, idx, iconRel);
        }
        closedir(d);
    }
    fputs("]", jf);
    fclose(jf);

    // If there's no launcher app, fall back to opening the first app
    // directly so the user gets *something* useful.
    struct stat lst;
    if (stat(launcherIdx, &lst) != 0) {
        dbglog("apps: launcher not installed, looking for any app");
        DIR *d2 = opendir(appsDir);
        if (!d2) return;
        struct dirent *de;
        while ((de = readdir(d2))) {
            if (de->d_name[0] == '.') continue;
            if (strcmp(de->d_name, "launcher") == 0) continue;
            char idx[320];
            snprintf(idx, sizeof(idx), "%s/%s/index.html", appsDir, de->d_name);
            if (stat(idx, &lst) == 0) {
                closedir(d2);
                show_webapp(parent, idx, de->d_name);
                return;
            }
        }
        closedir(d2);
        return;
    }

    // Try the embedded view path first (nickel's MainWindowController::
    // pushView). If the user hasn't opted in via the flag file, falls back
    // to the floating QDialog launch.
    if (try_show_launcher_embedded(launcherIdx)) {
        dbglog("apps: launcher embedded into nickel nav stack");
        return;
    }
    show_webapp(parent, launcherIdx, "Apps");
}
