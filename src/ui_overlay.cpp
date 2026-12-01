#include "ui_overlay.h"
#include "config.h"
#include "device_gate.h"
#include "upscaler_engine.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gtav_up {

namespace {

// Obsidian Graphite + Majestic Crimson Studio Palette
constexpr ImVec4 kBgBase        { 0.051f, 0.063f, 0.090f, 0.98f }; // #0D1017
constexpr ImVec4 kBgCard        { 0.078f, 0.094f, 0.133f, 0.98f }; // #141822
constexpr ImVec4 kBgControl     { 0.114f, 0.133f, 0.188f, 1.00f }; // #1D2230
constexpr ImVec4 kBgControlHov  { 0.149f, 0.173f, 0.239f, 1.00f }; // #262C3D
constexpr ImVec4 kBgControlAct  { 0.180f, 0.212f, 0.290f, 1.00f }; // #2E364A
constexpr ImVec4 kBorderSubtle  { 0.165f, 0.192f, 0.263f, 0.85f }; // #2A3143

constexpr ImVec4 kAccent        { 0.910f, 0.110f, 0.353f, 1.00f }; // #E81C5A
constexpr ImVec4 kAccentBright  { 1.000f, 0.278f, 0.502f, 1.00f }; // #FF4780
constexpr ImVec4 kAccentDim     { 0.749f, 0.082f, 0.282f, 1.00f }; // #BF1548

constexpr ImVec4 kTextPrimary   { 0.945f, 0.957f, 0.976f, 1.00f }; // #F1F4F9
constexpr ImVec4 kTextSecondary { 0.588f, 0.631f, 0.714f, 1.00f }; // #96A1B6
constexpr ImVec4 kTextMuted     { 0.408f, 0.451f, 0.541f, 1.00f }; // #68738A

constexpr ImVec4 kEmerald       { 0.102f, 0.808f, 0.525f, 1.00f }; // #1ACE86
constexpr ImVec4 kAmber         { 0.976f, 0.659f, 0.145f, 1.00f }; // #F9A825
constexpr ImVec4 kCoral         { 0.980f, 0.310f, 0.420f, 1.00f }; // #FA4F6B

inline const char* tr(bool ru, const char* r, const char* e) noexcept {
    return ru ? r : e;
}

inline ImU32 col_u32(const ImVec4& c, float alpha_mul = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, std::clamp(c.w * alpha_mul, 0.0f, 1.0f)));
}

struct ScopedStyle {
    int colors = 0;
    int vars   = 0;
    void push_col(ImGuiCol idx, const ImVec4& col) {
        ImGui::PushStyleColor(idx, col);
        colors++;
    }
    void push_var(ImGuiStyleVar idx, float v) {
        ImGui::PushStyleVar(idx, v);
        vars++;
    }
    void push_var(ImGuiStyleVar idx, const ImVec2& v) {
        ImGui::PushStyleVar(idx, v);
        vars++;
    }
    ~ScopedStyle() {
        if (colors > 0) ImGui::PopStyleColor(colors);
        if (vars   > 0) ImGui::PopStyleVar(vars);
    }
};

const char* mode_short_name(AAMode m, bool ru) {
    switch (m) {
        case AAMode::Off:  return ru ? "Выкл" : "Off";
        case AAMode::DLSS: return "DLSS";
        case AAMode::FSR3: return "FSR 3.1";
        case AAMode::TAA:  return "TAA";
        default:           return "?";
    }
}

const char* active_backend_short(AAMode m, bool is_upscaling, bool ru) {
    switch (m) {
        case AAMode::Off:  return ru ? "Выкл" : "Off";
        case AAMode::DLSS: return is_upscaling ? "DLSS Up" : "DLAA";
        case AAMode::FSR3: return is_upscaling ? "FSR 3.1" : "FSR AA";
        case AAMode::TAA:  return "TAA";
        default:           return "?";
    }
}

const char* format_backend_status(const EngineStatus& st, const std::string& raw, bool ru) {
    if (raw != "Not initialized")
        return raw.c_str();
    if (!st.device_ready)
        return tr(ru, "Ожидание устройства GTA V (DX11)", "Waiting for GTA V D3D11 device");
    if (st.msaa_detected)
        return tr(ru, "На паузе — отключите MSAA в настройках GTA V", "Paused — disable MSAA in GTA V settings");
    if (st.render_w == 0 || st.render_h == 0)
        return tr(ru, "Ожидание 3D-сцены (проверьте MSAA = Выкл и DX11)", "Waiting for 3D scene (check MSAA Off & DX11)");
    if (!st.camera_ok)
        return tr(ru, "Ожидание камеры 3D-сцены (зайдите в игровой мир)", "Waiting for 3D camera (enter game world)");
    if (st.resolves_total == 0) {
        if (st.camera_captures > 65) {
            if (st.known_pipelines == 0)
                return tr(ru, "Шейдеры Post-FX не найдены (см. ReShade.log)",
                              "Post-FX shaders not matched (check ReShade.log)");
            return tr(ru, "Нет Post-FX: поставьте Спецэффекты/Шейдеры = Высоко+ (см. ReShade.log)",
                          "No Post-FX trigger: set GTA V Post FX & Shader Quality = High+ (see ReShade.log)");
        }
        return tr(ru, "Ожидание кадра пост-обработки", "Waiting for post-FX / composite frame");
    }
    return raw.c_str();
}

const char* quality_label(float scale, bool ru) {
    if (scale >= 0.995f) return ru ? "Натив 1:1" : "Native 1:1";
    if (scale >= 0.800f) return ru ? "Ультра" : "Ultra Q";
    if (scale >= 0.640f) return ru ? "Качество" : "Quality";
    if (scale >= 0.550f) return ru ? "Баланс" : "Balanced";
    if (scale >= 0.450f) return ru ? "Произв." : "Perf";
    return ru ? "Ультра П." : "Ultra P";
}

bool draw_toggle_switch(const char* id, bool* v, float width = 40.0f, float height = 20.0f) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    bool clicked = ImGui::InvisibleButton(id, ImVec2(width, height));
    if (clicked) {
        *v = !(*v);
    }
    const bool hovered = ImGui::IsItemHovered();
    const float radius = height * 0.5f;

    ImVec4 track_col = *v
        ? (hovered ? kAccentBright : kAccent)
        : (hovered ? kBgControlHov : kBgControl);
    ImVec4 border_col = *v ? kAccentBright : kBorderSubtle;

    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), col_u32(track_col), radius);
    dl->AddRect(p, ImVec2(p.x + width, p.y + height), col_u32(border_col, *v ? 0.65f : 0.90f), radius, 0, 1.0f);

    const float thumb_r = radius - 3.0f;
    const float thumb_x = *v ? (p.x + width - radius) : (p.x + radius);
    dl->AddCircleFilled(ImVec2(thumb_x, p.y + radius), thumb_r,
                        *v ? IM_COL32(255, 255, 255, 255) : col_u32(kTextSecondary), 20);
    return clicked;
}

void draw_status_chip(const char* text, const ImVec4& accent) {
    ImVec2 txt_sz = ImGui::CalcTextSize(text);
    const float dot_r = 3.5f;
    const float pad_x = 8.0f;
    const float pad_y = 3.0f;
    const float w = pad_x + dot_r * 2.0f + 6.0f + txt_sz.x + pad_x;
    const float h = txt_sz.y + pad_y * 2.0f;

    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + w, p0.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(p0, p1, col_u32(accent, 0.14f), h * 0.5f);
    dl->AddRect(p0, p1, col_u32(accent, 0.48f), h * 0.5f, 0, 1.0f);
    dl->AddCircleFilled(ImVec2(p0.x + pad_x + dot_r, p0.y + h * 0.5f), dot_r, col_u32(accent), 14);
    dl->AddText(ImVec2(p0.x + pad_x + dot_r * 2.0f + 6.0f, p0.y + pad_y), col_u32(accent), text);

    ImGui::Dummy(ImVec2(w, h));
}

