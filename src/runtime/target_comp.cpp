// Rebel Strike's targeting computer locks: see target_comp.h and RS-WEAPONS.md 2d.
#include "target_comp.h"
#include "control.h"
#include "custom_sound.h"
#include "object_track.h"
#include "game_addrs.h"
#include "hud_panels.h"
#include "mod_list.h"
#include "mouse_flight.h"
#include "objects.h"
#include "rs_import.h"
#include "runtime.h"
#include "wingmen_ext.h"
#include "game_funcs.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace rt::targetcomp {
namespace {
constexpr u32 kNone = 0xFFFFFFFFu;
constexpr double kPi = 3.14159265358979;

// RS TargetComp's lock entry: the target and the arrows' animation (1 -> 0)
struct Lock {
    u32 handle = kNone, obj = 0;
    double anim = 1;
};
std::vector<Lock> s_locks;  // oldest first (game thread)
u32 s_pick = kNone;         // TargetComp_PickAlongAim's last pick
double s_pickT = 0;         // time on it since its last lock (or since picked)
bool s_pickLocked = false;  // it has taken a lock since it was picked (the next one waits 0.1 s, the first 0.01 s)
double s_tcFade = 0;        // the targeting computer view's fade (TargetComp_UpdateView? +0x528, 3 / s)
u32 s_tcLast = 0;           // stats +0x2C (targeting computer seconds) last frame: it counts while the view is on

// what the render thread draws: each lock's target point and its animation
struct Mark {
    float pos[3];
    float anim;
    bool extra;  // a second or later lock on the same target
};
std::mutex s_mu;
std::vector<Mark> s_marks;  // (s_mu)
std::atomic<float> s_white{0.f};

// the RS arrow textures, made once on a worker thread (rs_import "png@hud_lckarw_*"); "" when there is no disc
const char* const kArrows[4] = {"hud_lckarw_t", "hud_lckarw_r", "hud_lckarw_b", "hud_lckarw_l"};
std::atomic<int> s_texState{0};  // 0 not asked, 1 making, 2 done
std::string s_texPath[4];        // (written before s_texState = 2)

void makeTextures() {
    if (s_texState.load() != 0) return;
    s_texState = 1;
    const std::filesystem::path dir = rsimport::cacheDir();
    if (dir.empty()) {
        s_texState = 2;
        return;
    }
    std::thread([dir] {
        for (int i = 0; i < 4; i++) {
            const rsimport::Made m = rsimport::make(std::string("png@") + kArrows[i], dir);
            if (m.kind == rsimport::Kind::Texture) {
                const auto u8 = m.path.u8string();
                s_texPath[i] = std::string(u8.begin(), u8.end());
            }
            else logf("target_comp", "rs:png@%s: %s (plain arrows instead)", kArrows[i], m.why.c_str());
        }
        s_texState = 2;
    }).detach();
}

// handle -> object (0: gone), the game's HandleToObject
u32 objectOf(Ctx& c, u32 scratch, u32 h) {
    if (h == kNone || h == 0) return 0;
    const u32 o = ::rt::control::guestCall(c, gfn::HandleToObject, {h}, {}, scratch);
    return guestPtr(o) ? o : 0;
}

double health(u32 obj) {
    if (track::isCraft(obj)) {
        const float hp = pkf(obj + 0x6F4);
        return std::isfinite(hp) ? hp : 0.0;
    }
    return double(s32(rd32(obj + 0xE4)));
}

// the object's bound sphere centre (the model instance's cache, as wingman_cmd.cpp centreOf); else its position
void centreOf(u32 obj, float out[3]) {
    constexpr gaddr::GameAddr kModelInstTable{0x7FDE9AD0u};
    for (u32 k = 0; k < 3; k++) out[k] = pkf(obj + 0xA8 + 4 * k);
    const u32 h = rd32(obj + 0xC8);
    if (!h || h == kNone) return;
    const u32 gens = rd32(kModelInstTable + 0x3428), ptrs = rd32(kModelInstTable + 0x3424);
    if (!guestPtr(gens) || !guestPtr(ptrs)) return;
    const u32 slot = (h & 0xFFF) * 4;
    if (rd32(gens + slot) != (h >> 12)) return;
    const u32 inst = rd32(ptrs + slot);
    if (!guestPtr(inst)) return;
    float c[3], d2 = 0;
    for (u32 k = 0; k < 3; k++) c[k] = pkf(inst + 0x1B8 + 4 * k), d2 += (c[k] - out[k]) * (c[k] - out[k]);
    const float r = pkf(inst + 0x1C4);
    if (!(r > 0.05f && r < 5000.f) || !std::isfinite(d2) || std::sqrt(d2) > r * 2 + 50) return;
    for (int k = 0; k < 3; k++) out[k] = c[k];
}

bool isWingman(u32 handle) {
    return handle != kNone && (handle == rd32(gaddr::kWingmen + 0x18) || handle == rd32(gaddr::kWingmen + 0x1C) || wingext::isExtra(handle));
}

// RS's world ray (the lock needs a clear line): CollisionRay 7FCACF80 (start, unit direction, mask 0xC: the terrain
// and the static world), as sonic_mine.cpp's line of sight
bool clearLine(Ctx& c, u32 scratch, const float from[3], const float to[3]) {
    float v[3];
    for (int k = 0; k < 3; k++) v[k] = to[k] - from[k];
    const double dist = std::sqrt(double(v[0]) * v[0] + double(v[1]) * v[1] + double(v[2]) * v[2]);
    if (!(dist > 1.0)) return true;
    for (u32 k = 0; k < 3; k++) wrf(scratch + 0x10 + 4 * k, from[k]), wrf(scratch + 0x20 + 4 * k, v[k] / dist);
    const u32 hit = ::rt::control::guestCall(c, gfn::CollisionRay, {scratch + 0x10, scratch + 0x20, 0xC, scratch + 0x30, 0, 0, 0, 0}, {dist}, scratch);
    if (!(hit & 0xFF)) return true;
    double hd2 = 0;
    for (u32 k = 0; k < 3; k++) {
        const double e = double(pkf(scratch + 0x30 + 4 * k)) - from[k];
        hd2 += e * e;
    }
    return !std::isfinite(hd2) || std::sqrt(hd2) >= dist - 15.0;  // (what it hit is the target's own ground, near it)
}

// TargetComp_PickAlongAim: the enemy fighter nearest the aim line in front of the camera within range (kNone: none)
u32 pickAlongAim(double range, bool all, u32 craft, float eye[3], u32* objOut) {
    mouse::View v;
    float dir[3];
    if (!mouse::aimRay(eye, dir)) {
        if (!mouse::view(v) || !v.valid) return kNone;
        for (int k = 0; k < 3; k++) eye[k] = v.eye[k], dir[k] = -v.back[k];
    }
    const u32 mine = rd32(craft + 8);
    double best = 1e30;
    u32 pick = kNone;
    for (const track::ObjectInfo& o : track::trackedObjects()) {
        if (!guestPtr(o.ptr) || o.ptr == craft) continue;
        const u32 team = rd32(o.ptr + 8);
        if (!((team == 1 || team == 2) && (mine == 1 || mine == 2) && team != mine)) continue;  // (enemies only)
        const u32 cls = o.cls ? o.cls : track::objectClass(o.ptr);
        if (!all && !o.craft && objects::classGroup(cls) != "starship") continue;  // (RS: the craft lists, fighters)
        const u32 h = rd32(o.ptr + 0x14);
        if (h == kNone || h == 0 || isWingman(h) || health(o.ptr) <= 0) continue;
        float p[3];
        centreOf(o.ptr, p);
        const double d[3] = {double(p[0]) - eye[0], double(p[1]) - eye[1], double(p[2]) - eye[2]};
        const double len = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        const double t = d[0] * dir[0] + d[1] * dir[1] + d[2] * dir[2];
        if (!(len > 1.0) || len > range || t <= 0) continue;  // (in front of the camera, in range)
        const double score = len * (len - t);
        if (score < best) best = score, pick = h, *objOut = o.ptr;
    }
    return pick;
}

int locksOn(u32 handle) {
    return int(std::count_if(s_locks.begin(), s_locks.end(), [&](const Lock& l) { return l.handle == handle; }));
}

void publish(Ctx& c, u32 scratch) {
    std::vector<Mark> marks;
    std::vector<u32> seen;
    for (const Lock& l : s_locks) {
        Mark m;
        const u32 obj = objectOf(c, scratch, l.handle);
        if (!obj) continue;
        centreOf(obj, m.pos);
        m.anim = float(l.anim);
        m.extra = std::find(seen.begin(), seen.end(), l.handle) != seen.end();
        seen.push_back(l.handle);
        marks.push_back(m);
    }
    std::lock_guard lk(s_mu);
    s_marks = std::move(marks);
}
}  // namespace

