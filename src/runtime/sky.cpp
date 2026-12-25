// The swappable sky (sky.h).
#include "sky.h"
#include "game_addrs.h"

#include "environment.h"
#include "gfx/gx_bridge.h"
#include "game_funcs.h"
#include "runtime.h"
#include "lang.h"
#include "sky_objects.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cctype>
#include <map>
#include <mutex>

namespace rt::sky {
namespace {

struct Entry {
    Info info;
    DrawFn fn;
};

std::mutex s_mu;
std::map<std::string, Entry> s_skies;     // the added ones, by name
std::string s_selected = "default";       // asked for
int s_level = -1;                         // the level the counters are for
bool s_loggedThisLevel = false;
std::string s_lastShownLogged;
u8 s_tintR = 0, s_tintG = 0, s_tintB = 0;  // the sky tint (setTint)
float s_tintAmount = 0.f;
u32 s_horizonRgb = 0;  // the horizon blend (setHorizon)
float s_horizonAmount = 0.f, s_horizonTop = 0.f;

// a marker in order with the game's own GX commands (as skybox_files.cpp's cube marker): the sky window, the tint
void tintMarker(u32 magic) {
    wr8(0xCC008000, 0x61);
    wr32(0xCC008000, 0x7E000000u | magic);
}

bool validName(const std::string& n) {
    if (n.empty() || n.size() > 48) return false;
    for (char ch : n)
        if (!(std::isalnum(u8(ch)) || ch == '_' || ch == '-')) return false;
    return true;
}
std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(u8(ch)));
    return s;
}

// what is drawn for s_selected (s_mu held)
std::string shownLocked() {
    if (s_selected == "default" || s_selected == "none") return s_selected;
    return s_skies.count(s_selected) ? s_selected : std::string("default");
}

}  // namespace

bool add(const std::string& nameIn, const std::string& label, DrawFn fn, const std::string& source) {
    const std::string name = lower(nameIn);
    if (!validName(name) || name == "default" || name == "none" || !fn) return false;
    std::lock_guard lk(s_mu);
    s_skies[name] = Entry{Info{name, label.empty() ? name : label, source}, std::move(fn)};
    logf("sky", "sky \"%s\" added (%s)%s", name.c_str(), label.c_str(), s_selected == name ? ": it was wanted, shown now" : "");
    return true;
}

bool remove(const std::string& nameIn) {
    const std::string name = lower(nameIn);
    std::lock_guard lk(s_mu);
    return s_skies.erase(name) > 0;
}

bool select(const std::string& nameIn, const char* who) {
    std::string name = lower(nameIn);
    if (name.empty()) name = "default";
    if (!validName(name)) return false;
    std::lock_guard lk(s_mu);
    s_selected = name;
    const bool ok = name == "default" || name == "none" || s_skies.count(name);
    logf("sky", "sky \"%s\" picked (%s)%s", name.c_str(), who ? who : "?", ok ? "" : ": no sky of that name added yet, the game's sky shows until it is");
    return ok;
}

std::string selected() {
    std::lock_guard lk(s_mu);
    return s_selected;
}
std::string shown() {
    std::lock_guard lk(s_mu);
    return shownLocked();
}
bool exists(const std::string& nameIn) {
    const std::string name = lower(nameIn);
    std::lock_guard lk(s_mu);
    return name == "default" || name == "none" || s_skies.count(name) > 0;
}

std::vector<Info> list() {
    std::lock_guard lk(s_mu);
    std::vector<Info> out;
    out.push_back({"default", lang::text("LEVEL_SKY_DEFAULT"), "game"});
    out.push_back({"none", lang::text("LEVEL_SKY_NONE"), "game"});
    for (const auto& [n, e] : s_skies) {
        Info i = e.info;  // (the game's own skies have a text key LEVEL_SKY_<NAME>; a mod's sky keeps its label)
        std::string key = "LEVEL_SKY_";
        for (const char ch : n) key += ch == '-' ? '_' : char(std::toupper(static_cast<unsigned char>(ch)));
        i.label = lang::textOr(key, i.label);
        out.push_back(std::move(i));
    }
    return out;
}

void levelChanged(int level) {
    std::lock_guard lk(s_mu);
    if (level == s_level) return;
    s_level = level;
    skyobj::levelChanged();  // (sky objects last for the level they were added in)
    s_loggedThisLevel = false;
    s_lastShownLogged.clear();
    if (s_selected != "default") logf("sky", "level %d: back to the level's own sky (was \"%s\")", level, s_selected.c_str());
    s_selected = "default";
}

void setTint(u8 r, u8 g, u8 b, float amount) {
    std::lock_guard lk(s_mu);
    s_tintR = r, s_tintG = g, s_tintB = b;
    s_tintAmount = std::clamp(amount, 0.f, 1.f);
}
void setHorizon(u8 r, u8 g, u8 b, float amount, float topDegrees) {
    std::lock_guard lk(s_mu);
    s_horizonRgb = (u32(r) << 16) | (u32(g) << 8) | b;
    s_horizonAmount = std::clamp(amount, 0.f, 1.f);
    s_horizonTop = std::clamp(topDegrees, 0.5f, 60.f) * 0.0174532925f;
}
void horizon(u32& rgb, float& amount, float& topRadians) {
    std::lock_guard lk(s_mu);
    rgb = s_horizonRgb, amount = s_horizonAmount, topRadians = s_horizonTop;
}

