#include "mod_tray.h"

#include "../camera_api.h"
#include "../card_icons.h"
#include "../hangar_bay.h"
#include "../mod_list.h"
#include "../mod_ui.h"

#include <SDL3/SDL_mouse.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>
#include <vector>

namespace rt::gfx {
namespace {

constexpr ImU32 kGold = IM_COL32(255, 214, 70, 255), kAmber = IM_COL32(255, 150, 40, 255), kText = IM_COL32(226, 233, 245, 255),
                kGrey = IM_COL32(150, 145, 140, 255);
constexpr float kDragStart = 6.f;     // px the pointer moves before a press is a drag, not a click
constexpr float kNoteDelay = 0.45f;   // seconds on a card before its hint joins its name

ImU32 fade(ImU32 c, int a) { return (c & 0x00FFFFFFu) | (ImU32(a) << IM_COL32_A_SHIFT); }
bool inside(ImVec2 p, ImVec2 a, ImVec2 b) { return p.x >= a.x && p.x < b.x && p.y >= a.y && p.y < b.y; }
ImVec2 sizeOf(ImFont* f, float px, const std::string& s, float wrap = 0.f) { return f->CalcTextSizeA(px, FLT_MAX, wrap, s.c_str()); }
void textAt(ImDrawList* dl, ImFont* f, float px, ImVec2 at, ImU32 col, const std::string& s, float wrap = 0.f) {
    dl->AddText(f, px, at, col, s.c_str(), nullptr, wrap);
}
bool leftHeld() {  // (both: ImGui's state, and SDL's in case ImGui missed the button going up over the game)
    return ImGui::IsMouseDown(ImGuiMouseButton_Left) && (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON_LMASK) != 0;
}

void drawCard(ImDrawList* dl, ImVec2 p0, float h, const modui::TrayCard& c, bool lit, int a) {
    gfx::drawCard(dl, p0.x, p0.y, h, c.icon, c.image, fade(c.color ? c.color : kAmber, a), c.caption, lit);
}

// a tab or button: orange when on, dark when off
void drawButton(ImDrawList* dl, ImFont* f, float px, ImVec2 a, ImVec2 b, const std::string& text, bool on, bool hot, bool disabled, float u) {
    const ImU32 fill = disabled ? IM_COL32(48, 44, 40, 190) : on ? IM_COL32(214, 110, 10, 240) : hot ? IM_COL32(70, 44, 14, 240) : IM_COL32(30, 22, 12, 225);
    dl->AddRectFilled(a, b, fill);
    dl->AddRect(a, b, disabled ? IM_COL32(120, 110, 100, 160) : hot ? kGold : on ? IM_COL32(255, 181, 90, 255) : fade(kAmber, 110), 0.f, 0, (hot ? 1.6f : 1.f) * u);
    const ImVec2 s = sizeOf(f, px, text);
    textAt(dl, f, px, ImVec2((a.x + b.x - s.x) * 0.5f, (a.y + b.y - s.y) * 0.5f), disabled ? kGrey : on ? IM_COL32_WHITE : hot ? kGold : fade(kAmber, 210), text);
}

// the press on a card, from the button going down to it coming up
struct Press {
    int index = -1;  // the card, -1 none
    std::string id;  // the tray and the card's name: a changed tray ends it
    ImVec2 from;
    bool moved = false;  // off its spot: dragged (the mouse is the GUI's until it is let go)
} s_press;
float s_scroll = 0.f, s_scrollTo = 0.f;  // the row's scroll (px of it hidden on the left): shown, and where it goes
std::string s_scrollKey;                 // the tray and tab it is for

void endPress() {
    if (s_press.moved) modui::setDragging(false), modui::setTrayCarry(-1, false);
    s_press = Press{};
}

}  // namespace

void drawCard(ImDrawList* dl, float x, float y, float h, const std::string& icon, const std::string& image, unsigned color,
              const std::string& caption, bool lit, int dots) {
    int iw = 0, ih = 0;
    void* tex = image.empty() ? nullptr : modlist::thumbnail(image, &iw, &ih);
    const float w = cardicon::widthFor(h);
    const ImVec2 p0(x, y), p1(x + w, y + h);
    cardicon::draw(dl, p0, h, tex ? "blank" : icon, color, tex ? nullptr : caption.c_str(), lit);
    const ImU32 plate = IM_COL32(12, 13, 16, ((color >> IM_COL32_A_SHIFT) & 0xFFu) * 215u / 255u);
    if (tex) {
        dl->AddImage(ImTextureID(uintptr_t(tex)), p0, p1, ImVec2(0, 0), ImVec2(1, 1), color);
        if (!caption.empty()) {  // (over the picture's foot, on a dark plate)
            const float fs = std::max(11.f, h * 0.26f);
            const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.f, caption.c_str());
            const ImVec2 at((p0.x + p1.x - ts.x) * 0.5f, p1.y - h * 0.05f - ts.y);
            dl->AddRectFilled(ImVec2(at.x - 3.f, at.y), ImVec2(at.x + ts.x + 3.f, at.y + ts.y), plate, 3.f);
            dl->AddText(nullptr, fs, at, color, caption.c_str());
        }
    }
    // (rows of six, from the foot up)
    const int rows = (dots + 5) / 6;
    const float r = std::max(1.2f, h * 0.026f), step = w * 0.135f;
    for (int i = 0; i < dots; i++) {
        const int row = i / 6, inRow = row == rows - 1 ? dots - row * 6 : 6;
        dl->AddCircleFilled(ImVec2((p0.x + p1.x) * 0.5f + (float(i % 6) - float(inRow - 1) * 0.5f) * step, p1.y - h * (0.115f + 0.075f * float(rows - 1 - row))), r, color);
    }
}

