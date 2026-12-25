// The game's liquid plane (lava / water): see liquid.h.
#include "liquid.h"
#include "control.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "level_assets.h"
#include "runtime.h"
#include "settings.h"
#include "terrain.h"
#include "world_spawn.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace rt::liquid {
namespace {
constexpr gaddr::GameAddr kSurface{0x80096240};  // the surface object (0: none)
constexpr gaddr::GameAddr kHeight{0x80095FC8};   // the plane's world height (WaterInit?)
// the look values LiquidSurfaceCreate? writes and LiquidSurfaceDraw? reads (MAW-LAVA.md section 1)
constexpr gaddr::GameAddr kBumpA{0x80095438}, kBumpB{0x8009543C}, kBaseFade{0x80095440};
constexpr gaddr::GameAddr kFlow{0x80095448};      // 4 floats: layer 1 RotX, RotY, layer 2 RotX, RotY (degrees)
constexpr gaddr::GameAddr kFadeNear{0x80095458}, kFadeFar{0x8009545C};
constexpr gaddr::GameAddr kColour{0x80095460}, kGlow{0x80095464};  // RGBA bytes
constexpr gaddr::GameAddr kWarpScale{0x80096210}, kWarpSpeed{0x80096214};  // material kind 29
constexpr int kLava = 4, kWater = 6;  // the level number LiquidSurfaceCreate? takes each style from

// the numbers a script can change, in one row (fades step all of them)
enum Num { BumpA, BumpB, BaseFade, Flow0, Flow1, Flow2, Flow3, FadeNear, FadeFar, WarpScale, WarpSpeed, Height, kNums };
u32 numAddr(int n) {
    switch (n) {
    case BumpA: return u32(kBumpA);
    case BumpB: return u32(kBumpB);
    case BaseFade: return u32(kBaseFade);
    case Flow0: case Flow1: case Flow2: case Flow3: return u32(kFlow) + 4u * u32(n - Flow0);
    case FadeNear: return u32(kFadeNear);
    case FadeFar: return u32(kFadeFar);
    case WarpScale: return u32(kWarpScale);
    case WarpSpeed: return u32(kWarpSpeed);
    default: return u32(kHeight);
    }
}
struct Look {
    std::array<double, kNums> num{};
    std::array<u8, 4> colour{}, glow{};
};
Look read() {
    Look l;
    for (int n = 0; n < kNums; n++) l.num[size_t(n)] = pkf(numAddr(n));
    for (u32 k = 0; k < 4; k++) l.colour[k] = pk8(u32(kColour) + k), l.glow[k] = pk8(u32(kGlow) + k);
    return l;
}
void write(const Look& l) {
    for (int n = 0; n < kNums; n++) wrf(numAddr(n), l.num[size_t(n)]);
    for (u32 k = 0; k < 4; k++) wr8(u32(kColour) + k, l.colour[k]), wr8(u32(kGlow) + k, l.glow[k]);
}

struct State {
    bool known = false;  // a surface was made this level (the outputs below are good)
    u32 out3 = 0, out4 = 0;  // LiquidSurfaceCreate?'s outputs, kept for a remake
    int level = -1;      // the level it was made for
    int style = -1;      // the style it shows now (kLava / kWater)
    Look own;            // the level's own values (reset)
    // a fade: from -> to over `total` seconds
    Look from, to;
    double t = 0, total = 0;
    int wantStyle = -1, ticket = -1;  // a swap waiting for the other style's textures (a donor pack)
    u32 splashOwn[2] = {}; bool splashKept = false;  // the game's own spray colours, while ours are in (setSplash)
    u32 splashRgba = 0;   // the splashes' colour in now (0: the game's own), hle_MeshColourSet inside hle_WaterFxDraw
    u32 userSplash = 0;   // terrain.set_liquid splash_color (0: none: applySplash picks)
    bool inWaterFx = false;
} s;

// The splashes' colours: the splash and ripple models (WaterFxDraw? 7FC89BC4 gives each MeshColourSet? its slot's
// RGBA, RGB 0 and a fading alpha: hle_MeshColourSet puts ours in for the RGB) and the spray: WaterSprayEmit? 7FCEEEBC (each splash particle, WaterSplash? 7FCEEF9C's emitter) blends these
// two RGBA words (ColourLerp? 7FC74394, r13-0x6BB4 / r13-0x6BB0, read nowhere else) at random and gives the particle an
// alpha of 160-220. The same on every level (the Maw's lava splashes white water too), so ours go back at the next
// level's surface (hle_LiquidSurfaceCreate) and on reset.
constexpr gaddr::GameAddr kSplashColours{0x800941EC};
void setSplash(u32 rgba) {  // 0: the game's own (applySplash decides)
    const u32 at = u32(kSplashColours);
    s.splashRgba = rgba;
    if (!rgba) {
        if (s.splashKept) wr32(at, s.splashOwn[0]), wr32(at + 4, s.splashOwn[1]), s.splashKept = false;
        return;
    }
    if (!s.splashKept) s.splashOwn[0] = pk32(at), s.splashOwn[1] = pk32(at + 4), s.splashKept = true;
    // the second a shade darker, as the game's own pair (the blend keeps the spray from being one flat colour)
    const auto dark = [](u32 v) { return u32(((v >> 24) & 0xFF) * 3 / 4) << 24 | u32(((v >> 16) & 0xFF) * 3 / 4) << 16 |
                                         u32(((v >> 8) & 0xFF) * 3 / 4) << 8 | (v & 0xFF); };
    wr32(at, rgba);
    wr32(at + 4, dark(rgba));
}
u32 splashNow() { return s.splashRgba ? s.splashRgba : pk32(u32(kSplashColours)); }

// The game shipped the Maw's lava with its white water splashes. Fixed (F1 GAMEPLAY > ORIGINAL GAME BUGS "Lava
// splashes", settings fix_lava_splashes): orange on any lava plane, the Maw's own or a swap, and a custom level's own
// water drawn as lava (terrain.set_look water_style). A mod's splash_color wins.
constexpr u32 kLavaSplash = 0xFF8C28FFu;
bool live();
void applySplash() {
    u32 want = 0;
    if (s.known && live()) want = s.userSplash ? s.userSplash : s.style == kLava && settings::get().fixLavaSplashes ? kLavaSplash : 0;
    else if (::rt::terrain::waterIsLava() && settings::get().fixLavaSplashes) want = kLavaSplash;  // (a custom level's own lava)
    if (want != s.splashRgba) setSplash(want);
}

int styleOf(int level) { return level == kLava ? kLava : kWater; }
const char* styleName(int st) { return st == kLava ? "lava" : "water"; }

bool live() { return s.known && guestPtr(pk32(u32(kSurface))); }

// each style's textures, as LiquidTexturesLoad? 7FD429FC finds them (PackFileFind "extra/<name>"), and the level whose
// part packs have them
const std::vector<const char*>& texturesOf(int style) {
    static const std::vector<const char*> lava = {"lavacol1", "lava1", "lava_ref"}, water = {"watercol1", "spot", "water3"};
    return style == kLava ? lava : water;
}
bool texturesLoaded(Ctx& c, int style) {
    const u32 name = ::rt::control::guestScratch(c);
    for (const char* n : texturesOf(style)) {
        const std::string path = std::string("extra/") + n;
        for (size_t i = 0; i <= path.size(); i++) wr8(name + u32(i), i < path.size() ? u8(path[i]) : 0);
        if (!::rt::control::guestCall(c, gfn::PackFileFind, name, 0)) return false;
    }
    return true;
}

// the surface made again as `style` (the game's own textures and numbers for it); the plane's height stays. Only with
// its textures loaded (texturesLoaded): LiquidTexturesLoad? reads a missing one's 0.
void remake(Ctx& c, int style) {
    const double height = pkf(u32(kHeight));
    const u32 lv = u32(gaddr::kCurrentLevel);
    const u32 was = pk32(lv);
    ::rt::control::guestCall(c, gfn::LiquidSurfaceFree, 0);
    wr32(lv, u32(style));
    ::rt::control::guestCall(c, gfn::LiquidSurfaceCreate_orig, s.out3, s.out4);
    wr32(lv, was);
    wrf(u32(kHeight), height);
    s.style = style;
    s.total = 0;
    logf("liquid", "surface made again as %s (level %d)", styleName(style), int(was));
}

// a swap: at once when this level has the style's textures, else they are brought from the level that has them (its
// part packs' extra folders, a donor pack: level_assets.h) and the swap waits for them (frame). false + why: no swap.
bool swapTo(Ctx& c, int style, std::string& why) {
    s.wantStyle = -1;
    if (style == s.style) return true;
    if (texturesLoaded(c, style)) return remake(c, style), true;
    std::vector<::rt::assets::PartFile> files;
    for (const int part : {0, 1, 2})
        for (const char* n : texturesOf(style)) files.push_back({style, part, std::string("extra/") + n});
    s.ticket = ::rt::assets::requestModels({}, style, files);
    if (s.ticket < 0) return why = "its textures could not be asked for", false;
    s.wantStyle = style;
    logf("liquid", "%s textures asked for from level %d", styleName(style), style);
    return true;
}
}  // namespace

