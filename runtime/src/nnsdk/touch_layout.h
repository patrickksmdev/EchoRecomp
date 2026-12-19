#pragma once
// Disposición de los controles táctiles, compartida por el loader (que los pulsa) y por el presentador (que los dibuja).
// Las coordenadas son píxeles de la ventana/swapchain, con el origen arriba a la izquierda.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace nnsdk::touch {

enum Control : int {
    kNone = -1,
    kLeftStick = 0,
    kRightStick,
    kFaceA,
    kFaceB,
    kFaceX,
    kFaceY,
    kShoulderL,
    kShoulderZL,
    kShoulderR,
    kShoulderZR,
    kMinus,
    kPlus,
    kDpadUp,
    kDpadDown,
    kDpadLeft,
    kDpadRight,
    kMenu,
    kCount
};

struct Circle {
    float x = 0, y = 0, r = 0;
};

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
};

struct Layout {
    float w = 0, h = 0;
    Circle left_stick{}, right_stick{};
    Circle face[4]{};  // A (derecha), B (abajo), X (arriba), Y (izquierda)
    Circle dpad[4]{};  // arriba, abajo, izquierda, derecha
    Circle menu{};     // botón del panel de ajustes
    Rect l{}, zl{}, r{}, zr{}, minus{}, plus{};
};

// Configuración editable del jugador: una entrada por control, en coordenadas normalizadas (0..1) y escala.
// x < 0 significa "usa el sitio de fábrica" (para no depender del tamaño de pantalla al guardar).
struct LayoutEntry {
    float x = -1.0f, y = -1.0f, scale = 1.0f;
    float alpha = 1.0f;  // opacidad de este control; se multiplica por global_alpha al dibujar
};
struct LayoutConfig {
    LayoutEntry e[kCount];
    float global_alpha = 1.0f;  // opacidad de todos los controles a la vez
};

inline const char* control_name(int id) {
    static const char* names[kCount] = {"left_stick", "right_stick", "face_a", "face_b", "face_x", "face_y",
                                        "shoulder_l", "shoulder_zl", "shoulder_r", "shoulder_zr", "minus", "plus",
                                        "dpad_up", "dpad_down", "dpad_left", "dpad_right", "menu"};
    return id >= 0 && id < kCount ? names[id] : "";
}

inline Layout default_layout(float w, float h) {
    Layout l;
    l.w = w;
    l.h = h;
    const float stick_r = std::max(38.0f, h * 0.095f);
    l.left_stick = {w * 0.145f, h * 0.72f, stick_r};
    l.right_stick = {w * 0.655f, h * 0.72f, std::max(34.0f, h * 0.085f)};

    // El gesto de "atrás" del sistema vive en los 160 px del borde derecho. Ningún control debe taparlo: ni los
    // hombros ni el grupo de botones (A queda a la derecha del centro del grupo).
    const float edge = 170.0f;

    const float face_r = std::max(24.0f, h * 0.045f);
    const float gap = h * 0.085f;
    const float fx = std::min(w * 0.865f, w - edge - gap - face_r * 1.18f - 8.0f);
    const float fy = h * 0.70f;
    l.face[0] = {fx + gap, fy, face_r};  // A
    l.face[1] = {fx, fy + gap, face_r};  // B
    l.face[2] = {fx, fy - gap, face_r};  // X
    l.face[3] = {fx - gap, fy, face_r};  // Y

    // Cruceta abajo a la izquierda, separada del stick: en pantallas 20:9 queda sitio y no estorba al gesto de atrás.
    const float dr = std::clamp(h * 0.032f, 22.0f, 44.0f);
    const float dg = dr * 1.55f;
    const float dx = std::max(dr + 12.0f, w * 0.075f), dy = h - dg - dr - std::max(8.0f, h * 0.018f);
    l.dpad[0] = {dx, dy - dg, dr};
    l.dpad[1] = {dx, dy + dg, dr};
    l.dpad[2] = {dx - dg, dy, dr};
    l.dpad[3] = {dx + dg, dy, dr};

    // Botón del panel, dentro de la zona útil pero lejos del borde del gesto de atrás.
    l.menu = {std::min(w - edge - 70.0f, w - 200.0f), std::max(78.0f, h * 0.075f), 44.0f};

    const float bw = std::max(96.0f, w * 0.085f);
    const float bh = std::max(44.0f, h * 0.075f);
    const float margin = std::max(24.0f, w * 0.035f);
    l.l = {margin, h * 0.10f, bw, bh};
    l.zl = {margin, h * 0.19f, bw, bh};
    l.r = {w - margin - bw, h * 0.10f, bw, bh};
    l.zr = {w - margin - bw, h * 0.19f, bw, bh};
    if (l.r.x + l.r.w > w - edge) {
        l.r.x = std::max(margin, w - edge - l.r.w);
        l.zr.x = l.r.x;
    }

    const float sw = std::max(48.0f, w * 0.045f);
    const float sh = std::max(36.0f, h * 0.055f);
    l.minus = {w * 0.465f - sw * 0.5f, h * 0.07f, sw, sh};
    l.plus = {w * 0.535f - sw * 0.5f, h * 0.07f, sw, sh};
    return l;
}