void drawModTray(ImDrawList* dl, float ui, float t, ImFont* body, ImFont* title, bool visible) {
    static std::string restKey;  // what the pointer rests on, and since when
    static float restSince = 0.f;
    modui::TrayView v;
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    if (!visible || disp.x <= 0.f || disp.y <= 0.f || !modui::tray(v)) {
        endPress();
        restKey.clear();
        for (int i = 0; i < 2; i++) modui::setTrayRect(i, 0.f, 0.f, 0.f, 0.f);
        return;
    }
    const float u = ui;
    if (!body) body = ImGui::GetFont();
    if (!title) title = body;
    const ImGuiIO& io = ImGui::GetIO();

    // ---- the box: a fixed width (the tabs keep their place), room left for a panel on either side; over the free
    // camera's status line
    const float pad = 8.f * u, tabH = 24.f * u, cardH = 88.f * u, cardW = cardicon::widthFor(cardH), gap = 9.f * u, groupGap = 26.f * u;
    const float W = std::min({980.f * u, std::max(disp.x * 0.45f, disp.x - 800.f * u), disp.x - 16.f * u});
    const float H = pad + tabH + pad + (v.collapsed ? 0.f : cardH + pad * 1.5f);
    const float foot = std::max(ImGui::GetFontSize() + 28.f * disp.y / 1080.f, disp.y * 0.036f);
    const ImVec2 a((disp.x - W) * 0.5f, disp.y - foot - H), b(a.x + W, a.y + H);
    modui::setTrayRect(0, a.x / disp.x, a.y / disp.y, b.x / disp.x, b.y / disp.y);
    const float cut = 10.f * u;
    auto frame = [&](ImVec2 p0, ImVec2 p1) {
        const ImVec2 pts[6] = {ImVec2(p0.x + cut, p0.y), ImVec2(p1.x, p0.y), ImVec2(p1.x, p1.y - cut), ImVec2(p1.x - cut, p1.y), ImVec2(p0.x, p1.y), ImVec2(p0.x, p0.y + cut)};
        dl->AddConvexPolyFilled(pts, 6, IM_COL32(0, 0, 0, 185));
        dl->AddPolyline(pts, 6, fade(kAmber, 60), ImDrawFlags_Closed, 4.f * u);
        dl->AddPolyline(pts, 6, kAmber, ImDrawFlags_Closed, 1.3f * u);
    };
    frame(a, b);
    // its side box: on the right of it, on a narrow screen over its right end; folded away with it
    const size_t mainCards = v.cards.size() - v.sideCards;
    const bool hasSide = v.sideCards > 0 && !v.collapsed;
    ImVec2 sa(0.f, 0.f), sb(0.f, 0.f);
    std::vector<ImVec2> sideAt;  // its cards' places: a card with a gap before it begins a new row
    if (hasSide) {
        float widest = 0.f, cx = 0.f, cy = 0.f;
        for (size_t j = 0; j < v.sideCards; j++) {
            if (j > 0 && v.cards[mainCards + j].gapBefore) cx = 0.f, cy += cardH + gap;
            sideAt.push_back(ImVec2(cx, cy));
            cx += cardW + gap;
            widest = std::max(widest, cx - gap);
        }
        const float sw = std::max(widest, sizeOf(title, 14.f * u, v.sideTitle).x) + 3.f * pad, off = 6.f * u, sh = H + cy;
        const bool beside = b.x + off + sw <= disp.x - 4.f * u;
        sa = beside ? ImVec2(b.x + off, b.y - sh) : ImVec2(b.x - sw, a.y - off - sh);  // (more rows: higher)
        sb = ImVec2(sa.x + sw, sa.y + sh);
        frame(sa, sb);
    }
    modui::setTrayRect(1, sa.x / disp.x, sa.y / disp.y, sb.x / disp.x, sb.y / disp.y);

    // the pointer is the tray's: over it, not the camera's, no GUI dragged, no window on top there
    const ImVec2 m = io.MousePos;
    const bool cameraBusy = (cam::active() && cam::pointerBusy()) || hangarbay::pointerBusy();
    const bool onSide = hasSide && inside(m, sa, sb);
    const bool ours = (inside(m, a, b) || onSide) && !cameraBusy && !modui::dragging() && s_press.index < 0 && !modui::pointerOnGui().window &&
                      !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);
    const bool mine = ours && !onSide;
    const bool click = ours && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    std::string rest, noteName, note;  // under the pointer: its key, and the note over it
    ImVec2 noteA, noteB;
    ImU32 noteCol = kGold;
    auto point = [&](const std::string& key, const std::string& name, const std::string& hint, ImVec2 p0, ImVec2 p1, ImU32 col) {
        rest = key, noteName = name, note = hint, noteA = p0, noteB = p1, noteCol = col;
    };

    // ---- the top strip: tabs on the left, buttons and the fold arrow on the right
    const float px = 14.f * u, y0 = a.y + pad, y1 = y0 + tabH;
    float right = b.x - pad;
    if (v.canCollapse) {
        const ImVec2 p0(right - tabH, y0), p1(right, y1);
        const bool hot = mine && inside(m, p0, p1);
        drawButton(dl, title, px, p0, p1, "", false, hot, false, u);
        const float cx = (p0.x + p1.x) * 0.5f, cy = (y0 + y1) * 0.5f, r = 5.f * u, s = v.collapsed ? -1.f : 1.f;
        dl->AddTriangleFilled(ImVec2(cx - r, cy - s * r * 0.6f), ImVec2(cx + r, cy - s * r * 0.6f), ImVec2(cx, cy + s * r * 0.7f), hot ? kGold : kAmber);
        if (hot) point("fold", "", v.collapseHint, p0, p1, kGold);
        if (hot && click) modui::trayAction(v.serial, modui::TrayOp::Collapse, 0);
        right = p0.x - 5.f * u;
    }
    for (size_t i = v.buttons.size(); i-- > 0;) {
        const modui::TrayButton& k = v.buttons[i];
        const float w = sizeOf(title, px, k.text).x + 18.f * u;
        const ImVec2 p0(right - w, y0), p1(right, y1);
        const bool hot = mine && inside(m, p0, p1);
        drawButton(dl, title, px, p0, p1, k.text, k.active, hot && !k.disabled, k.disabled, u);
        if (hot) point("b" + std::to_string(i), "", k.hint, p0, p1, kGold);
        if (hot && click && !k.disabled) modui::trayAction(v.serial, modui::TrayOp::Button, int(i));
        right = p0.x - 5.f * u;
    }
    float x = a.x + pad + cut * 0.4f;
    float tabsW = 0.f;
    for (const modui::TrayButton& k : v.tabs) tabsW += sizeOf(title, px, k.text).x + 22.f * u;
    // (a narrow screen: the tabs' text a little smaller, so they end before the buttons)
    const float squeeze = tabsW > right - x - 6.f * u ? std::max(0.5f, (right - x - 6.f * u) / tabsW) : 1.f;
    std::string tabKey = v.id;
    for (size_t i = 0; i < v.tabs.size(); i++) {
        const modui::TrayButton& k = v.tabs[i];
        const float w = (sizeOf(title, px, k.text).x + 22.f * u) * squeeze;
        const ImVec2 p0(x, y0), p1(x + w - 3.f * u, y1);
        const bool hot = mine && inside(m, p0, p1);
        drawButton(dl, title, px * squeeze, p0, p1, k.text, k.active, hot && !k.disabled, k.disabled, u);
        if (hot) point("t" + std::to_string(i), "", k.hint, p0, p1, kGold);
        if (hot && click && !k.disabled) modui::trayAction(v.serial, modui::TrayOp::Tab, int(i));
        if (k.active) tabKey += "#" + std::to_string(i);
        x += w;
    }

    // ---- the rows of cards
    auto drawOne = [&](size_t i, ImVec2 p0, bool on) {  // (on: the pointer may be on it)
        const modui::TrayCard& c = v.cards[i];
        const ImVec2 p1(p0.x + cardW, p0.y + cardH);
        const bool hot = on && inside(m, p0, p1);
        const bool carried = s_press.moved && s_press.index == int(i);
        const ImU32 col = c.color ? c.color : kAmber;
        drawCard(dl, p0, cardH, c, (hot && !c.disabled) || c.active, c.disabled ? 90 : carried ? 80 : 255);
        if (c.active || (hot && !c.disabled)) {
            const float glow = c.active ? 0.6f + 0.4f * std::sin(t * 5.f) : 1.f, o = 3.f * u;
            dl->AddRect(ImVec2(p0.x - o, p0.y - o), ImVec2(p1.x + o, p1.y + o), fade(c.active ? kGold : IM_COL32_WHITE, int(210.f * glow)), cardH * 0.1f, 0, 1.8f * u);
        }
        if (hot) point("c" + std::to_string(i), c.text, c.hint, p0, p1, c.disabled ? kGrey : col);
        if (hot && click && !c.disabled) s_press = Press{int(i), v.id + "#" + c.text, m, false};
    };
    if (hasSide) {
        textAt(dl, title, px, ImVec2(sa.x + pad + cut * 0.4f, y0 - a.y + sa.y + (tabH - px) * 0.5f), kAmber, v.sideTitle);
        for (size_t j = 0; j < v.sideCards; j++) {
            drawOne(mainCards + j, ImVec2(sa.x + pad * 1.5f + sideAt[j].x, y1 + pad * 1.2f - a.y + sa.y + sideAt[j].y), ours && onSide);
        }
    }
    if (!v.collapsed) {
        const float cy = y1 + pad * 1.2f;
        if (mainCards == 0) {
            const float mp = 15.f * u, wrap = W - 6.f * pad;
            const ImVec2 s = sizeOf(body, mp, v.message, wrap);
            textAt(dl, body, mp, ImVec2((a.x + b.x - s.x) * 0.5f, cy + (cardH - s.y) * 0.5f), fade(kText, 215), v.message, wrap);
        }
        float rowW = 0.f;
        for (size_t i = 0; i < mainCards; i++) rowW += cardW + (i == 0 ? 0.f : v.cards[i].gapBefore ? groupGap : gap);
        float x0 = a.x + pad * 1.5f, x1 = b.x - pad * 1.5f;
        const bool scrolls = rowW > x1 - x0;
        const float arrowW = 20.f * u;
        if (scrolls) x0 += arrowW + 5.f * u, x1 -= arrowW + 5.f * u;
        const float most = std::max(0.f, rowW - (x1 - x0));
        if (tabKey != s_scrollKey) s_scrollKey = tabKey, s_scroll = s_scrollTo = 0.f;
        if (scrolls) {
            const float step = (cardW + gap) * 2.f;
            if (mine && io.MouseWheel != 0.f) s_scrollTo -= io.MouseWheel * step;
            for (int side = 0; side < 2; side++) {
                const ImVec2 p0(side ? x1 + 5.f * u : x0 - 5.f * u - arrowW, cy), p1(p0.x + arrowW, cy + cardH);
                const bool more = side ? s_scrollTo < most - 1.f : s_scrollTo > 1.f;
                const bool hot = mine && more && inside(m, p0, p1);
                drawButton(dl, title, px, p0, p1, "", false, hot, !more, u);
                const float ax = (p0.x + p1.x) * 0.5f, ay = (p0.y + p1.y) * 0.5f, r = 6.f * u, d = side ? 1.f : -1.f;
                dl->AddTriangleFilled(ImVec2(ax - d * r * 0.6f, ay - r), ImVec2(ax - d * r * 0.6f, ay + r), ImVec2(ax + d * r * 0.7f, ay), more ? (hot ? kGold : kAmber) : kGrey);
                if (hot && click) s_scrollTo += d * step;
            }
        }
        s_scrollTo = std::clamp(s_scrollTo, 0.f, most);
        s_scroll += (s_scrollTo - s_scroll) * std::min(1.f, io.DeltaTime * 14.f);
        s_scroll = std::clamp(s_scroll, 0.f, most);
        const float over = 5.f * u;  // (a card's glow may stand out of the row)
        dl->PushClipRect(ImVec2(x0 - over, cy - over), ImVec2(x1 + over, cy + cardH + over), true);
        float cx = scrolls ? x0 - s_scroll : (x0 + x1 - rowW) * 0.5f;
        for (size_t i = 0; i < mainCards; i++) {
            const modui::TrayCard& c = v.cards[i];
            if (i > 0) {
                if (c.gapBefore) dl->AddLine(ImVec2(cx + groupGap * 0.5f, cy + 6.f * u), ImVec2(cx + groupGap * 0.5f, cy + cardH - 6.f * u), fade(kAmber, 110), u);
                cx += c.gapBefore ? groupGap : gap;
            }
            const ImVec2 p0(cx, cy);
            cx += cardW;
            if (cx < x0 || p0.x > x1) continue;
            drawOne(i, p0, mine && m.x >= x0 && m.x <= x1);
        }
        dl->PopClipRect();
    }

    // ---- a press on a card: let go where it was is a click, dragged off and let go over the world is a drop
    if (s_press.index >= 0) {
        const bool same = size_t(s_press.index) < v.cards.size() && s_press.id == v.id + "#" + v.cards[size_t(s_press.index)].text;
        if (!same) {
            endPress();  // (the cards changed under it)
        } else {
            const modui::TrayCard& c = v.cards[size_t(s_press.index)];
            const float dx = m.x - s_press.from.x, dy = m.y - s_press.from.y;
            if (!s_press.moved && c.drop && dx * dx + dy * dy > kDragStart * kDragStart) s_press.moved = true, modui::setDragging(true);
            const bool over = inside(m, a, b) || onSide || modui::pointerOnGui().any || ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);
            if (!leftHeld()) {
                if (!s_press.moved && dx * dx + dy * dy <= kDragStart * kDragStart) modui::trayAction(v.serial, modui::TrayOp::Card, s_press.index);
                else if (s_press.moved && !over) modui::trayAction(v.serial, modui::TrayOp::Drop, s_press.index);
                endPress();
            } else if (s_press.moved) {
                modui::setTrayCarry(s_press.index, over);
                // the card under the pointer with its name over it, reddish where letting go does nothing
                ImDrawList* top = ImGui::GetForegroundDrawList();
                const ImU32 edge = over ? IM_COL32(200, 70, 50, 255) : kGold;
                const float np = 15.f * u, q = 7.f * u;
                const ImVec2 s = sizeOf(body, np, c.text), p0(m.x + 16.f * u, m.y + 12.f * u), p1(p0.x + s.x + 2.f * q, p0.y + s.y + q);
                top->AddRectFilled(p0, p1, over ? IM_COL32(60, 16, 12, 215) : IM_COL32(12, 10, 6, 215));
                top->AddRect(p0, p1, edge, 0.f, 0, u);
                textAt(top, body, np, ImVec2(p0.x + q, p0.y + q * 0.5f), over ? kText : kGold, c.text);
                drawCard(top, ImVec2(p0.x, p1.y + 4.f * u), 74.f * u, c, true, over ? 110 : 255);
            }
        }
    }

    // ---- the note over what the pointer is on: a card's name at once, the hint after a moment
    if (rest != restKey) restKey = rest, restSince = t;
    if (rest.empty() || s_press.moved) return;
    const bool withHint = !note.empty() && t - restSince >= kNoteDelay;
    if (noteName.empty() && !withHint) return;
    const float np = 17.f * u, hp = 13.f * u, q = 7.f * u, wrap = 340.f * u;
    const ImVec2 ns = noteName.empty() ? ImVec2(0, 0) : sizeOf(title, np, noteName), hs = withHint ? sizeOf(body, hp, note, wrap) : ImVec2(0, 0);
    const float between = !noteName.empty() && withHint ? 3.f * u : 0.f;
    const float w = std::max(ns.x, hs.x) + 2.f * q, h = ns.y + between + hs.y + 1.6f * q;
    const float nx = std::clamp((noteA.x + noteB.x - w) * 0.5f, 6.f * u, std::max(6.f * u, disp.x - 6.f * u - w)), ny = std::max(4.f * u, noteA.y - 8.f * u - h);
    dl->AddRectFilled(ImVec2(nx, ny), ImVec2(nx + w, ny + h), IM_COL32(0, 0, 0, 225));
    dl->AddRect(ImVec2(nx, ny), ImVec2(nx + w, ny + h), fade(noteCol, 220), 0.f, 0, u);
    if (!noteName.empty()) textAt(dl, title, np, ImVec2(nx + q, ny + q * 0.8f), noteCol, noteName);
    if (withHint) textAt(dl, body, hp, ImVec2(nx + q, ny + q * 0.8f + ns.y + between), kText, note, wrap);
}

}  // namespace rt::gfx