namespace {
// The sun moved round the horizon (environment.h sunTurn): the view turned round the eye by it while the game's
// sky draws, so the sun painted in the sky stays with the light. V' = V T(P) R T(-P): rotation Vr R, translation
// Vr R Vr^T t (P the eye). Put back right after.
struct ViewTurn {
    u32 at = 0;
    u32 saved[12] = {};
};
ViewTurn turnView() {
    ViewTurn t;
    const double a = env::sunTurn();
    if (std::fabs(a) < 1e-5) return t;
    const u32 view = rd32(gaddr::kViewPtr);
    if ((view & 3) || view < 0x7E000000u || view + 0xB0 >= kGuestRamEnd) return t;
    t.at = view + 0x74;
    double v[12];
    for (int i = 0; i < 12; i++) t.saved[i] = rd32(t.at + 4 * u32(i)), v[i] = bflt(t.saved[i]);
    const double ca = std::cos(a), sa = std::sin(a);
    const double R[9] = {ca, 0, sa, 0, 1, 0, -sa, 0, ca};  // (x' = x cos + z sin, z' = -x sin + z cos)
    double vr[9], q[9], out[12];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) vr[r * 3 + c] = v[r * 4 + c];
    for (int r = 0; r < 3; r++)  // Vr R
        for (int c = 0; c < 3; c++) out[r * 4 + c] = vr[r * 3] * R[c] + vr[r * 3 + 1] * R[3 + c] + vr[r * 3 + 2] * R[6 + c];
    for (int r = 0; r < 3; r++)  // Q = (Vr R) Vr^T
        for (int c = 0; c < 3; c++) q[r * 3 + c] = out[r * 4] * vr[c * 3] + out[r * 4 + 1] * vr[c * 3 + 1] + out[r * 4 + 2] * vr[c * 3 + 2];
    for (int r = 0; r < 3; r++) out[r * 4 + 3] = q[r * 3] * v[3] + q[r * 3 + 1] * v[7] + q[r * 3 + 2] * v[11];
    for (int i = 0; i < 12; i++) {
        const float f = float(out[i]);
        u32 b;
        std::memcpy(&b, &f, 4);
        wr32(t.at + 4 * u32(i), b);
    }
    return t;
}
void unturnView(const ViewTurn& t) {
    if (t.at)
        for (int i = 0; i < 12; i++) wr32(t.at + 4 * u32(i), t.saved[i]);
}

// the sky's own drawing (the game's or an added one); show is not "none"
void drawSky(Ctx& c, const DrawFn& fn) {
    if (fn) {
        const Ctx in = c;
        bool drawn = false;
        drawn = fn(c, in.r[3], in.r[4]);
        if (drawn) return;
        c = in;  // (the game's own sky after all, with the registers it was called with)
    }
    gfn::SkyDraw_orig(c);
}
}  // namespace

// SkyDraw = OBJsky::Draw 0x7FCEC230 (object r3, pass r4)
void draw(Ctx& c) {
    DrawFn fn;
    std::string show;
    bool tinted = false;
    u8 tr = 0, tg = 0, tb = 0;
    float ta = 0.f;
    int level = -1;
    {
        std::lock_guard lk(s_mu);
        show = shownLocked();
        if (!s_loggedThisLevel) {
            s_loggedThisLevel = true;
            logf("sky", "OBJsky::Draw GA(0x7FCEC230u) called (object %08X, pass %u, level %d): the sky hook works; showing \"%s\"", c.r[3], c.r[4],
                 s_level, show.c_str());
        }
        if (show != s_lastShownLogged) {
            if (!s_lastShownLogged.empty()) logf("sky", "now showing \"%s\"", show.c_str());
            s_lastShownLogged = show;
        }
        if (show != "default" && show != "none") fn = s_skies[show].fn;
        level = s_level;
        tinted = s_tintAmount > 0.002f;
        tr = s_tintR, tg = s_tintG, tb = s_tintB, ta = s_tintAmount;
    }
    if (show == "none") {  // (no sky, but the sky objects still: sky_objects.h)
        tintMarker(gfx::kSkyDrawMagic);
        skyobj::draw(c);
        tintMarker(gfx::kSkyDrawMagic | 1);
        return;
    }
    // the sky draw window: the sky is drawn after the ground, round the game's camera (the parked player in the
    // editor), so without it the dome cast a big sun shadow (lighting.h)
    tintMarker(gfx::kSkyDrawMagic);
    if (tinted) tintMarker(gfx::kSkyTintMagic | gfx::skyTintQueue(tr, tg, tb, ta));
    // the heat shimmer: OBJsky::Draw queues the distort mesh at +0xE4 (DistortMeshQueue 0x7FCEC68C, Tatooine; made by
    // DistortMeshCreate type 2 = a band round the camera at the sky's creation 0x7FD8C09C) when it isn't 0. Only
    // Tatooine's sky (level 0) keeps the mesh there: other levels' branches of the draw keep a sky MODEL at +0xE4 and
    // draw it unchecked (Endor's, level 9, at 7FCECF3C), so clearing it there crashed (ModelDraw of 0, 2026-12-10)
    const u32 obj = c.r[3], shimmer = level == 0 ? rd32(obj + 0xE4) : 0;
    const bool hide = shimmer && env::active() && !env::heatShimmer();
    if (hide) wr32(obj + 0xE4, 0);
    const ViewTurn turned = turnView();
    drawSky(c, fn);
    unturnView(turned);
    if (hide) wr32(obj + 0xE4, shimmer);
    if (tinted) tintMarker(gfx::kSkyTintEnd);
    skyobj::draw(c);  // our own background objects over the sky, behind everything else (sky_objects.h)
    tintMarker(gfx::kSkyDrawMagic | 1);
}

}  // namespace rt::sky