void draw_metric_tile(const char* label, const char* value, const char* sub,
                      const ImVec4& accent, float width, float height = 52.0f) {
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + width, p0.y + height);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(p0, p1, col_u32(kBgCard), 6.0f);
    dl->AddRect(p0, p1, col_u32(kBorderSubtle), 6.0f, 0, 1.0f);
    dl->AddRectFilled(ImVec2(p0.x + 1.0f, p0.y + 8.0f), ImVec2(p0.x + 3.0f, p1.y - 8.0f), col_u32(accent, 0.90f), 1.0f);

    const float x = p0.x + 10.0f;
    dl->PushClipRect(ImVec2(p0.x + 4.0f, p0.y + 2.0f), ImVec2(p1.x - 4.0f, p1.y - 2.0f), true);
    dl->AddText(ImVec2(x, p0.y + 5.0f), col_u32(kTextMuted), label);
    dl->AddText(ImVec2(x, p0.y + 19.0f), col_u32(accent), value);
    dl->AddText(ImVec2(x, p0.y + 34.0f), col_u32(kTextSecondary), sub);
    dl->PopClipRect();

    ImGui::Dummy(ImVec2(width, height));
}

void draw_frametime_graph(const std::array<float, 60>& ring, uint32_t head, float height) {
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    float w = std::max(100.0f, ImGui::GetContentRegionAvail().x);
    ImVec2 p1(p0.x + w, p0.y + height);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(p0, p1, col_u32(kBgBase, 0.92f), 5.0f);
    dl->AddRect(p0, p1, col_u32(kBorderSubtle, 0.75f), 5.0f, 0, 1.0f);

    float max_ms = 28.0f;
    for (float v : ring) {
        if (v > max_ms) max_ms = std::min(v * 1.15f, 75.0f);
    }

    auto y_for_ms = [&](float ms) {
        float norm = std::clamp(ms / max_ms, 0.0f, 1.0f);
        return p1.y - 3.0f - norm * (height - 6.0f);
    };

    float y60 = y_for_ms(16.67f);
    dl->AddLine(ImVec2(p0.x + 2.0f, y60), ImVec2(p1.x - 2.0f, y60), col_u32(kTextMuted, 0.30f), 1.0f);
    float y120 = y_for_ms(8.33f);
    if (y120 > p0.y + 4.0f && y120 < p1.y - 4.0f) {
        dl->AddLine(ImVec2(p0.x + 2.0f, y120), ImVec2(p1.x - 2.0f, y120), col_u32(kEmerald, 0.22f), 1.0f);
    }

    constexpr uint32_t N = 60;
    ImVec2 pts[N];
    float step = (w - 4.0f) / static_cast<float>(N - 1);
    for (uint32_t i = 0; i < N; ++i) {
        float ms = ring[(head + i) % N];
        if (ms <= 0.1f) ms = 16.67f;
        pts[i] = ImVec2(p0.x + 2.0f + step * static_cast<float>(i), y_for_ms(ms));
    }

    const ImU32 fill_col = col_u32(kAccent, 0.18f);
    for (uint32_t i = 0; i + 1 < N; ++i) {
        ImVec2 a = pts[i];
        ImVec2 b = pts[i + 1];
        dl->AddQuadFilled(a, b, ImVec2(b.x, p1.y - 2.0f), ImVec2(a.x, p1.y - 2.0f), fill_col);
    }
    dl->AddPolyline(pts, static_cast<int>(N), col_u32(kAccentBright, 0.95f), 0, 1.6f);
    dl->AddText(ImVec2(p1.x - 42.0f, std::clamp(y60 - 12.0f, p0.y + 1.0f, p1.y - 13.0f)),
                col_u32(kTextMuted, 0.65f), "16.7ms");

    ImGui::Dummy(ImVec2(w, height));
}

bool draw_preset_card(const char* id, const char* title, const char* subtitle, bool selected, float width) {
    const float height = 38.0f;
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + width, p0.y + height);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    bool clicked = ImGui::InvisibleButton(id, ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();

    ImVec4 bg = selected
        ? ImVec4(kAccent.x, kAccent.y, kAccent.z, hovered ? 0.22f : 0.15f)
        : (hovered ? kBgControlHov : kBgCard);
    ImVec4 bd = selected ? kAccent : (hovered ? kAccentDim : kBorderSubtle);

    dl->AddRectFilled(p0, p1, col_u32(bg), 6.0f);
    dl->AddRect(p0, p1, col_u32(bd, selected ? 0.90f : 0.80f), 6.0f, 0, 1.0f);
    if (selected) {
        dl->AddRectFilled(ImVec2(p0.x + 8.0f, p0.y + 1.0f), ImVec2(p1.x - 8.0f, p0.y + 3.0f), col_u32(kAccentBright), 1.0f);
    }

    ImVec2 tsz = ImGui::CalcTextSize(title);
    ImVec2 ssz = ImGui::CalcTextSize(subtitle);
    dl->PushClipRect(ImVec2(p0.x + 3.0f, p0.y + 2.0f), ImVec2(p1.x - 3.0f, p1.y - 2.0f), true);
    dl->AddText(ImVec2(p0.x + std::max(4.0f, (width - tsz.x) * 0.5f), p0.y + 5.0f),
                col_u32(kTextPrimary, selected ? 1.0f : 0.90f), title);
    dl->AddText(ImVec2(p0.x + std::max(4.0f, (width - ssz.x) * 0.5f), p0.y + 20.0f),
                col_u32(selected ? kAccentBright : kTextMuted), subtitle);
    dl->PopClipRect();

    return clicked;
}

void draw_tab_strip(const char* const* labels, int count, int& active_tab) {
    const float total_w = ImGui::GetContentRegionAvail().x;
    const float tab_w   = total_w / static_cast<float>(count);
    const float tab_h   = 28.0f;
    ImVec2 base = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddLine(ImVec2(base.x, base.y + tab_h - 1.0f),
                ImVec2(base.x + total_w, base.y + tab_h - 1.0f),
                col_u32(kBorderSubtle), 1.0f);

    for (int i = 0; i < count; ++i) {
        if (i > 0) ImGui::SameLine(0.0f, 0.0f);
        ImVec2 p0(base.x + tab_w * static_cast<float>(i), base.y);
        ImVec2 p1(p0.x + tab_w, base.y + tab_h);
        ImGui::SetCursorScreenPos(p0);

        char id_buf[32];
        std::snprintf(id_buf, sizeof(id_buf), "##mj_tab_%d", i);
        if (ImGui::InvisibleButton(id_buf, ImVec2(tab_w, tab_h))) {
            active_tab = i;
        }
        const bool hovered = ImGui::IsItemHovered();
        const bool sel     = (active_tab == i);

        if (sel) {
            dl->AddRectFilled(p0, ImVec2(p1.x, p1.y - 2.0f), col_u32(kAccent, 0.10f), 4.0f);
            dl->AddRectFilled(ImVec2(p0.x + 12.0f, p1.y - 2.5f), ImVec2(p1.x - 12.0f, p1.y), col_u32(kAccentBright), 1.5f);
        } else if (hovered) {
            dl->AddRectFilled(p0, ImVec2(p1.x, p1.y - 1.0f), col_u32(kBgControl, 0.55f), 4.0f);
        }

        ImVec2 tsz = ImGui::CalcTextSize(labels[i]);
        dl->AddText(ImVec2(p0.x + (tab_w - tsz.x) * 0.5f, p0.y + (tab_h - tsz.y) * 0.5f - 1.0f),
                    col_u32(sel ? kAccentBright : (hovered ? kTextPrimary : kTextSecondary)),
                    labels[i]);
    }
    ImGui::SetCursorScreenPos(ImVec2(base.x, base.y + tab_h));
    ImGui::Dummy(ImVec2(total_w, 4.0f));
}

