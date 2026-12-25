// Ship lights, game thread: ship_lights.h has the overview.
#include "ship_lights.h"

#include "control.h"
#include "environment.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "gfx/mat4.h"
#include "objects.h"
#include "play_mode.h"
#include "runtime.h"
#include "turret.h"
#include "weapon_models.h"
#include "world_spawn.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <random>
#include <set>

namespace rt::shiplights {
namespace {

// The game's model light queues (ModelLightsSystemInit 7FC8C7FC allocates them, ModelLightsUpdate 7FC8BB48 fills
// them, ModelLightGlowsDraw 7FC8C0D0 / ModelLightBeamsDraw 7FC8C3D0 draw and empty them). r13 = 0x8009ADA0 (USA).
using gaddr::GameAddr;
constexpr GameAddr kGlows{0x80095EF0};        // [r13-0x4EB0] glow array, 0x14 each: pos xyz, intensity (x 255 = alpha), size
constexpr GameAddr kGlowCount{0x80095EF4};    // u16 [r13-0x4EAC]
constexpr GameAddr kBeamCount{0x80095EF6};    // u16 [r13-0x4EAA]
constexpr GameAddr kBeams{0x80095EF8};        // [r13-0x4EA8] beam array, 0x28 each: pos, dir, length, size, width, intensity
constexpr GameAddr kColourLists{0x7FDF4660};  // 5 pointers: u16 glow indices per colour (white, blue, green, red, yellow)
constexpr GameAddr kColourCounts{0x7FDF4674}; // 5 x u16
constexpr u32 kMaxGlows = 200, kMaxBeams = 32;
constexpr GameAddr kRenderer{0x80096200};     // [r13-0x4BA0] render state (DynLightPointAdd's r3)
constexpr GameAddr kDynLightOwner{0x8009611C};// [r13-0x4C84] the owner the AT-PT lamp passes (lights of one owner merge)
constexpr double kGlowReach2 = 25000000.0;// ModelLightsUpdate: nothing past 5000 units (squared)
constexpr float kLampGlowSize = 8.f;      // a glow standing at a world spot (setStaticGlows) up to this size (world units) is a lamp's

struct ShipLight {
    u32 handle = 0;     // the object's game handle (+0x14); 0 with player
    bool player = false;
    float off[3] = {};  // its own axes: right, up, forward
    float dir[3] = {0.f, 0.f, 1.f};
    // riding a model node (a walker's head): 0 none (the object's own axes), -1 the node nearest the light (found once
    // its model is posed), else that node. Its place / direction in that node's own axes once found
    int bone = 0;
    bool boneReady = false;
    float boneOff[3] = {}, boneDir[3] = {};
    int colour = 0;     // 0 white 1 blue 2 green 3 red 4 yellow
    float size = 1.5f, brightness = 1.f, push = 0.f, cone = -1.f;
    bool glow = true;
    bool blink = false;
    float tOff = 0.8f, tIn = 0.f, tOn = 0.08f, tOutF = 0.12f, phase = 0.f;
    bool beam = false;
    float beamLength = 8.f, beamWidth = 0.4f;
    bool ground = false;
    float groundRadius = 32.f, groundAhead = 0.f;
    bool groundPool = false;  // the light lies on the ground ahead (a headlamp's pool) instead of at the lamp
    float groundReach = 80.f, groundLift = 4.f;  // pool: gone at this height over the ground; the light this far up
    u8 groundRgba[4] = {255, 255, 255, 255};
    bool spot = false;     // a spot light of the lighting engine (custom levels): a cone along dir, per pixel
    float spotRange = 250.f, spotAngle = 25.f, spotBrightness = 1.f;  // reach, half-angle (degrees)
    float spotRgb[3] = {1.f, 1.f, 1.f};
    bool on = true;
    bool cockpit = false;  // the player's own glows in the cockpit view (beams and ground light always)
};

std::map<u32, ShipLight> s_lights;
u32 s_next = lua::shiplights::kFirstId;
std::set<u32> s_offObjects;     // light.set_on(obj, false): handles whose lights stay off (new ones too)
bool s_playerOff = false;
double s_clock = 0.0;           // game seconds (blinks), advanced at each frame start

// The game's own model lights (the Academy's searchlights and runway lights, the AT-AT / AT-PT lamps, the Maw train,
// the tanker...) as real lights of the lighting engine (custom levels): each frame's queued beams become spots along
// them, its glows small point lights in their colour.
// World space, caught from the game's queues before ours go in (ModelLightsDraw), once a frame.
struct GameBeam { float pos[3], dir[3], length, intensity; };
struct GameGlow { float pos[3], size, intensity; int colour; };
std::vector<GameBeam> s_gameBeams;
std::vector<GameGlow> s_gameGlows;
bool s_gameCaught = false;  // (this frame's caught: the second world pass finds the queues already drawn)
struct GameLightSettings {
    bool beams = true, glows = true;
    float beamReach = 6.f, beamMinReach = 150.f, beamAngle = 18.f, beamBrightness = 1.5f;  // reach: x the beam's length
    float glowRadius = 6.f, glowBrightness = 0.6f;                                          // radius: x the glow's size
} s_game;
// objects whose own model lights wait for a mission flag: their vtable and the byte their update sets when it comes on
struct GameSwitch { GameAddr vtable; u32 offset; };
constexpr GameSwitch kGameSwitches[] = {
    {GameAddr{0x7FDD0E20}, 0x1E0},  // OBJacademySearchLight (Update 7FCFFC58; vtable as its Destroy 7FCFFBBC sets it)
};
// Aiming the game's searchlights (the level editor's TRACK PLAYER). OBJacademySearchLight::Update 7FCFFC58 turns the head by animation time: channel 0 = +0x1D4 (yaw,
// radians, +1.0 x ramp +0x1DC a second, wrapped at 2 pi), channel 4 = 0.35 x pi/2 x (1 + sin +0x1D8) (tilt, 0-1.1;
// +0x1D8 +0.6 x ramp a second). Which way those turn the beam in the world is learned from the beams it queues while
// it sweeps (yaw = +-time + offset, pitch = a x tilt + b); then the hook writes +0x1D4 / +0x1D8 so that the update's
// own step lands on the wanted times (the sweep goes on from there when the aim is let go).
constexpr GameAddr kSearchLightVt{0x7FDD0E20};
constexpr float kTwoPi = 6.2831853f, kTiltMax = 0.35f * 1.5707963f * 2.f;
struct LightAim {
    // calibration
    std::vector<float> ty, tt, wy, wp;  // samples: yaw time, tilt time, world yaw, world pitch
    bool calibrated = false, failed = false;
    float yawSign = 1.f, yawOff = 0.f, tiltA = 1.f, tiltB = 0.f;
    float lamp[3] = {}; bool lampSeen = false;  // the beam's start, last seen
    // aim
    int kind = 0;       // 0 none, 1 player, 2 object (handle), 3 point
    u32 handle = 0;
    float point[3] = {};
    float speed = 1.5708f;  // radians a second
    bool active = false;    // (cur set from the light when the aim starts)
    float curYaw = 0.f, curTilt = 0.f;
};
std::map<u32, LightAim> s_aims;  // by the searchlight's game handle (+0x14)
// The objects' own model lights (glows, beams; the cast light made from them) per object in custom levels (the level
// editor's right-click > EXTRAS > LIGHTS; off by default): in a custom level
// ModelLightsUpdate runs only for objects switched on with light.set_model_lights; original missions are untouched.
// The classes that have them, by their Update (each calls ModelLightsUpdate 7FC8BB48 on its light component)
std::set<u32> s_modelLightsOn;  // game handles (+0x14)
// light.set_level_lights: the whole custom level's lights on (every object's own model lights, the searchlights' switch;
// the player's craft goes by light.is_on("player")); off at every level load
bool s_levelLights = false;
constexpr GameAddr kLightUpdates[] = {
    {0x7FCFB2A0},  // OBJturboLaserTurret::Update
    {0x7FCFF59C},  // OBJacademy::Update? (9 yellow blinkers)
    {0x7FCFF7C4},  // OBJacademyRadar::Update
    {0x7FCFFC58},  // OBJacademySearchLight::Update
    {0x7FCFFFE8},  // OBJacademyPlatform::Update
    {0x7FD00274},  // OBJacademyShuttlePlatform::Update
    {0x7FD00CDC},  // OBJimperialShuttle::Update
    {0x7FD018F0},  // OBJmawBase::Update
    {0x7FD01F0C},  // OBJmawTrainEngine::Update
    {0x7FD027B0},  // OBJmawShieldGen::Update
    {0x7FD049E8},  // OBJatpt::Update
    {0x7FD08FD4},  // OBJimperialTanker::Update
    {0x7FD0EBB0},  // OBJbespinGasPlatform::Update
    {0x7FD14230},  // OBJatat::Update
    {0x7FD2170C},  // OBJimperialLander::Update
};
// Walkers whose Update runs its model lights only in one original mission, and not in a cutscene: OBJatat::Update
// 7FD14230 at level 7 part 0 (component +0x1A0, cutscene byte +0x3E5), OBJatpt::Update 7FD049E8 at level 4 part 1
// (component +0x128, cutscene byte +0x345; [0x7FDE822C] level, [0x7FDE8230] part). A custom level runs as level 99, so
// their lamps never ran there: walkerLights makes the same call (hle_ModelLightsUpdate then decides whether they run)
struct GatedLights {
    GameAddr update;
    u32 comp, cutscene;
};
constexpr GatedLights kGatedLights[] = {
    {GameAddr{0x7FD14230}, 0x1A0, 0x3E5},  // OBJatat::Update
    {GameAddr{0x7FD049E8}, 0x128, 0x345},  // OBJatpt::Update
};
bool hasModelLights(u32 obj) {
    const u32 vt = rd32(obj + 0x80);
    if (!guestPtr(vt)) return false;
    const u32 upd = rd32(vt + 0xC);
    for (const GameAddr& a : kLightUpdates)
        if (upd == u32(a)) return true;
    return false;
}
// The objects' own effects (the level editor's EXTRAS > FX, off by default): the fires a few
// kinds of object keep burning by themselves, undamaged. Each comes from one function of theirs, hooked; in a custom
// level it runs only for objects switched on with fx.set_object_fx (their fires put out otherwise)
std::set<u32> s_fxOn;  // game handles (+0x14)
constexpr u32 kNoHandle = 0xFFFFFFFF;
bool hasObjectFx(u32 obj) {
    const u32 vt = rd32(obj + 0x80);
    if (!guestPtr(vt)) return false;
    const u32 upd = rd32(vt + 0xC);
    return upd == GA(0x7FD0E9A4u) ||                          // OBJbespinBalloonEngine::Update: 3 exhaust fires
           (upd == GA(0x7FD018F0u) && rd8(obj + 0x1B8) != 0); // OBJmawBase::Update, model gfxRefinerytop: its flare
}
bool fxOff(u32 obj) { return env::active() && !s_fxOn.count(rd32(obj + 0x14)); }
// puts out a fire whose handle is kept at a (FireEmitterStop 7FC7D70C, half a second) and forgets it
void putOut(Ctx& c, u32 a) {
    const u32 h = rd32(a);
    if (h != kNoHandle) control::guestCall(c, gfn::FireEmitterStop, h, 0, 0, 0, 0.5);
    wr32(a, kNoHandle);
}
constexpr float kGlowRgb[5][3] = {{1.f, 1.f, 1.f}, {0.45f, 0.65f, 1.f}, {0.35f, 1.f, 0.45f}, {1.f, 0.28f, 0.22f}, {1.f, 0.85f, 0.35f}};
std::mt19937 s_rng{0x5EED};

u32 playerCraft() {
    const u32 p = rd32(gaddr::kPlayer);
    return guestPtr(p) && guestPtr(rd32(p + 0x80)) ? p : 0;
}

// the light's object now (0: gone; the light is dropped)
u32 objectOf(const ShipLight& L) {
    if (L.player) return playerCraft();
    const u32 obj = worldspawn::anyObject(double(L.handle));
    return obj && rd32(obj + 0x14) == L.handle ? obj : 0;
}
bool isOn(const ShipLight& L) { return L.on && !(L.player ? s_playerOff : s_offObjects.count(L.handle) > 0); }
// there to light the world, on screen or not (its model loaded, not dead / hidden): a ship off screen still lights the
// ground and ships in front of it
bool lit(u32 obj) { return rd32(obj + 0xC8) != 0 && !(rd32(obj) & 0x06u); }
// drawn now: its model's draw flag too (ModelLightsUpdate's checks +0xC8 / +0xDC, +0 0x06). A ship under a custom model
// (its own draw skipped, so no draw flag to go by) counts as drawn
bool shown(u32 obj) { return lit(obj) && (rd8(obj + 0xDC) != 0 || worldspawn::drawSkipped(obj) || wmodels::playerSkinned(obj)); }

// A model node's posed matrix in its model's space (the object's own axes): rotation rows R and translation t
// (objects::nodePose, as ModelNodeMatrix 7FC1171C reads it). Last drawn frame's pose, so it moves with the walk and the
// head's aim. false: no such node.
bool posedNode(u32 obj, int node, float R[3][3], float tr[3]) {
    const u32 m = objects::nodePose(obj, node);
    if (!m) return false;
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 3; k++) R[r][k] = rdf(m + 16 * u32(r) + 4 * u32(k));
        tr[r] = rdf(m + 12 + 16 * u32(r));
    }
    return true;
}
// a rotation's inverse (gfx::invert4 on it as a 4x4)
bool invert3(const float a[3][3], float o[3][3]) {
    const float m[16] = {a[0][0], a[0][1], a[0][2], 0.f, a[1][0], a[1][1], a[1][2], 0.f,
                         a[2][0], a[2][1], a[2][2], 0.f, 0.f, 0.f, 0.f, 1.f};
    float inv[16];
    if (!gfx::invert4(m, inv)) return false;
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) o[r][k] = inv[4 * r + k];
    return true;
}
// The light's place and direction in the object's own axes now: as given, or carried by its node (once found: the
// nearest node's origin for bone -1, as the model stands the first time the light is drawn; logged)
void localPlace(u32 obj, ShipLight& L, float off[3], float dir[3]) {
    for (int k = 0; k < 3; k++) off[k] = L.off[k], dir[k] = L.dir[k];
    if (L.bone == 0) return;
    float R[3][3], tr[3];
    if (!L.boneReady) {
        int node = L.bone;
        if (node < 0) {
            float best = 1e30f;
            node = 0;
            for (int n = 1; n <= 255; n++) {
                if (!posedNode(obj, n, R, tr)) continue;
                const float d = (tr[0] - L.off[0]) * (tr[0] - L.off[0]) + (tr[1] - L.off[1]) * (tr[1] - L.off[1]) +
                                (tr[2] - L.off[2]) * (tr[2] - L.off[2]);
                if (d < best) best = d, node = n;
            }
            if (!node) return;  // (not posed yet: try again next frame)
        }
        float Ri[3][3];
        if (!posedNode(obj, node, R, tr) || !invert3(R, Ri)) return;
        const float v[3] = {L.off[0] - tr[0], L.off[1] - tr[1], L.off[2] - tr[2]};
        for (int r = 0; r < 3; r++) {
            L.boneOff[r] = Ri[r][0] * v[0] + Ri[r][1] * v[1] + Ri[r][2] * v[2];
            L.boneDir[r] = Ri[r][0] * L.dir[0] + Ri[r][1] * L.dir[1] + Ri[r][2] * L.dir[2];
        }
        L.bone = node;
        L.boneReady = true;
        logf("shiplights", "light on %s (handle %08X) rides model node %d (0x%X)", L.player ? "your craft" : "an object",
             L.handle, node, node);
    }
    if (!posedNode(obj, L.bone, R, tr)) return;
    for (int r = 0; r < 3; r++) {
        off[r] = tr[r] + R[r][0] * L.boneOff[0] + R[r][1] * L.boneOff[1] + R[r][2] * L.boneOff[2];
        dir[r] = R[r][0] * L.boneDir[0] + R[r][1] * L.boneDir[1] + R[r][2] * L.boneDir[2];
    }
}

