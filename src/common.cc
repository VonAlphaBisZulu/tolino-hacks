#include "common.h"
#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>

void dbglog(const char *fmt, ...) {
    // In /tmp: nickel turns .txt files on the user partition into books.
    static const char *path = "/tmp/tolinom.log";
    struct stat st;
    bool big = stat(path, &st) == 0 && st.st_size > 200000;
    FILE *f = fopen(path, big ? "w" : "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

std::string run_capture(const char *cmd) {
    std::string out;
    FILE *p = popen(cmd, "r");
    if (!p) return out;
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), p)) > 0 && out.size() < 16384)
        out.append(buf, n);
    pclose(p);
    return out;
}

static std::u16string to_utf16(const std::string &s) {
    std::u16string out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i++];
        unsigned int cp = c;
        int more = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (more < 0) { out += u'�'; continue; }
        if (more) cp = c & (0x3f >> more);
        bool ok = true;
        for (int k = 0; k < more; k++) {
            if (i >= s.size() || ((unsigned char)s[i] & 0xc0) != 0x80) { ok = false; break; }
            cp = cp << 6 | ((unsigned char)s[i++] & 0x3f);
        }
        if (!ok) { out += u'�'; continue; }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += (char16_t)(0xd800 + (cp >> 10));
            out += (char16_t)(0xdc00 + (cp & 0x3ff));
        } else {
            out += (char16_t)cp;
        }
    }
    return out;
}

QStr::QStr(const std::string &utf8) : text(to_utf16(utf8)) {
    qs = {nullptr, (char16_t *)text.c_str(), (long)text.size()};
}

ctor_t         fn_btnCtor;
addWidget_t    fn_addWidget;
op_new_t       fn_new;
setQS_t        fn_setSS;
setBool_t      fn_setCheckable;
isChecked_t    fn_isChecked;
dlgCtor_t      fn_dlgCtor;
setQS_t        fn_setTitle;
setQS_t        fn_setText;
setBool_t      fn_showClose;
addW_t         fn_dlgAddWidget;
exec_t         fn_exec;
menuItemCtor_t fn_miCtor;
setQS_t        fn_miSetText;
void_fn_t      fn_miRegGest;
static connect_t fn_connect;

bool qt_ready() {
    static int state = 0;  // 0 = not tried, 1 = ok, -1 = something is missing
    if (state) return state > 0;
    struct { void **out; const char *sym; bool required; } table[] = {
        {(void **)&fn_btnCtor, "_ZN11QPushButtonC1ERK7QStringP7QWidget", true},
        {(void **)&fn_addWidget, "_ZN10QBoxLayout9addWidgetEP7QWidgeti6QFlagsIN2Qt13AlignmentFlagEE", true},
        {(void **)&fn_new, "_Znwj", true},
        {(void **)&fn_setSS, "_ZN7QWidget13setStyleSheetERK7QString", true},
        {(void **)&fn_setCheckable, "_ZN15QAbstractButton12setCheckableEb", true},
        {(void **)&fn_isChecked, "_ZNK15QAbstractButton9isCheckedEv", true},
        {(void **)&fn_connect, "_ZN7QObject7connectEPKS_PKcS1_S3_N2Qt14ConnectionTypeE", true},
        {(void **)&fn_dlgCtor, "_ZN18ConfirmationDialogC1EP7QWidget", true},
        {(void **)&fn_setTitle, "_ZN18ConfirmationDialog8setTitleERK7QString", true},
        {(void **)&fn_setText, "_ZN18ConfirmationDialog7setTextERK7QString", true},
        {(void **)&fn_showClose, "_ZN18ConfirmationDialog15showCloseButtonEb", true},
        {(void **)&fn_dlgAddWidget, "_ZN18ConfirmationDialog9addWidgetEP7QWidget", true},
        {(void **)&fn_exec, "_ZN7QDialog4execEv", true},
        {(void **)&fn_miCtor, "_ZN12MenuTextItemC1EP7QWidgetbb", true},
        {(void **)&fn_miSetText, "_ZN12MenuTextItem7setTextERK7QString", true},
        {(void **)&fn_miRegGest, "_ZN12MenuTextItem22registerForTapGesturesEv", false},
    };
    state = 1;
    for (auto &t : table) {
        *t.out = dlsym(RTLD_DEFAULT, t.sym);
        if (!*t.out) {
            dbglog("missing symbol: %s", t.sym);
            if (t.required) state = -1;
        }
    }
    return state > 0;
}

void qt_connect(const void *from, const char *signal, const void *to, const char *slot,
                bool queued) {
    FakeConnection c = {nullptr};
    fn_connect(&c, from, signal, to, slot, queued ? 2 : 0);
}

void qt_call_later(const void *receiver, const char *slot) {
    typedef void (*singleShot_t)(int, const void *, const char *);
    static singleShot_t fn = (singleShot_t)dlsym(RTLD_DEFAULT,
        "_ZN6QTimer10singleShotEiPK7QObjectPKc");
    if (fn && receiver) fn(0, receiver, slot);
}