inline bool in_circle(const Circle& c, float x, float y, float factor) {
    const float dx = x - c.x, dy = y - c.y;
    const float r = c.r * factor;
    return dx * dx + dy * dy <= r * r;
}

inline bool in_rect(const Rect& r, float x, float y, float pad = 0.0f) {
    return x >= r.x - pad && x <= r.x + r.w + pad && y >= r.y - pad && y <= r.y + r.h + pad;
}

// Devuelve el control que empieza en (x, y), o kNone. Los botones tienen prioridad sobre los sticks para que el borde
// de un stick no se coma un botón cercano.
inline int hit(const Layout& l, float x, float y) {
    if (in_circle(l.menu, x, y, 1.3f)) return kMenu;
    if (in_rect(l.l, x, y, 8)) return kShoulderL;
    if (in_rect(l.zl, x, y, 8)) return kShoulderZL;
    if (in_rect(l.r, x, y, 8)) return kShoulderR;
    if (in_rect(l.zr, x, y, 8)) return kShoulderZR;
    if (in_rect(l.minus, x, y, 8)) return kMinus;
    if (in_rect(l.plus, x, y, 8)) return kPlus;
    for (int i = 0; i < 4; i++)
        if (in_circle(l.face[i], x, y, 1.18f)) return kFaceA + i;
    for (int i = 0; i < 4; i++)
        if (in_circle(l.dpad[i], x, y, 1.18f)) return kDpadUp + i;
    if (in_circle(l.left_stick, x, y, 1.35f)) return kLeftStick;
    if (in_circle(l.right_stick, x, y, 1.45f)) return kRightStick;
    return kNone;
}

// Bit de nn::hid::NpadButton que pulsa cada botón táctil (los sticks no pulsan un bit fijo).
inline uint64_t npad_bit(int control) {
    switch (control) {
        case kFaceA: return 1ull << 0;
        case kFaceB: return 1ull << 1;
        case kFaceX: return 1ull << 2;
        case kFaceY: return 1ull << 3;
        case kShoulderL: return 1ull << 6;
        case kShoulderR: return 1ull << 7;
        case kShoulderZL: return 1ull << 8;
        case kShoulderZR: return 1ull << 9;
        case kPlus: return 1ull << 10;
        case kMinus: return 1ull << 11;
        case kDpadUp: return 1ull << 13;
        case kDpadDown: return 1ull << 15;
        case kDpadLeft: return 1ull << 12;
        case kDpadRight: return 1ull << 14;
        default: return 0;
    }
}