// world point and unit direction of a light on its object
bool place(u32 obj, ShipLight& L, float pos[3], float dir[3]) {
    float lo[3], ld[3];
    localPlace(obj, L, lo, ld);
    float rows[3][3];
    for (int r = 0; r < 3; r++)
        for (int k = 0; k < 3; k++) rows[r][k] = rdf(obj + 0x84 + 0xC * r + 4 * k);
    float n = 0;
    for (int k = 0; k < 3; k++) {
        pos[k] = rdf(obj + 0xA8 + 4 * k) + lo[0] * rows[0][k] + lo[1] * rows[1][k] + lo[2] * rows[2][k];
        dir[k] = ld[0] * rows[0][k] + ld[1] * rows[1][k] + ld[2] * rows[2][k];
        n += dir[k] * dir[k];
    }
    n = std::sqrt(n);
    if (!(n > 1e-6f) || !std::isfinite(pos[0] + pos[1] + pos[2])) return false;
    for (int k = 0; k < 3; k++) dir[k] /= n;
    return true;
}
// the game's blink: off -> fade in -> on -> fade out (ModelLightsUpdate's state machine), as a function of time
float blinkLevel(const ShipLight& L) {
    if (!L.blink) return 1.f;
    const double cycle = double(L.tOff) + L.tIn + L.tOn + L.tOutF;
    if (!(cycle > 1e-4)) return 1.f;
    double u = std::fmod(s_clock + L.phase, cycle);
    if (u < L.tOff) return 0.f;
    u -= L.tOff;
    if (u < L.tIn) return float(u / L.tIn);
    u -= L.tIn;
    if (u < L.tOn) return 1.f;
    u -= L.tOn;
    return L.tOutF > 0 ? float(1.0 - u / L.tOutF) : 0.f;
}

