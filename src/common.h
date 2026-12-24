// Shared helpers for libtolinom. No Qt headers: nickel ships Qt 6.5 without
// them, so everything is looked up by its mangled name at run time.
#pragma once
#include <dlfcn.h>
#include <stddef.h>
#include <string>
#include <vector>

#define ADDS "/mnt/onboard/.adds"

struct QWidget;

// Memory layouts of the Qt 6 types we pass by hand (32-bit ARM).
struct FakeQString { void *d; char16_t *ptr; long size; };  // d == null: static data
struct FakeQUrl { void *d; };
struct FakeQRect { int x1, y1, x2, y2; };                   // inclusive corners
struct FakeConnection { void *d; };  // returned through a hidden first argument

// A QString on the stack that points at a string literal.
#define STACK_QS(v, lit) \
    static const char16_t v##_data[] = lit; \
    FakeQString v = {nullptr, (char16_t *)v##_data, \
                     (long)(sizeof(v##_data) / sizeof(char16_t)) - 1}

// Owns UTF-16 text. Must outlive every widget call that is still using it.
struct QStr {
    std::u16string text;
    FakeQString qs;
    explicit QStr(const std::string &utf8);
    QStr(const QStr &) = delete;
    QStr &operator=(const QStr &) = delete;
    const FakeQString *get() const { return &qs; }
};

void dbglog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Runs a command and returns its output.
std::string run_capture(const char *cmd);

// The Qt functions used in more than one place. qt_ready() resolves them and
// returns false if this firmware lacks one we cannot do without.
typedef void  (*ctor_t)(void *, const void *, QWidget *);
typedef void  (*addWidget_t)(void *, void *, int, int);
typedef void *(*op_new_t)(unsigned int);
typedef void  (*setBool_t)(void *, bool);
typedef void  (*setQS_t)(void *, const void *);
typedef void  (*addW_t)(void *, void *);
typedef void  (*connect_t)(FakeConnection *, const void *, const char *,
                           const void *, const char *, int);
typedef bool  (*isChecked_t)(const void *);
typedef void  (*dlgCtor_t)(void *, void *);
typedef int   (*exec_t)(void *);
typedef void  (*menuItemCtor_t)(void *, void *, bool, bool);
typedef void  (*void_fn_t)(void *);

extern ctor_t         fn_btnCtor;
extern addWidget_t    fn_addWidget;
extern op_new_t       fn_new;
extern setQS_t        fn_setSS;
extern setBool_t      fn_setCheckable;
extern isChecked_t    fn_isChecked;
extern dlgCtor_t      fn_dlgCtor;
extern setQS_t        fn_setTitle;
extern setQS_t        fn_setText;
extern setBool_t      fn_showClose;
extern addW_t         fn_dlgAddWidget;
extern exec_t         fn_exec;
extern menuItemCtor_t fn_miCtor;
extern setQS_t        fn_miSetText;
extern void_fn_t      fn_miRegGest;
bool qt_ready();
void qt_connect(const void *from, const char *signal, const void *to, const char *slot,
                bool queued = false);
void qt_call_later(const void *receiver, const char *slot);  // safe from any thread

// epdc.cc: display refresh mode while an app is on screen
void epdc_app_dialog(bool active, bool color);
void epdc_app_embedded(void *view);   // fast mode ends once another view is shown
void epdc_check_view();               // called regularly by the poll thread
bool epdc_fast_mode();
void epdc_full_refresh();

// apps.cc, panel.cc
struct Website { std::string name, url, icon, window, manifest; };
std::vector<Website> find_websites();
void open_website(const std::string &url, const std::string &window);
void close_website();
void add_reader_scripts(void *page);  // page: a QWebEnginePage
void show_apps_launcher(void *parent);
void show_panel(void *parent);
void panel_watch();                   // called regularly by the poll thread
bool connect_wifi();                  // false if already connected
bool library_sync_later();            // false if nickel is not ready yet
