#include "hle.h"
#include "rt.h"
#include "ue4ss_mini.h"
#include <SDL.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int64_t sampling_number;
    uint64_t buttons;
    int32_t stick_lx;
    int32_t stick_ly;
    int32_t stick_rx;
    int32_t stick_ry;
    uint32_t attributes;
    uint32_t _pad;
} NnNpadState;

typedef struct {
    int64_t sampling_number;
    uint64_t modifiers;
    uint64_t keys[4];
} NnKeyboardState;

typedef struct {
    int64_t sampling_number;
    int32_t x;
    int32_t y;
    int32_t delta_x;
    int32_t delta_y;
    int32_t wheel_delta_x;
    int32_t wheel_delta_y;
    uint32_t buttons;
    uint32_t attributes;
} NnMouseState;

static pthread_mutex_t g_hid_mu = PTHREAD_MUTEX_INITIALIZER;
static SDL_GameController *g_pad = NULL;
static int64_t g_sample_num = 1;
static uint64_t g_last_poll_ns = 0;
static NnNpadState g_npad_state = {0};

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void open_first_controller(void) {
    if (g_pad && SDL_GameControllerGetAttached(g_pad)) return;
    if (g_pad) {
        SDL_GameControllerClose(g_pad);
        g_pad = NULL;
    }
    int n = SDL_NumJoysticks();
    for (int i = 0; i < n; i++) {
        if (SDL_IsGameController(i)) {
            g_pad = SDL_GameControllerOpen(i);
            if (g_pad) {
                LOG("[hid] GameController opened: %s\n", SDL_GameControllerName(g_pad));
                break;
            }
        }
    }
}

static int32_t clamp_axis(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32767) return -32767;
    if (v > -4000 && v < 4000) return 0;
    return v;
}

extern void hle_vi_toggle_fullscreen(void);
extern bool echo_menu_is_open(void);
extern void echo_menu_toggle(void);
extern void echo_menu_close(void);
extern void echo_menu_push_event(const void *sdl_event);

static void request_clean_exit(const char *reason) {
    static int g_exiting = 0;
    if (__atomic_test_and_set(&g_exiting, __ATOMIC_SEQ_CST)) {
        return;
    }
    LOG("[echo-recomp] closing cleanly (%s)\n", reason);
    if (g_pad) {
        SDL_GameControllerClose(g_pad);
        g_pad = NULL;
    }
    fflush(NULL);
    _exit(0);
}