// the game's queued glows and beams, before ours are added (hle ModelLightsDraw), once a frame
void catchGameLights() {
    if (s_gameCaught) return;
    const u32 nb = rd16(kBeamCount), ng = rd16(kGlowCount);
    if (nb == 0 && ng == 0) return;
    s_gameCaught = true;
    s_gameBeams.clear();
    s_gameGlows.clear();
    const u32 beams = rd32(kBeams), glows = rd32(kGlows);
    if (guestPtr(beams))
        for (u32 i = 0; i < std::min(nb, kMaxBeams); i++) {
            const u32 e = beams + i * 0x28;
            GameBeam b;
            for (u32 k = 0; k < 3; k++) b.pos[k] = rdf(e + 4 * k), b.dir[k] = rdf(e + 0xC + 4 * k);
            b.length = rdf(e + 0x18), b.intensity = rdf(e + 0x24);
            if (std::isfinite(b.pos[0] + b.pos[1] + b.pos[2] + b.dir[0] + b.dir[1] + b.dir[2] + b.length + b.intensity))
                s_gameBeams.push_back(b);
        }
    if (guestPtr(glows)) {
        std::vector<int> colourOf(std::min(ng, kMaxGlows), 0);
        for (u32 c = 0; c < 5; c++) {
            const u32 list = rd32(kColourLists + 4 * c), n = rd16(kColourCounts + 2 * c);
            if (!guestPtr(list)) continue;
            for (u32 j = 0; j < n && j < kMaxGlows; j++) {
                const u32 idx = rd16(list + 2 * j);
                if (idx < colourOf.size()) colourOf[idx] = int(c);
            }
        }
        for (u32 i = 0; i < colourOf.size(); i++) {
            const u32 e = glows + i * 0x14;
            GameGlow g;
            for (u32 k = 0; k < 3; k++) g.pos[k] = rdf(e + 4 * k);
            g.intensity = rdf(e + 0xC), g.size = rdf(e + 0x10), g.colour = colourOf[i];
            if (g.intensity > 0.02f && std::isfinite(g.pos[0] + g.pos[1] + g.pos[2] + g.size)) s_gameGlows.push_back(g);
        }
    }
}

// one glow into the game's queue at pos (world): false when it is full
bool queueGlow(u32 glows, const float pos[3], int colour, float intensity, float size, float dist) {
    const u32 n = rd16(kGlowCount);
    const u32 list = rd32(kColourLists + 4u * u32(colour));
    const u32 cnt = rd16(kColourCounts + 2u * u32(colour));
    if (n >= kMaxGlows || cnt >= kMaxGlows || !guestPtr(list)) return false;
    wr16(list + 2 * cnt, n);
    wr16(kColourCounts + 2u * u32(colour), cnt + 1);
    const u32 g = glows + n * 0x14;
    for (u32 k = 0; k < 3; k++) wrf(g + 4 * k, pos[k]);
    wrf(g + 0xC, intensity);
    // bigger with distance: x (1 + clamp(0.001 x (d - 100), 0, 4)), as the game's
    wrf(g + 0x10, size * (1.f + std::clamp(0.001f * (dist - 100.f), 0.f, 4.f)));
    wr16(kGlowCount, n + 1);
    return true;
}

std::vector<StaticGlow> s_static;  // setStaticGlows

void addGlowsAndBeams() {
    if (s_lights.empty() && s_static.empty()) return;
    const u32 cam = rd32(gaddr::kViewPtr), glows = rd32(kGlows), beams = rd32(kBeams);
    if (!guestPtr(cam) || !guestPtr(glows)) return;
    const float eye[3] = {rdf(cam + 0x24), rdf(cam + 0x28), rdf(cam + 0x2C)};
    for (const StaticGlow& s : s_static) {  // (placed custom models' "_light" / "_glow" markers, model_damage.cpp)
        if (!(s.intensity > 0.f) || s.colour < 0 || s.colour > 4) continue;
        float at[3] = {s.pos[0], s.pos[1], s.pos[2]};
        if (s.obj) {
            if (!guestPtr(rd32(s.obj + 0x80))) continue;  // (gone)
            for (u32 k = 0; k < 3; k++) {
                at[k] = rdf(s.obj + 0xA8 + 4 * k);
                for (u32 r = 0; r < 3; r++) at[k] += s.pos[r] * rdf(s.obj + 0x84 + 0xC * r + 4 * k) * turret::rowScale(s.obj, int(r));
            }
            if (!std::isfinite(at[0] + at[1] + at[2])) continue;
        }
        const float v[3] = {eye[0] - at[0], eye[1] - at[1], eye[2] - at[2]};
        const float dist2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
        if (!(dist2 < kGlowReach2)) continue;
        // a big one (a model's lit band of windows, not a lamp) is dimmer the bigger it is, and grows with distance by
        // no more than a lamp's glow does: the game grows its small lamps up to x5 far away so they stay seen, which
        // only balloons a glow tens of units across into a blown-out disc showing the sprite's edge
        const float dim = std::clamp(kLampGlowSize / s.size, 0.35f, 1.f);
        const float grow = std::min(s.size, kLampGlowSize) * std::clamp(0.001f * (std::sqrt(dist2) - 100.f), 0.f, 4.f);
        if (!queueGlow(glows, at, s.colour, std::min(1.f, s.intensity * dim), s.size + grow, 0.f)) break;
    }
    const u32 craft = playerCraft();
    const bool cockpit = playmode::cockpitView();
    for (auto it = s_lights.begin(); it != s_lights.end();) {
        ShipLight& L = it->second;
        const u32 obj = objectOf(L);
        if (!obj && !L.player) {  // (its object went: so does the light)
            it = s_lights.erase(it);
            continue;
        }
        ++it;
        if (!obj || !isOn(L) || !shown(obj)) continue;
        float pos[3], dir[3];
        if (!place(obj, L, pos, dir)) continue;
        float v[3] = {eye[0] - pos[0], eye[1] - pos[1], eye[2] - pos[2]};
        const float dist2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
        if (!(dist2 < kGlowReach2)) continue;
        const float dist = std::sqrt(dist2);
        if (dist > 1e-4f)
            for (float& k : v) k /= dist;
        const float facing = v[0] * dir[0] + v[1] * dir[1] + v[2] * dir[2];
        const float level = blinkLevel(L) * L.brightness;
        if (!(level > 0.f)) continue;
        // a beam (mode 5): faded out as the camera looks down it (|facing| 0.9 .. 1)
        if (L.beam && guestPtr(beams)) {
            const u32 n = rd16(kBeamCount);
            const float along = 1.f - std::clamp(10.f * (std::fabs(facing) - 0.9f), 0.f, 1.f);
            if (n < kMaxBeams && along > 0.f) {
                const u32 b = beams + n * 0x28;
                for (u32 k = 0; k < 3; k++) wrf(b + 4 * k, pos[k]), wrf(b + 0xC + 4 * k, dir[k]);
                wrf(b + 0x18, L.beamLength);
                wrf(b + 0x1C, 0.18f * L.size);
                wrf(b + 0x20, L.beamWidth);
                wrf(b + 0x24, std::min(1.f, level * along));
                wr16(kBeamCount, n + 1);
            }
        }
        if (!L.glow || (L.player && obj == craft && cockpit && !L.cockpit)) continue;
        // the view cone: -1 seen from every side, else full from 0.2 past it (ModelLightsUpdate: 5 x (facing - cone))
        const float view = L.cone <= -1.f ? 1.f : std::clamp(5.f * (facing - L.cone), 0.f, 1.f);
        const float intensity = std::min(1.f, level * view);
        if (!(intensity > 0.f)) continue;
        const float at[3] = {pos[0] + L.push * dir[0], pos[1] + L.push * dir[1], pos[2] + L.push * dir[2]};
        queueGlow(glows, at, L.colour, intensity, 0.5f * L.size, dist);
    }
}