// Caja que cubre un control, para limitar el scissor del pase Vulkan. Incluye el borde y los dedos del stick.
inline Rect bounds(const Layout& l, int control, float margin = 4.0f) {
    switch (control) {
        case kLeftStick: {
            const Circle& c = l.left_stick;
            const float r = c.r * 1.35f + margin;
            return {c.x - r, c.y - r, r * 2, r * 2};
        }
        case kRightStick: {
            const Circle& c = l.right_stick;
            const float r = c.r * 1.45f + margin;
            return {c.x - r, c.y - r, r * 2, r * 2};
        }
        case kFaceA:
        case kFaceB:
        case kFaceX:
        case kFaceY: {
            const Circle& c = l.face[control - kFaceA];
            const float r = c.r * 1.18f + margin;
            return {c.x - r, c.y - r, r * 2, r * 2};
        }
        case kShoulderL: return {l.l.x - margin, l.l.y - margin, l.l.w + margin * 2, l.l.h + margin * 2};
        case kShoulderZL: return {l.zl.x - margin, l.zl.y - margin, l.zl.w + margin * 2, l.zl.h + margin * 2};
        case kShoulderR: return {l.r.x - margin, l.r.y - margin, l.r.w + margin * 2, l.r.h + margin * 2};
        case kShoulderZR: return {l.zr.x - margin, l.zr.y - margin, l.zr.w + margin * 2, l.zr.h + margin * 2};
        case kMinus: return {l.minus.x - margin, l.minus.y - margin, l.minus.w + margin * 2, l.minus.h + margin * 2};
        case kPlus: return {l.plus.x - margin, l.plus.y - margin, l.plus.w + margin * 2, l.plus.h + margin * 2};
        case kDpadUp:
        case kDpadDown:
        case kDpadLeft:
        case kDpadRight: {
            const Circle& c = l.dpad[control - kDpadUp];
            const float r = c.r * 1.18f + margin;
            return {c.x - r, c.y - r, r * 2, r * 2};
        }
        case kMenu: {
            const Circle& c = l.menu;
            const float r = c.r * 1.3f + margin;
            return {c.x - r, c.y - r, r * 2, r * 2};
        }
        default: return {};
    }
}

