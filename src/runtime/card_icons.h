// Objective card pictures (2026-12-19, dark UI plan step 7: "actual mini cards with symbols"): a small playing
// card with a symbol, drawn with ImGui lines and shapes (no textures). Used by the GUI's card rows (ui.window item
// `icon`, gfx/menu.cpp; also the card carried while it is dragged) and the free camera's world marks (camera.marks
// `card`, free_cam.cpp: the mini card over a target in the level editor). Header only.
//
// Symbols: destroy (crosshair), count (crosshair, its caption "x10"), protect (shield), must (filled shield with !),
// reach (flag), survive (heart), inside (a dashed box round a dot), timelimit (clock), keepout (a no-entry sign,
// 2026-12-23); event cards (event_cards.lua,
// 2026-12-19): hit (burst), destroyed (filled explosion), friendly (shield with an X), wave (three chevrons); what a
// card sets off (2026-12-23): weather (a cloud with rain), voice (a speech bubble), sound (a speaker), music (a note), text (a T);
// wave_start / wave_end (a flag of chevrons going up / a tick under one); blank (no symbol: a picture goes on it);
// anything else: "?".
#pragma once
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace rt::cardicon {

// the card's width for a height (a playing card's shape)
inline float widthFor(float h) { return h * 0.72f; }

// a card with its top-left at p0, `h` tall; `col` its colour (edge and symbol), `caption` small text along its foot
// ("" none), `lit` a brighter fill (hover / dragged)
inline void draw(ImDrawList* dl, ImVec2 p0, float h, const std::string& icon, ImU32 col, const char* caption = nullptr, bool lit = false) {
    if (!dl || h < 4.f) return;
    const float w = widthFor(h);
    const ImVec2 p1(p0.x + w, p0.y + h);
    const float rr = h * 0.09f, th = std::max(1.f, h * 0.045f);
    const ImU32 a = (col >> IM_COL32_A_SHIFT) & 0xFF;
    const ImU32 fill = IM_COL32(lit ? 38 : 22, lit ? 40 : 24, lit ? 46 : 28, a * 235 / 255);
    dl->AddRectFilled(ImVec2(p0.x + h * 0.03f, p0.y + h * 0.04f), ImVec2(p1.x + h * 0.03f, p1.y + h * 0.04f), IM_COL32(0, 0, 0, a * 110 / 255), rr);  // (shadow)
    dl->AddRectFilled(p0, p1, fill, rr);
    dl->AddRect(p0, p1, col, rr, 0, th * 1.3f);
    // an inner line, like a card's printed border
    const float in = h * 0.07f;
    dl->AddRect(ImVec2(p0.x + in, p0.y + in), ImVec2(p1.x - in, p1.y - in), (col & 0x00FFFFFFu) | ((a * 70 / 255) << IM_COL32_A_SHIFT), rr * 0.6f, 0, 1.f);
    const bool hasCap = caption && *caption;
    const float cx = (p0.x + p1.x) * 0.5f, cy = p0.y + h * (hasCap ? 0.42f : 0.5f);
    const float r = w * 0.3f;
    const ImU32 dark = IM_COL32(22, 24, 28, a);
    auto shield = [&](bool filled) {
        const ImVec2 s[6] = {ImVec2(cx - r, cy - r * 0.95f), ImVec2(cx, cy - r * 1.15f), ImVec2(cx + r, cy - r * 0.95f),
                             ImVec2(cx + r * 0.9f, cy + r * 0.2f), ImVec2(cx, cy + r * 1.2f), ImVec2(cx - r * 0.9f, cy + r * 0.2f)};
        if (filled) dl->AddConvexPolyFilled(s, 6, col);
        else dl->AddPolyline(s, 6, col, ImDrawFlags_Closed, th * 1.2f);
    };
    if (icon == "destroy" || icon == "count") {
        const float rc = icon == "count" ? r * 0.85f : r;
        dl->AddCircle(ImVec2(cx, cy), rc, col, 0, th * 1.2f);
        dl->AddCircle(ImVec2(cx, cy), rc * 0.45f, col, 0, th);
        dl->AddLine(ImVec2(cx - rc * 1.35f, cy), ImVec2(cx - rc * 0.55f, cy), col, th * 1.2f);
        dl->AddLine(ImVec2(cx + rc * 0.55f, cy), ImVec2(cx + rc * 1.35f, cy), col, th * 1.2f);
        dl->AddLine(ImVec2(cx, cy - rc * 1.35f), ImVec2(cx, cy - rc * 0.55f), col, th * 1.2f);
        dl->AddLine(ImVec2(cx, cy + rc * 0.55f), ImVec2(cx, cy + rc * 1.35f), col, th * 1.2f);
        dl->AddCircleFilled(ImVec2(cx, cy), th * 1.1f, col);
    } else if (icon == "protect") {
        shield(false);
        dl->AddLine(ImVec2(cx, cy - r * 0.7f), ImVec2(cx, cy + r * 0.75f), col, th);
        dl->AddLine(ImVec2(cx - r * 0.6f, cy - r * 0.25f), ImVec2(cx + r * 0.6f, cy - r * 0.25f), col, th);
    } else if (icon == "must") {
        shield(true);
        dl->AddLine(ImVec2(cx, cy - r * 0.65f), ImVec2(cx, cy + r * 0.25f), dark, th * 1.6f);
        dl->AddCircleFilled(ImVec2(cx, cy + r * 0.6f), th * 1.1f, dark);
    } else if (icon == "reach") {
        const float x0 = cx - r * 0.7f;
        dl->AddLine(ImVec2(x0, cy - r * 1.15f), ImVec2(x0, cy + r * 1.2f), col, th * 1.3f);
        const ImVec2 f[3] = {ImVec2(x0, cy - r * 1.1f), ImVec2(cx + r * 1.0f, cy - r * 0.6f), ImVec2(x0, cy - r * 0.1f)};
        dl->AddTriangleFilled(f[0], f[1], f[2], col);
        dl->AddLine(ImVec2(x0 - r * 0.45f, cy + r * 1.2f), ImVec2(x0 + r * 0.45f, cy + r * 1.2f), col, th * 1.3f);
    } else if (icon == "survive") {
        const float hr = r * 0.52f;
        dl->AddCircleFilled(ImVec2(cx - hr * 0.95f, cy - hr * 0.45f), hr, col);
        dl->AddCircleFilled(ImVec2(cx + hr * 0.95f, cy - hr * 0.45f), hr, col);
        dl->AddTriangleFilled(ImVec2(cx - hr * 1.9f, cy - hr * 0.2f), ImVec2(cx + hr * 1.9f, cy - hr * 0.2f), ImVec2(cx, cy + r * 1.1f), col);
    } else if (icon == "inside") {
        const float b = r * 1.05f;
        const ImVec2 c[4] = {ImVec2(cx - b, cy - b), ImVec2(cx + b, cy - b), ImVec2(cx + b, cy + b), ImVec2(cx - b, cy + b)};
        for (int i = 0; i < 4; i++) {  // (dashed: three dashes a side)
            const ImVec2 s = c[i], e = c[(i + 1) % 4];
            for (int k = 0; k < 3; k++) {
                const float t0 = (float(k) + 0.15f) / 3.f, t1 = (float(k) + 0.75f) / 3.f;
                dl->AddLine(ImVec2(s.x + (e.x - s.x) * t0, s.y + (e.y - s.y) * t0), ImVec2(s.x + (e.x - s.x) * t1, s.y + (e.y - s.y) * t1), col, th);
            }
        }
        dl->AddCircleFilled(ImVec2(cx, cy), r * 0.32f, col);
    } else if (icon == "timelimit") {
        dl->AddCircle(ImVec2(cx, cy), r * 1.05f, col, 0, th * 1.3f);
        dl->AddLine(ImVec2(cx, cy), ImVec2(cx, cy - r * 0.75f), col, th * 1.3f);
        dl->AddLine(ImVec2(cx, cy), ImVec2(cx + r * 0.55f, cy + r * 0.3f), col, th * 1.3f);
        dl->AddLine(ImVec2(cx - r * 0.35f, cy - r * 1.5f), ImVec2(cx + r * 0.35f, cy - r * 1.5f), col, th * 1.3f);
    } else if (icon == "keepout") {
        // a no-entry sign: a ring with a bar across
        dl->AddCircle(ImVec2(cx, cy), r * 1.1f, col, 0, th * 1.5f);
        dl->AddRectFilled(ImVec2(cx - r * 0.7f, cy - r * 0.2f), ImVec2(cx + r * 0.7f, cy + r * 0.2f), col, th * 0.5f);
    } else if (icon == "hit" || icon == "destroyed") {
        // (event cards, 2026-12-19) hit: a burst outline; destroyed: a filled explosion with a dark heart
        ImVec2 pts[16];
        for (int i = 0; i < 16; i++) {
            const float ang = float(i) * 3.14159265f / 8.f - 3.14159265f / 2.f;
            const float rad = (i % 2 == 0) ? r * 1.25f : r * (icon == "hit" ? 0.6f : 0.55f);
            pts[i] = ImVec2(cx + std::cos(ang) * rad, cy + std::sin(ang) * rad);
        }
        if (icon == "destroyed") {
            for (int i = 0; i < 16; i++) dl->AddTriangleFilled(ImVec2(cx, cy), pts[i], pts[(i + 1) % 16], col);
            dl->AddCircleFilled(ImVec2(cx, cy), r * 0.28f, dark);
        } else {
            dl->AddPolyline(pts, 16, col, ImDrawFlags_Closed, th * 1.2f);
            dl->AddCircleFilled(ImVec2(cx, cy), r * 0.18f, col);
        }
    } else if (icon == "friendly") {
        // a shield with an X: a hit on your own side
        shield(false);
        const float x = r * 0.42f;
        dl->AddLine(ImVec2(cx - x, cy - x * 0.9f), ImVec2(cx + x, cy + x * 1.1f), col, th * 1.3f);
        dl->AddLine(ImVec2(cx + x, cy - x * 0.9f), ImVec2(cx - x, cy + x * 1.1f), col, th * 1.3f);
    } else if (icon == "wave") {
        // three chevrons: a wave of fighters
        for (int k = 0; k < 3; k++) {
            const float y = cy - r * 0.85f + float(k) * r * 0.8f;
            const ImVec2 c3[3] = {ImVec2(cx - r * 0.95f, y + r * 0.55f), ImVec2(cx, y), ImVec2(cx + r * 0.95f, y + r * 0.55f)};
            dl->AddPolyline(c3, 3, col, 0, th * 1.4f);
        }
    } else if (icon == "wave_start" || icon == "wave_end") {
        const float up = icon == "wave_start" ? 0.f : r * 0.35f;
        for (int k = 0; k < (icon == "wave_start" ? 2 : 1); k++) {
            const float y = cy - r * 1.05f + float(k) * r * 0.6f;
            const ImVec2 c3[3] = {ImVec2(cx - r * 0.95f, y + r * 0.55f), ImVec2(cx, y), ImVec2(cx + r * 0.95f, y + r * 0.55f)};
            dl->AddPolyline(c3, 3, col, 0, th * 1.4f);
        }
        if (icon == "wave_start") {  // (a play mark under them)
            dl->AddTriangleFilled(ImVec2(cx - r * 0.4f, cy + r * 0.3f), ImVec2(cx + r * 0.6f, cy + r * 0.8f), ImVec2(cx - r * 0.4f, cy + r * 1.3f), col);
        } else {  // (a tick)
            const ImVec2 t3[3] = {ImVec2(cx - r * 0.75f, cy + up), ImVec2(cx - r * 0.15f, cy + r * 0.6f + up), ImVec2(cx + r * 0.85f, cy - r * 0.5f + up)};
            dl->AddPolyline(t3, 3, col, 0, th * 1.8f);
        }
    } else if (icon == "weather") {
        dl->AddCircleFilled(ImVec2(cx - r * 0.5f, cy - r * 0.25f), r * 0.45f, col);
        dl->AddCircleFilled(ImVec2(cx + r * 0.1f, cy - r * 0.55f), r * 0.55f, col);
        dl->AddCircleFilled(ImVec2(cx + r * 0.65f, cy - r * 0.2f), r * 0.4f, col);
        dl->AddRectFilled(ImVec2(cx - r * 0.5f, cy - r * 0.3f), ImVec2(cx + r * 0.65f, cy + r * 0.2f), col);
        for (int k = 0; k < 3; k++) {
            const float x = cx - r * 0.45f + float(k) * r * 0.5f;
            dl->AddLine(ImVec2(x + r * 0.12f, cy + r * 0.45f), ImVec2(x - r * 0.12f, cy + r * 1.05f), col, th * 1.2f);
        }
    } else if (icon == "voice") {
        dl->AddRect(ImVec2(cx - r * 1.05f, cy - r * 0.9f), ImVec2(cx + r * 1.05f, cy + r * 0.45f), col, r * 0.35f, 0, th * 1.2f);
        dl->AddTriangleFilled(ImVec2(cx - r * 0.55f, cy + r * 0.45f), ImVec2(cx - r * 0.05f, cy + r * 0.45f), ImVec2(cx - r * 0.6f, cy + r * 1.1f), col);
        for (int k = -1; k <= 1; k++) dl->AddCircleFilled(ImVec2(cx + float(k) * r * 0.5f, cy - r * 0.22f), th * 1.1f, col);
    } else if (icon == "sound") {
        dl->AddRectFilled(ImVec2(cx - r * 1.05f, cy - r * 0.35f), ImVec2(cx - r * 0.5f, cy + r * 0.35f), col);
        const ImVec2 c4[4] = {ImVec2(cx - r * 0.55f, cy - r * 0.35f), ImVec2(cx, cy - r * 0.9f), ImVec2(cx, cy + r * 0.9f), ImVec2(cx - r * 0.55f, cy + r * 0.35f)};
        dl->AddConvexPolyFilled(c4, 4, col);
        for (int k = 1; k <= 2; k++) {
            dl->PathArcTo(ImVec2(cx, cy), r * (0.1f + 0.42f * float(k)), -0.75f, 0.75f, 12);
            dl->PathStroke(col, 0, th * 1.2f);
        }
    } else if (icon == "music") {
        const float x0 = cx - r * 0.45f, x1 = cx + r * 0.65f;
        dl->AddCircleFilled(ImVec2(x0 - r * 0.25f, cy + r * 0.8f), r * 0.32f, col);
        dl->AddCircleFilled(ImVec2(x1 - r * 0.25f, cy + r * 0.6f), r * 0.32f, col);
        dl->AddLine(ImVec2(x0, cy + r * 0.8f), ImVec2(x0, cy - r * 0.8f), col, th * 1.2f);
        dl->AddLine(ImVec2(x1, cy + r * 0.6f), ImVec2(x1, cy - r * 1.0f), col, th * 1.2f);
        dl->AddLine(ImVec2(x0, cy - r * 0.75f), ImVec2(x1, cy - r * 0.95f), col, th * 2.4f);
    } else if (icon == "text") {
        dl->AddLine(ImVec2(cx - r * 0.85f, cy - r * 0.9f), ImVec2(cx + r * 0.85f, cy - r * 0.9f), col, th * 1.8f);
        dl->AddLine(ImVec2(cx, cy - r * 0.9f), ImVec2(cx, cy + r * 1.0f), col, th * 1.8f);
    } else if (icon != "blank") {
        dl->AddText(nullptr, h * 0.45f, ImVec2(cx - h * 0.11f, cy - h * 0.25f), col, "?");
    }
    if (hasCap) {
        const float fs = std::max(8.f, h * 0.24f);
        const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, 1e6f, 0.f, caption);
        dl->AddText(nullptr, fs, ImVec2(cx - ts.x * 0.5f, p1.y - in - fs * 1.05f), col, caption);
    }
}

}  // namespace rt::cardicon
