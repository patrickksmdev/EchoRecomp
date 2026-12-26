#pragma once

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "imgui.h"

#ifndef ECHO_VERSION
#define ECHO_VERSION "dev"
#endif

namespace echo_ui {

// Unified palette (dark slate + warm gold accent + muted semantic colors)
inline constexpr ImVec4 kAccent      = ImVec4(0.94f, 0.75f, 0.32f, 1.00f);
inline constexpr ImVec4 kAccentHover = ImVec4(0.98f, 0.81f, 0.42f, 1.00f);
inline constexpr ImVec4 kAccentAct   = ImVec4(0.80f, 0.60f, 0.20f, 1.00f);
inline constexpr ImVec4 kAccentDim   = ImVec4(0.68f, 0.52f, 0.22f, 1.00f);
inline constexpr ImVec4 kOnAccent    = ImVec4(0.08f, 0.07f, 0.05f, 1.00f);

inline constexpr ImVec4 kText        = ImVec4(0.95f, 0.94f, 0.91f, 1.00f);
inline constexpr ImVec4 kTextMuted   = ImVec4(0.64f, 0.69f, 0.78f, 1.00f);
inline constexpr ImVec4 kTextDim     = ImVec4(0.48f, 0.53f, 0.62f, 1.00f);

inline constexpr ImVec4 kSuccess     = ImVec4(0.35f, 0.84f, 0.56f, 1.00f);  // soft emerald
inline constexpr ImVec4 kWarning     = ImVec4(0.95f, 0.76f, 0.36f, 1.00f);  // warm amber
inline constexpr ImVec4 kDanger      = ImVec4(0.96f, 0.44f, 0.44f, 1.00f);  // soft coral

struct UiFonts {
    ImFont* regular = nullptr;
    ImFont* bold = nullptr;
    ImFont* mono = nullptr;
    bool loaded_custom = false;
    float base_px = 20.0f;

    float font_scale(float ui_scale) const {
        if (loaded_custom) {
            // Loaded at 20px for crispness; render at ~15px logical * ui_scale
            return ui_scale * (15.0f / base_px);
        }
        return ui_scale;
    }
};

inline const char* first_existing_file(const char* const* candidates, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (candidates[i] && access(candidates[i], R_OK) == 0) {
            return candidates[i];
        }
    }
    return nullptr;
}

inline UiFonts load_ui_fonts() {
    static const ImWchar kGlyphRanges[] = {
        0x0020, 0x00FF,  // Basic Latin + Latin Supplement (includes ·)
        0x2010, 0x2027,  // Dashes, smart quotes, bullet •, ellipsis …
        0x2190, 0x2193,  // Arrows ← ↑ → ↓
        0,
    };
    static const char* kRegularCandidates[] = {
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    };
    static const char* kBoldCandidates[] = {
        "/usr/share/fonts/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/noto/NotoSans-Medium.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    };
    static const char* kMonoCandidates[] = {
        "/usr/share/fonts/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    };

    ImGuiIO& io = ImGui::GetIO();
    UiFonts out{};

    const char* reg_path = first_existing_file(kRegularCandidates, sizeof(kRegularCandidates) / sizeof(kRegularCandidates[0]));
    const char* bold_path = first_existing_file(kBoldCandidates, sizeof(kBoldCandidates) / sizeof(kBoldCandidates[0]));
    const char* mono_path = first_existing_file(kMonoCandidates, sizeof(kMonoCandidates) / sizeof(kMonoCandidates[0]));

    if (reg_path) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        cfg.PixelSnapH = true;
        out.regular = io.Fonts->AddFontFromFileTTF(reg_path, out.base_px, &cfg, kGlyphRanges);
    }
    if (bold_path) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        cfg.PixelSnapH = true;
        out.bold = io.Fonts->AddFontFromFileTTF(bold_path, out.base_px, &cfg, kGlyphRanges);
    }
    if (mono_path) {
        ImFontConfig cfg;
        cfg.OversampleH = 2;
        cfg.OversampleV = 2;
        cfg.PixelSnapH = true;
        out.mono = io.Fonts->AddFontFromFileTTF(mono_path, 17.0f, &cfg, kGlyphRanges);
    }

    if (out.regular) {
        io.FontDefault = out.regular;
        out.loaded_custom = true;
    } else {
        out.regular = io.Fonts->AddFontDefault();
        io.FontDefault = out.regular;
    }
    if (!out.bold) out.bold = out.regular;
    if (!out.mono) out.mono = out.regular;
    return out;
}