void frame(Ctx& c) {
    applySplash();  // (the F1 toggle, a style swap, the surface gone)
    if (s.wantStyle >= 0) {
        std::string why;
        switch (::rt::assets::ticket(s.ticket, &why)) {
        case ::rt::assets::Ticket::Pending: break;
        case ::rt::assets::Ticket::Ready:
            if (live() && texturesLoaded(c, s.wantStyle)) remake(c, s.wantStyle);
            else logf("liquid", "%s textures not found after loading: no swap", styleName(s.wantStyle));
            s.wantStyle = -1;
            break;
        default:
            logf("liquid", "%s textures could not be loaded (%s): no swap", styleName(s.wantStyle), why.c_str());
            s.wantStyle = -1;
        }
    }
    if (!(s.total > 0)) return;
    if (!live()) return void(s.total = 0);
    s.t = std::min(s.total, s.t + std::clamp(double(pkf(gaddr::kGameFrameSeconds)), 0.0, 0.25));
    const double k = s.t / s.total;
    Look l;
    for (int n = 0; n < kNums; n++) l.num[size_t(n)] = s.from.num[size_t(n)] + (s.to.num[size_t(n)] - s.from.num[size_t(n)]) * k;
    for (size_t i = 0; i < 4; i++) {
        l.colour[i] = u8(std::lround(s.from.colour[i] + (s.to.colour[i] - s.from.colour[i]) * k));
        l.glow[i] = u8(std::lround(s.from.glow[i] + (s.to.glow[i] - s.from.glow[i]) * k));
    }
    write(l);
    if (s.t >= s.total) s.total = 0;
}

