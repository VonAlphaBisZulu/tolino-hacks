// Display refresh mode for web apps.
//
// Chromium repaints with full updates, which make the e-paper flash on every
// tap. While one of our apps is on screen we turn them into partial updates.
// Partial updates cannot render colour properly, so this must end as soon as
// the app is gone: otherwise covers and picture books look washed out.
#include "common.h"
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

// Start of the driver's mxcfb_update_data.
struct EpdcUpdate {
    unsigned int x, y, w, h;
    unsigned int waveform_mode;
    unsigned int update_mode;    // 0 = partial, 1 = full
    unsigned int update_marker;
    int          temp;
    unsigned int flags;
};
#define KOBO_MXCFB_SEND_UPDATE 0x4024462eUL  // _IOW('F', 0x2e, 36 bytes)

static signed char g_fdkind[1024];           // 0 = unknown, 1 = framebuffer, -1 = other
static volatile bool g_dialog = false;       // app in its own dialog
static volatile bool g_dialog_color = false; // that app asked for colour
static void * volatile g_embedded = nullptr; // app inside nickel's view stack

static bool is_framebuffer(int fd) {
    if (fd < 0 || fd >= (int)sizeof(g_fdkind)) return false;
    if (!g_fdkind[fd]) {
        char link[64], target[64];
        snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
        ssize_t n = readlink(link, target, sizeof(target) - 1);
        target[n > 0 ? n : 0] = 0;
        g_fdkind[fd] = strncmp(target, "/dev/fb", 7) ? -1 : 1;
    }
    return g_fdkind[fd] == 1;
}

extern "C" __attribute__((visibility("default"))) int close(int fd) {
    static int (*real)(int) = (int (*)(int))dlsym(RTLD_NEXT, "close");
    if (fd >= 0 && fd < (int)sizeof(g_fdkind)) g_fdkind[fd] = 0;  // may be reused
    return real(fd);
}

typedef int (*ioctl_t)(int, unsigned long, ...);
static ioctl_t real_ioctl() {
    static ioctl_t real = (ioctl_t)dlsym(RTLD_NEXT, "ioctl");
    return real;
}

extern "C" __attribute__((visibility("default"))) int ioctl(int fd, unsigned long request, ...) {
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (request == KOBO_MXCFB_SEND_UPDATE && arg && is_framebuffer(fd)
            && ((g_dialog && !g_dialog_color) || g_embedded) && epdc_fast_mode()) {
        ((EpdcUpdate *)arg)->update_mode = 0;
    }
    return real_ioctl()(fd, request, arg);
}

bool epdc_fast_mode() {
    return access(ADDS "/tolinom-epdc-fast", F_OK) == 0;
}

void epdc_app_dialog(bool active, bool color) {
    g_dialog_color = color;
    g_dialog = active;
}

void epdc_app_embedded(void *view) {
    g_embedded = view;
}

// Nickel does not tell us when the user leaves the embedded view, so compare
// it with the current one. currentView() only reads two pointers.
void epdc_check_view() {
    if (!g_embedded) return;
    typedef void *(*instance_t)();
    typedef void *(*currentView_t)(const void *);
    static instance_t instance = (instance_t)dlsym(RTLD_DEFAULT,
        "_ZN20MainWindowController14sharedInstanceEv");
    static currentView_t currentView = (currentView_t)dlsym(RTLD_DEFAULT,
        "_ZNK20MainWindowController11currentViewEv");
    void *mwc = instance ? instance() : nullptr;
    if (!mwc || !currentView || currentView(mwc) != g_embedded) {
        g_embedded = nullptr;
        dbglog("apps: left the embedded view, normal refresh again");
        epdc_full_refresh();
    }
}

// Clean the whole screen once, to remove ghosting left by partial updates.
void epdc_full_refresh() {
    for (int fd = 0; fd < (int)sizeof(g_fdkind); fd++) {
        if (g_fdkind[fd] != 1) continue;
        EpdcUpdate u;
        memset(&u, 0, sizeof(u));
        u.w = 1072;
        u.h = 1448;
        u.waveform_mode = 2;  // GC16
        u.update_mode = 1;
        u.temp = -1;          // ambient
        real_ioctl()(fd, KOBO_MXCFB_SEND_UPDATE, &u);
        return;
    }
}