void addGroundLights(Ctx& c) {
    if (s_lights.empty()) return;
    const u32 renderer = rd32(kRenderer), owner = rd32(kDynLightOwner);
    const u32 scratch = control::guestScratch(c);  // (rgba at +0, position at +0x10)
    for (auto& [id, L] : s_lights) {
        if (!L.ground || !isOn(L)) continue;
        const u32 obj = objectOf(L);
        if (!obj || !lit(obj)) continue;
        const float level = blinkLevel(L) * L.brightness;
        if (!(level > 0.f)) continue;
        float pos[3], dir[3];
        if (!place(obj, L, pos, dir)) continue;
        float at[3] = {pos[0] + L.groundAhead * dir[0], pos[1] + L.groundAhead * dir[1], pos[2] + L.groundAhead * dir[2]};
        float fade = 1.f;
        if (L.groundPool) {
            // a pool on the ground: `ahead` along the lamp's heading (flattened), `lift` over the ground there, fading
            // out as the lamp climbs to `reach` over it (the ground under the pool; nothing there: no pool)
            float fx = dir[0], fz = dir[2];
            float h = std::sqrt(fx * fx + fz * fz);
            if (h < 0.05f) continue;  // (pointing straight up or down)
            fx /= h, fz /= h;
            const double x = pos[0] + L.groundAhead * fx, z = pos[2] + L.groundAhead * fz;
            double gy = 0.0;
            if (!worldspawn::groundHeight(c, x, z, gy)) continue;
            const float alt = pos[1] - float(gy);
            if (alt < -2.f || alt > L.groundReach) continue;
            fade = 1.f - std::clamp(alt / L.groundReach, 0.f, 1.f);
            at[0] = float(x), at[1] = float(gy) + L.groundLift, at[2] = float(z);
        }
        const float k3 = std::min(1.f, level) * fade;
        if (!(k3 > 0.01f)) continue;
        for (u32 k = 0; k < 4; k++) wr8(scratch + k, u8(std::clamp(float(L.groundRgba[k]) * (k < 3 ? k3 : 1.f), 0.f, 255.f)));
        for (u32 k = 0; k < 3; k++) wrf(scratch + 0x10 + 4 * k, at[k]);
        control::guestCall(c, gfn::DynLightPointAdd, renderer, owner, 0u, scratch, L.groundRadius, scratch + 0x10);
    }
}

}  // namespace

// The spot lights for the lighting engine's frame (lighting.cpp, game thread, at its marker): view space, as its own
// lights. A ship light's spot is the cone the lamp throws: everything in it (ground, ships, buildings) is lit per pixel,
// fading out towards the cone's edge and with distance. Your own craft's lamps shine in the cockpit view too.
void addSpotLights(const float m[12], std::vector<gfx::FrameLight2>& out) {
    for (auto& [id, L] : s_lights) {
        if (!L.spot || !isOn(L)) continue;
        const u32 obj = objectOf(L);
        if (!obj || !lit(obj)) continue;
        const float level = blinkLevel(L) * L.spotBrightness * L.brightness;
        if (!(level > 0.01f)) continue;
        float pos[3], dir[3];
        if (!place(obj, L, pos, dir)) continue;
        gfx::FrameLight2 l;
        for (int r = 0; r < 3; r++) {
            l.a[r] = m[4 * r] * pos[0] + m[4 * r + 1] * pos[1] + m[4 * r + 2] * pos[2] + m[4 * r + 3];
            l.b[r] = m[4 * r] * dir[0] + m[4 * r + 1] * dir[1] + m[4 * r + 2] * dir[2];
        }
        const float n = std::sqrt(l.b[0] * l.b[0] + l.b[1] * l.b[1] + l.b[2] * l.b[2]);
        if (!(n > 1e-6f)) continue;
        for (float& v : l.b) v /= n;
        l.cone = std::clamp(std::cos(L.spotAngle * 3.14159265f / 180.f), 0.02f, 0.995f);
        l.radius = L.spotRange;
        l.intensity = level;
        for (int c = 0; c < 3; c++) l.rgb[c] = L.spotRgb[c];
        l.kind = 5;
        out.push_back(l);
    }
    // the game's own beams and glows (last caught frame)
    const auto view = [&](const float w[3], float v[3], bool point) {
        for (int r = 0; r < 3; r++) v[r] = m[4 * r] * w[0] + m[4 * r + 1] * w[1] + m[4 * r + 2] * w[2] + (point ? m[4 * r + 3] : 0.f);
    };
    if (s_game.beams)
        for (const GameBeam& b : s_gameBeams) {
            const float k = std::clamp(2.f * b.intensity, 0.f, 1.f) * s_game.beamBrightness;
            if (!(k > 0.01f)) continue;
            gfx::FrameLight2 l;
            view(b.pos, l.a, true);
            view(b.dir, l.b, false);
            const float n = std::sqrt(l.b[0] * l.b[0] + l.b[1] * l.b[1] + l.b[2] * l.b[2]);
            if (!(n > 1e-6f)) continue;
            for (float& v : l.b) v /= n;
            l.cone = std::clamp(std::cos(s_game.beamAngle * 3.14159265f / 180.f), 0.02f, 0.995f);
            l.radius = std::max(s_game.beamMinReach, b.length * s_game.beamReach);
            l.intensity = k;
            l.kind = 5;
            out.push_back(l);
        }
    if (s_game.glows)
        for (const GameGlow& g : s_gameGlows) {
            gfx::FrameLight2 l;
            view(g.pos, l.a, true);
            for (int c = 0; c < 3; c++) l.b[c] = l.a[c], l.rgb[c] = kGlowRgb[g.colour][c];
            l.radius = std::clamp(g.size * s_game.glowRadius, 4.f, 80.f);
            l.intensity = std::min(g.intensity, 1.f) * s_game.glowBrightness;
            l.kind = 5;
            out.push_back(l);
        }
}

// ---- the searchlights' aim -------------------------------------------------------------------------------------------
float wrapPi(float a) {
    a = std::fmod(a, kTwoPi);
    if (a > 3.14159265f) a -= kTwoPi;
    if (a < -3.14159265f) a += kTwoPi;
    return a;
}
void yawPitch(const float d[3], float& yaw, float& pitch) {
    yaw = std::atan2(d[0], d[2]);
    pitch = std::atan2(d[1], std::sqrt(d[0] * d[0] + d[2] * d[2]));
}
// fits yaw = sign x time + offset (sign +-1, circular mean) and pitch = a x tilt + b (least squares) from the samples
void calibrate(u32 handle, LightAim& A) {
    const size_t n = A.ty.size();
    if (n < 24 || A.calibrated || A.failed) return;
    float tMin = 1e9f, tMax = -1e9f, sx = 0, sy = 0;
    for (size_t i = 0; i < n; i++) tMin = std::min(tMin, A.tt[i]), tMax = std::max(tMax, A.tt[i]);
    for (size_t i = 0; i < n; i++) sx += std::cos(A.ty[i]), sy += std::sin(A.ty[i]);
    if (tMax - tMin < 0.3f || std::hypot(sx, sy) / float(n) > 0.8f) return;  // (not swept far enough yet)
    float best = -1.f;
    for (const float sg : {1.f, -1.f}) {
        float cx = 0, cy = 0;
        for (size_t i = 0; i < n; i++) {
            const float o = A.wy[i] - sg * A.ty[i];
            cx += std::cos(o), cy += std::sin(o);
        }
        const float r = std::hypot(cx, cy) / float(n);
        if (r > best) best = r, A.yawSign = sg, A.yawOff = std::atan2(cy, cx);
    }
    double mt = 0, mp = 0;
    for (size_t i = 0; i < n; i++) mt += A.tt[i], mp += A.wp[i];
    mt /= double(n), mp /= double(n);
    double cov = 0, var = 0, err = 0;
    for (size_t i = 0; i < n; i++) cov += (A.tt[i] - mt) * (A.wp[i] - mp), var += (A.tt[i] - mt) * (A.tt[i] - mt);
    A.tiltA = float(cov / var), A.tiltB = float(mp - A.tiltA * mt);
    for (size_t i = 0; i < n; i++) {
        const double e = A.wp[i] - (A.tiltA * A.tt[i] + A.tiltB);
        err += e * e;
    }
    err = std::sqrt(err / double(n));
    const bool good = best > 0.97f && err < 0.08 && std::fabs(A.tiltA) > 0.2f;
    if (!good && n < 240) return;  // (more of the sweep first)
    A.calibrated = good, A.failed = !good;
    logf("shiplights", "searchlight %08X aim %s: yaw = %+.0f x time %+.3f (fit %.3f), pitch = %.3f x tilt %+.3f "
         "(error %.3f rad, %zu samples)", handle, good ? "learned" : "NOT learned (it keeps sweeping)", A.yawSign, A.yawOff,
         best, A.tiltA, A.tiltB, err, n);
}
// where an aimed light wants to look: world yaw / pitch from its lamp; false: no target (or it is gone)
bool aimTarget(u32 obj, LightAim& A, float& yaw, float& pitch) {
    float p[3];
    if (A.kind == 1) {
        const u32 pc = playerCraft();
        if (!pc) return false;
        for (u32 k = 0; k < 3; k++) p[k] = rdf(pc + 0xA8 + 4 * k);
    } else if (A.kind == 2) {
        const u32 o = worldspawn::anyObject(double(A.handle));
        if (!o) return false;
        for (u32 k = 0; k < 3; k++) p[k] = rdf(o + 0xA8 + 4 * k);
    } else if (A.kind == 3) {
        for (u32 k = 0; k < 3; k++) p[k] = A.point[k];
    } else {
        return false;
    }
    float d[3];
    for (u32 k = 0; k < 3; k++) d[k] = p[k] - (A.lampSeen ? A.lamp[k] : rdf(obj + 0xA8 + 4 * k));
    if (!(d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > 1.f)) return false;
    yawPitch(d, yaw, pitch);
    return true;
}

