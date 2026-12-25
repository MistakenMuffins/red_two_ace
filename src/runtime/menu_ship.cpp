// A live 3D ship in the front-end menus: see menu_ship.h (and LUA-API.md "A 3D ship in the menus").
#include "menu_ship.h"
#include "control.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "level_assets.h"
#include "model_look.h"
#include "runtime.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <map>
#include <string>

namespace rt::menuship {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

// ---- the game's pieces (main.dol 2026-12-04; names in debug\functionNames.txt) ------------------------------------
constexpr gaddr::GameAddr kFrontendVt{0x7FDE63F4u};   // OBJfrontend's vtable: +0x0C Update (nothing), +0x14 Draw 7FD798F8, +0x50 Remove 7FD79838
constexpr gaddr::GameAddr kWObjectVt{0x7FDBC4B0u};    // the base object's vtable (set before ObjectRegister?, as 7FD799D8 does)
constexpr u32 kObjectSize = 0xEC;         // an OBJfrontend (7FD799BC)
constexpr gaddr::GameAddr kObjectGroup{0x80095D88u};  // [r13 - 0x5018 on the USA disc]: the group ObjectRegister? files a new object in (+0x78)
constexpr u32 kFrontendGroup = 0xF;       // the front end's (TitleObjectsCreate? 7FD69A4C)
constexpr u32 kVtRemove = 0x50;           // OBJfrontend::Remove 7FD79838: ModelFree, then deletes the object
// the object (OBJfrontend::Init 7FD797C4 / Draw 7FD798F8)
constexpr u32 kVt = 0x80, kHandle = 0x0C;
constexpr u32 kMatrix = 0x84;              // rows right +0x84, up +0x90, nose +0x9C, place +0xA8 (4 x 3 floats)
constexpr u32 kModel = 0xC8;               // model instance handle
constexpr u32 kModelIndex = 0xE0;          // the front end's model table index (0x7FDE6148; not used for ours)
// ObjectTagAdd? tags the title menu draw (7FD6B144) draws, both pass 1 (ModelDraw): 0 in perspective, 0x20 under
// its flat MTXOrtho (x -w/2..w/2, y -h/2..h/2 in screen pixels, depth 0..1000; the menu's own X-wing cards, vtable
// 0x7FDE631C, join 0x20 and 0x22 in their Init 7FD79E50)
constexpr u32 kTagPerspective = 0, kTagFlat = 0x20;
constexpr gaddr::GameAddr kModelAnimApply{0x7FC10FE8u};  // ModelAnimApply?(model, slot, time): evaluates the model's animation slot (8000A410)
constexpr u32 kScale = 0xC4;               // float: Draw's MtxScaledCopy? scales the axes by it (MtxIdentity sets 1)
constexpr u32 kHidden = 0xE1;              // s8: -1 hidden (Draw skips it)
// Where the menus' 3D pieces stand: in the menu camera's own space, the camera at 0 looking down -z (the X-wing cards
// at (0, 0, -110..-190) with no turn, 2026-12-04 object dump), so the ship is placed the same way.
// AnimPlayerSetTime? 7FC99AC0 (player r3, byte offset r4, time f1): the time goes into the instance's per-channel
// float array at that offset (0x8000A7F0: [slot +0x14] + r4). An animation's tracks each name their channel (first
// byte of a 0x20-byte track: 1 in the X-wing's plCraft_an and XWing_hangar_an); SFoilsAnimate passes 4 = channel 1.
// (2026-12-04 first build: r4 was left over from the caller and the write went to 0x01DFB2A4: FATAL.)
constexpr u32 kFoilChannel = 1;
// the pack
constexpr const char* kPrefix = "r2ms_";

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// A call into the game with a stack frame of its own; [old sp - 0x200, old sp) is ours meanwhile (the 12-byte
// animation player and the model name go there). Registers are put back after.
constexpr u32 kGap = 0x200;
static_assert(kGap == 0x200, "control::guestCall's gap");
template <class F>
u32 call(Ctx& c, F&& setup, void (*fn)(Ctx&)) {
    const u32 sp = c.r[1];
    return ::rt::control::guestCall(c, [&](Ctx& t) { setup(t, sp); }, fn);
}
// scratch in the gap: the animation player at sp - 0x40, a name at sp - 0x80
constexpr u32 kPlayerAt = 0x40, kNameAt = 0x80;
void putName(u32 at, const std::string& s) {
    for (size_t i = 0; i < 31; i++) wr8(at + u32(i), i < s.size() ? u8(s[i]) : 0);
    wr8(at + 31, 0);
}

// ---- what Lua asked for ---------------------------------------------------------------------------------------------
struct Want {
    std::string craft;            // "" none (the ship goes)
    double x = 0, y = 0, distance = 30;  // in front of the camera: right, up, ahead
    double yaw = 0, pitch = 0, roll = 0;  // degrees; 0, 0, 0 = its nose at the camera
    double spin = 0;              // degrees a second added to yaw
    double scale = 1;
    double foils = 0;             // where the S-foils go, 0..1 of the ship's animation
    double foilSpeed = 1;         // animation lengths a second (1: a whole open or close takes 1 s)
    bool foilLoop = false;        // back and forth on its own (foils_loop), resting foilHold seconds at each end
    double foilHold = 1.5;
    bool ortho = false;           // flat (the menu's orthographic pass, x / y / scale in screen pixels)
    bool hasLook = false;         // drawn another way (model_look.h: look = "wireframe", a hologram)
    looks::Look look;
};

// ---- what there is ----------------------------------------------------------------------------------------------
struct Ship {
    std::string craft;            // what it was made for
    std::string model;            // our registered model name ("r2ms_XWing_hangar"), "" until the pack is built
    int ticket = 0;               // the pack (level_assets)
    std::string error;            // why it can't be shown (logged once)
    u32 obj = 0, handle = 0, mdl = 0, anim = 0;
    double foils = 0, spin = 0;   // now
    double held = 0;              // foils_loop: seconds resting at this end
    bool logged = false;
    bool ortho = false;           // the tag it was made in
};
// one per id (menu.ship's id, "ship" when left out): what Lua asked for and what there is
struct Entry {
    Want want;
    Ship ship;
};
std::map<std::string, Entry> s_ships;
// the entry being worked on (frame() sets them for each in turn)
Ship* sh = nullptr;
Want* wa = nullptr;

bool alive(u32 o) { return guestPtr(o) && pk32(o + kVt) == kFrontendVt && pk32(o + kHandle) == sh->handle; }

void removeObject(Ctx& c) {
    if (sh->obj) looks::clear(sh->obj);
    if (alive(sh->obj)) {
        const u32 fnAddr = pk32(kFrontendVt + kVtRemove);
        call(c, [&](Ctx& t, u32) { t.r[3] = sh->obj; }, lookupFn(fnAddr));
        logf("menuship", "%s: object %08X removed", sh->craft.c_str(), sh->obj);
    }
    sh->obj = sh->handle = sh->mdl = sh->anim = 0;
}

// The animation player (12 bytes: model +0, object +4, animation +8), as the hangar craft keeps at +0x4C4
void putPlayer(u32 sp) {
    const u32 p = sp - kPlayerAt;
    wr32(p + 0, sh->mdl), wr32(p + 4, sh->obj), wr32(p + 8, sh->anim);
}

bool makeObject(Ctx& c) {
    // ObjectNew(0xEC) in the front end's group, the base vtable, ObjectRegister?, then OBJfrontend's (7FD799B8)
    const u32 groupAt = kObjectGroup;
    const u32 oldGroup = rd32(groupAt);
    wr32(groupAt, kFrontendGroup);
    const u32 o = call(c, [&](Ctx& t, u32) { t.r[3] = kObjectSize; }, gfn::ObjectNew);
    if (!guestPtr(o)) {
        wr32(groupAt, oldGroup);
        sh->error = "no room for the object";
        return false;
    }
    wr32(o + kVt, kWObjectVt);
    call(c, [&](Ctx& t, u32) { t.r[3] = o; }, gfn::ObjectRegister);
    wr32(o + kVt, kFrontendVt);
    wr32(groupAt, oldGroup);
    // OBJfrontend::Init 7FD797C4 with our model: ModelCreate(name, 0) -> +0xC8, ObjectAddModel?, identity, hidden
    wr8(o + kModelIndex, 0);
    const u32 m = call(c, [&](Ctx& t, u32 sp) { putName(sp - kNameAt, sh->model), t.r[3] = sp - kNameAt, t.r[4] = 0; }, gfn::ModelCreate);
    wr32(o + kModel, m);
    sh->obj = o, sh->handle = pk32(o + kHandle), sh->mdl = m;
    if (!m) {
        sh->error = "ModelCreate gave no model for " + sh->model;
        removeObject(c);
        return false;
    }
    call(c, [&](Ctx& t, u32) { t.r[3] = o, t.r[4] = m; }, gfn::ObjectAddModel);
    // MtxIdentity 7FC0A630 on +0x84: 3x4 identity, 4 zero floats, then the scale +0xC4 = 1 (Draw's MtxScaledCopy?
    // scales the axes by it: left at 0, the ship drew at size 0)
    for (int i = 0; i < 17; i++) wrf(o + kMatrix + u32(i) * 4, (i == 0 || i == 4 || i == 8 || i == 16) ? 1.0 : 0.0);
    wr8(o + kHidden, 0xFF);
    // the draw list: the front end draws only tagged objects (ObjectListDraw 7FC0CC64); its panels join tag 0
    // (OBJfrontendPanel::Init? 7FD79A94), its X-wing cards the flat tag 0x20
    sh->ortho = wa->ortho;
    call(c, [&](Ctx& t, u32) { t.r[3] = o, t.r[4] = sh->ortho ? kTagFlat : kTagPerspective; }, gfn::ObjectTagAdd);
    // its animation (the S-foils): AnimFind?(model name, 0), AnimPlayerSetAnim (as the hangar craft, 7FD5FE70)
    sh->anim = call(c, [&](Ctx& t, u32 sp) { putName(sp - kNameAt, sh->model), t.r[3] = sp - kNameAt, t.r[4] = 0; }, gfn::AnimFind);
    if (sh->anim) call(c, [&](Ctx& t, u32 sp) { putPlayer(sp), t.r[3] = sp - kPlayerAt, t.r[4] = sh->anim; }, gfn::AnimPlayerSetAnim);
    sh->foils = wa->foils;
    logf("menuship", "%s: object %08X, model %s (%08X), animation %08X", sh->craft.c_str(), o, sh->model.c_str(), m, sh->anim);
    return true;
}

// The ship's matrix, in the menu camera's space: it stands at (x, y, -distance), turned by yaw / pitch / roll from
// facing the camera.
void place(double dt) {
    sh->spin = std::fmod(sh->spin + wa->spin * dt, 360.0);
    const double yaw = (wa->yaw + sh->spin) * kDeg, pitch = wa->pitch * kDeg, roll = wa->roll * kDeg;
    // facing the camera: right = camera x, up = camera y, nose = camera +z (at the viewer); then roll (about the nose),
    // pitch (about right), yaw (about up), all in camera space
    auto rotate = [](double a[3], int axis, double ang) {
        const double c = std::cos(ang), sn = std::sin(ang);
        const int i = (axis + 1) % 3, j = (axis + 2) % 3;
        const double ai = a[i], aj = a[j];
        a[i] = c * ai - sn * aj, a[j] = sn * ai + c * aj;
    };
    double axes[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (auto& a : axes) {
        rotate(a, 2, roll);
        rotate(a, 0, pitch);
        rotate(a, 1, yaw);
    }
    const double pos[3] = {wa->x, wa->y, -wa->distance};
    for (int r = 0; r < 3; r++) {
        for (int i = 0; i < 3; i++) wrf(sh->obj + kMatrix + u32(r * 12 + i * 4), axes[r][i]);
    }
    for (int i = 0; i < 3; i++) wrf(sh->obj + kMatrix + 36 + u32(i * 4), pos[i]);
    wrf(sh->obj + kScale, wa->scale);
    if (!sh->logged) {
        sh->logged = true;
        logf("menuship", "%s at %.1f %.1f %.1f (camera space), scale %.2f", sh->craft.c_str(), pos[0], pos[1], pos[2], wa->scale);
    }
}

// One ship's frame: loads, makes, places and animates it. false: it is gone (asked away) and its entry can go.
bool frameShip(Ctx& c, double dt) {
    if (sh->obj && !alive(sh->obj)) {  // (the front end ended and deleted it)
        looks::clear(sh->obj);
        sh->obj = sh->handle = sh->mdl = sh->anim = 0;
    }
    // another ship (or none): the old one goes
    if (sh->craft != wa->craft) {
        removeObject(c);
        *sh = Ship{};
        sh->craft = wa->craft;
    }
    if (sh->craft.empty()) return false;
    if (!sh->error.empty()) return true;
    if (sh->obj && sh->ortho != wa->ortho) removeObject(c);  // (flat or not: made again in the other draw list)

    // its pack: plCraft/<craft>_ha, whole, under our names. Asked for again when it went (LevelUnload drops packs).
    // Two ships of one craft share it: one asks, the other waits for it.
    if (!sh->obj && (sh->model.empty() || !assets::modelLoaded(sh->model))) {
        for (const auto& [id, e] : s_ships) {
            if (&e.ship == sh || e.ship.craft != sh->craft) continue;
            if (e.ship.ticket) return true;  // (the other one is loading it)
            if (!e.ship.model.empty() && assets::modelLoaded(e.ship.model)) sh->model = e.ship.model;
        }
    }
    if (!sh->obj && (sh->model.empty() || !assets::modelLoaded(sh->model))) {
        if (!sh->ticket) {
            sh->ticket = assets::requestDataPack("plCraft/" + sh->craft + "_ha", kPrefix);
            logf("menuship", "%s: loading plCraft/%s_ha", sh->craft.c_str(), sh->craft.c_str());
        }
        std::string why;
        const assets::Ticket k = assets::ticket(sh->ticket, &why);
        if (k == assets::Ticket::Pending) return true;
        const auto models = assets::ticketModels(sh->ticket);
        sh->ticket = 0;
        if (k != assets::Ticket::Ready) sh->error = why.empty() ? "the pack could not be made" : why;
        else if (models.empty()) sh->error = "the pack holds no model";
        else if (!assets::modelLoaded(models[0])) sh->error = models[0] + " is not registered after loading";
        if (!sh->error.empty()) {
            logf("menuship", "%s: %s", sh->craft.c_str(), sh->error.c_str());
            return true;
        }
        sh->model = models[0];
    }
    if (!sh->obj && !makeObject(c)) {
        logf("menuship", "%s: %s", sh->craft.c_str(), sh->error.c_str());
        return true;
    }
    // foils_loop: at an end, rest, then go to the other one
    if (wa->foilLoop && sh->foils == wa->foils && (sh->held += dt) >= wa->foilHold) {
        sh->held = 0;
        wa->foils = wa->foils >= 0.5 ? 0.0 : 1.0;
    }
    // the S-foils move toward where they should be
    const double step = std::max(0.0, wa->foilSpeed) * dt;
    if (sh->foils < wa->foils) sh->foils = std::min(wa->foils, sh->foils + step);
    else sh->foils = std::max(wa->foils, sh->foils - step);
    if (sh->anim) {
        call(c, [&](Ctx& k, u32 sp) { putPlayer(sp), k.r[3] = sp - kPlayerAt, k.r[4] = kFoilChannel * 4, setF(k, 1, sh->foils); }, gfn::AnimPlayerSetTime);
        // then the pose: ModelAnimApply? 7FC10FE8(model, slot 0, time), what AnimPlayerApply calls with time 0. The
        // menu's own X-wing cards pass their clip time here (7FD7A104), so the S-foil position goes in as well, in
        // case the hangar animation runs on that time (2026-12-04: channel 1 alone left the S-foils still)
        call(c, [&](Ctx& k, u32) { k.r[3] = sh->mdl, k.r[4] = 0, setF(k, 1, sh->foils); }, lookupFn(kModelAnimApply));
    }
    place(dt);
    if (wa->hasLook) looks::set(sh->obj, wa->look);
    else looks::clear(sh->obj);
    call(c, [&](Ctx& k, u32) { k.r[3] = sh->obj, k.r[4] = sh->mdl; }, gfn::ObjectAddModel);  // (the pose, each frame: 7FD60218)
    wr8(sh->obj + kHidden, 0);
    return true;
}

double s_lastFrame = 0;

}  // namespace

void frame(Ctx& c) {
    const double t = now();
    const double dt = s_lastFrame > 0 ? std::clamp(t - s_lastFrame, 0.0, 0.1) : 0.0;
    s_lastFrame = t;
    assets::frame(c);  // (data packs that finished building get registered here in the menus)
    for (auto it = s_ships.begin(); it != s_ships.end();) {
        sh = &it->second.ship, wa = &it->second.want;
        it = frameShip(c, dt) ? std::next(it) : s_ships.erase(it);
    }
    sh = nullptr, wa = nullptr;
}

namespace {
// menu.ship's id when left out
const char* const kDefaultId = "ship";
}  // namespace
}  // namespace rt::menuship