// Lua side
namespace lua_side {
sol::table colourTable(sol::state_view lv, const std::array<u8, 4>& c) {
    sol::table t = lv.create_table();
    t["r"] = c[0], t["g"] = c[1], t["b"] = c[2], t["a"] = c[3];
    return t;
}
// {r, g, b [, a]} or {1, 2, 3 [, 4]}, 0-255; false: not a colour
bool colourArg(const sol::object& o, std::array<u8, 4>& out) {
    if (!o.is<sol::table>()) return false;
    const sol::table t = o.as<sol::table>();
    const char* const keys[4] = {"r", "g", "b", "a"};
    for (int i = 0; i < 4; i++) {
        sol::optional<double> v = t[keys[i]];
        if (!v) v = t.get<sol::optional<double>>(i + 1);
        if (!v) {
            if (i == 3) break;  // (alpha left as it was)
            return false;
        }
        if (!std::isfinite(*v)) return false;
        out[size_t(i)] = u8(std::clamp(std::lround(*v), 0L, 255L));
    }
    return true;
}
}  // namespace lua_side

}  // namespace rt::liquid

namespace rt {
// LiquidSurfaceCreate? 0x7FD416C8 (hle, hooks.txt; outputs r3 / r4): the game's own, then the level's values kept
void hle_LiquidSurfaceCreate(Ctx& c) {
    namespace lq = ::rt::liquid;
    const u32 out3 = c.r[3], out4 = c.r[4];
    gfn::LiquidSurfaceCreate_orig(c);
    lq::setSplash(0);  // (a last level's splash colours)
    lq::s = {};
    lq::s.known = true, lq::s.out3 = out3, lq::s.out4 = out4;
    lq::s.level = int(pk32(u32(gaddr::kCurrentLevel)));
    lq::s.style = lq::styleOf(lq::s.level);
    lq::s.own = lq::read();
    lq::applySplash();
    logf("liquid", "level %d: a %s plane at height %.1f", lq::s.level, lq::styleName(lq::s.style), pkf(u32(lq::kHeight)));
}
void hle_WaterFxDraw(Ctx& c) {
    ::rt::liquid::s.inWaterFx = true;
    gfn::WaterFxDraw_orig(c);
    ::rt::liquid::s.inWaterFx = false;
}
void hle_MeshColourSet(Ctx& c) {
    const u32 tint = ::rt::liquid::s.splashRgba;
    if (tint && ::rt::liquid::s.inWaterFx) c.r[4] = tint >> 24, c.r[5] = (tint >> 16) & 0xFF, c.r[6] = (tint >> 8) & 0xFF;
    gfn::MeshColourSet_orig(c);
}
}  // namespace rt