static void hid_poll_locked(void) {
    uint64_t t = now_ns();
    if (t - g_last_poll_ns < 4000000ull) return;
    g_last_poll_ns = t;
    ue4ss_mini_tick(t);

    if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER)) {
        SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);
    }
    SDL_PumpEvents();

    SDL_Event ev;
    while (SDL_PeepEvents(&ev, 1, SDL_GETEVENT, SDL_FIRSTEVENT, SDL_LASTEVENT) > 0) {
        if (ev.type == SDL_QUIT) {
            request_clean_exit("SDL_QUIT");
        } else if (ev.type == SDL_WINDOWEVENT) {
            if (ev.window.event == SDL_WINDOWEVENT_CLOSE) {
                request_clean_exit("window close");
            } else if (echo_menu_is_open()) {
                echo_menu_push_event(&ev);
            }
        } else if (ev.type == SDL_CONTROLLERDEVICEADDED || ev.type == SDL_CONTROLLERDEVICEREMOVED) {
            open_first_controller();
        } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat && ev.key.keysym.scancode == SDL_SCANCODE_F1) {
            echo_menu_toggle();
        } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat && ev.key.keysym.scancode == SDL_SCANCODE_ESCAPE &&
                   echo_menu_is_open()) {
            echo_menu_close();
        } else if (ev.type == SDL_KEYDOWN && !ev.key.repeat && !echo_menu_is_open()) {
            ue4ss_on_key_down((int)ev.key.keysym.scancode, (uint16_t)ev.key.keysym.mod);
        } else if (echo_menu_is_open()) {
            echo_menu_push_event(&ev);
        }
    }
    if (!g_pad) open_first_controller();

    /* Controller Back+Start (Minus+Plus) toggles the settings menu */
    static int prev_pad_menu = 0;
    int pad_menu = 0;
    if (g_pad && SDL_GameControllerGetAttached(g_pad)) {
        pad_menu = SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK) &&
                   SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START);
    }
    if (pad_menu && !prev_pad_menu) {
        echo_menu_toggle();
    }
    prev_pad_menu = pad_menu;

    if (echo_menu_is_open()) {
        int numkeys_open = 0;
        const Uint8 *ks_open = SDL_GetKeyboardState(&numkeys_open);
        int alt_open = (ks_open && numkeys_open > SDL_SCANCODE_RALT) &&
                       (ks_open[SDL_SCANCODE_LALT] || ks_open[SDL_SCANCODE_RALT]);
        if (ks_open && numkeys_open > SDL_SCANCODE_F4 && ks_open[SDL_SCANCODE_F4] && alt_open) {
            request_clean_exit("Alt+F4");
        }
        int fs_open = (ks_open && numkeys_open > SDL_SCANCODE_F11) &&
                      (ks_open[SDL_SCANCODE_F11] || (alt_open && ks_open[SDL_SCANCODE_RETURN]));
        static int prev_fs_open = 0;
        if (fs_open && !prev_fs_open) {
            hle_vi_toggle_fullscreen();
            SDL_ShowCursor(SDL_ENABLE);
        }
        prev_fs_open = fs_open;

        g_npad_state.sampling_number = g_sample_num++;
        g_npad_state.buttons = 0;
        g_npad_state.stick_lx = 0;
        g_npad_state.stick_ly = 0;
        g_npad_state.stick_rx = 0;
        g_npad_state.stick_ry = 0;
        g_npad_state.attributes = 1u;
        return;
    }

    uint64_t btns = 0;
    int32_t lx = 0, ly = 0, rx = 0, ry = 0;

    if (g_pad && SDL_GameControllerGetAttached(g_pad)) {
        SDL_GameControllerType ctype = SDL_GameControllerGetType(g_pad);
        int is_nintendo = (ctype == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO ||
                           ctype == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
                           ctype == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT ||
                           ctype == SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR);
        if (is_nintendo) {
            if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_A)) btns |= (1ull << 0); /* A */
            if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_B)) btns |= (1ull << 1); /* B */
            if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_X)) btns |= (1ull << 2); /* X */
            if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_Y)) btns |= (1ull << 3); /* Y */
        } else {
            if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_B)) btns |= (1ull << 0); /* A */
            if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_A)) btns |= (1ull << 1); /* B */
            if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_Y)) btns |= (1ull << 2); /* X */
            if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_X)) btns |= (1ull << 3); /* Y */
        }
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSTICK)) btns |= (1ull << 4);
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSTICK)) btns |= (1ull << 5);
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) btns |= (1ull << 6); /* L */
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) btns |= (1ull << 7); /* R */
        if (SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 8000) btns |= (1ull << 8); /* ZL */
        if (SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 8000) btns |= (1ull << 9); /* ZR */
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_START)) btns |= (1ull << 10); /* Plus */
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_BACK)) btns |= (1ull << 11); /* Minus */
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_LEFT)) btns |= (1ull << 12);
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_UP)) btns |= (1ull << 13);
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_RIGHT)) btns |= (1ull << 14);
        if (SDL_GameControllerGetButton(g_pad, SDL_CONTROLLER_BUTTON_DPAD_DOWN)) btns |= (1ull << 15);

        lx = clamp_axis((int32_t)SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTX));
        ly = clamp_axis(-(int32_t)SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_LEFTY));
        rx = clamp_axis((int32_t)SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTX));
        ry = clamp_axis(-(int32_t)SDL_GameControllerGetAxis(g_pad, SDL_CONTROLLER_AXIS_RIGHTY));
    }

    int numkeys = 0;
    const Uint8 *ks = SDL_GetKeyboardState(&numkeys);
    int alt_held = 0;
    int fs_combo = 0;
    if (ks && numkeys > SDL_SCANCODE_RALT) {
        alt_held = ks[SDL_SCANCODE_LALT] || ks[SDL_SCANCODE_RALT];
    }
    if (ks && numkeys > SDL_SCANCODE_F4 && ks[SDL_SCANCODE_F4] && alt_held) {
        request_clean_exit("Alt+F4");
    }
    if (ks && numkeys > SDL_SCANCODE_F11) {
        fs_combo = ks[SDL_SCANCODE_F11] || (alt_held && ks[SDL_SCANCODE_RETURN]);
    }
    static int prev_fs_combo = 0;
    if (fs_combo && !prev_fs_combo) {
        hle_vi_toggle_fullscreen();
    }
    prev_fs_combo = fs_combo;
    if (ks && numkeys > SDL_SCANCODE_ESCAPE) {
        if ((ks[SDL_SCANCODE_RETURN] && !alt_held) || ks[SDL_SCANCODE_Z] || ks[SDL_SCANCODE_SPACE]) btns |= (1ull << 0); /* A */
        if (ks[SDL_SCANCODE_BACKSPACE] || ks[SDL_SCANCODE_X] || ks[SDL_SCANCODE_ESCAPE]) btns |= (1ull << 1); /* B */
        if (ks[SDL_SCANCODE_C]) btns |= (1ull << 2); /* X */
        if (ks[SDL_SCANCODE_V]) btns |= (1ull << 3); /* Y */
        if (ks[SDL_SCANCODE_Q]) btns |= (1ull << 6); /* L */
        if (ks[SDL_SCANCODE_E]) btns |= (1ull << 7); /* R */
        if (ks[SDL_SCANCODE_1]) btns |= (1ull << 8); /* ZL */
        if (ks[SDL_SCANCODE_3]) btns |= (1ull << 9); /* ZR */
        if (ks[SDL_SCANCODE_TAB]) btns |= (1ull << 10); /* Plus */
        if (ks[SDL_SCANCODE_M]) btns |= (1ull << 11); /* Minus */
        if (ks[SDL_SCANCODE_LEFT]) btns |= (1ull << 12);
        if (ks[SDL_SCANCODE_UP]) btns |= (1ull << 13);
        if (ks[SDL_SCANCODE_RIGHT]) btns |= (1ull << 14);
        if (ks[SDL_SCANCODE_DOWN]) btns |= (1ull << 15);
        if (ks[SDL_SCANCODE_A]) lx = -32767;
        if (ks[SDL_SCANCODE_D]) lx = 32767;
        if (ks[SDL_SCANCODE_W]) ly = 32767;
        if (ks[SDL_SCANCODE_S]) ly = -32767;
    }

    if (lx < -16384) btns |= (1ull << 16);
    if (ly > 16384)  btns |= (1ull << 17);
    if (lx > 16384)  btns |= (1ull << 18);
    if (ly < -16384) btns |= (1ull << 19);
    if (rx < -16384) btns |= (1ull << 20);
    if (ry > 16384)  btns |= (1ull << 21);
    if (rx > 16384)  btns |= (1ull << 22);
    if (ry < -16384) btns |= (1ull << 23);

    static int auto_input = -1;
    if (auto_input < 0) {
        const char *e = getenv("ECHO_AUTO_INPUT");
        auto_input = (e && e[0] == '1') ? 1 : 0;
    }
    if (auto_input && g_sample_num > 650 && g_sample_num < 1800 && (g_sample_num % 45) < 4) {
        uint64_t step = (g_sample_num - 650) / 45;
        btns |= (step % 4 == 2) ? (1ull << 13) : (1ull << 0); /* A, A, Up, A */
    }

    if (btns != g_npad_state.buttons) {
        LOG("[hid] buttons=0x%llx lx=%d ly=%d\n", (unsigned long long)btns, lx, ly);
    }
    g_npad_state.sampling_number = g_sample_num++;
    g_npad_state.buttons = btns;
    g_npad_state.stick_lx = lx;
    g_npad_state.stick_ly = ly;
    g_npad_state.stick_rx = rx;
    g_npad_state.stick_ry = ry;
    g_npad_state.attributes = 1u; /* IsConnected */
}