void update(Ctx& c, double dt, const Params& p) {
    const u32 craft = rd32(gaddr::kPlayer);
    if (!guestPtr(craft)) return clear();
    makeTextures();
    // TargetComp_UpdateView?: the targeting computer view fades the arrows to white (its seconds count while it is on)
    const u32 tc = rd32(gaddr::kStats + 0x2C);
    s_tcFade = std::clamp(s_tcFade + (tc != s_tcLast ? 3.0 : -3.0) * dt, 0.0, 1.0);
    s_tcLast = tc;
    s_white = float(s_tcFade);
    const u32 scratch = (c.r[1] - 0x100u) & ~0xFu;  // ray start +0x10, direction +0x20, hit +0x30
    // the arrows' animation; locks on dead targets go (TargetComp_RemoveLock)
    std::erase_if(s_locks, [&](Lock& l) {
        l.anim = std::max(0.0, l.anim - 4.0 * dt);
        const u32 obj = objectOf(c, scratch, l.handle);
        return !obj || health(obj) <= 0;
    });
    if (p.lockMode && p.room > 0) {
        float eye[3];
        u32 obj = 0;
        const u32 pick = pickAlongAim(p.range, p.allTargets, craft, eye, &obj);
        if (pick != s_pick) s_pick = pick, s_pickT = 0, s_pickLocked = false;
        if (pick != kNone && obj) {
            s_pickT += dt;
            const double wait = s_pickLocked ? 0.1 : 0.01;
            const int on = locksOn(pick);
            const bool wants = p.damagePerLock <= 0 ? on == 0 : double(on) * p.damagePerLock < health(obj);
            if (s_pickT >= wait && wants) {
                float at[3];
                centreOf(obj, at);
                if (clearLine(c, scratch, eye, at)) {
                    s_pickT = 0;
                    // a full list drops its oldest lock (TargetComp_AddLock); a list of only this target keeps it
                    while (int(s_locks.size()) >= p.room && !s_locks.empty() && on < p.room) s_locks.erase(s_locks.begin());
                    if (int(s_locks.size()) < p.room) {
                        s_locks.push_back({pick, obj, 1.0});
                        s_pickLocked = true;
                        if (!p.lockSound.empty()) csound::play(p.lockSound);  // (RS "targeting_computer_lockon")
                    }
                }
            }
        }
    } else {
        s_pick = kNone, s_pickT = 0, s_pickLocked = false;
        while (p.room >= 0 && int(s_locks.size()) > std::max(0, p.room)) s_locks.erase(s_locks.begin());  // (less ammo)
    }
    publish(c, scratch);
}

