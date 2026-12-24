// The "Tolino Hacks" panel. All the work is done by th.py; this file only
// shows its status and passes taps on.
#include "common.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <map>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vector>
#include <memory>

#define TH "python3 " ADDS "/th.py "

// --- live state, read directly because it is polled while the panel is open ---

static bool pid_alive(const char *service) {
    char path[96], want[32], cmdline[256] = {0};
    snprintf(path, sizeof(path), "/tmp/tolino-hacks/%s.pid", service);
    FILE *f = fopen(path, "r");
    int pid = 0;
    if (!f) return false;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    if (pid <= 0) return false;
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    ssize_t n = read(fd, cmdline, sizeof(cmdline) - 1);
    close(fd);
    for (ssize_t i = 0; i + 1 < n; i++) if (!cmdline[i]) cmdline[i] = ' ';
    snprintf(want, sizeof(want), "supervise %s", service);
    return strstr(cmdline, want) != nullptr;
}

static std::string wifi_ip() {
    std::string found;
    struct ifaddrs *list = nullptr;
    if (getifaddrs(&list) != 0) return found;
    for (struct ifaddrs *i = list; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        if (strcmp(i->ifa_name, "wlan0")) continue;
        char ip[INET_ADDRSTRLEN] = {0};
        inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, ip, sizeof(ip));
        found = ip;
    }
    freeifaddrs(list);
    return found;
}

// Nickel switches WiFi off when idle. Ask it to join a known network again,
// without its dialogs. Returns false if WiFi is already up.
bool connect_wifi() {
    if (!wifi_ip().empty()) return false;
    typedef void *(*instance_t)();
    static instance_t instance = (instance_t)dlsym(RTLD_DEFAULT,
        "_ZN23WirelessWorkflowManager14sharedInstanceEv");
    static void_fn_t connect = (void_fn_t)dlsym(RTLD_DEFAULT,
        "_ZN23WirelessWorkflowManager23connectWirelessSilentlyEv");
    void *manager = instance && connect ? instance() : nullptr;
    if (!manager) return false;
    dbglog("wifi: connecting");
    connect(manager);
    return true;
}

static std::string state_now() {
    std::string s = pid_alive("ssh") ? "ssh " : "";
    if (pid_alive("tunnel")) {
        s += "tunnel ";
        FILE *f = fopen("/tmp/tolino-hacks/tunnel.state", "r");
        char buf[128] = {0};
        if (f) {
            if (fgets(buf, sizeof(buf), f)) s += buf;
            fclose(f);
        }
    }
    s += wifi_ip();
    return s;
}

static void * volatile g_openPanel = nullptr;
static std::string g_shownState;   // written only while g_openPanel is null

// Poll thread: close the panel when something changed; show_panel() then
// builds it again with fresh information.
void panel_watch() {
    static int ticks = 0;
    if (!g_openPanel) { ticks = 0; return; }
    if (++ticks < 14) return;      // about every 2 seconds
    ticks = 0;
    if (state_now() == g_shownState) return;
    void *dlg = __sync_lock_test_and_set(&g_openPanel, nullptr);
    if (dlg) qt_call_later(dlg, "1accept()");
}

// --- dialogs -----------------------------------------------------------------

static setBool_t fn_setAccVis, fn_setRejVis;
static setQS_t   fn_setAccText, fn_setRejText;

static void resolve_dialog() {
    static bool done = false;
    if (done) return;
    done = true;
    fn_setAccVis = (setBool_t)dlsym(RTLD_DEFAULT, "_ZN18ConfirmationDialog22setAcceptButtonVisibleEb");
    fn_setRejVis = (setBool_t)dlsym(RTLD_DEFAULT, "_ZN18ConfirmationDialog22setRejectButtonVisibleEb");
    fn_setAccText = (setQS_t)dlsym(RTLD_DEFAULT, "_ZN18ConfirmationDialog19setAcceptButtonTextERK7QString");
    fn_setRejText = (setQS_t)dlsym(RTLD_DEFAULT, "_ZN18ConfirmationDialog19setRejectButtonTextERK7QString");
}

// Shows a message. Returns true only if the accept button was tapped; the
// other button, X and tapping outside all count as "no".
static bool ask(void *parent, const char *title, const std::string &text,
                const char *accept, const char *reject) {
    void *dlg = fn_new(32768);
    fn_dlgCtor(dlg, parent);
    QStr t(title), body(text), acc(accept), rej(reject ? reject : "");
    fn_setTitle(dlg, t.get());
    fn_setText(dlg, body.get());
    fn_showClose(dlg, true);
    if (fn_setAccText) fn_setAccText(dlg, acc.get());
    if (fn_setRejText && reject) fn_setRejText(dlg, rej.get());
    if (fn_setRejVis) fn_setRejVis(dlg, reject != nullptr);
    return fn_exec(dlg) == 1;
}

// Splits th.py's answer into its first line and the text for the user.
static std::string split_result(const std::string &out, std::string *text) {
    size_t nl = out.find('\n');
    *text = nl == std::string::npos ? "" : out.substr(nl + 1);
    while (!text->empty() && text->back() == '\n') text->pop_back();
    return out.substr(0, nl);
}

static void run_and_report(void *parent, const char *args, const char *title) {
    std::string text;
    std::string cmd = std::string(TH) + args + " 2>/dev/null";
    std::string result = split_result(run_capture(cmd.c_str()), &text);
    if (result != "ok" && text.empty()) text = "Something went wrong.";
    if (!text.empty()) ask(parent, title, text, "OK", nullptr);
}