static void fill_npad_state(NnNpadState *out, uint32_t id) {
    if (!out) return;
    pthread_mutex_lock(&g_hid_mu);
    hid_poll_locked();
    if (id == 0u) {
        *out = g_npad_state;
    } else {
        memset(out, 0, sizeof(*out));
        out->sampling_number = g_npad_state.sampling_number;
    }
    pthread_mutex_unlock(&g_hid_mu);
}

HLE_FUNC("_ZN2nn3hid14InitializeNpadEv", hle_hid_init_npad) {
    pthread_mutex_lock(&g_hid_mu);
    hid_poll_locked();
    pthread_mutex_unlock(&g_hid_mu);
    c->x[0] = 0;
}

HLE_FUNC("_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hle_hid_set_style) {
    (void)c;
}

HLE_FUNC("_ZN2nn3hid22SetSupportedNpadIdTypeEPKjm", hle_hid_set_id_type) {
    (void)c;
}

HLE_FUNC("_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE", hle_hid_set_hold_type) {
    (void)c;
}

HLE_FUNC("_ZN2nn3hid15GetNpadStyleSetERKj", hle_hid_get_style_set) {
    uint32_t id = c->x[0] ? *(const uint32_t *)(uintptr_t)c->x[0] : 0u;
    c->x[0] = (id == 0u) ? 1u : 0u; /* NpadStyleFullKey for Player 1 */
}

HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadFullKeyStateERKj", hle_hid_get_fullkey_state) {
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[0];
    uint32_t id = c->x[1] ? *(const uint32_t *)(uintptr_t)c->x[1] : 0u;
    fill_npad_state(out, id);
}

HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadFullKeyStateEiRKj", hle_hid_get_fullkey_states) {
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[0];
    int count = (int)c->x[1];
    uint32_t id = c->x[2] ? *(const uint32_t *)(uintptr_t)c->x[2] : 0u;
    if (out && count > 0) fill_npad_state(&out[0], id);
    c->x[0] = (count > 0 && id == 0u) ? 1u : 0u;
}

HLE_FUNC("_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_16NpadFullKeyStateEiRKj", hle_hid_detail_get_fullkey_states) {
    int *out_cnt = (int *)(uintptr_t)c->x[0];
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[1];
    int count = (int)c->x[2];
    uint32_t id = c->x[3] ? *(const uint32_t *)(uintptr_t)c->x[3] : 0u;
    int n = (out && count > 0 && id == 0u) ? 1 : 0;
    if (n) fill_npad_state(&out[0], id);
    if (out_cnt) *out_cnt = n;
    c->x[0] = 0;
}

HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_17NpadHandheldStateERKj", hle_hid_get_handheld_state) {
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[0];
    uint32_t id = c->x[1] ? *(const uint32_t *)(uintptr_t)c->x[1] : 0u;
    fill_npad_state(out, id);
}

HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_17NpadHandheldStateEiRKj", hle_hid_get_handheld_states) {
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[0];
    int count = (int)c->x[1];
    uint32_t id = c->x[2] ? *(const uint32_t *)(uintptr_t)c->x[2] : 0u;
    if (out && count > 0) fill_npad_state(&out[0], id);
    c->x[0] = (count > 0 && id == 0u) ? 1u : 0u;
}

HLE_FUNC("_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_17NpadHandheldStateEiRKj", hle_hid_detail_get_handheld_states) {
    int *out_cnt = (int *)(uintptr_t)c->x[0];
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[1];
    int count = (int)c->x[2];
    uint32_t id = c->x[3] ? *(const uint32_t *)(uintptr_t)c->x[3] : 0u;
    int n = (out && count > 0 && id == 0u) ? 1 : 0;
    if (n) fill_npad_state(&out[0], id);
    if (out_cnt) *out_cnt = n;
    c->x[0] = 0;
}

HLE_FUNC("_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj", hle_hid_get_joydual_state) {
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[0];
    uint32_t id = c->x[1] ? *(const uint32_t *)(uintptr_t)c->x[1] : 0u;
    fill_npad_state(out, id);
}

HLE_FUNC("_ZN2nn3hid13GetNpadStatesEPNS0_16NpadJoyDualStateEiRKj", hle_hid_get_joydual_states) {
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[0];
    int count = (int)c->x[1];
    uint32_t id = c->x[2] ? *(const uint32_t *)(uintptr_t)c->x[2] : 0u;
    if (out && count > 0) fill_npad_state(&out[0], id);
    c->x[0] = (count > 0 && id == 0u) ? 1u : 0u;
}

