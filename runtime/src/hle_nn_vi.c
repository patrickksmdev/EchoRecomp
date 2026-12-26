#include "hle.h"
#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <pthread.h>
#include <time.h>

void hle_os_create_event_ptr(uint64_t addr, bool auto_clear, bool signaled);
void hle_os_signal_event_ptr(uint64_t addr);

static SDL_Window *g_window = NULL;

SDL_Window *hle_vi_get_window(void) {
    return g_window;
}

extern bool echo_menu_fullscreen(void);
extern void echo_menu_set_fullscreen(bool fullscreen);
extern int echo_menu_window_width(void);
extern int echo_menu_window_height(void);
extern void echo_menu_set_window_size(int width, int height);

void hle_vi_set_window_size(int width, int height) {
    if (width < 320 || height < 240) return;
    echo_menu_set_window_size(width, height);
    if (!g_window) return;
    Uint32 flags = SDL_GetWindowFlags(g_window);
    int is_fs = (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0;
    if (!is_fs) {
        SDL_SetWindowSize(g_window, width, height);
        SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        LOG("[vi] window size set to %dx%d\n", width, height);
    } else {
        LOG("[vi] saved window size %dx%d (applies when exiting fullscreen)\n", width, height);
    }
}

void hle_vi_toggle_fullscreen(void) {
    if (!g_window) return;
    Uint32 flags = SDL_GetWindowFlags(g_window);
    int is_fs = (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0;
    Uint32 next = is_fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP;
    if (SDL_SetWindowFullscreen(g_window, next) == 0) {
        if (is_fs) {
            int w = echo_menu_window_width();
            int h = echo_menu_window_height();
            SDL_SetWindowSize(g_window, w, h);
            SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        }
        SDL_ShowCursor(is_fs ? SDL_ENABLE : SDL_DISABLE);
        echo_menu_set_fullscreen(!is_fs);
        LOG("[vi] fullscreen %s\n", is_fs ? "off" : "on");
    } else {
        LOG("[vi] SDL_SetWindowFullscreen failed: %s\n", SDL_GetError());
    }
}

HLE_FUNC("_ZN2nn2vi10InitializeEv", hle_vi_init) {
    if (!SDL_WasInit(SDL_INIT_VIDEO)) {
        if (SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
            LOG("[vi] SDL_InitSubSystem failed: %s\n", SDL_GetError());
        }
    }
    LOG("[vi] nn::vi::Initialize()\n");
}

HLE_FUNC("_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE", hle_vi_open_display) {
    if (c->x[0]) ST64(c->x[0], 1);
    c->x[0] = RES_OK;
}

static pthread_mutex_t g_vsync_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_vsync_evs[16];
static int g_nvsync_evs = 0;
static int g_vsync_started = 0;

static void *vsync_thread_fn(void *arg) {
    (void)arg;
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        next.tv_nsec += 16666667L;
        if (next.tv_nsec >= 1000000000L) {
            next.tv_nsec -= 1000000000L;
            next.tv_sec++;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
        pthread_mutex_lock(&g_vsync_mtx);
        int n = g_nvsync_evs;
        for (int i = 0; i < n; i++) {
            hle_os_signal_event_ptr(g_vsync_evs[i]);
        }
        pthread_mutex_unlock(&g_vsync_mtx);
    }
    return NULL;
}

void hle_vi_add_60hz_event(uint64_t addr) {
    if (!addr) return;
    hle_os_create_event_ptr(addr, true, false);
    pthread_mutex_lock(&g_vsync_mtx);
    int exists = 0;
    for (int i = 0; i < g_nvsync_evs; i++) {
        if (g_vsync_evs[i] == addr) { exists = 1; break; }
    }
    if (!exists && g_nvsync_evs < 16) {
        g_vsync_evs[g_nvsync_evs++] = addr;
    }
    if (!g_vsync_started) {
        g_vsync_started = 1;
        pthread_t th;
        pthread_create(&th, NULL, vsync_thread_fn, NULL);
        pthread_detach(th);
    }
    pthread_mutex_unlock(&g_vsync_mtx);
}

HLE_FUNC("_ZN2nn2vi20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE", hle_vi_vsync_ev) {
    hle_vi_add_60hz_event(c->x[0]);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE", hle_vi_create_layer) {
    if (!g_window) {
        Uint32 wflags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;
        const char *fs_env = getenv("ECHO_FULLSCREEN");
        int start_fs = (fs_env && fs_env[0]) ? (fs_env[0] == '1') : (echo_menu_fullscreen() ? 1 : 0);
        if (start_fs) wflags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
        int win_w = echo_menu_window_width();
        int win_h = echo_menu_window_height();
        if (win_w < 320 || win_h < 240) {
            win_w = 1280;
            win_h = 720;
        }
        g_window = SDL_CreateWindow("echo-recomp",
                                    SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                    win_w, win_h,
                                    wflags);
        if (g_window) {
            extern void echo_set_window_icon(SDL_Window *win);
            echo_set_window_icon(g_window);
        }
        if (start_fs && g_window) SDL_ShowCursor(SDL_DISABLE);
        LOG("[vi] created SDL2 Vulkan window %p %dx%d%s\n", (void *)g_window, win_w, win_h,
            start_fs ? " (fullscreen)" : "");
    }
    if (c->x[0]) ST64(c->x[0], 1);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE", hle_vi_get_native_win) {
    if (c->x[0]) ST64(c->x[0], (uint64_t)(uintptr_t)g_window);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2vi20GetLatestFrameNumberEPmPKNS0_5LayerE", hle_vi_latest_frame) {
    if (c->x[0]) ST64(c->x[0], 0);
    c->x[0] = RES_OK;
}

HLE_FUNC("_ZN2nn2vi16ListFrameHistoryEPNS0_9FrameInfoEiPKNS0_5LayerE", hle_vi_frame_history) {
    c->x[0] = 0;
}

extern void *nvnBootstrapLoader(const char *name);
HLE_FUNC("nvnBootstrapLoader", hle_nvn_bootstrap) {
    const char *name = (const char *)(uintptr_t)c->x[0];
    c->x[0] = (uint64_t)(uintptr_t)nvnBootstrapLoader(name);
}