namespace rt::lua::menuship {
namespace ms = rt::menuship;
namespace {
std::string lower(std::string v) {
    for (char& ch : v) ch = char(std::tolower(u8(ch)));
    return v;
}
double num(const sol::table& t, const char* k, double d) {
    const sol::object o = t[k];
    return o.is<double>() ? o.as<double>() : d;
}
bool none(const sol::object& o) { return !o.valid() || o == sol::lua_nil || (o.is<bool>() && !o.as<bool>()); }
// every ship asked away (the entries go on the next frame, once their objects are removed)
void clearAll() {
    for (auto& [id, e] : ms::s_ships) e.want.craft.clear();
}
}  // namespace

void reset() { clearAll(); }

void bind(sol::state& lua) {
    sol::object mo = lua["menu"];
    sol::table menu = mo.is<sol::table>() ? mo.as<sol::table>() : lua.create_named_table("menu");

    // menu.ship({ id, craft = "xwing", x, y, distance, yaw, pitch, roll, spin, scale, foils, foil_speed, foils_loop,
    // foils_hold, ortho, look, colour, alpha, width, crease, fill, hidden, flicker }): that ship (look = "wireframe": a
    // hologram, the other look fields as world.set_look's; look = "none": its own look again) (id: any name, "ship" when left out; fields left out keep their value; another
    // craft starts over). menu.ship(nil | false): every ship goes. menu.ship(id, nil | false): that one goes.
    menu["ship"] = [](sol::object arg, sol::object second) {
        if (arg.is<std::string>()) {
            if (!none(second)) throw sol::error("menu.ship(id, nil): removes that ship; to show one pass a table with id");
            const auto it = ms::s_ships.find(arg.as<std::string>());
            if (it != ms::s_ships.end()) it->second.want.craft.clear();
            return;
        }
        if (none(arg)) {
            clearAll();
            return;
        }
        if (!arg.is<sol::table>()) throw sol::error("menu.ship: a table ({ craft = \"xwing\", ... }) or nil");
        const sol::table t = arg.as<sol::table>();
        const sol::object ido = t["id"];
        const std::string id = ido.is<std::string>() ? ido.as<std::string>() : ms::kDefaultId;
        ms::Want& w = ms::s_ships[id].want;
        const sol::object craft = t["craft"];
        if (craft.is<std::string>()) {
            std::string cn = lower(craft.as<std::string>());
            for (char ch : cn)
                if (!std::isalnum(u8(ch))) throw sol::error("menu.ship: craft \"" + cn + "\" is not a craft name");
            w.craft = cn;
        } else if (w.craft.empty()) {
            ms::s_ships.erase(id);
            throw sol::error("menu.ship: craft is needed (\"xwing\", \"bwing\", \"awing\", ...)");
        }
        w.x = num(t, "x", w.x), w.y = num(t, "y", w.y), w.distance = num(t, "distance", w.distance);
        w.yaw = num(t, "yaw", w.yaw), w.pitch = num(t, "pitch", w.pitch), w.roll = num(t, "roll", w.roll);
        w.spin = num(t, "spin", w.spin), w.scale = num(t, "scale", w.scale);
        w.foils = std::clamp(num(t, "foils", w.foils), 0.0, 1.0);
        w.foilSpeed = num(t, "foil_speed", w.foilSpeed);
        const sol::object loop = t["foils_loop"];
        if (loop.is<bool>()) w.foilLoop = loop.as<bool>();
        w.foilHold = std::max(0.0, num(t, "foils_hold", w.foilHold));
        const sol::object ortho = t["ortho"];
        if (ortho.is<bool>()) w.ortho = ortho.as<bool>();
        // its look (model_look.h): look = "wireframe" turns it on, "none" (or false) off; the style fields change it
        const sol::object look = t["look"];
        if (look.is<std::string>() && look.as<std::string>() == "none") w.hasLook = false;
        else if (look.is<bool>() && !look.as<bool>()) w.hasLook = false;
        else {
            const bool on = look.is<std::string>() || look.is<bool>();
            if (on || w.hasLook) {
                ::rt::looks::Look l = w.look;
                std::string why;
                if (!::rt::looks::parse(t, l, why)) throw sol::error("menu.ship: " + why);
                w.look = l, w.hasLook = true;
            }
        }
    };
    // menu.ship_foils(0..1 [, speed [, id]]): where the S-foils go (the ship's animation), at speed lengths a second;
    // every ship, or only id
    menu["ship_foils"] = [](double to, sol::optional<double> speed, sol::optional<std::string> id) {
        for (auto& [name, e] : ms::s_ships) {
            if (id && name != *id) continue;
            e.want.foilLoop = false;
            e.want.foils = std::clamp(to, 0.0, 1.0);
            if (speed) e.want.foilSpeed = *speed;
        }
    };
    // menu.ship_info([id]): { id, craft, model, shown, foils, error } or nil when that ship was not asked for
    menu["ship_info"] = [](sol::this_state ts, sol::optional<std::string> id) -> sol::object {
        const auto it = ms::s_ships.find(id ? *id : std::string(ms::kDefaultId));
        if (it == ms::s_ships.end() || it->second.want.craft.empty()) return sol::make_object(ts, sol::lua_nil);
        const ms::Ship& sh = it->second.ship;
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        out["id"] = it->first;
        out["craft"] = it->second.want.craft;
        out["model"] = sh.model;
        out["shown"] = sh.obj != 0;
        out["foils"] = sh.foils;
        if (it->second.want.hasLook) out["look"] = ::rt::looks::toTable(lv, it->second.want.look);
        if (!sh.error.empty()) out["error"] = sh.error;
        return out;
    };
}

}  // namespace rt::lua::menuship