HLE_FUNC("_ZN2nn3hid6detail13GetNpadStatesEPiPNS0_16NpadJoyDualStateEiRKj", hle_hid_detail_get_joydual_states) {
    int *out_cnt = (int *)(uintptr_t)c->x[0];
    NnNpadState *out = (NnNpadState *)(uintptr_t)c->x[1];
    int count = (int)c->x[2];
    uint32_t id = c->x[3] ? *(const uint32_t *)(uintptr_t)c->x[3] : 0u;
    int n = (out && count > 0 && id == 0u) ? 1 : 0;
    if (n) fill_npad_state(&out[0], id);
    if (out_cnt) *out_cnt = n;
    c->x[0] = 0;
}

HLE_FUNC("_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hle_hid_get_sixaxis) {
    uint64_t *handles = (uint64_t *)(uintptr_t)c->x[0];
    int count = (int)c->x[1];
    if (handles && count > 0) handles[0] = 1;
    c->x[0] = (count > 0) ? 1u : 0u;
}

HLE_FUNC("_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", hle_hid_get_vib_handles) {
    uint64_t *handles = (uint64_t *)(uintptr_t)c->x[0];
    int count = (int)c->x[1];
    if (handles && count > 0) handles[0] = 1;
    c->x[0] = (count > 0) ? 1u : 0u;
}

HLE_FUNC("_ZN2nn3hid18InitializeKeyboardEv", hle_hid_init_kbd) {
    (void)c;
}

HLE_FUNC("_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE", hle_hid_get_kbd_state) {
    NnKeyboardState *out = (NnKeyboardState *)(uintptr_t)c->x[0];
    if (!out) return;
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_hid_mu);
    hid_poll_locked();
    out->sampling_number = g_npad_state.sampling_number;
    pthread_mutex_unlock(&g_hid_mu);
}

HLE_FUNC("_ZN2nn3hid15InitializeMouseEv", hle_hid_init_mouse) {
    (void)c;
}

HLE_FUNC("_ZN2nn3hid13GetMouseStateEPNS0_10MouseStateE", hle_hid_get_mouse_state) {
    NnMouseState *out = (NnMouseState *)(uintptr_t)c->x[0];
    if (!out) return;
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_hid_mu);
    hid_poll_locked();
    out->sampling_number = g_npad_state.sampling_number;
    pthread_mutex_unlock(&g_hid_mu);
}

typedef struct {
    float amplitude_low;
    float frequency_low;
    float amplitude_high;
    float frequency_high;
} NnVibrationValue;

HLE_FUNC("_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", hle_hid_init_vib) {
    (void)c;
}

HLE_FUNC("_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", hle_hid_send_vib) {
    const NnVibrationValue *v = (const NnVibrationValue *)(uintptr_t)c->x[1];
    if (!v) return;
    float lo = v->amplitude_low;
    float hi = v->amplitude_high;
    if (lo < 0.0f) lo = 0.0f; else if (lo > 1.0f) lo = 1.0f;
    if (hi < 0.0f) hi = 0.0f; else if (hi > 1.0f) hi = 1.0f;
    uint16_t low_freq  = (uint16_t)(lo * 65535.0f);
    uint16_t high_freq = (uint16_t)(hi * 65535.0f);

    static uint16_t s_last_lo = 0, s_last_hi = 0;
    static Uint32 s_last_ms = 0;
    Uint32 now = SDL_GetTicks();
    if (low_freq == s_last_lo && high_freq == s_last_hi) {
        if ((low_freq == 0 && high_freq == 0) || (now - s_last_ms) < 100u) return;
    }
    s_last_lo = low_freq;
    s_last_hi = high_freq;
    s_last_ms = now;

    pthread_mutex_lock(&g_hid_mu);
    if (g_pad && SDL_GameControllerGetAttached(g_pad)) {
        Uint32 dur = (low_freq || high_freq) ? 500u : 0u;
        SDL_GameControllerRumble(g_pad, low_freq, high_freq, dur);
    }
    pthread_mutex_unlock(&g_hid_mu);
}
HLE_FUNC("_ZN2nn3hid18StartSixAxisSensorERKNS0_19SixAxisSensorHandleE", hle_hid_start_sixaxis) { (void)c; }
HLE_FUNC("_ZN2nn3hid25SetGyroscopeZeroDriftModeERKNS0_19SixAxisSensorHandleERKNS0_22GyroscopeZeroDriftModeE", hle_hid_set_gyro) { (void)c; }
HLE_FUNC("_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEiRKNS0_19SixAxisSensorHandleE", hle_hid_get_sixaxis_states) {
    c->x[0] = 0;
}