bool draw_studio_slider(const char* id, const char* label, const char* tooltip,
                        float* v, float vmin, float vmax, float def_val,
                        const char* fmt, bool& save_requested, bool& live_edited,
                        float disp_mul = 1.0f) {
    char val_buf[32];
    std::snprintf(val_buf, sizeof(val_buf), fmt, (*v) * disp_mul);

    const float avail = ImGui::GetContentRegionAvail().x;
    ImGui::TextColored(kTextPrimary, "%s", label);
    if (tooltip && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tooltip);
    }

    ImVec2 vsz = ImGui::CalcTextSize(val_buf);
    ImGui::SameLine();
    float rem = ImGui::GetContentRegionAvail().x;
    if (rem > vsz.x + 8.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + rem - vsz.x - 6.0f);
    }

    ImVec2 vp = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(vp.x - 5.0f, vp.y - 1.0f),
                      ImVec2(vp.x + vsz.x + 5.0f, vp.y + vsz.y + 1.0f),
                      col_u32(kBgControl), 4.0f);
    ImGui::TextColored(kAccentBright, "%s", val_buf);
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *v = def_val;
        save_requested = true;
        live_edited    = true;
    }

    ScopedStyle st;
    st.push_var(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 3.0f));
    st.push_var(ImGuiStyleVar_FrameRounding, 4.0f);
    st.push_var(ImGuiStyleVar_GrabRounding, 4.0f);
    st.push_var(ImGuiStyleVar_GrabMinSize, 14.0f);
    ImGui::SetNextItemWidth(avail);
    bool edited = ImGui::SliderFloat(id, v, vmin, vmax, "", ImGuiSliderFlags_AlwaysClamp);
    if (edited) {
        if (!std::isfinite(*v)) *v = def_val;
        *v = std::clamp(*v, vmin, vmax);
        live_edited = true;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        save_requested = true;
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        *v = def_val;
        save_requested = true;
        live_edited    = true;
        edited         = true;
    }
    if (tooltip && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tooltip);
    }
    ImGui::Spacing();
    return edited;
}

bool draw_switch_row(const char* id, const char* title, const char* desc, bool* v, bool& changed, const char* tooltip = nullptr) {
    const float w = ImGui::GetContentRegionAvail().x;
    const float h = 42.0f;
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + w, p0.y + h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    bool toggled = ImGui::InvisibleButton(id, ImVec2(w, h));
    if (toggled) {
        *v = !(*v);
        changed = true;
    }
    const bool hovered = ImGui::IsItemHovered();
    if (tooltip && hovered) {
        ImGui::SetTooltip("%s", tooltip);
    }

    dl->AddRectFilled(p0, p1, col_u32(hovered ? kBgControl : kBgBase, hovered ? 0.65f : 0.45f), 6.0f);
    dl->AddRect(p0, p1, col_u32(*v ? kAccentDim : kBorderSubtle, *v ? 0.50f : 0.65f), 6.0f, 0, 1.0f);

    dl->PushClipRect(ImVec2(p0.x + 8.0f, p0.y + 2.0f), ImVec2(p1.x - 56.0f, p1.y - 2.0f), true);
    dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 6.0f), col_u32(*v ? kTextPrimary : kTextSecondary), title);
    dl->AddText(ImVec2(p0.x + 10.0f, p0.y + 22.0f), col_u32(kTextMuted), desc);
    dl->PopClipRect();

    const float sw_w = 38.0f;
    const float sw_h = 20.0f;
    const float radius = sw_h * 0.5f;
    ImVec2 sp0(p1.x - sw_w - 10.0f, p0.y + (h - sw_h) * 0.5f);
    ImVec2 sp1(sp0.x + sw_w, sp0.y + sw_h);
    ImVec4 track_col = *v
        ? (hovered ? kAccentBright : kAccent)
        : (hovered ? kBgControlHov : kBgControl);
    dl->AddRectFilled(sp0, sp1, col_u32(track_col), radius);
    dl->AddRect(sp0, sp1, col_u32(*v ? kAccentBright : kBorderSubtle, *v ? 0.65f : 0.90f), radius, 0, 1.0f);
    const float thumb_x = *v ? (sp1.x - radius) : (sp0.x + radius);
    dl->AddCircleFilled(ImVec2(thumb_x, sp0.y + radius), radius - 3.0f,
                        *v ? IM_COL32(255, 255, 255, 255) : col_u32(kTextSecondary), 20);
    return toggled;
}

bool draw_pill_btn(const char* label, bool selected, const ImVec2& size, bool solid_active = false) {
    ScopedStyle st;
    if (selected) {
        if (solid_active) {
            st.push_col(ImGuiCol_Button,        kAccent);
            st.push_col(ImGuiCol_ButtonHovered, kAccentBright);
            st.push_col(ImGuiCol_ButtonActive,  kAccentDim);
            st.push_col(ImGuiCol_Border,        kAccentBright);
            st.push_col(ImGuiCol_Text,          ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        } else {
            st.push_col(ImGuiCol_Button,        ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.22f));
            st.push_col(ImGuiCol_ButtonHovered, ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.36f));
            st.push_col(ImGuiCol_ButtonActive,  ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.48f));
            st.push_col(ImGuiCol_Border,        kAccent);
            st.push_col(ImGuiCol_Text,          kAccentBright);
        }
    } else {
        st.push_col(ImGuiCol_Button,        kBgControl);
        st.push_col(ImGuiCol_ButtonHovered, kBgControlHov);
        st.push_col(ImGuiCol_ButtonActive,  kBgControlAct);
        st.push_col(ImGuiCol_Border,        kBorderSubtle);
        st.push_col(ImGuiCol_Text,          kTextSecondary);
    }
    return ImGui::Button(label, size);
}

void draw_keycap(const char* key_txt, const char* desc_txt) {
    ImVec2 ksz = ImGui::CalcTextSize(key_txt);
    ImVec2 p0  = ImGui::GetCursorScreenPos();
    ImVec2 p1(p0.x + ksz.x + 10.0f, p0.y + ksz.y + 4.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p0, p1, col_u32(kBgControl), 4.0f);
    dl->AddRect(p0, p1, col_u32(kBorderSubtle), 4.0f, 0, 1.0f);
    dl->AddText(ImVec2(p0.x + 5.0f, p0.y + 2.0f), col_u32(kAccentBright), key_txt);
    ImGui::Dummy(ImVec2(ksz.x + 10.0f, ksz.y + 4.0f));
    ImGui::SameLine(0.0f, 5.0f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kTextMuted, "%s", desc_txt);
}

} // namespace