inline void push_bold(const UiFonts& fonts) {
    if (fonts.bold) ImGui::PushFont(fonts.bold);
}

inline void pop_bold(const UiFonts& fonts) {
    if (fonts.bold) ImGui::PopFont();
}

inline void push_mono(const UiFonts& fonts) {
    if (fonts.mono) ImGui::PushFont(fonts.mono);
}

inline void pop_mono(const UiFonts& fonts) {
    if (fonts.mono) ImGui::PopFont();
}

// Compact rounded pill badge
inline void draw_badge(const char* text, ImU32 bg_col, ImU32 text_col, float scale, float font_mult = 0.80f) {
    ImGui::SetWindowFontScale(font_mult);
    ImVec2 ts = ImGui::CalcTextSize(text);
    const float pad_x = 7.0f * scale;
    const float pad_y = 2.0f * scale;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 sz(ts.x + pad_x * 2.0f, ts.y + pad_y * 2.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), bg_col, sz.y * 0.5f);
    dl->AddText(ImVec2(p.x + pad_x, p.y + pad_y), text_col, text);
    ImGui::Dummy(sz);
    ImGui::SetWindowFontScale(1.0f);
}

// Keycap chip + label for footer hints
inline float draw_keycap_hint(const char* key, const char* label, float scale) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float start_x = ImGui::GetCursorScreenPos().x;
    const float base_y = ImGui::GetCursorScreenPos().y;

    ImGui::SetWindowFontScale(0.84f);
    ImVec2 kts = ImGui::CalcTextSize(key);
    const float kpad_x = 6.0f * scale;
    const float kpad_y = 2.0f * scale;
    const float kw = kts.x + kpad_x * 2.0f;
    const float kh = kts.y + kpad_y * 2.0f;

    dl->AddRectFilled(ImVec2(start_x, base_y), ImVec2(start_x + kw, base_y + kh),
                      IM_COL32(36, 43, 58, 235), 4.0f * scale);
    dl->AddRect(ImVec2(start_x, base_y), ImVec2(start_x + kw, base_y + kh),
                IM_COL32(95, 110, 140, 120), 4.0f * scale);
    dl->AddText(ImVec2(start_x + kpad_x, base_y + kpad_y), IM_COL32(236, 232, 220, 255), key);

    const float gap = 6.0f * scale;
    ImVec2 lts = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(start_x + kw + gap, base_y + kpad_y), IM_COL32(150, 160, 180, 255), label);
    ImGui::SetWindowFontScale(1.0f);

    const float total_w = kw + gap + lts.x;
    ImGui::Dummy(ImVec2(total_w, kh));
    return total_w;
}

// Modern pill toggle switch (keyboard/gamepad focusable via InvisibleButton)
inline bool toggle_switch(const char* id, bool* v, float scale) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float height = 22.0f * scale;
    const float width = 40.0f * scale;
    const float radius = height * 0.5f;

    bool clicked = ImGui::InvisibleButton(id, ImVec2(width, height));
    if (clicked && v) *v = !(*v);

    bool hovered = ImGui::IsItemHovered();
    bool on = v ? *v : false;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImU32 bg = on ? (hovered ? IM_COL32(248, 206, 102, 255) : IM_COL32(238, 190, 82, 255))
                  : (hovered ? IM_COL32(62, 74, 98, 255) : IM_COL32(44, 52, 70, 255));
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), bg, radius);
    if (!on) {
        dl->AddRect(p, ImVec2(p.x + width, p.y + height), IM_COL32(105, 118, 145, 95), radius, 0, 1.0f);
    }

    const float knob_pad = 3.0f * scale;
    const float knob_r = radius - knob_pad;
    const float knob_x = on ? (p.x + width - radius) : (p.x + radius);
    const float knob_y = p.y + radius;
    ImU32 knob_col = on ? IM_COL32(22, 20, 16, 255) : IM_COL32(220, 226, 238, 255);
    dl->AddCircleFilled(ImVec2(knob_x, knob_y), knob_r, knob_col, 24);

    if (ImGui::IsItemFocused()) {
        dl->AddRect(ImVec2(p.x - 2.0f, p.y - 2.0f), ImVec2(p.x + width + 2.0f, p.y + height + 2.0f),
                    IM_COL32(242, 194, 87, 190), radius + 2.0f, 0, 1.5f);
    }

    return clicked;
}