inline float clip01(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float clip_scale(float v) { return std::clamp(v, 0.55f, 2.0f); }
// Nunca invisible del todo: a 0.15 el control apenas se ve pero sigue siendo localizable al buscarlo con el dedo.
inline float clip_alpha(float v) { return std::clamp(v, 0.15f, 1.0f); }
inline float control_alpha(const LayoutConfig& cfg, int id) {
    const float a = id >= 0 && id < kCount ? cfg.global_alpha * cfg.e[id].alpha : cfg.global_alpha;
    return std::max(0.08f, clip01(a));  // aunque bajen los dos factores, el control sigue siendo visible
}

inline void control_center(const Layout& l, int id, float& x, float& y) {
    switch (id) {
        case kLeftStick: x = l.left_stick.x; y = l.left_stick.y; break;
        case kRightStick: x = l.right_stick.x; y = l.right_stick.y; break;
        case kMenu: x = l.menu.x; y = l.menu.y; break;
        case kFaceA: case kFaceB: case kFaceX: case kFaceY: {
            const Circle& c = l.face[id - kFaceA]; x = c.x; y = c.y; break;
        }
        case kDpadUp: case kDpadDown: case kDpadLeft: case kDpadRight: {
            const Circle& c = l.dpad[id - kDpadUp]; x = c.x; y = c.y; break;
        }
        case kShoulderL: x = l.l.x + l.l.w * 0.5f; y = l.l.y + l.l.h * 0.5f; break;
        case kShoulderZL: x = l.zl.x + l.zl.w * 0.5f; y = l.zl.y + l.zl.h * 0.5f; break;
        case kShoulderR: x = l.r.x + l.r.w * 0.5f; y = l.r.y + l.r.h * 0.5f; break;
        case kShoulderZR: x = l.zr.x + l.zr.w * 0.5f; y = l.zr.y + l.zr.h * 0.5f; break;
        case kMinus: x = l.minus.x + l.minus.w * 0.5f; y = l.minus.y + l.minus.h * 0.5f; break;
        case kPlus: x = l.plus.x + l.plus.w * 0.5f; y = l.plus.y + l.plus.h * 0.5f; break;
        default: x = 0; y = 0; break;
    }
}

// Aplica la configuración del jugador encima del layout de fábrica. La configuración guarda centros normalizados,
// así que sobrevive a cambios de resolución y a la barra de la cámara del POCO.
inline Layout make_layout(float w, float h, const LayoutConfig* cfg) {
    Layout l = default_layout(w, h);
    if (!cfg) return l;
    const auto circle = [&](Circle& c, int id) {
        const LayoutEntry& e = cfg->e[id];
        if (e.x >= 0.0f) c.x = e.x * w;
        if (e.y >= 0.0f) c.y = e.y * h;
        c.r = std::clamp(c.r * e.scale, 12.0f, std::max(140.0f, h * 0.22f));
    };
    const auto rect = [&](Rect& r, int id) {
        const LayoutEntry& e = cfg->e[id];
        const float cx = (e.x >= 0.0f ? e.x * w : r.x + r.w * 0.5f);
        const float cy = (e.y >= 0.0f ? e.y * h : r.y + r.h * 0.5f);
        r.w = std::clamp(r.w * e.scale, 32.0f, w * 0.42f);
        r.h = std::clamp(r.h * e.scale, 24.0f, h * 0.22f);
        r.x = cx - r.w * 0.5f;
        r.y = cy - r.h * 0.5f;
    };
    circle(l.left_stick, kLeftStick);
    circle(l.right_stick, kRightStick);
    for (int i = 0; i < 4; i++) circle(l.face[i], kFaceA + i);
    for (int i = 0; i < 4; i++) circle(l.dpad[i], kDpadUp + i);
    circle(l.menu, kMenu);
    rect(l.l, kShoulderL);
    rect(l.zl, kShoulderZL);
    rect(l.r, kShoulderR);
    rect(l.zr, kShoulderZR);
    rect(l.minus, kMinus);
    rect(l.plus, kPlus);
    return l;
}

inline Layout make_layout(float w, float h) { return make_layout(w, h, nullptr); }

inline std::string layout_config_path() {
    const char* d = getenv("NIER_DATA");
    return std::string(d ? d : "/sdcard/NieR") + "/touch_layout.txt";
}

inline bool load_layout_config(const char* path, LayoutConfig& cfg) {
    cfg = LayoutConfig{};
    FILE* f = fopen(path, "re");
    if (!f) return false;
    char line[256];
    bool any = false, versioned = false;
    float global = 1.0f;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "# touch_layout v2", 17) || !strncmp(line, "# touch_layout v3", 17)) versioned = true;
        // v3 guarda la opacidad global aquí; un v2 (o un archivo sin esta línea) sigue siendo totalmente opaco.
        if (!strncmp(line, "# alpha_global", 14)) {
            float a = 1.0f;
            if (sscanf(line + 14, "%f", &a) == 1 && std::isfinite(a)) global = clip_alpha(a);
            continue;
        }
        if (line[0] == '#' || line[0] == '\n') continue;
        int id = -1;
        float x = 0, y = 0, s = 1, a = 1;
        const int fields = sscanf(line, "%d %f %f %f %f", &id, &x, &y, &s, &a);
        if (fields != 4 && fields != 5) continue;
        if (id < 0 || id >= kCount) continue;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(s)) continue;
        cfg.e[id].x = x < 0.0f ? -1.0f : clip01(x);  // -1: deja el sitio de fábrica para esa resolución
        cfg.e[id].y = y < 0.0f ? -1.0f : clip01(y);
        cfg.e[id].scale = clip_scale(s);
        cfg.e[id].alpha = fields == 5 && std::isfinite(a) ? clip_alpha(a) : 1.0f;
        any = true;
    }
    fclose(f);
    cfg.global_alpha = global;
    return any && versioned;  // un archivo de una versión anterior se descarta: sus coordenadas están mal escaladas
}