void draw_ui_overlay(reshade::api::effect_runtime* runtime) {
    if (!runtime || !device_gate::is_game_swapchain(runtime))
        return;

    static ImGuiID sized_windows[4] = {};
    static uint32_t sized_count = 0;
    if (!ImGui::IsWindowDocked()) {
        ImGui::SetWindowSize(ImVec2(560.0f, 600.0f), ImGuiCond_FirstUseEver);
        const ImGuiID wid = ImGui::GetID("##mj_studio_root");
        bool already_sized = false;
        for (uint32_t i = 0; i < sized_count; ++i) {
            if (sized_windows[i] == wid) { already_sized = true; break; }
        }
        if (!already_sized) {
            if (sized_count < 4u) sized_windows[sized_count++] = wid;
            ImVec2 ws = ImGui::GetWindowSize();
            if (ws.x < 520.0f || ws.y < 540.0f) {
                ImGui::SetWindowSize(ImVec2(std::max(ws.x, 560.0f), std::max(ws.y, 600.0f)), ImGuiCond_Always);
            }
        }
    }

    Config& cfg = config_get();
    const bool ru = (cfg.ui_language == 0);
    EngineStatus st = UpscalerEngine::instance().get_status();
    bool changed       = false;
    bool slider_edited = false;
    static int active_tab = 0;
    static AAMode remembered_mode = AAMode::DLSS;
    if (cfg.mode != AAMode::Off) remembered_mode = cfg.mode;

    ScopedStyle theme;
    theme.push_var(ImGuiStyleVar_FrameRounding,   5.0f);
    theme.push_var(ImGuiStyleVar_ChildRounding,   7.0f);
    theme.push_var(ImGuiStyleVar_GrabRounding,    4.0f);
    theme.push_var(ImGuiStyleVar_FrameBorderSize, 1.0f);
    theme.push_var(ImGuiStyleVar_ChildBorderSize, 1.0f);
    theme.push_var(ImGuiStyleVar_WindowPadding,   ImVec2(12.0f, 10.0f));
    theme.push_var(ImGuiStyleVar_ItemSpacing,     ImVec2(8.0f, 6.0f));

    theme.push_col(ImGuiCol_Text,             kTextPrimary);
    theme.push_col(ImGuiCol_ChildBg,          kBgCard);
    theme.push_col(ImGuiCol_Border,           kBorderSubtle);
    theme.push_col(ImGuiCol_FrameBg,          kBgControl);
    theme.push_col(ImGuiCol_FrameBgHovered,   kBgControlHov);
    theme.push_col(ImGuiCol_FrameBgActive,    kBgControlAct);
    theme.push_col(ImGuiCol_CheckMark,        kAccent);
    theme.push_col(ImGuiCol_SliderGrab,       kAccent);
    theme.push_col(ImGuiCol_SliderGrabActive, kAccentBright);
    theme.push_col(ImGuiCol_Button,           kBgControl);
    theme.push_col(ImGuiCol_ButtonHovered,    kBgControlHov);
    theme.push_col(ImGuiCol_ButtonActive,     kBgControlAct);
    theme.push_col(ImGuiCol_Header,           ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.24f));
    theme.push_col(ImGuiCol_HeaderHovered,    ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.38f));
    theme.push_col(ImGuiCol_HeaderActive,     ImVec4(kAccent.x, kAccent.y, kAccent.z, 0.52f));
    theme.push_col(ImGuiCol_Separator,        kBorderSubtle);

    // =========================================================================
    // 1. HERO HEADER BAR: Wordmark + Status Chip + RU/EN + Master Switch
    // =========================================================================
    {
        const char* status_txt = tr(ru, "ВЫКЛ", "OFF");
        ImVec4      status_col = kTextMuted;
        if (!st.device_ready) {
            status_txt = tr(ru, "ОЖИДАНИЕ", "WAITING");
            status_col = kAmber;
        } else if (st.msaa_detected) {
            status_txt = "MSAA ON";
            status_col = kCoral;
        } else if (cfg.mode == AAMode::Off) {
            status_txt = tr(ru, "ПАУЗА", "PAUSED");
            status_col = kTextSecondary;
        } else if (!st.camera_ok) {
            status_txt = tr(ru, "ГОТОВ", "STANDBY");
            status_col = kAmber;
        } else if (st.resolves_total == 0) {
            if (st.camera_captures > 65) {
                status_txt = tr(ru, "НЕТ POST-FX", "NO POST-FX");
                status_col = kCoral;
            } else {
                status_txt = tr(ru, "ГОТОВ", "STANDBY");
                status_col = kAmber;
            }
        } else if (st.fallback_to_taa) {
            status_txt = "FALLBACK";
            status_col = kAmber;
        } else {
            status_txt = tr(ru, "АКТИВЕН", "ACTIVE");
            status_col = kEmerald;
        }

        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(kAccentBright, "MAJESTIC");
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::TextColored(kTextPrimary, "UPSCALER");
        ImGui::SameLine(0.0f, 6.0f);
#ifdef MAJESTIC_DEV_CAPTURE
        ImGui::TextColored(kAmber, "v2.1.0-dev");
#else
        ImGui::TextColored(kTextMuted, "v2.1.0");
#endif
        ImGui::SameLine(0.0f, 8.0f);
        draw_status_chip(status_txt, status_col);

        const float right_w = 56.0f + 10.0f + 42.0f;
        ImGui::SameLine();
        float avail = ImGui::GetContentRegionAvail().x;
        if (avail > right_w) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - right_w);
        }
        if (draw_pill_btn("RU", ru, ImVec2(26.0f, 20.0f))) {
            if (!ru) { cfg.ui_language = 0; changed = true; }
        }
        ImGui::SameLine(0.0f, 3.0f);
        if (draw_pill_btn("EN", !ru, ImVec2(26.0f, 20.0f))) {
            if (ru) { cfg.ui_language = 1; changed = true; }
        }
        ImGui::SameLine(0.0f, 10.0f);
        bool power_on = (cfg.mode != AAMode::Off);
        if (draw_toggle_switch("##mj_master_sw", &power_on, 42.0f, 20.0f)) {
            cfg.mode = power_on ? ((remembered_mode != AAMode::Off) ? remembered_mode : AAMode::DLSS) : AAMode::Off;
            changed = true;
            UpscalerEngine::instance().push_toast(
                power_on ? (std::string("Majestic Upscaler: ") + mode_short_name(cfg.mode, ru) + (ru ? " ВКЛ" : " ON"))
                         : tr(ru, "Majestic Upscaler: ВЫКЛ", "Majestic Upscaler: OFF"));
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tr(ru, "Включить / выключить апскейлер (F9)", "Enable / disable upscaler (F9)"));
        }
    }

    // Crimson accent gradient hairline
    {
        ImVec2 p0 = ImGui::GetCursorScreenPos();
        float w = ImGui::GetContentRegionAvail().x;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilledMultiColor(
            p0, ImVec2(p0.x + w, p0.y + 2.0f),
            col_u32(kAccent, 0.95f), col_u32(kAccentBright, 0.25f),
            col_u32(kAccentBright, 0.25f), col_u32(kAccent, 0.95f));
        ImGui::Dummy(ImVec2(0.0f, 6.0f));
    }

    float live_scale = (st.display_w > 0 && st.render_w > 0)
        ? (static_cast<float>(st.render_w) / static_cast<float>(st.display_w))
        : cfg.detected_frame_scaling;
    bool is_upscaling = (live_scale < 0.995f);

    // =========================================================================
    // 2. LIVE TELEMETRY STRIP (4 KPI Tiles + Filled Crimson Frametime Graph)
    // =========================================================================
    if (!st.device_ready) {
        if (ImGui::BeginChild("##mj_wait", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
            ImGui::TextColored(kAmber, "%s", tr(ru, "Ожидание игрового устройства GTA V (D3D11 / grcWindow)...",
                                                    "Waiting for GTA V D3D11 device (grcWindow)..."));
        }
        ImGui::EndChild();
    } else if (st.msaa_detected) {
        if (ImGui::BeginChild("##mj_msaa", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
            ImGui::TextColored(kCoral, "%s", tr(ru, "Обнаружен MSAA — апскейлер на паузе",
                                                    "MSAA Detected — Upscaler Paused"));
            ImGui::TextColored(kTextSecondary, "%s", tr(ru, "Отключите MSAA в настройках графики GTA V для работы DLSS / FSR 3.1 / TAA.",
                                                            "Turn MSAA Off in GTA V Graphics settings to activate DLSS / FSR 3.1 / TAA."));
        }
        ImGui::EndChild();
    } else {
        const float gap = 6.0f;
        const float tile_w = std::max(80.0f, (ImGui::GetContentRegionAvail().x - gap * 3.0f) / 4.0f);

        char v_fps[32], s_fps[32];
        std::snprintf(v_fps, sizeof(v_fps), "%.0f FPS", st.fps);
        std::snprintf(s_fps, sizeof(s_fps), "%.1f ms", st.frame_time_ms);
        draw_metric_tile(tr(ru, "КАДРЫ", "FRAME"), v_fps, s_fps, kTextPrimary, tile_w);

        ImGui::SameLine(0.0f, gap);
        char v_gpu[32], s_gpu[32];
        ImVec4 gcol = kTextMuted;
        if (cfg.mode != AAMode::Off && st.camera_ok) {
            std::snprintf(v_gpu, sizeof(v_gpu), "%.2f ms", st.upscaler_gpu_ms);
            std::snprintf(s_gpu, sizeof(s_gpu), "%s  %u/%u",
                          active_backend_short(st.active_backend, is_upscaling, ru),
                          st.jitter_phase, st.jitter_phase_count);
            gcol = st.fallback_to_taa ? kAmber : kAccentBright;
        } else {
            std::snprintf(v_gpu, sizeof(v_gpu), "-- ms");
            std::snprintf(s_gpu, sizeof(s_gpu), "%s", cfg.mode == AAMode::Off ? tr(ru, "пауза", "paused") : tr(ru, "ожидание", "standby"));
        }
        draw_metric_tile("UPSCALER", v_gpu, s_gpu, gcol, tile_w);

        ImGui::SameLine(0.0f, gap);
        char v_res[32], s_res[32];
        const uint32_t rw = st.render_w ? st.render_w : st.display_w;
        const uint32_t rh = st.render_h ? st.render_h : st.display_h;
        std::snprintf(v_res, sizeof(v_res), "%ux%u", rw, rh);
        if (st.display_w > 0 && st.render_w > 0 && (st.render_w != st.display_w || st.render_h != st.display_h)) {
            std::snprintf(s_res, sizeof(s_res), "-> %ux%u %s", st.display_w, st.display_h, quality_label(live_scale, ru));
        } else {
            std::snprintf(s_res, sizeof(s_res), "%s", quality_label(1.0f, ru));
        }
        draw_metric_tile(tr(ru, "РЕНДЕР", "RENDER"), v_res, s_res, kTextPrimary, tile_w);

        ImGui::SameLine(0.0f, gap);
        char v_vram[32], s_vram[32];
        ImVec4 vcol = kEmerald;
        if (st.vram_budget_mb > 0) {
            const float pct = static_cast<float>(st.vram_used_mb) / static_cast<float>(st.vram_budget_mb);
            if (pct >= 0.95f || st.vram_shared_mb >= 512)      vcol = kCoral;
            else if (pct >= 0.85f || st.vram_shared_mb >= 128) vcol = kAmber;
            std::snprintf(v_vram, sizeof(v_vram), "%.1f / %.1f GB",
                          st.vram_used_mb / 1024.0f, st.vram_budget_mb / 1024.0f);
            std::snprintf(s_vram, sizeof(s_vram), "3D MV: %u", st.moving_objects);
        } else {
            std::snprintf(v_vram, sizeof(v_vram), "%u MV", st.moving_objects);
            std::snprintf(s_vram, sizeof(s_vram), "LOD %+.2f", st.applied_lod_bias);
            vcol = kAccentBright;
        }
        draw_metric_tile("VRAM / MV", v_vram, s_vram, vcol, tile_w);

        draw_frametime_graph(st.frametime_history, st.frametime_head, 24.0f);
    }

    ImGui::Spacing();

    // =========================================================================
    // 3. BACKEND SELECTOR BAR (DLSS | FSR 3.1 | Built-in TAA)
    // =========================================================================
    {
        constexpr AAMode kModes[3] = { AAMode::DLSS, AAMode::FSR3, AAMode::TAA };
        const char* kLabels[3] = {
            "NVIDIA DLSS",
            "AMD FSR 3.1",
            tr(ru, "Встроенный TAA", "Built-in TAA"),
        };
        const float gap = 6.0f;
        const float bw = std::max(90.0f, (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
        for (int i = 0; i < 3; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, gap);
            const bool active = (cfg.mode == kModes[i]);
            if (draw_pill_btn(kLabels[i], active, ImVec2(bw, 28.0f), true)) {
                if (cfg.mode != kModes[i]) {
                    cfg.mode = kModes[i];
                    remembered_mode = kModes[i];
                    changed = true;
                }
            }
        }
    }

    ImGui::Spacing();

    // =========================================================================
    // 4. QUICK PROFILE CARDS (4 Presets with Live Active Highlight)
    // =========================================================================
    {
        const int matched = config_matching_profile(cfg);
        const char* p_titles[4] = {
            tr(ru, "Кино",      "Quality"),
            tr(ru, "Баланс",    "Balanced"),
            tr(ru, "Ночь",      "Night & Rain"),
            tr(ru, "Макс FPS",  "Max FPS"),
        };
        const char* p_tags[4] = {
            tr(ru, "макс. кач.", "max quality"),
            tr(ru, "чёткость",   "crisp"),
            tr(ru, "дождь",      "anti-ghost"),
            tr(ru, "быстрый",    "fast"),
        };
        const char* p_tips[4] = {
            tr(ru, "Максимум качества: DLSS Preset K, резкость 0.15, все защиты ВКЛ",
                   "Maximum quality: DLSS Preset K, sharpness 0.15, all protections ON"),
            tr(ru, "Чёткий баланс: резкость 0.22 + LOD -0.25 (отлично с Frame Scaling 0.833)",
                   "Crisp balance: sharpness 0.22 + LOD -0.25 (great with Frame Scaling 0.833)"),
            tr(ru, "Минимум ряби и шлейфов ночью и в дождь: мягкая резкость 0.10 + усиленная стабильность",
                   "Minimum night/rain shimmer & ghosting: gentle sharpness 0.10 + high stability"),
            tr(ru, "Максимум FPS на ноутбуках: быстрый DLSS Preset E (CNN), без RCAS и Авто MV",
                   "Maximum FPS on laptops: fast DLSS Preset E (CNN), skips RCAS and Vehicle MV"),
        };

        const float gap = 6.0f;
        const float cw = std::max(70.0f, (ImGui::GetContentRegionAvail().x - gap * 3.0f) / 4.0f);
        for (int i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, gap);
            char pid[24];
            std::snprintf(pid, sizeof(pid), "##mj_prof_%d", i);
            if (draw_preset_card(pid, p_titles[i], p_tags[i], cfg.mode != AAMode::Off && matched == i, cw)) {
                config_apply_profile(static_cast<QuickProfile>(i),
                                     st.fallback_to_taa,
                                     !st.dlss_init_failed,
                                     !st.fsr_init_failed);
                UpscalerEngine::instance().push_toast(
                    std::string(tr(ru, "Профиль: ", "Profile: ")) + p_titles[i]);
                changed = false;
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", p_tips[i]);
            }
        }
    }

    ImGui::Spacing();

    // =========================================================================
    // 5. 3-TAB STUDIO WORKSPACE (Tuning | Protection | Tools)
    // =========================================================================
    const char* tab_labels[3] = {
        tr(ru, "Настройка",   "Tuning"),
        tr(ru, "Защита",      "Protection"),
        tr(ru, "Инструменты", "Tools"),
    };
    draw_tab_strip(tab_labels, 3, active_tab);

    if (ImGui::BeginChild("##mj_workspace", ImVec2(0.0f, 0.0f),
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY)) {
        const char* lod_lbl = cfg.live_lod_bias
            ? tr(ru, "Texture LOD Bias (live)", "Texture LOD Bias (live)")
            : tr(ru, "Texture LOD Bias (перезапуск)", "Texture LOD Bias (restart)");

        if (active_tab == 0) {
            // --- TAB 0: BACKEND TUNING ---
            if (cfg.mode == AAMode::Off) {
                ImGui::TextColored(kTextSecondary, "%s",
                    tr(ru, "Апскейлер на паузе. Выберите DLSS, FSR 3.1 или TAA выше (или нажмите F9).",
                           "Upscaler is paused. Select DLSS, FSR 3.1, or Built-in TAA above (or press F9)."));
            } else if (cfg.mode == AAMode::DLSS) {
                ImGui::TextColored(kTextSecondary, "%s", tr(ru, "ПРЕСЕТ МОДЕЛИ DLSS", "DLSS RENDER PRESET"));
                const char* p_names[6] = { "Default", "E (CNN)", "J", "K", "L", "M" };
                constexpr DlssPreset p_vals[6] = {
                    DlssPreset::Default, DlssPreset::E, DlssPreset::J,
                    DlssPreset::K, DlssPreset::L, DlssPreset::M
                };
                const float gap = 4.0f;
                const float total = ImGui::GetContentRegionAvail().x;
                const float wide_w = std::max(64.0f, total * 0.21f);
                const float ltr_w  = std::max(36.0f, (total - wide_w * 2.0f - gap * 5.0f) / 4.0f);
                for (int i = 0; i < 6; ++i) {
                    if (i > 0) ImGui::SameLine(0.0f, gap);
                    const bool sel = (cfg.dlss_preset == p_vals[i]);
                    const float bw = (i < 2) ? wide_w : ltr_w;
                    if (draw_pill_btn(p_names[i], sel, ImVec2(bw, 24.0f))) {
                        if (!sel) { cfg.dlss_preset = p_vals[i]; changed = true; }
                    }
                    if (p_vals[i] == DlssPreset::E && ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s", tr(ru, "Пресет E (CNN) — почти вдвое легче на GPU ноутбуков (выше FPS)",
                                                       "Preset E (CNN) — much lighter GPU cost on laptops (higher FPS)"));
                    } else if (p_vals[i] == DlssPreset::K && ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s", tr(ru, "Пресет K (Transformer) — максимальная чёткость и стабильность краёв",
                                                       "Preset K (Transformer) — highest edge clarity and temporal stability"));
                    }
                }
                ImGui::Spacing();

                draw_studio_slider("##sl_dlss_sharp",
                    tr(ru, "Резкость DLSS (HDR RCAS)", "DLSS Sharpness (HDR RCAS)"),
                    tr(ru, "Контрастно-адаптивная резкость без тёмных ореолов. 0.00 отключает проход.\nДвойной клик — сброс (0.15).",
                           "Perceptual HDR contrast-adaptive sharpening. 0.00 skips the pass.\nDouble-click to reset (0.15)."),
                    &cfg.dlss_sharpness, 0.00f, 1.00f, 0.15f, "%.2f", changed, slider_edited);

                draw_studio_slider("##sl_dlss_lod", lod_lbl,
                    tr(ru, "Сдвиг детализации текстур. 0.00 для DLAA, -0.25 .. -0.50 для Frame Scaling < 1.0.",
                           "Texture mipmap detail bias. 0.00 for DLAA, -0.25 to -0.50 for Frame Scaling < 1.0."),
                    &cfg.dlss_lod_bias, -3.00f, 0.50f, 0.00f, "%+.2f", changed, slider_edited);

                draw_switch_row("##sw_dlss_exp",
                    tr(ru, "Умная экспозиция GTA V (AdaptiveExp)",
                           "Smart GTA V Exposure (AdaptiveExp)"),
                    tr(ru, "Вкл = чистая ночь без шлейфов и яркие LED-диски",
                           "On = zero-ghost night + bright static & spinning LEDs"),
                    &cfg.dlss_game_exposure, changed,
                    tr(ru, "Рекомендуется ВКЛ (AdaptiveExp).\nДнём и в сумерках использует экспозицию GTA V (1:1 яркость), а глубокой ночью плавно поднимает порог до 16x — убирает шлейфы на 340+ км/ч без затухания LED-дисков.\nВыкл = стандартный NVIDIA AutoExposure.",
                           "Recommended ON (AdaptiveExp).\nUses native GTA V exposure in day/dusk and raises deep-night exposure up to a bounded 16x ceiling — zero 340+ km/h bumper ghosting without AutoExposure LED erasure.\nOff = standard NVIDIA AutoExposure."));

                ImGui::Spacing();
                ImGui::TextColored(kTextMuted, "%s: %s", tr(ru, "Статус", "Status"),
                                   format_backend_status(st, st.dlss_status, ru));

            } else if (cfg.mode == AAMode::FSR3) {
                draw_studio_slider("##sl_fsr_stab",
                    tr(ru, "Стабильность ярких пикселей", "Bright Pixel Stability"),
                    tr(ru, "Снижает мерцание тонких бликов, хрома и мокрого асфальта в FSR 3.1.",
                           "Reduces shimmer on bright speculars, chrome, and wet asphalt in FSR 3.1."),
                    &cfg.fsr_stability, 0.00f, 1.00f, 0.05f, "%.2f", changed, slider_edited);

                draw_studio_slider("##sl_fsr_react",
                    tr(ru, "Реакция на освещение и эффекты", "Lighting & Effect Reactiveness"),
                    tr(ru, "Сила отклика на реактивную маску (фары, дождь, неон, стёкла).",
                           "Sensitivity to the reactive mask (headlights, rain, neon, glass)."),
                    &cfg.fsr_reactiveness, 0.00f, 1.00f, 1.00f, "%.2f", changed, slider_edited);

                draw_studio_slider("##sl_fsr_sharp",
                    tr(ru, "Встроенная резкость FSR (RCAS)", "Built-in FSR Sharpness (RCAS)"), nullptr,
                    &cfg.fsr_sharpness, 0.00f, 1.00f, 0.15f, "%.2f", changed, slider_edited);

                draw_studio_slider("##sl_fsr_lod", lod_lbl, nullptr,
                    &cfg.fsr_lod_bias, -3.00f, 0.50f, 0.00f, "%+.2f", changed, slider_edited);

                ImGui::TextColored(kTextMuted, "%s: %s", tr(ru, "Статус", "Status"),
                                   format_backend_status(st, st.fsr_status, ru));

            } else if (cfg.mode == AAMode::TAA) {
                draw_studio_slider("##sl_taa_str",
                    tr(ru, "Сила сглаживания (Temporal Stability)", "Temporal Stability"), nullptr,
                    &cfg.taa_strength, 0.50f, 0.97f, 0.90f, "%.2f", changed, slider_edited);

                draw_studio_slider("##sl_taa_ghost",
                    tr(ru, "Подавление шлейфов (Anti-Ghosting)", "Anti-Ghosting Strictness"),
                    tr(ru, "Жёсткость YCoCg-отсечения и чувствительность геометрической деокклюзии глубины.",
                           "YCoCg variance clipping tightness and geometric depth disocclusion sensitivity."),
                    &cfg.taa_anti_ghost, 0.00f, 1.00f, 0.50f, "%.2f", changed, slider_edited);

                draw_studio_slider("##sl_taa_flick",
                    tr(ru, "Подавление мерцания (Anti-Flicker)", "Anti-Flicker Stabilization"),
                    tr(ru, "Успокаивает заборы, провода и мокрый асфальт (автоматически отключается при деокклюзии).",
                           "Calms fences, wires, and wet asphalt (automatically bypassed during disocclusion)."),
                    &cfg.taa_anti_flicker, 0.00f, 1.00f, 0.45f, "%.2f", changed, slider_edited);

                draw_studio_slider("##sl_taa_sharp",
                    tr(ru, "Резкость TAA (HDR RCAS)", "TAA Sharpness (HDR RCAS)"), nullptr,
                    &cfg.taa_sharpness, 0.00f, 1.00f, 0.25f, "%.2f", changed, slider_edited);

                draw_studio_slider("##sl_taa_lod", lod_lbl, nullptr,
                    &cfg.taa_mip_bias, -3.00f, 0.50f, -0.25f, "%+.2f", changed, slider_edited);
            }

        } else if (active_tab == 1) {
            // --- TAB 1: PROTECTION & QUALITY ---
            draw_switch_row("##sw_hdr_led",
                tr(ru, "Защита яркости LED / HDR (DLSS)", "HDR LED Brightness Guard (DLSS)"),
                tr(ru, "1:1 яркость стоячих и крутящихся LED-дисков ночью (авто-выкл днём)",
                       "1:1 static & spinning LED wheel brightness at night (auto-off in daylight)"),
                &cfg.hdr_led_guard, changed,
                tr(ru, "Восстанавливает локальную HDR-энергию тонких LED-спиц и неона ночью после DLSS.\nДнём автоматически отключается по яркости сцены — 0% вибрации текстур и 0% ночных шлейфов.",
                       "Restores local HDR energy of thin LED wheel spokes and neon at night after DLSS.\nAutomatically turns off in daylight by scene luminance — 0% texture shimmer and 0% night ghosting."));

            draw_switch_row("##sw_veh",
                tr(ru, "3D Motion Vectors (машины и пешеходы)", "Vehicle & Ped 3D Motion Vectors"),
                tr(ru, "Точные 3D-векторы авто до 450+ км/ч — без шлейфов кузова",
                       "Rigid-body 3D object velocities up to 450+ km/h"),
                &cfg.vehicle_mv, changed);

            draw_switch_row("##sw_glass",
                tr(ru, "Глубина за стёклами (Pre-Alpha Depth)", "Pre-Alpha Glass Depth"),
                tr(ru, "Глубина до прозрачных стёкол — чёткий салон и дорога",
                       "Opaque depth before windows keeps interiors & roads sharp"),
                &cfg.glass_depth, changed);

            draw_switch_row("##sw_react",
                tr(ru, "Реактивная маска (дождь / фары / неон)", "Reactive Mask (Rain / Headlights / Neon)"),
                tr(ru, "Для FSR 3.1 и TAA (в DLSS не тратит дополнительную VRAM)",
                       "Used by FSR 3.1 & TAA (zero extra VRAM cost on DLSS)"),
                &cfg.reactive_mask, changed);

            draw_switch_row("##sw_disocc",
                tr(ru, "Геометрическая деокклюзия глубины (TAA)", "Geometric Depth Disocclusion (TAA)"),
                tr(ru, "Сравнение глубины с прошлым кадром для чистого TAA",
                       "Previous-frame depth bracket for instant TAA ghost rejection"),
                &cfg.depth_disocclusion, changed);

            draw_switch_row("##sw_lod",
                tr(ru, "Живой Texture LOD Bias", "Live Texture LOD Bias"),
                tr(ru, "Применяет сдвиг детализации текстур на лету без перезапуска",
                       "Applies anisotropic mipmap bias live without game restart"),
                &cfg.live_lod_bias, changed);

        } else {
            // --- TAB 2: TOOLS, DIAGNOSTICS & DEV CAPTURE ---
            ImGui::TextColored(kTextSecondary, "%s", tr(ru, "ИНСПЕКТОР БУФЕРОВ (ОТЛАДКА)", "BUFFER INSPECTOR (DEBUG)"));
            {
                const char* dbg_names[6] = {
                    tr(ru, "Выкл",     "Off"),
                    tr(ru, "Векторы",  "Motion"),
                    tr(ru, "Деоккл.",  "Disocc"),
                    tr(ru, "Реактив.", "Reactive"),
                    tr(ru, "История",  "History"),
                    tr(ru, "Jitter",   "Jitter"),
                };
                const float gap = 4.0f;
                const float bw = std::max(50.0f, (ImGui::GetContentRegionAvail().x - gap * 5.0f) / 6.0f);
                for (int i = 0; i < 6; ++i) {
                    if (i > 0) ImGui::SameLine(0.0f, gap);
                    bool sel = (static_cast<int>(cfg.debug_view) == i);
                    if (draw_pill_btn(dbg_names[i], sel, ImVec2(bw, 24.0f))) {
                        cfg.debug_view = static_cast<TaaDebugView>(i);
                    }
                }
                if (cfg.mode == AAMode::Off && cfg.debug_view != TaaDebugView::Off) {
                    ImGui::TextColored(kAmber, "%s", tr(ru, "Включите DLSS / FSR 3.1 / TAA для просмотра буферов.",
                                                            "Enable DLSS / FSR 3.1 / TAA to inspect live buffers."));
                }
            }

#ifdef MAJESTIC_DEV_CAPTURE
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            {
                const char* cap_lbl = st.capture_active
                    ? tr(ru, "Идёт запись 4 сырых кадров...", "Capturing 4 raw frames...")
                    : tr(ru, "Снять 4 сырых кадра для лаборатории (F11)", "Capture 4 Raw Frames for Visual Lab (F11)");
                if (draw_pill_btn(cap_lbl, true, ImVec2(ImGui::GetContentRegionAvail().x, 28.0f), true) &&
                    !st.capture_active && cfg.mode != AAMode::Off) {
                    UpscalerEngine::instance().request_dev_capture();
                }
                if (!st.last_capture_dir.empty()) {
                    ImGui::TextColored(kEmerald, "%s: %s", tr(ru, "Последний дамп", "Last capture"), st.last_capture_dir.c_str());
                } else {
                    ImGui::TextColored(kTextMuted, "%s", tr(ru, "Сохраняет HDR Input + Output + Depth + MV + Exposure в папку majestic_captures",
                                                                "Dumps HDR Input + Output + Depth + MV + Exposure to majestic_captures"));
                }
            }
#endif

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            changed |= ImGui::Checkbox(tr(ru, "Горячая клавиша F9 (Вкл / Выкл)",
                                              "Hotkey F9 (Toggle On / Off)"), &cfg.hotkeys_enabled);
            changed |= ImGui::Checkbox(tr(ru, "Компактный HUD сверху экрана",
                                              "Compact Top Performance HUD"), &cfg.mini_hud);
            if (cfg.mini_hud) {
                ImGui::SameLine();
                changed |= ImGui::Checkbox(tr(ru, "Только при нехватке VRAM", "Only on VRAM warning"),
                                           &cfg.mini_hud_only_warn);
            }

            ImGui::Spacing();
            ImGui::TextColored(kTextMuted, "%s: %llu  |  3D MV: %u  |  CB: %u  |  LOD: %+.2f (%u)",
                               tr(ru, "Кадров", "Resolves"),
                               static_cast<unsigned long long>(st.resolves_total),
                               st.moving_objects,
                               st.secondary_cbs,
                               st.applied_lod_bias,
                               st.biased_samplers);

            ImGui::Spacing();
            if (ImGui::CollapsingHeader(tr(ru, "Гайд по настройке", "Quick Setup Guide"))) {
                ImGui::PushStyleColor(ImGuiCol_Text, kTextSecondary);
                ImGui::TextWrapped("%s", tr(ru,
                    "1. В настройках графики GTA V выключите FXAA, MSAA и TXAA.\n"
                    "2. Frame Scaling 1.000 = нативное сглаживание (DLAA / FSR Native AA / TAA). 0.833 (5/6) или 0.750 (3/4) = апскейл с приростом FPS.\n"
                    "3. RTX GPU: DLSS Пресет K (чёткость) или Пресет E (выше FPS на ноутбуках). AMD/GTX: FSR 3.1 или встроенный TAA.\n"
                    "4. Держите включёнными 3D Motion Vectors и Glass Depth для чистой картинки без шлейфов.",
                    "1. Disable in-game FXAA, MSAA, and TXAA in GTA V Graphics settings.\n"
                    "2. Frame Scaling 1.000 = Native AA / DLAA. 0.833 (5/6) or 0.750 (3/4) = Upscaling for higher FPS.\n"
                    "3. RTX GPUs: DLSS Preset K (clarity) or Preset E (higher laptop FPS). AMD/GTX: FSR 3.1 or built-in TAA.\n"
                    "4. Keep Vehicle 3D Motion Vectors and Glass Depth enabled for ghost-free driving."));
                ImGui::PopStyleColor();
            }
        }
    }
    ImGui::EndChild();

    ImGui::Spacing();

    // =========================================================================
    // 6. ACTION FOOTER: Keycap Hints + Reset Button
    // =========================================================================
    {
        draw_keycap("F9", tr(ru, "Вкл/Выкл", "Toggle"));
#ifdef MAJESTIC_DEV_CAPTURE
        ImGui::SameLine(0.0f, 10.0f);
        draw_keycap("F11", tr(ru, "Дамп", "Dump"));
#endif

        const char* reset_lbl = tr(ru, "Сбросить", "Reset");
        const float btn_w = 96.0f;
        ImGui::SameLine();
        float rem = ImGui::GetContentRegionAvail().x;
        if (rem > btn_w) {
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + rem - btn_w);
        }
        if (draw_pill_btn(reset_lbl, false, ImVec2(btn_w, 22.0f))) {
            config_reset_defaults();
            UpscalerEngine::instance().push_toast(tr(ru, "Настройки сброшены", "Settings reset"));
            changed = false;
        }
    }

    if (changed) {
        config_save();
    } else if (slider_edited) {
        config_sync_atomics();
    }
}