static void pull_inbox(void *parent) {
    std::string text;
    std::string result = split_result(run_capture(TH "inbox-pull 2>/dev/null"), &text);
    if (result != "ok") {
        ask(parent, "Inbox", text.empty() ? "Something went wrong." : text, "OK", nullptr);
        return;
    }
    if (ask(parent, "Downloaded from inbox", text, "Delete from server", "Keep on server"))
        run_and_report(parent, "inbox-clear", "Inbox");
}

// --- the panel ---------------------------------------------------------------

void show_panel(void *parent) {
    if (!qt_ready()) return;
    resolve_dialog();

    typedef void (*labelCtor_t)(void *, const void *, void *, int);
    static labelCtor_t fn_labelCtor = (labelCtor_t)dlsym(RTLD_DEFAULT,
        "_ZN10TouchLabelC1ERK7QStringP7QWidget6QFlagsIN2Qt10WindowTypeEE");
    static void_fn_t fn_labelInit = (void_fn_t)dlsym(RTLD_DEFAULT, "_ZN10TouchLabel10initializeEv");

    for (;;) {
        std::string shown = state_now();
        std::map<std::string, std::string> st;
        std::string out = run_capture(TH "status 2>/dev/null");
        for (size_t pos = 0; pos < out.size();) {
            size_t end = out.find('\n', pos);
            if (end == std::string::npos) end = out.size();
            size_t eq = out.find('=', pos);
            if (eq < end) {
                std::string v = out.substr(eq + 1, end - eq - 1);
                for (char &c : v) if (c == '|') c = '\n';
                st[out.substr(pos, eq - pos)] = v;
            }
            pos = end + 1;
        }
        if (st.empty()) st["error"] = "th.py did not answer. Install the update again.";
        bool ssh = st["ssh"] == "1", tunnel = st["tunnel"] == "1";
        int waiting = atoi(st["inbox"].c_str());

        struct Row { std::string label, info; void *tracker; };
        enum { SSH, TUNNEL, INBOX, LIBRARY, WIFI, BACKUP };
        std::vector<Row> rows = {
            {std::string(ssh ? "☑" : "☐") + "  SSH in this WiFi", st["ssh_info"], nullptr},
            {std::string(tunnel ? "☑" : "☐") + "  Remote Access", st["tunnel_info"], nullptr},
            {"▼  Pull Inbox" + (waiting ? " (" + std::to_string(waiting) + ")" : std::string()), "", nullptr},
            {"↻  Refresh Library", "", nullptr},
            {"↻  Reconnect WiFi", "", nullptr},
            {"■  Save Backup", st["backup_info"], nullptr},
        };

        void *dlg = fn_new(32768);
        fn_dlgCtor(dlg, parent);
        STACK_QS(title, u"Tolino Hacks");
        fn_setTitle(dlg, &title);
        fn_showClose(dlg, true);
        if (fn_setRejVis) fn_setRejVis(dlg, false);
        if (fn_setAccVis) fn_setAccVis(dlg, false);  // rows close the panel

        STACK_QS(rowStyle, u"*{font-style:normal;}");
        STACK_QS(infoStyle, u"QLabel{font-size:9pt;font-weight:300;color:#333;"
                             "padding:4px 48px 14px 48px;}");
        STACK_QS(empty, u"");
        std::vector<std::unique_ptr<QStr>> texts;    // must outlive fn_exec()
        auto text = [&](const std::string &s) {
            texts.emplace_back(new QStr(s));
            return texts.back()->get();
        };
        auto add_info = [&](const std::string &s) {
            if (s.empty() || !fn_labelCtor) return;
            void *w = fn_new(32768);
            fn_labelCtor(w, text(s), nullptr, 0);
            if (fn_labelInit) fn_labelInit(w);
            fn_setSS(w, &infoStyle);
            fn_dlgAddWidget(dlg, w);
        };

        if (!st["error"].empty()) add_info("Settings problem: " + st["error"]);
        for (Row &r : rows) {
            void *w = fn_new(32768);
            fn_miCtor(w, nullptr, false, false);
            fn_miSetText(w, text(r.label));
            fn_setSS(w, &rowStyle);
            fn_dlgAddWidget(dlg, w);
            // Only after the row has its parent, or the first tap is lost.
            if (fn_miRegGest) fn_miRegGest(w);
            add_info(r.info);
            // A hidden check box remembers which row was tapped.
            r.tracker = fn_new(32768);
            fn_btnCtor(r.tracker, &empty, nullptr);
            fn_setCheckable(r.tracker, true);
            qt_connect(w, "2tapped(bool)", r.tracker, "1toggle()");
            qt_connect(w, "2tapped(bool)", dlg, "1accept()");
        }

        g_shownState = shown;
        __sync_synchronize();
        g_openPanel = dlg;
        int result = fn_exec(dlg);
        g_openPanel = nullptr;
        if (result != 1) return;

        auto tapped = [&](int i) { return fn_isChecked(rows[i].tracker); };
        if ((tapped(SSH) && !ssh) || (tapped(TUNNEL) && !tunnel)) connect_wifi();
        if (tapped(SSH))
            run_and_report(parent, ssh ? "ssh stop" : "ssh start", "SSH");
        if (tapped(TUNNEL))
            run_and_report(parent, tunnel ? "tunnel stop" : "tunnel start", "Remote Access");
        if (tapped(INBOX)) pull_inbox(parent);
        if (tapped(LIBRARY)) library_sync_later();
        if (tapped(WIFI) && !connect_wifi()) run_and_report(parent, "wifi-reconnect", "WiFi");
        if (tapped(BACKUP)) run_and_report(parent, "backup", "Backup");
    }
}