inline bool save_layout_config(const char* path, const LayoutConfig& cfg) {
    // Escribir a un temporal y renombrar: si la app muere a mitad, el archivo anterior sigue entero. Antes se escribía
    // directo sobre touch_layout.txt y un cierre forzado podía dejarlo truncado (el editor parecía no guardar).
    const std::string tmp = std::string(path) + ".tmp";
    FILE* f = fopen(tmp.c_str(), "we");
    if (!f) return false;
    fprintf(f, "# touch_layout v3\n");
    fprintf(f, "# alpha_global %.4f  # opacidad de todos los controles (0.15..1)\n", clip_alpha(cfg.global_alpha));
    fprintf(f, "# Controles tactiles: id x y escala opacidad (x e y normalizados, 0..1; -1 = sitio de fabrica).\n");
    for (int i = 0; i < kCount; i++) {
        const LayoutEntry& e = cfg.e[i];
        fprintf(f, "%2d %.6f %.6f %.4f %.4f  # %s\n", i, e.x, e.y, clip_scale(e.scale), clip_alpha(e.alpha),
                control_name(i));
    }
    const bool ok = fflush(f) == 0;
    if (fclose(f) != 0 || !ok) {
        remove(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), path) != 0) {
        remove(tmp.c_str());
        return false;
    }
    return true;
}

inline void set_control_center(LayoutConfig& cfg, int id, float nx, float ny, float w, float h) {
    if (id < 0 || id >= kCount) return;
    cfg.e[id].x = clip01(nx / w);
    cfg.e[id].y = clip01(ny / h);
}

inline void scale_control(LayoutConfig& cfg, int id, float factor) {
    if (id < 0 || id >= kCount) return;
    cfg.e[id].scale = clip_scale(cfg.e[id].scale * factor);
}

// Grupos del editor: la cruceta y A/B/X/Y se mueven y escalan como un solo bloque; el resto va por separado.
// Así no hay que colocar cuatro botones a mano cada vez que se quiere llevar el grupo a otro sitio.
enum EditGroup : int {
    kGroupNone = -1,
    kGroupLeftStick = 0,
    kGroupRightStick,
    kGroupFace,
    kGroupDpad,
    kGroupShoulderL,
    kGroupShoulderZL,
    kGroupShoulderR,
    kGroupShoulderZR,
    kGroupMinus,
    kGroupPlus,
    kGroupMenu,
    kGroupCount
};

inline int editor_group(int control) {
    if (control >= kFaceA && control <= kFaceY) return kGroupFace;
    if (control >= kDpadUp && control <= kDpadRight) return kGroupDpad;
    switch (control) {
        case kLeftStick: return kGroupLeftStick;
        case kRightStick: return kGroupRightStick;
        case kShoulderL: return kGroupShoulderL;
        case kShoulderZL: return kGroupShoulderZL;
        case kShoulderR: return kGroupShoulderR;
        case kShoulderZR: return kGroupShoulderZR;
        case kMinus: return kGroupMinus;
        case kPlus: return kGroupPlus;
        case kMenu: return kGroupMenu;
        default: return kGroupNone;
    }
}

inline int group_controls(int group, int* out) {
    switch (group) {
        case kGroupFace:
            for (int i = 0; i < 4; i++) out[i] = kFaceA + i;
            return 4;
        case kGroupDpad:
            for (int i = 0; i < 4; i++) out[i] = kDpadUp + i;
            return 4;
        case kGroupLeftStick: out[0] = kLeftStick; return 1;
        case kGroupRightStick: out[0] = kRightStick; return 1;
        case kGroupShoulderL: out[0] = kShoulderL; return 1;
        case kGroupShoulderZL: out[0] = kShoulderZL; return 1;
        case kGroupShoulderR: out[0] = kShoulderR; return 1;
        case kGroupShoulderZR: out[0] = kShoulderZR; return 1;
        case kGroupMinus: out[0] = kMinus; return 1;
        case kGroupPlus: out[0] = kPlus; return 1;
        case kGroupMenu: out[0] = kMenu; return 1;
        default: return 0;
    }
}

inline void group_center(const Layout& l, int group, float& x, float& y) {
    int ids[4];
    const int n = group_controls(group, ids);
    float sx = 0, sy = 0;
    for (int i = 0; i < n; i++) {
        float cx = 0, cy = 0;
        control_center(l, ids[i], cx, cy);
        sx += cx, sy += cy;
    }
    x = n ? sx / n : 0;
    y = n ? sy / n : 0;
}