void walkerLights(Ctx& c, u32 obj) {
    if (!env::active() || !guestPtr(obj)) return;
    const u32 vt = rd32(obj + 0x80);
    if (!guestPtr(vt)) return;
    const u32 upd = rd32(vt + 0xC);
    for (const GatedLights& g : kGatedLights)
        if (upd == u32(g.update)) {
            if (rd8(obj + g.cutscene) == 0) control::guestCall(c, gfn::ModelLightsUpdate, obj + g.comp, obj);
            return;
        }
}

void clear() {
    s_lights.clear();
    s_aims.clear();
    s_modelLightsOn.clear();
    s_fxOn.clear();
    s_gameBeams.clear();
    s_gameGlows.clear();
    s_offObjects.clear();
    s_playerOff = false;
    s_levelLights = false;
    s_static.clear();
}

void setStaticGlows(std::vector<StaticGlow>&& glows) { s_static = std::move(glows); }

}  // namespace rt::shiplights

// ---- hooks ---------------------------------------------------------------------------------------------------------------
namespace rt {
// ModelLightsDraw 0x7FC8C9A4 (hle, hooks.txt): beams then glows of the frame's model lights; ours go in the queues first
void hle_ModelLightsDraw(Ctx& c) {
    shiplights::catchGameLights();
    shiplights::addGlowsAndBeams();
    gfn::ModelLightsDraw_orig(c);
}
// RenderFrameBegin 0x7FD29D28 (hle, hooks.txt): once a frame, the render state's new pass (the dynamic light list
// starts empty); the blink clock moves on and the ground lights go into the new list
void hle_RenderFrameBegin(Ctx& c) {
    gfn::RenderFrameBegin_orig(c);
    if (!shiplights::s_gameCaught) shiplights::s_gameBeams.clear(), shiplights::s_gameGlows.clear();  // (none last frame)
    shiplights::s_gameCaught = false;
    shiplights::s_clock += std::clamp(double(bflt(rd32(gaddr::kGameFrameSeconds))), 0.0, 0.25);
    shiplights::addGroundLights(c);
    // asleep walkers (the editor's edit mode, a path rider, world.set_asleep) skip their Update: their lamps from here
    if (env::active())
        for (const u32 obj : worldspawn::asleepObjects()) shiplights::walkerLights(c, obj);
}
// ModelLightsUpdate 0x7FC8BB48 (hle, hooks.txt; lights component r3, object r4): in a custom level an object's own
// model lights run only when switched on: the whole level's (light.set_level_lights) or the object's own
// (light.set_model_lights, the editor's EXTRAS > LIGHTS); the player's craft (the Imperial shuttle flown) by
// light.is_on("player") (the Ship Lights mod sets it from the level's lights, Insert overrides it)
// A host under a custom entity skin (worldspawn::drawSkipped) shows none: its lamps sit on the model it no longer draws.
void hle_ModelLightsUpdate(Ctx& c) {
    using namespace shiplights;
    const u32 obj = c.r[4];
    if (worldspawn::drawSkipped(obj)) return;
    if (env::active() && guestPtr(obj) && !s_modelLightsOn.count(rd32(obj + 0x14))) {
        const bool on = obj == playerCraft() ? !s_playerOff : s_levelLights;
        if (!on) return;
    }
    gfn::ModelLightsUpdate_orig(c);
}
// BalloonEngineFireUpdate 0x7FD0E89C (hle; engine r3): makes the Bespin balloon engine's 3 exhaust fires again when
// gone (handles +0x140..+0x148). In a custom level only with its FX on (fx.set_object_fx); off: they are put out
void hle_BalloonEngineFireUpdate(Ctx& c) {
    const u32 obj = c.r[3];
    if (shiplights::fxOff(obj)) {
        for (u32 i = 0; i < 3; i++) shiplights::putOut(c, obj + 0x140 + 4 * i);
        return;
    }
    gfn::BalloonEngineFireUpdate_orig(c);
}
// MawBaseFlareUpdate 0x7FD0150C (hle; Maw base r3, from its Update / CutsceneUpdate): the refinery top's flare (model
// gfxRefinerytop, +0x1B8 set at creation; fire handle +0x1AC, timer +0x1B4). Custom levels: only with its FX on
void hle_MawBaseFlareUpdate(Ctx& c) {
    const u32 obj = c.r[3];
    if (shiplights::fxOff(obj)) {
        shiplights::putOut(c, obj + 0x1AC);
        return;
    }
    gfn::MawBaseFlareUpdate_orig(c);
}
// OBJacademySearchLight::Update 0x7FCFFC58 (hle, hooks.txt): an aimed searchlight (light.set_game_aim) gets its turn and
// tilt times written first, so the update's own step lands on them; the beams it queues teach which way they turn
void hle_OBJacademySearchLight_Update(Ctx& c) {
    using namespace shiplights;
    const u32 obj = c.r[3];
    const u32 handle = rd32(obj + 0x14);
    const auto it = s_aims.find(handle);
    LightAim* A = it != s_aims.end() ? &it->second : nullptr;
    if (s_levelLights && env::active() && rd8(obj + 0x1E0) == 0) wr8(obj + 0x1E0, 1);  // (its switch: light.set_game_on)
    const bool running = rd8(obj + 0x1E0) != 0;
    float wantYaw = 0.f, wantTilt = 0.f;
    bool aiming = false;
    if (A && running && A->calibrated && A->kind != 0) {
        float yaw, pitch;
        if (aimTarget(obj, *A, yaw, pitch)) {
            const float dt = std::clamp(rdf(gaddr::kGameFrameSeconds), 0.f, 0.25f);
            if (!A->active) {
                A->active = true;
                A->curYaw = rdf(obj + 0x1D4);
                A->curTilt = std::clamp((1.f + std::sin(rdf(obj + 0x1D8))) * kTiltMax * 0.5f, 0.f, kTiltMax);
            }
            const float ty = A->yawSign * (yaw - A->yawOff);
            const float tt = std::clamp((pitch - A->tiltB) / A->tiltA, 0.f, kTiltMax);
            const float step = A->speed * dt;
            A->curYaw += std::clamp(wrapPi(ty - A->curYaw), -step, step);
            A->curYaw = std::fmod(A->curYaw + kTwoPi, kTwoPi);
            A->curTilt += std::clamp(tt - A->curTilt, -step, step);
            wantYaw = A->curYaw, wantTilt = A->curTilt, aiming = true;
            // (the update: ramp +0x1DC up to 1 by the frame time, yaw += ramp x dt, phase += 0.6 x ramp x dt)
            float ramp = rdf(obj + 0x1DC);
            if (ramp < 1.f) ramp = std::min(ramp + dt, 1.f);
            const float u = std::clamp(wantTilt / (kTiltMax * 0.5f) - 1.f, -1.f, 1.f);
            wrf(obj + 0x1D4, wantYaw - ramp * dt);
            wrf(obj + 0x1D8, std::asin(u) - 0.6f * ramp * dt);
        }
    }
    if (A && !aiming) A->active = false;
    const u32 before = rd16(kBeamCount);
    gfn::OBJacademySearchLight_Update_orig(c);
    // the beam it queued this frame: a sample (until learned) and the lamp's place
    if (!running && rd8(obj + 0x1E0) == 0) return;
    const u32 after = rd16(kBeamCount), beams = rd32(kBeams);
    if (after != before + 1 || !guestPtr(beams)) return;
    const u32 e = beams + before * 0x28;
    float pos[3], dir[3];
    for (u32 k = 0; k < 3; k++) pos[k] = rdf(e + 4 * k), dir[k] = rdf(e + 0xC + 4 * k);
    if (!std::isfinite(pos[0] + pos[1] + pos[2] + dir[0] + dir[1] + dir[2])) return;
    LightAim& L = s_aims[handle];
    std::copy(pos, pos + 3, L.lamp);
    L.lampSeen = true;
    if (L.calibrated || L.failed) return;
    float yaw, pitch;
    yawPitch(dir, yaw, pitch);
    const float t0 = rdf(obj + 0x1D4);
    if (!L.ty.empty() && std::fabs(wrapPi(t0 - L.ty.back())) < 0.03f) return;  // (a sample every few degrees of sweep)
    if (L.ty.size() >= 400) L.ty.clear(), L.tt.clear(), L.wy.clear(), L.wp.clear();
    L.ty.push_back(t0);
    L.tt.push_back((1.f + std::sin(rdf(obj + 0x1D8))) * kTiltMax * 0.5f);
    L.wy.push_back(yaw), L.wp.push_back(pitch);
    if (L.ty.size() % 8 == 0) calibrate(handle, L);
}
}  // namespace rt