std::vector<u32> takeLocks() {
    std::vector<u32> out;
    for (const Lock& l : s_locks) out.push_back(l.handle);
    s_locks.clear();
    s_pick = kNone, s_pickT = 0, s_pickLocked = false;
    std::lock_guard lk(s_mu);
    s_marks.clear();
    return out;
}

size_t count() { return s_locks.size(); }

void clear() {
    s_locks.clear();
    s_pick = kNone, s_pickT = 0, s_pickLocked = false;
    std::lock_guard lk(s_mu);
    s_marks.clear();
}

// ---- render thread ---------------------------------------------------------------------------------------------
void draw(ImDrawList* dl, float ui) {
    std::vector<Mark> marks;
    {
        std::lock_guard lk(s_mu);
        if (s_marks.empty()) return;
        marks = s_marks;
    }
    if (!hudui::shown()) return;
    const float hudA = hudui::fade();
    if (hudA <= 0.01f) return;
    mouse::View v;
    if (!mouse::view(v) || !v.valid) return;
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x, H = std::max(io.DisplaySize.y, 1.f);
    const float pw = v.aspect > 0.3f ? std::min(W, H * v.aspect) : W, ph = v.aspect > 0.3f ? pw / v.aspect : H;
    const float k = ph / 448.f;  // (RS's HUD units: 640 x 448)
    // the colour: red RGBA FF5032FF lerped to white by the targeting computer view (ColorLerp 7F3B5208)
    const float w = std::clamp(s_white.load(), 0.f, 1.f);
    const int cr = 255, cg = int(0x50 + (255 - 0x50) * w), cb = int(0x32 + (255 - 0x32) * w);
    void* tex[4] = {};
    int tw[4] = {}, th[4] = {};
    bool haveTex = s_texState.load() == 2;
    for (int i = 0; haveTex && i < 4; i++) haveTex = !s_texPath[i].empty() && (tex[i] = modlist::thumbnail(s_texPath[i], &tw[i], &th[i])) && tw[i] > 0;
    auto dot3 = [](const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    for (const Mark& m : marks) {
        if (m.extra && m.anim <= 0.f) continue;  // (a further lock on one target: only while it animates)
        const float d[3] = {m.pos[0] - v.eye[0], m.pos[1] - v.eye[1], m.pos[2] - v.eye[2]};
        const float cam[3] = {dot3(d, v.right), dot3(d, v.up), dot3(d, v.back)};
        float clip[4];
        for (int r = 0; r < 4; r++) clip[r] = v.proj[r * 4] * cam[0] + v.proj[r * 4 + 1] * cam[1] + v.proj[r * 4 + 2] * cam[2] + v.proj[r * 4 + 3];
        if (clip[3] <= 0.f) continue;  // (behind the camera)
        const ImVec2 c((W - pw) * 0.5f + (clip[0] / clip[3] * 0.5f + 0.5f) * pw, (H - ph) * 0.5f + (0.5f - clip[1] / clip[3] * 0.5f) * ph);
        const float a = 0.55f * (1.f - m.anim) * hudA;
        if (a <= 0.004f) continue;
        const ImU32 col = IM_COL32(cr, cg, cb, int(std::clamp(a, 0.f, 1.f) * 255.f));
        const float off = (20.f + 20.f * m.anim) * k;
        const float rot = float(45.0 * m.anim * kPi / 180.0), cs = std::cos(rot), sn = std::sin(rot);
        auto turn = [&](float x, float y) { return ImVec2(c.x + x * cs - y * sn, c.y + x * sn + y * cs); };
        // top, right, bottom, left: each arrow's centre `off` out from the target, pointing in
        const float dirs[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
        for (int i = 0; i < 4; i++) {
            const float dx = dirs[i][0], dy = dirs[i][1];
            if (haveTex) {
                const float hw = float(tw[i]) * 0.5f * k, hh = float(th[i]) * 0.5f * k;
                const float cx = dx * off, cy = dy * off;
                dl->AddImageQuad(ImTextureID(uintptr_t(tex[i])), turn(cx - hw, cy - hh), turn(cx + hw, cy - hh), turn(cx + hw, cy + hh),
                                 turn(cx - hw, cy + hh), ImVec2(0, 0), ImVec2(1, 0), ImVec2(1, 1), ImVec2(0, 1), col);
            } else {  // (no disc: a plain arrowhead pointing at the target)
                const float len = 9.f * k, half = 6.f * k, px = -dy, py = dx;
                const float tipX = dx * (off - len * 0.5f), tipY = dy * (off - len * 0.5f);
                const float baseX = dx * (off + len * 0.5f), baseY = dy * (off + len * 0.5f);
                dl->AddTriangleFilled(turn(tipX, tipY), turn(baseX + px * half, baseY + py * half), turn(baseX - px * half, baseY - py * half), col);
            }
        }
    }
}
}  // namespace rt::targetcomp