inline Rect group_bounds(const Layout& l, int group, float margin = 8.0f) {
    int ids[4];
    const int n = group_controls(group, ids);
    if (n == 0) return {};
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; i++) {
        const Rect r = bounds(l, ids[i], margin);
        x0 = std::min(x0, r.x), y0 = std::min(y0, r.y);
        x1 = std::max(x1, r.x + r.w), y1 = std::max(y1, r.y + r.h);
    }
    return {x0, y0, x1 - x0, y1 - y0};
}

// Mueve el grupo entero: el centro del grupo va al dedo y cada control conserva su sitio relativo.
inline void move_group(LayoutConfig& cfg, const Layout& l, int group, float nx, float ny, float w, float h) {
    int ids[4];
    const int n = group_controls(group, ids);
    float cx = 0, cy = 0;
    group_center(l, group, cx, cy);
    const float dx = nx - cx, dy = ny - cy;
    for (int i = 0; i < n; i++) {
        float ix = 0, iy = 0;
        control_center(l, ids[i], ix, iy);
        set_control_center(cfg, ids[i], ix + dx, iy + dy, w, h);
    }
}

// Escala el grupo entero alrededor de su centro (también la separación entre sus botones).
inline void scale_group(LayoutConfig& cfg, const Layout& l, int group, float factor, float w, float h) {
    if (!(factor > 0.0f) || !std::isfinite(factor)) return;
    int ids[4];
    const int n = group_controls(group, ids);
    float cx = 0, cy = 0;
    group_center(l, group, cx, cy);
    for (int i = 0; i < n; i++) {
        float ix = 0, iy = 0;
        control_center(l, ids[i], ix, iy);
        set_control_center(cfg, ids[i], cx + (ix - cx) * factor, cy + (iy - cy) * factor, w, h);
        cfg.e[ids[i]].scale = clip_scale(cfg.e[ids[i]].scale * factor);
    }
}

// Opacidad de un grupo del editor: A/B/X/Y y la cruceta cambian juntos; el resto, uno por uno.
inline void alpha_group(LayoutConfig& cfg, int group, float factor) {
    if (!(factor > 0.0f) || !std::isfinite(factor)) return;
    int ids[4];
    const int n = group_controls(group, ids);
    for (int i = 0; i < n; i++) cfg.e[ids[i]].alpha = clip_alpha(cfg.e[ids[i]].alpha * factor);
}

// Botones del editor. Compartidos por el loader (que los toca) y el presentador (que los dibuja): centro abajo, donde
// no se cruzan con los hombros ni con los botones -/+ (que viven en el centro de arriba). A-/A+ cambian la opacidad
// del último control elegido (o del grupo, en A/B/X/Y y la cruceta).
struct EditorButtons {
    Rect alpha_less, alpha_more, save, reset, exit;
};
inline EditorButtons editor_buttons(float w, float h) {
    const float bw = std::clamp(w * 0.075f, 140.0f, 220.0f);
    const float bh = std::clamp(h * 0.060f, 44.0f, 88.0f);
    const float gap = bw * 0.18f;
    const float y = h - bh - std::max(14.0f, h * 0.015f);
    const float total = bw * 5.0f + gap * 4.0f;
    const float x = w * 0.5f - total * 0.5f;
    const float step = bw + gap;
    return {{x, y, bw, bh},
            {x + step, y, bw, bh},
            {x + step * 2.0f, y, bw, bh},
            {x + step * 3.0f, y, bw, bh},
            {x + step * 4.0f, y, bw, bh}};
}

// Para el editor: control más cercano al dedo, con un margen generoso (los pulgares no son precisos).
inline int nearest_control(const Layout& l, float x, float y, float max_dist = 180.0f) {
    int best = kNone;
    float best_d = max_dist * max_dist;
    for (int i = 0; i < kCount; i++) {
        float cx = 0, cy = 0;
        control_center(l, i, cx, cy);
        const float dx = x - cx, dy = y - cy;
        const float d = dx * dx + dy * dy;
        if (d < best_d) best_d = d, best = i;
    }
    return best;
}

}  // namespace nnsdk::touch