namespace rt::lua::liquid {
namespace lq = ::rt::liquid;
void bind(sol::state& lua) {
    sol::table terrain = ::rt::lua::apiTable(lua.lua_state(), "terrain");
    // terrain.get_liquid() -> the level's liquid plane, or nil (no plane: most maps, space)
    terrain["get_liquid"] = [](sol::this_state ts) -> sol::object {
        if (!lq::live()) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lv(ts);
        const lq::Look l = lq::read();
        sol::table t = lv.create_table();
        t["style"] = lq::styleName(lq::s.style);
        t["height"] = l.num[lq::Height];
        t["color"] = lq::lua_side::colourTable(lv, l.colour);
        t["glow_color"] = lq::lua_side::colourTable(lv, l.glow);
        t["bump"] = lv.create_table_with(1, l.num[lq::BumpA], 2, l.num[lq::BumpB]);
        t["flow_angles"] = lv.create_table_with(1, l.num[lq::Flow0], 2, l.num[lq::Flow1], 3, l.num[lq::Flow2], 4, l.num[lq::Flow3]);
        t["base_fade"] = l.num[lq::BaseFade];
        t["fade_near"] = l.num[lq::FadeNear];
        t["fade_far"] = l.num[lq::FadeFar];
        t["warp_scale"] = l.num[lq::WarpScale];
        t["warp_speed"] = l.num[lq::WarpSpeed];
        const u32 sp = lq::splashNow();
        t["splash_color"] = lq::lua_side::colourTable(lv, {u8(sp >> 24), u8(sp >> 16), u8(sp >> 8), u8(sp)});
        return sol::make_object(ts, t);
    };
    // terrain.set_liquid(t [, seconds]) -> true, or false and why
    terrain["set_liquid"] = [](sol::table t, sol::optional<double> seconds) -> std::tuple<bool, std::string> {
        if (!lq::live()) return {false, "this level has no liquid plane"};
        Ctx& c = ::rt::worldspawn::luaCtx();
        if (const sol::optional<std::string> st = t["style"]) {
            const int want = *st == "lava" ? lq::kLava : *st == "water" ? lq::kWater : -1;
            if (want < 0) return {false, "style must be \"lava\" or \"water\""};
            std::string why;
            if (!lq::swapTo(c, want, why)) return {false, why};
        }
        lq::Look to = lq::read();
        const lq::Look now = to;
        auto num = [&](const char* key, int n) -> bool {
            const sol::object o = t[key];
            if (!o.valid() || o.get_type() == sol::type::lua_nil) return true;
            if (!o.is<double>() || !std::isfinite(o.as<double>())) return false;
            to.num[size_t(n)] = o.as<double>();
            return true;
        };
        for (const auto& [key, n] : {std::pair{"height", int(lq::Height)}, {"base_fade", lq::BaseFade}, {"fade_near", lq::FadeNear},
                                     {"fade_far", lq::FadeFar}, {"warp_scale", lq::WarpScale}, {"warp_speed", lq::WarpSpeed}})
            if (!num(key, n)) return {false, std::string(key) + " must be a number"};
        for (const auto& [key, first, count] : {std::tuple{"bump", int(lq::BumpA), 2}, {"flow_angles", lq::Flow0, 4}}) {
            const sol::object o = t[key];
            if (!o.valid() || o.get_type() == sol::type::lua_nil) continue;
            if (!o.is<sol::table>()) return {false, std::string(key) + " must be a table of numbers"};
            const sol::table a = o.as<sol::table>();
            for (int i = 0; i < count; i++)
                if (const sol::optional<double> v = a[i + 1]; v && std::isfinite(*v)) to.num[size_t(first + i)] = *v;
        }
        for (const auto& [key, col] : {std::pair{"color", &to.colour}, {"glow_color", &to.glow}}) {
            const sol::object o = t[key];
            if (o.valid() && o.get_type() != sol::type::lua_nil && !lq::lua_side::colourArg(o, *col))
                return {false, std::string(key) + " must be {r, g, b [, a]} (0-255)"};
        }
        if (const sol::object o = t["splash_color"]; o.valid() && o.get_type() != sol::type::lua_nil) {
            std::array<u8, 4> sc{255, 255, 255, 255};
            if (!lq::lua_side::colourArg(o, sc)) return {false, "splash_color must be {r, g, b [, a]} (0-255)"};
            lq::s.userSplash = (u32(sc[0]) << 24) | (u32(sc[1]) << 16) | (u32(sc[2]) << 8) | sc[3];
            lq::applySplash();
        }
        const double secs = seconds.value_or(0.0);
        if (std::isfinite(secs) && secs > 0) {
            lq::s.from = now, lq::s.to = to, lq::s.t = 0, lq::s.total = std::min(secs, 600.0);
        } else {
            lq::s.total = 0;
            lq::write(to);
        }
        return {true, ""};
    };
    // terrain.reset_liquid([seconds]) -> true, or false and why: the level's own style and values
    terrain["reset_liquid"] = [](sol::optional<double> seconds) -> std::tuple<bool, std::string> {
        if (!lq::live()) return {false, "this level has no liquid plane"};
        Ctx& c = ::rt::worldspawn::luaCtx();
        std::string why;
        if (!lq::swapTo(c, lq::styleOf(lq::s.level), why)) return {false, why};
        lq::s.userSplash = 0;
        lq::applySplash();
        const double secs = seconds.value_or(0.0);
        if (std::isfinite(secs) && secs > 0) lq::s.from = lq::read(), lq::s.to = lq::s.own, lq::s.t = 0, lq::s.total = std::min(secs, 600.0);
        else lq::s.total = 0, lq::write(lq::s.own);
        return {true, ""};
    };
    // terrain.is_in_liquid(x, y, z) -> true when the point is under the plane and over the ground there
    terrain["is_in_liquid"] = [](double x, double y, double z) -> bool {
        if (!lq::live() || !std::isfinite(x + y + z) || y >= pkf(u32(lq::kHeight))) return false;
        Ctx& c = ::rt::worldspawn::luaCtx();
        double ground = 0;
        return !::rt::worldspawn::groundHeight(c, x, z, ground) || y > ground;
    };
}
}  // namespace rt::lua::liquid