void draw_hud_overlay(reshade::api::effect_runtime* runtime) {
    if (!runtime || !device_gate::is_game_swapchain(runtime))
        return;
    const Config& cfg = config_get();
    EngineStatus st = UpscalerEngine::instance().get_status();
    if (!st.device_ready)
        return;

    const ImGuiIO& io = ImGui::GetIO();
    const float sw = (io.DisplaySize.x > 100.0f) ? io.DisplaySize.x : static_cast<float>(st.display_w);
    const float sh = (io.DisplaySize.y > 100.0f) ? io.DisplaySize.y : static_cast<float>(st.display_h);
    if (sw < 100.0f || sh < 100.0f) return;

    constexpr ImGuiWindowFlags kHudFlags =
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoMove;

    ScopedStyle hud_style;
    hud_style.push_var(ImGuiStyleVar_WindowRounding, 6.0f);
    hud_style.push_var(ImGuiStyleVar_WindowBorderSize, 1.0f);
    hud_style.push_var(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 5.0f));
    hud_style.push_col(ImGuiCol_WindowBg, kBgBase);
    hud_style.push_col(ImGuiCol_Border, kAccentDim);

    bool mini_hud_shown = false;
    if (cfg.mini_hud) {
        const bool has_vram = (st.vram_budget_mb > 0);
        const float pct = has_vram
            ? (static_cast<float>(st.vram_used_mb) / static_cast<float>(st.vram_budget_mb))
            : 0.0f;
        const bool warn = has_vram && (pct >= 0.85f || st.vram_shared_mb >= 128);
        if (!cfg.mini_hud_only_warn || warn) {
            mini_hud_shown = true;
            ImVec4 vcol = (pct >= 0.95f || st.vram_shared_mb >= 512) ? kCoral
                        : (warn ? kAmber : kEmerald);
            ImGui::SetNextWindowPos(ImVec2(sw * 0.5f, 10.0f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
            ImGui::SetNextWindowBgAlpha(0.86f);
            if (ImGui::Begin("##mj_mini_hud", nullptr, kHudFlags)) {
                ImGui::TextColored(kAccentBright, "MJ");
                ImGui::SameLine(0.0f, 7.0f);
                if (has_vram) {
                    ImGui::TextColored(kTextPrimary, "%.0f FPS  |  GPU %.2f ms  |  ", st.fps, st.upscaler_gpu_ms);
                    ImGui::SameLine(0.0f, 0.0f);
                    if (st.vram_shared_mb >= 128) {
                        ImGui::TextColored(vcol, "VRAM %u/%u MB (+%u MB RAM!)",
                                           st.vram_used_mb, st.vram_budget_mb, st.vram_shared_mb);
                    } else {
                        ImGui::TextColored(vcol, "VRAM %u/%u MB", st.vram_used_mb, st.vram_budget_mb);
                    }
                } else {
                    ImGui::TextColored(kTextPrimary, "%.0f FPS  |  GPU %.2f ms", st.fps, st.upscaler_gpu_ms);
                }
            }
            ImGui::End();
        }
    }

    if (st.toast_remaining_s > 0.01f && !st.toast_text.empty()) {
        float alpha = std::clamp(st.toast_remaining_s * 2.5f, 0.0f, 0.90f);
        float toast_y = mini_hud_shown ? 46.0f : 18.0f;
        ImGui::SetNextWindowPos(ImVec2(sw * 0.5f, toast_y), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowBgAlpha(alpha);
        if (ImGui::Begin("##mj_toast", nullptr, kHudFlags)) {
            ImGui::TextColored(kTextPrimary, "%s", st.toast_text.c_str());
        }
        ImGui::End();
    }
}

} // namespace gtav_up