// Button helpers
inline bool primary_button(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.88f, 0.67f, 0.24f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.96f, 0.77f, 0.34f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.76f, 0.56f, 0.17f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Text, kOnAccent);
    bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}

inline bool secondary_button(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15f, 0.19f, 0.26f, 0.92f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.23f, 0.29f, 0.40f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.28f, 0.36f, 0.50f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_Text, kText);
    bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}

inline bool ghost_button(const char* label, const ImVec2& size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.20f, 0.25f, 0.34f, 0.55f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.25f, 0.31f, 0.42f, 0.75f));
    ImGui::PushStyleColor(ImGuiCol_Text, kTextMuted);
    bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(4);
    return clicked;
}

inline void draw_row_divider(float alpha = 0.18f) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x, p.y), ImVec2(p.x + w, p.y),
                                        IM_COL32(120, 140, 175, static_cast<int>(alpha * 255.0f)), 1.0f);
    ImGui::Dummy(ImVec2(0, 1.0f));
}

// Clean setting row: left column has title (+ optional badge) & description; right side holds a control.
inline void draw_setting_label_col(const char* title, const char* desc, bool needs_restart,
                                   const UiFonts& fonts, float left_w, float scale) {
    ImGui::BeginGroup();
    push_bold(fonts);
    ImGui::TextColored(kText, "%s", title);
    pop_bold(fonts);
    if (needs_restart) {
        ImGui::SameLine(0.0f, 8.0f * scale);
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 1.0f * scale);
        draw_badge("Restart", IM_COL32(238, 175, 62, 42), IM_COL32(246, 198, 102, 240), scale, 0.78f);
    }
    if (desc && desc[0]) {
        ImGui::SetWindowFontScale(0.90f);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + left_w);
        ImGui::TextColored(kTextMuted, "%s", desc);
        ImGui::PopTextWrapPos();
        ImGui::SetWindowFontScale(1.0f);
    }
    ImGui::EndGroup();
}

inline bool setting_toggle_row(const char* id, const char* title, const char* desc, bool* v,
                               bool needs_restart, const UiFonts& fonts, float scale,
                               bool divider_after = true) {
    const float start_x = ImGui::GetCursorPosX();
    const float avail = std::max(180.0f * scale, ImGui::GetContentRegionAvail().x);
    const float ctrl_w = 48.0f * scale;
    const float left_w = std::max(120.0f * scale, avail - ctrl_w - 14.0f * scale);

    float row_y = ImGui::GetCursorPosY();
    draw_setting_label_col(title, desc, needs_restart, fonts, left_w, scale);
    float end_y = ImGui::GetCursorPosY();

    ImGui::SetCursorPos(ImVec2(start_x + avail - 40.0f * scale,
                               row_y + std::max(0.0f, ((end_y - row_y) - 22.0f * scale) * 0.5f - 2.0f * scale)));
    bool changed = toggle_switch(id, v, scale);

    ImGui::SetCursorPos(ImVec2(start_x, std::max(end_y, row_y + 28.0f * scale) + 6.0f * scale));
    if (divider_after) {
        draw_row_divider();
        ImGui::Dummy(ImVec2(0, 6.0f * scale));
    }
    return changed;
}

}  // namespace echo_ui