// ---- Lua: ship lights in the light table ---------------------------------------------------------------------------------
namespace rt::lua::shiplights {
namespace sl = rt::shiplights;
namespace {

bool vec3(const sol::object& o, float out[3]) {
    if (!o.is<sol::table>()) return false;
    const sol::table t = o.as<sol::table>();
    const sol::optional<double> x = t[1], y = t[2], z = t[3];
    const sol::optional<double> xn = t["x"], yn = t["y"], zn = t["z"];
    const double v[3] = {x ? *x : xn ? *xn : NAN, y ? *y : yn ? *yn : NAN, z ? *z : zn ? *zn : NAN};
    for (int c = 0; c < 3; c++)
        if (!std::isfinite(v[c])) return false;
    for (int c = 0; c < 3; c++) out[c] = float(v[c]);
    return true;
}
bool has(const sol::table& t, const char* key) {
    const sol::object o = t[key];
    return o.valid() && o.get_type() != sol::type::lua_nil;
}
const char* const kColours[5] = {"white", "blue", "green", "red", "yellow"};
// a glow colour: one of the 5 names (or 0-4), or "#rrggbb" -> the nearest of them
bool glowColour(const sol::object& o, int& out) {
    if (o.is<double>()) {
        const int v = int(o.as<double>());
        if (v < 0 || v > 4) return false;
        return out = v, true;
    }
    if (!o.is<std::string>()) return false;
    const std::string s = o.as<std::string>();
    for (int i = 0; i < 5; i++)
        if (s == kColours[i]) return out = i, true;
    unsigned v = 0;
    if (s.size() != 7 || s[0] != '#' || std::sscanf(s.c_str() + 1, "%6x", &v) != 1) return false;
    const float rgb[3] = {float((v >> 16) & 0xFF), float((v >> 8) & 0xFF), float(v & 0xFF)};
    const float ref[5][3] = {{255, 255, 255}, {80, 140, 255}, {80, 255, 110}, {255, 50, 40}, {255, 220, 60}};
    const float top = std::max({rgb[0], rgb[1], rgb[2], 1.f});
    float best = 1e9f;
    for (int i = 0; i < 5; i++) {
        float d = 0;
        for (int k = 0; k < 3; k++) d += (rgb[k] * 255.f / top - ref[i][k]) * (rgb[k] * 255.f / top - ref[i][k]);
        if (d < best) best = d, out = i;
    }
    return true;
}
bool rgba(const sol::object& o, u8 out[4]) {
    if (!o.is<std::string>()) return false;
    const std::string s = o.as<std::string>();
    unsigned v = 0;
    if (s.size() != 7 || s[0] != '#' || std::sscanf(s.c_str() + 1, "%6x", &v) != 1) return false;
    out[0] = u8(v >> 16), out[1] = u8(v >> 8), out[2] = u8(v), out[3] = 255;
    return true;
}
double num(const sol::table& t, const char* key, double def, double lo, double hi) {
    const sol::optional<double> v = t[key];
    return v && std::isfinite(*v) ? std::clamp(*v, lo, hi) : def;
}

// fills a ship light from a light.add / light.set table (fields left out stay); "" or why
std::string apply(const sol::table& t, sl::ShipLight& L, bool adding) {
    if (has(t, "follow")) {
        const sol::object o = t["follow"];
        if (o.is<std::string>() && o.as<std::string>() == "player") {
            L.player = true, L.handle = 0;
        } else if (o.is<double>()) {
            const u32 obj = rt::worldspawn::anyObject(o.as<double>());
            if (!obj) return "follow: no such object (gone?)";
            L.player = false, L.handle = rd32(obj + 0x14);
        } else {
            return "follow must be an object (world.spawn / world.objects handle) or \"player\"";
        }
    } else if (adding) {
        return "a ship light needs follow = object (or \"player\")";
    }
    for (const char* key : {"pos", "offset"})
        if (has(t, key) && !vec3(t[key], L.off)) return std::string(key) + " must be { x, y, z } (the object's right, up, forward)";
    if (has(t, "dir")) {
        if (!vec3(t["dir"], L.dir)) return "dir must be { x, y, z } (the object's right, up, forward)";
        const float n = std::sqrt(L.dir[0] * L.dir[0] + L.dir[1] * L.dir[1] + L.dir[2] * L.dir[2]);
        if (!(n > 1e-6f)) return "dir must not be 0";
        for (float& v : L.dir) v /= n;
    }
    if (has(t, "pos") || has(t, "offset") || has(t, "dir")) L.boneReady = false;  // (its node offsets found again)
    if (has(t, "node")) {
        // node = a model node it rides (a walker's head: the AT-AT's is 0x93), "auto" = the node nearest pos, false = none
        const sol::object o = t["node"];
        if (o.is<std::string>() && o.as<std::string>() == "auto") L.bone = -1;
        else if (o.is<bool>() && !o.as<bool>()) L.bone = 0;
        else if (o.is<double>() && o.as<double>() >= 1 && o.as<double>() <= 255) L.bone = int(o.as<double>());
        else return "node must be a model node (1 - 255), \"auto\" or false";
        L.boneReady = false;
    }
    if (has(t, "node_pos")) {
        // node_pos / node_dir: its spot and direction in that node's own axes (nodes.list's px .. pnz: where it was placed
        // on the part), used as they are instead of worked out from pos as the model first stands
        if (L.bone <= 0) return "node_pos needs node = a model node (1 - 255)";
        if (!vec3(t["node_pos"], L.boneOff)) return "node_pos must be { x, y, z } (the node's own axes)";
        float d[3] = {0.f, 0.f, 1.f};
        if (has(t, "node_dir") && !vec3(t["node_dir"], d)) return "node_dir must be { x, y, z } (the node's own axes)";
        const float n = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (!(n > 1e-6f)) return "node_dir must not be 0";
        for (int k = 0; k < 3; k++) L.boneDir[k] = d[k] / n;
        L.boneReady = true;
    }
    if (has(t, "glow")) {
        const sol::object o = t["glow"];
        if (o.get_type() == sol::type::boolean) {
            L.glow = o.as<bool>();
        } else if (o.is<sol::table>()) {
            const sol::table g = o.as<sol::table>();
            L.glow = true;
            if (has(g, "colour") && !glowColour(g["colour"], L.colour)) return "glow.colour: white, blue, green, red, yellow (or \"#rrggbb\")";
            if (has(g, "color") && !glowColour(g["color"], L.colour)) return "glow.color: white, blue, green, red, yellow (or \"#rrggbb\")";
            L.size = float(num(g, "size", L.size, 0.05, 200.0));
            L.push = float(num(g, "push", L.push, -50.0, 50.0));
            L.cone = float(num(g, "cone", L.cone, -1.0, 1.0));
        } else {
            return "glow must be a table or false";
        }
    }
    L.brightness = float(num(t, "brightness", L.brightness, 0.0, 4.0));
    if (has(t, "blink")) {
        const sol::object o = t["blink"];
        if (o.get_type() == sol::type::boolean) {
            L.blink = o.as<bool>();
        } else if (o.is<sol::table>()) {
            const sol::table b = o.as<sol::table>();
            L.blink = true;
            L.tOff = float(num(b, "off", L.tOff, 0.0, 60.0));
            L.tIn = float(num(b, "fade_in", L.tIn, 0.0, 60.0));
            L.tOn = float(num(b, "on", L.tOn, 0.0, 60.0));
            L.tOutF = float(num(b, "fade_out", L.tOutF, 0.0, 60.0));
            const double cycle = double(L.tOff) + L.tIn + L.tOn + L.tOutF;
            const sol::object s = b["start"];
            if (s.is<double>()) L.phase = float(s.as<double>());
            else if (s.is<std::string>() && s.as<std::string>() == "on") L.phase = L.tOff + L.tIn;
            else if (s.is<std::string>() && s.as<std::string>() == "random")
                L.phase = float(std::uniform_real_distribution<double>(0.0, std::max(cycle, 1e-3))(sl::s_rng));
            else if (s.is<std::string>() && s.as<std::string>() == "off") L.phase = 0.f;
            else if (s.valid() && s.get_type() != sol::type::lua_nil)
                return "blink.start: \"on\", \"off\", \"random\" or seconds into the cycle";
        } else {
            return "blink must be a table or false";
        }
    }
    if (has(t, "beam")) {
        const sol::object o = t["beam"];
        if (o.get_type() == sol::type::boolean) {
            L.beam = o.as<bool>();
        } else if (o.is<sol::table>()) {
            const sol::table b = o.as<sol::table>();
            L.beam = true;
            L.beamLength = float(num(b, "length", L.beamLength, 0.1, 500.0));
            L.beamWidth = float(num(b, "width", L.beamWidth, 0.01, 50.0));
        } else {
            return "beam must be a table or false";
        }
    }
    if (has(t, "ground")) {
        const sol::object o = t["ground"];
        if (o.get_type() == sol::type::boolean) {
            L.ground = o.as<bool>();
        } else if (o.is<sol::table>()) {
            const sol::table g = o.as<sol::table>();
            L.ground = true;
            L.groundRadius = float(num(g, "radius", L.groundRadius, 1.0, 2000.0));
            L.groundAhead = float(num(g, "ahead", L.groundAhead, -500.0, 500.0));
            if (const sol::optional<bool> v = g["pool"]) L.groundPool = *v;
            L.groundReach = float(num(g, "reach", L.groundReach, 1.0, 2000.0));
            L.groundLift = float(num(g, "lift", L.groundLift, 0.0, 200.0));
            if (has(g, "colour") && !rgba(g["colour"], L.groundRgba)) return "ground.colour must be \"#rrggbb\"";
            if (has(g, "color") && !rgba(g["color"], L.groundRgba)) return "ground.color must be \"#rrggbb\"";
        } else {
            return "ground must be a table or false";
        }
    }
    if (has(t, "spot")) {
        const sol::object o = t["spot"];
        if (o.is<bool>() && !o.as<bool>()) L.spot = false;
        else if (o.is<bool>()) L.spot = true;
        else if (o.is<sol::table>()) {
            const sol::table s = o.as<sol::table>();
            L.spot = true;
            L.spotRange = float(num(s, "range", L.spotRange, 5.0, 5000.0));
            L.spotAngle = float(num(s, "angle", L.spotAngle, 2.0, 85.0));
            L.spotBrightness = float(num(s, "brightness", L.spotBrightness, 0.0, 8.0));
            for (const char* key : {"colour", "color"})
                if (has(s, key)) {
                    u8 c[4];
                    if (!rgba(s[key], c)) return std::string("spot.") + key + " must be \"#rrggbb\"";
                    for (int k = 0; k < 3; k++) L.spotRgb[k] = c[k] / 255.f;
                }
        } else return "spot must be { range, angle, brightness, colour } or false";
    }
    if (const sol::optional<bool> v = t["on"]) L.on = *v;
    if (const sol::optional<bool> v = t["cockpit"]) L.cockpit = *v;
    if (!L.glow && !L.beam && !L.ground && !L.spot) return "nothing to show: glow, beam, ground or spot";
    return "";
}
sol::table vecTable(sol::state_view lv, const float v[3]) { return lv.create_table_with(1, v[0], 2, v[1], 3, v[2]); }

}  // namespace

bool isShipSpec(const sol::table& spec) {
    return has(spec, "glow") || has(spec, "beam") || has(spec, "ground") || has(spec, "blink") || has(spec, "spot");
}
bool isShipId(unsigned id) { return id >= kFirstId; }

unsigned add(const sol::table& spec, std::string& why) {
    if (sl::s_lights.size() >= 1024) return why = "1024 ship lights at most", 0;
    sl::ShipLight L;
    why = apply(spec, L, true);
    if (!why.empty()) return 0;
    const u32 id = sl::s_next++;
    sl::s_lights[id] = L;
    return id;
}
std::string set(unsigned id, const sol::table& spec) {
    const auto it = sl::s_lights.find(id);
    if (it == sl::s_lights.end()) return "no such light";
    sl::ShipLight L = it->second;
    if (std::string why = apply(spec, L, false); !why.empty()) return why;
    it->second = L;
    return "";
}
bool remove(unsigned id) { return sl::s_lights.erase(id) > 0; }
void clear() { sl::clear(); }

sol::object get(unsigned id, sol::state_view lv) {
    const auto it = sl::s_lights.find(id);
    if (it == sl::s_lights.end()) return sol::make_object(lv, sol::lua_nil);
    const sl::ShipLight& L = it->second;
    sol::table out = lv.create_table();
    out["id"] = id;
    if (L.player) out["follow"] = "player";
    else out["follow"] = double(L.handle);
    out["pos"] = vecTable(lv, L.off);
    out["dir"] = vecTable(lv, L.dir);
    if (L.bone > 0) out["node"] = L.bone;
    else if (L.bone < 0) out["node"] = "auto";
    out["brightness"] = L.brightness;
    out["on"] = L.on;
    if (L.glow) out["glow"] = lv.create_table_with("colour", kColours[L.colour], "size", L.size, "push", L.push, "cone", L.cone);
    if (L.blink) out["blink"] = lv.create_table_with("off", L.tOff, "fade_in", L.tIn, "on", L.tOn, "fade_out", L.tOutF, "start", L.phase);
    if (L.beam) out["beam"] = lv.create_table_with("length", L.beamLength, "width", L.beamWidth);
    if (L.ground) {
        char hex[8];
        std::snprintf(hex, sizeof hex, "#%02x%02x%02x", L.groundRgba[0], L.groundRgba[1], L.groundRgba[2]);
        out["ground"] = lv.create_table_with("radius", L.groundRadius, "ahead", L.groundAhead, "colour", std::string(hex),
                                             "pool", L.groundPool, "reach", L.groundReach, "lift", L.groundLift);
    }
    if (L.spot) {
        char hex[8];
        std::snprintf(hex, sizeof hex, "#%02x%02x%02x", int(L.spotRgb[0] * 255.f + .5f), int(L.spotRgb[1] * 255.f + .5f),
                      int(L.spotRgb[2] * 255.f + .5f));
        out["spot"] = lv.create_table_with("range", L.spotRange, "angle", L.spotAngle, "brightness", L.spotBrightness,
                                           "colour", std::string(hex));
    }
    return out;
}
void listInto(sol::table& out, int& n, double objectOrZero) {
    // (0: every ship light; -1: the ones riding "player")
    u32 handle = 0;
    bool player = objectOrZero < 0;
    if (objectOrZero > 0) {
        const u32 obj = rt::worldspawn::anyObject(objectOrZero);
        if (!obj) return;
        handle = rd32(obj + 0x14);
        player = obj == sl::playerCraft();
    }
    for (const auto& [id, L] : sl::s_lights)
        if (objectOrZero == 0 || (L.player ? player : (handle && L.handle == handle))) out[++n] = id;
}

void bind(sol::state& lua) {
    sol::table t = ::rt::lua::apiTable(lua.lua_state(), "light");
    // light.set_on(object | "player", on): every ship light on that object, and the ones added to it later, on / off
    // (the Ship Editor's LIGHTS button). true, or false and why.
    t["set_on"] = [](sol::object o, bool on, sol::this_state ts) -> std::tuple<bool, sol::object> {
        if (o.is<std::string>() && o.as<std::string>() == "player") {
            sl::s_playerOff = !on;
            return {true, sol::make_object(ts, sol::lua_nil)};
        }
        const u32 obj = o.is<double>() ? rt::worldspawn::anyObject(o.as<double>()) : 0;
        if (!obj) return {false, sol::make_object(ts, std::string("light.set_on: no such object"))};
        const u32 h = rd32(obj + 0x14);
        if (on) sl::s_offObjects.erase(h);
        else sl::s_offObjects.insert(h);
        if (obj == sl::playerCraft()) sl::s_playerOff = !on;
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    // light.set_game_lights{ beams = true, beam_reach = 6 (x the beam's length, at least beam_min_reach 150),
    // beam_angle = 18, beam_brightness = 1.5, glows = true, glow_radius = 6 (x the glow's size), glow_brightness = 0.6 }:
    // the game's own model lights (the Academy's searchlights and runway lights, the AT-AT / AT-PT lamps, the tanker...)
    // as real lights of the lighting engine (custom levels): beams throw a cone, glows light round them. Fields left out
    // stay. light.get_game_lights() -> that table.
    t["set_game_lights"] = [](sol::table s) {
        auto& g = sl::s_game;
        const auto num = [&](const char* k, float& v, float lo, float hi) {
            if (const sol::optional<double> d = s[k]) v = std::clamp(float(*d), lo, hi);
        };
        if (const sol::optional<bool> b = s["beams"]) g.beams = *b;
        if (const sol::optional<bool> b = s["glows"]) g.glows = *b;
        num("beam_reach", g.beamReach, 0.5f, 100.f);
        num("beam_min_reach", g.beamMinReach, 5.f, 3000.f);
        num("beam_angle", g.beamAngle, 2.f, 85.f);
        num("beam_brightness", g.beamBrightness, 0.f, 8.f);
        num("glow_radius", g.glowRadius, 0.5f, 50.f);
        num("glow_brightness", g.glowBrightness, 0.f, 8.f);
    };
    // light.set_game_on(obj, on = true) -> true, or false and why: switches on an object's own model lights that wait
    // for its mission's script (the Academy's searchlights: OBJacademySearchLight::Update 7FCFFC58 runs its lights only
    // once +0x1E0 is set, which it does when the mission flag in its placement record (+0xEC config +0x84) comes on; a
    // custom level's have none, so they stay dark). light.is_game_on(obj) -> on, or nil for an object without such a switch.
    t["set_game_on"] = [](double h, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        const u32 obj = rt::worldspawn::anyObject(h);
        if (!obj) return {false, "light.set_game_on: no such object"};
        for (const auto& s : sl::kGameSwitches)
            if (rd32(obj + 0x80) == s.vtable) {
                wr8(obj + s.offset, on.value_or(true) ? 1 : 0);
                return {true, ""};
            }
        return {false, "light.set_game_on: this object has no light switch (only the Academy searchlights so far)"};
    };
    t["is_game_on"] = [](double h, sol::this_state ts) -> sol::object {
        const u32 obj = rt::worldspawn::anyObject(h);
        if (obj)
            for (const auto& s : sl::kGameSwitches)
                if (rd32(obj + 0x80) == s.vtable) return sol::make_object(ts, rd8(obj + s.offset) != 0);
        return sol::make_object(ts, sol::lua_nil);
    };
    // light.set_game_aim(obj, target, { speed = 90 }) -> true, or false and why: points an object's own moving model
    // light (so far the Academy searchlights) at target: "player" (your craft), an object, or { x, y, z }; false / nil
    // lets it sweep again. speed: degrees a second. The light first learns which way its head turns from its sweep (a
    // few seconds after it comes on); until then it sweeps. light.get_game_aim(obj) -> { learned, aiming, samples } or nil
    t["set_game_aim"] = [](double h, sol::object target, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        const u32 obj = rt::worldspawn::anyObject(h);
        if (!obj) return {false, "light.set_game_aim: no such object"};
        if (rd32(obj + 0x80) != sl::kSearchLightVt) return {false, "light.set_game_aim: only the Academy searchlights so far"};
        sl::LightAim& A = sl::s_aims[rd32(obj + 0x14)];
        if (target.is<std::string>() && target.as<std::string>() == "player") {
            A.kind = 1;
        } else if (target.is<double>()) {
            const u32 o = rt::worldspawn::anyObject(target.as<double>());
            if (!o) return {false, "light.set_game_aim: no such target object"};
            A.kind = 2, A.handle = rd32(o + 0x14);
        } else if (target.is<sol::table>()) {
            if (!vec3(target, A.point)) return {false, "light.set_game_aim: a point is { x, y, z }"};
            A.kind = 3;
        } else if (target.get_type() == sol::type::lua_nil || target.get_type() == sol::type::none ||
                   (target.is<bool>() && !target.as<bool>())) {
            A.kind = 0;
        } else {
            return {false, "light.set_game_aim: target is \"player\", an object, { x, y, z } or false"};
        }
        if (opts)
            if (const sol::optional<double> d = (*opts)["speed"]) A.speed = std::clamp(float(*d), 1.f, 720.f) * 0.0174533f;
        return {true, ""};
    };
    t["get_game_aim"] = [](double h, sol::this_state ts) -> sol::object {
        const u32 obj = rt::worldspawn::anyObject(h);
        if (!obj || rd32(obj + 0x80) != sl::kSearchLightVt) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lv(ts);
        sol::table o = lv.create_table();
        const auto it = sl::s_aims.find(rd32(obj + 0x14));
        o["learned"] = it != sl::s_aims.end() && it->second.calibrated;
        o["failed"] = it != sl::s_aims.end() && it->second.failed;
        o["aiming"] = it != sl::s_aims.end() && it->second.active;
        o["samples"] = it != sl::s_aims.end() ? int(it->second.ty.size()) : 0;
        return o;
    };
    // light.set_model_lights(obj, on = true) -> true, or false and why: an object's own model lights (its lamps,
    // blinkers, searchlight beam, and the light they cast) on / off in a custom level, where they are off until switched
    // on (the level editor's EXTRAS > LIGHTS); original missions keep theirs. light.get_model_lights(obj) -> on, has (has:
    // its kind has model lights at all), or nil for no such object
    t["set_model_lights"] = [](double h, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        const u32 obj = rt::worldspawn::anyObject(h);
        if (!obj) return {false, "light.set_model_lights: no such object"};
        if (!sl::hasModelLights(obj)) return {false, "light.set_model_lights: this object has no model lights"};
        if (on.value_or(true)) sl::s_modelLightsOn.insert(rd32(obj + 0x14));
        else sl::s_modelLightsOn.erase(rd32(obj + 0x14));
        return {true, ""};
    };
    // light.set_level_lights(on = true) / light.is_level_lights(): the whole custom level's lights: every object's own
    // model lights (as light.set_model_lights on each) and the Academy searchlights switched on (light.set_game_on).
    // The player's craft's own go by light.is_on("player"). Off at every level load; original missions keep the game's own.
    // Mods that add lights can follow it (Ship Lights: your craft's and the ships' lamps). The level editor's WORLD >
    // LIGHTING > LEVEL LIGHTS keeps it in level.json (editor_data "level_lights")
    t["set_level_lights"] = [](sol::optional<bool> on) { sl::s_levelLights = on.value_or(true); };
    t["is_level_lights"] = []() { return sl::s_levelLights; };
    t["get_model_lights"] = [](double h) -> std::tuple<sol::optional<bool>, sol::optional<bool>> {
        const u32 obj = rt::worldspawn::anyObject(h);
        if (!obj) return {sol::nullopt, sol::nullopt};
        return {sl::s_modelLightsOn.count(rd32(obj + 0x14)) > 0, sl::hasModelLights(obj)};
    };
    // fx.set_object_fx(obj, on = true) -> true, or false and why: the fires an object keeps burning by itself, undamaged
    // (the Bespin balloon engine's exhausts, the Maw refinery top's flare), on / off. In a custom level they are off until
    // switched on (the level editor's EXTRAS > FX); original missions keep theirs. fx.get_object_fx(obj) -> on, has (has:
    // it has such fires at all), or nil for no such object
    sol::table fxt = ::rt::lua::apiTable(lua.lua_state(), "fx");
    fxt["set_object_fx"] = [](double h, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        const u32 obj = rt::worldspawn::anyObject(h);
        if (!obj) return {false, "fx.set_object_fx: no such object"};
        if (!sl::hasObjectFx(obj)) return {false, "fx.set_object_fx: this object has no effects of its own"};
        if (on.value_or(true)) sl::s_fxOn.insert(rd32(obj + 0x14));
        else sl::s_fxOn.erase(rd32(obj + 0x14));
        return {true, ""};
    };
    fxt["get_object_fx"] = [](double h) -> std::tuple<sol::optional<bool>, sol::optional<bool>> {
        const u32 obj = rt::worldspawn::anyObject(h);
        if (!obj) return {sol::nullopt, sol::nullopt};
        return {sl::s_fxOn.count(rd32(obj + 0x14)) > 0, sl::hasObjectFx(obj)};
    };
    t["get_game_lights"] = [](sol::this_state ts) {
        const auto& g = sl::s_game;
        sol::state_view lv(ts);
        sol::table o = lv.create_table();
        o["beams"] = g.beams, o["glows"] = g.glows, o["beam_reach"] = g.beamReach, o["beam_min_reach"] = g.beamMinReach;
        o["beam_angle"] = g.beamAngle, o["beam_brightness"] = g.beamBrightness, o["glow_radius"] = g.glowRadius;
        o["glow_brightness"] = g.glowBrightness;
        return o;
    };
    // light.is_on(object | "player") -> false when light.set_on turned its lights off
    t["is_on"] = [](sol::object o) -> bool {
        if (o.is<std::string>() && o.as<std::string>() == "player") return !sl::s_playerOff;
        const u32 obj = o.is<double>() ? rt::worldspawn::anyObject(o.as<double>()) : 0;
        if (!obj) return true;
        if (obj == sl::playerCraft() && sl::s_playerOff) return false;
        return sl::s_offObjects.count(rd32(obj + 0x14)) == 0;
    };
}

}  // namespace rt::lua::shiplights
