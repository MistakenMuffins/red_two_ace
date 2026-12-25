// Flight groups of placed objects: see group_ctrl.h. Lua: `group.*` (API\LUA-API.md "Flight groups (placed objects)").
#include "group_ctrl.h"

#include "cutscene.h"
#include "object_track.h"
#include "objects.h"
#include "play_mode.h"
#include "walker.h"
#include "world_spawn.h"
#include "runtime.h"
#include "spline_path.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

namespace rt::groupctl {
namespace detail {
constexpr double kDeg = 3.14159265358979323846 / 180.0;
constexpr size_t kMaxGroups = 32;
constexpr size_t kMaxMembers = 64;
constexpr int kGoneFrames = 120;       // a member with no object for this long in edit mode (nothing being made) is dropped



Rot yawRot(double yawDeg) {
    const double a = yawDeg * kDeg;
    Rot m;
    m.n = {std::sin(a), 0.0, std::cos(a)};
    m.r = {m.n.z, 0.0, -m.n.x};
    m.u = {0, 1, 0};
    return m;
}
double yawOf(const Rot& m) { return std::atan2(m.n.x, m.n.z) / kDeg; }
// rows for a nose direction, level (as spline_path's axesFor with no bank)
Rot noseRot(V3 nose) {
    nose = norm(nose);
    V3 r = cross(V3{0, 1, 0}, nose);
    if (len(r) < 1e-4) r = {1, 0, 0};
    r = norm(r);
    return {r, norm(cross(nose, r)), nose};
}
Rot orthonormal(Rot m) {
    m.n = norm(m.n);
    m.u = norm(m.u - m.n * dot(m.u, m.n), {0, 1, 0});
    m.r = norm(cross(m.u, m.n), {1, 0, 0});
    return m;
}
// a point / turn in the group's frame and back
V3 toLocal(const Rot& g, V3 d) { return {dot(d, g.r), dot(d, g.u), dot(d, g.n)}; }
V3 toWorld(const Rot& g, V3 l) { return g.r * l.x + g.u * l.y + g.n * l.z; }
Rot rotToLocal(const Rot& g, const Rot& m) { return {toLocal(g, m.r), toLocal(g, m.u), toLocal(g, m.n)}; }
Rot rotToWorld(const Rot& g, const Rot& l) { return {toWorld(g, l.r), toWorld(g, l.u), toWorld(g, l.n)}; }
bool sameRot(const Rot& a, const Rot& b) {
    return len(a.r - b.r) < 1e-5 && len(a.u - b.u) < 1e-5 && len(a.n - b.n) < 1e-5;
}

// an object's place and unit rows now
bool poseOf(u32 obj, V3& p, Rot& m) {
    if (!guestPtr(obj)) return false;
    p = {pkf(obj + 0xA8), pkf(obj + 0xAC), pkf(obj + 0xB0)};
    V3 rows[3];
    for (u32 i = 0; i < 3; i++) rows[i] = {pkf(obj + 0x84 + 12 * i), pkf(obj + 0x88 + 12 * i), pkf(obj + 0x8C + 12 * i)};
    if (!finite(p) || !finite(rows[0]) || !finite(rows[1]) || !finite(rows[2])) return false;
    m = orthonormal({norm(rows[0], {1, 0, 0}), norm(rows[1], {0, 1, 0}), norm(rows[2], {0, 0, 1})});
    return true;
}
void putPose(u32 obj, V3 p, const Rot& m) {
    const float pos[3] = {float(p.x), float(p.y), float(p.z)};
    const float rot[9] = {float(m.r.x), float(m.r.y), float(m.r.z), float(m.u.x), float(m.u.y), float(m.u.z),
                          float(m.n.x), float(m.n.y), float(m.n.z)};
    worldspawn::setPose(obj, pos, rot);  // (scale kept; pin, draw pose and collision follow)
}
// a tagged flight group's fighter goes along with its group's object, from (p0, m0) to (p1, m1): its place and turn
// relative to it kept (2026-12-08: on a turning path the fighters kept their heading and offsets unturned)
void carryObj(u32 obj, V3 p0, const Rot& m0, V3 p1, const Rot& m1) {
    V3 p;
    Rot m;
    if (poseOf(obj, p, m)) putPose(obj, p1 + toWorld(m1, toLocal(m0, p - p0)), rotToWorld(m1, rotToLocal(m0, m)));
}

std::mutex s_mu;
std::vector<Group> s_groups;
std::string s_sel;             // the selected one ("" none)
int s_picked = 0;              // clicks on a diamond (group.get_picked: the editor opens FLIGHT GROUP on it)
bool s_show = false;           // drawn (the level editor in level edit)
bool s_wasEdit = true;
bool s_inMission = false;
std::vector<u32> s_released;   // members a cutscene let go (release)
// play: the objects the groups hold (worldspawn::hold: awake, pinned where the group puts them, AI guns silent). Not
// asleep (2026-12-08: "theres no sound in play this": an asleep object's update doesn't run, so its engine sound
// never played, and its sounds are turned down); the pin puts them back on their spot after their own update.
std::vector<u32> s_heldHere;
void holdHere(Ctx& c, u32 obj) {
    if (std::find(s_heldHere.begin(), s_heldHere.end(), obj) != s_heldHere.end()) return;
    if (!worldspawn::held(obj)) worldspawn::hold(c, obj, 0);
    s_heldHere.push_back(obj);
}
// A ground unit a group moves in play (an AT-AT, a tank; not walker.cpp's walkers, which walk themselves): in cutscene
// mode (flag 0x20, as spline_path.cpp's ground riders) with the velocity the group moved it at, so its CutsceneUpdate
// plays the walk / drive clip at that pace instead of it sliding (2026-12-08, the AT-AT on a MOVE)
constexpr u32 kCutsceneFlag = 0x20;
std::vector<u32> s_paced;  // the ones we set the flag on
// A flying member the group moves in play: its speed (+0xC0) is the speed it is moved at, and it is kept 10 over the
// ground. OBJflock::Update's AiMoveCollide? 7FCE3E0C sweeps each member ahead by its speed and a hit there is a
// crash (HitObject? -> OBJtie*::Damage): with its own attack speed the sweep reached the ground under a low path
// and the TIEs broke up (2026-12-08 20:06, real play: "the ties started crashing")
constexpr double kClearance = 10.0;
void keepClear(Ctx& c, V3& at) {
    double gy = 0;
    if (worldspawn::groundHeight(c, at.x, at.z, gy) && at.y < gy + kClearance) at.y = gy + kClearance;
}
void flySpeed(u32 obj, V3 from, V3 to, double dt) {
    if (dt > 1e-4 && finite(from) && finite(to)) wrf(obj + 0xC0, len(to - from) / dt);
}
void pace(u32 obj, V3 from, V3 to, double dt) {
    if (walker::isWalker(obj) || objects::classGroup(track::objectClass(obj)) != "ground") return;
    if (std::find(s_paced.begin(), s_paced.end(), obj) == s_paced.end()) {
        if (peekGuest32(obj) & kCutsceneFlag) return;  // (a puppet already: whoever made it one paces it)
        s_paced.push_back(obj);
        wr32(obj, peekGuest32(obj) | kCutsceneFlag);
    }
    const double k = dt > 1e-4 ? 1.0 / dt : 0.0;
    wrf(obj + 0xB4, (to.x - from.x) * k), wrf(obj + 0xB8, 0.0), wrf(obj + 0xBC, (to.z - from.z) * k);
}
// let go of what the groups hold (only: all of them), the game runs it again
void letGoHere(const std::vector<u32>* only = nullptr) {
    std::erase_if(s_heldHere, [&](u32 obj) {
        if (only && std::find(only->begin(), only->end(), obj) == only->end()) return false;
        worldspawn::letGo(obj);
        return true;
    });
    std::erase_if(s_paced, [&](u32 obj) {
        if (only && std::find(only->begin(), only->end(), obj) == only->end()) return false;
        if (guestPtr(obj) && !worldspawn::isPuppet(obj)) {  // (a cutscene's puppet now keeps its flag)
            wr32(obj, peekGuest32(obj) & ~kCutsceneFlag);
            for (const u32 o : {0xB4u, 0xB8u, 0xBCu}) wrf(obj + o, 0.0);
        }
        return true;
    });
}

Group* find(const std::string& name) {
    for (Group& g : s_groups)
        if (g.name == name) return &g;
    return nullptr;
}
Group* groupOfId(u32 id) {
    for (Group& g : s_groups)
        for (const Member& m : g.members)
            if (m.id == id) return &g;
    return nullptr;
}
void dropId(u32 id) {
    for (Group& g : s_groups) std::erase_if(g.members, [&](const Member& m) { return m.id == id; });
}
double hashPhase(u32 id, int k) {
    u32 h = id * 2654435761u + u32(k) * 40503u;
    h ^= h >> 13, h *= 0x5bd1e995u, h ^= h >> 15;
    return double(h % 6283u) / 1000.0;
}

// ---- LOOSE (2026-12-08: "The whole group turns as like a solid object instead of following a curve naturally
// with their own flight logic") ---------------------------------------------------------------------------------------
// A member's spot is not turned rigidly round the controller: one behind it (its spot's nose offset < 0) has its spot
// that far back along the controller's way (the trail), in the controller's frame there, so it turns where the
// controller turned. It flies after that spot (a spring, the spot's speed fed forward), its nose along its own way
// (at most kTurn rad/s, more when far off), banking into turns (at most 60 degrees), floating a little round the spot.
// It is never more than kFar behind. Looseness 0..1 scales the lag, the turn and the float.
constexpr double kCrumbStep = 2.0;     // a crumb every 2 units moved
constexpr double kTrailJump = 400.0;   // moved this far in one frame: put there, its way starts again
constexpr double kBankG = 120.0;       // bank = atan(speed x turn rate / kBankG)
constexpr double kMaxBank = 60.0 * kDeg;
void layCrumb(Group& g) {
    if (!g.trail.empty()) {
        const double step = len(g.pos - g.trail.back().pos);
        if (step < kCrumbStep) return;
        if (step > kTrailJump) g.trail.clear();
        else g.trailD += step;
    }
    if (g.trail.empty()) g.trailD = 0;
    g.trail.push_back({g.trailD, g.pos, g.rot});
    double keep = 0;  // (as far back as the last member, and a bit)
    for (const Member& m : g.members) keep = std::max(keep, -m.off.z);
    keep += 50.0;
    size_t drop = 0;
    while (drop + 1 < g.trail.size() && g.trailD - g.trail[drop + 1].d > keep) drop++;
    if (g.trail.size() - drop > 8192) drop = g.trail.size() - 8192;
    if (drop) g.trail.erase(g.trail.begin(), g.trail.begin() + ptrdiff_t(drop));
}
// the controller's pose `back` units behind it along its way (before its way starts: straight back from there)
void trailAt(const Group& g, double back, V3& p, Rot& r) {
    const double head = g.trail.empty() ? 0.0 : g.trailD + len(g.pos - g.trail.back().pos);
    const size_t n = g.trail.size() + 1;  // (the crumbs, then the controller now)
    const auto at = [&](size_t i) { return i < g.trail.size() ? g.trail[i] : Crumb{head, g.pos, g.rot}; };
    const double d = head - back;
    const Crumb c0 = at(0);
    if (d <= c0.d) {
        p = c0.pos - c0.rot.n * (c0.d - d), r = c0.rot;
        return;
    }
    size_t lo = 0, hi = n - 1;  // at(lo).d < d <= at(hi).d
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        (at(mid).d < d ? lo : hi) = mid;
    }
    const Crumb a = at(lo), b = at(hi);
    const double f = b.d > a.d ? std::clamp((d - a.d) / (b.d - a.d), 0.0, 1.0) : 1.0;
    p = a.pos + (b.pos - a.pos) * f;
    r = orthonormal({a.rot.r + (b.rot.r - a.rot.r) * f, a.rot.u + (b.rot.u - a.rot.u) * f, a.rot.n + (b.rot.n - a.rot.n) * f});
}
// unit a turned toward unit b by at most `most` radians
V3 turnToward(V3 a, V3 b, double most) {
    const double c = std::clamp(dot(a, b), -1.0, 1.0);
    if (std::acos(c) <= most) return b;
    V3 side = b - a * c;  // (b's part across a)
    if (len(side) < 1e-6) side = cross(a, V3{0, 1, 0});
    return norm(a * std::cos(most) + norm(side, {1, 0, 0}) * std::sin(most), a);
}
// a LOOSE member's next place and turn (to / want: its rigid spot, which it chases when it is beside or ahead of the
// controller)
// One craft (a member, or one of a flight group member's fighters): m its state, seed its float's phases, off / offRot
// its spot in the group's frame, p / r where it stands (taken the first frame), to / want its rigid spot in, its pose out.
void flyLoose(const Group& g, Flyer& m, u32 seed, V3 off, const Rot& offRot, V3 p, const Rot& r, double dt, V3& to, Rot& want) {
    const double lz = std::clamp(g.looseness, 0.0, 1.0);
    V3 slot = to;
    Rot slotRot = want;
    if (off.z < 0) {
        V3 tp;
        Rot tr;
        trailAt(g, -off.z, tp, tr);
        slot = tp + tr.r * off.x + tr.u * off.y;
        slotRot = rotToWorld(tr, offRot);
    }
    if (!m.live) {
        m.live = true, m.pos = p, m.vel = {}, m.cur = r, m.bank = 0, m.lastSlot = slot;
        for (int i = 0; i < 3; i++) m.ph[i] = hashPhase(seed, i);
    }
    const V3 slotVel = dt > 0 ? (slot - m.lastSlot) * (1.0 / dt) : V3{};
    m.lastSlot = slot;
    // its float: slow swings round its spot, each member its own
    const double amp = 3.0 + 25.0 * lz, t = g.clock;
    slot = slot + slotRot.r * (amp * std::sin(t * (0.35 + 0.1 * m.ph[0]) + m.ph[1])) +
           slotRot.u * (0.6 * amp * std::sin(t * (0.45 + 0.08 * m.ph[1]) + m.ph[2])) +
           slotRot.n * (0.4 * amp * std::sin(t * (0.25 + 0.06 * m.ph[2]) + m.ph[0]));
    if (dt > 0) {
        const double k = 1.2 + (1.0 - lz) * 6.0;  // (stiffness: 7.2 tight .. 1.2 loose)
        const V3 acc = (slot - m.pos) * (k * k) + (slotVel - m.vel) * (2.0 * 0.85 * k);
        m.vel = m.vel + acc * dt;
        m.pos = m.pos + m.vel * dt;
        const double far = 60.0 + 240.0 * lz;  // (never further off its spot than this)
        const V3 gap = m.pos - slot;
        const bool behind = len(gap) > far * 0.5;
        if (len(gap) > far) m.pos = slot + norm(gap) * far;
        // its nose along its way (at low speed: as its spot's), turning at most so fast
        const double speed = len(m.vel), w = std::clamp((speed - 10.0) / 40.0, 0.0, 1.0);
        const V3 wantN = norm(slotRot.n * (1.0 - w) + norm(m.vel, slotRot.n) * w, slotRot.n);
        const double most = (4.0 - 2.5 * lz) * (behind ? 3.0 : 1.0) * dt;
        const V3 was = m.cur.n, nose = turnToward(was, wantN, most);
        // the bank: into the turn (right wing down turning right), eased
        const double rate = dot(nose - was, noseRot(was).r) / dt;
        const double bankWant = g.ground ? 0.0 : std::clamp(std::atan2(speed * rate, kBankG), -kMaxBank, kMaxBank);
        m.bank += (bankWant - m.bank) * (1.0 - std::exp(-3.0 * dt));
        const Rot level = noseRot(nose);
        const double cb = std::cos(m.bank), sb = std::sin(m.bank);
        m.cur = orthonormal({level.r * cb - level.u * sb, level.u * cb + level.r * sb, level.n});
    }
    to = m.pos, want = m.cur;
}

}  // namespace detail
using namespace detail;

void frame(Ctx& c, bool inMission, double dt) {
    std::lock_guard lk(s_mu);
    if (!inMission) {
        if (s_inMission && !s_groups.empty()) logf("group", "mission ended: %zu group(s) dropped", s_groups.size());
        s_groups.clear(), s_sel.clear(), s_released.clear(), s_heldHere.clear(), s_paced.clear();
        s_show = false, s_wasEdit = true, s_inMission = false;
        return;
    }
    s_inMission = true;
    const bool editMode = playmode::craftless() && !worldspawn::scenePlaying();
    if (editMode != s_wasEdit) {
        for (Group& g : s_groups) {
            if (!editMode) {  // (play starts: where it was placed is kept)
                g.homeSet = true, g.homePos = g.pos, g.homeRot = g.rot;
                g.dist = 0, g.clock = 0;
            } else if (g.homeSet) {  // (back to editing: where it was placed)
                g.pos = g.homePos, g.rot = g.homeRot;
            }
            for (Member& m : g.members) m.fly.live = false, m.crew.clear();
            g.trail.clear();
        }
        if (editMode) letGoHere();
        logf("group", "%s: %zu group(s)", editMode ? "back to editing" : "play", s_groups.size());
        s_wasEdit = editMode;
    }
    const bool pending = worldspawn::spawnsPending();
    for (Group& g : s_groups) {
        // the controller rides its path (play)
        // (it waits while none of its members is in the world: HIDDEN FOR CUTSCENE ones not called yet, or not made
        // yet; 2026-12-11: called bombers came in at the path's end, their group had ridden it from the start)
        const bool anyHere = std::any_of(g.members.begin(), g.members.end(),
                                         [](const Member& m) { return !worldspawn::objectsOfId(m.id).empty(); });
        if (g.held > 0) g.held--;  // (the cutscene drives it)
        else if (!editMode && !g.path.empty() && anyHere) {
            bool closed = false;
            const double L = splinepath::pathLength(g.path, &closed);
            if (L > 1e-6) {
                g.dist += std::max(0.0, g.speed) * dt;
                if (!closed) g.dist = std::min(g.dist, L);
                double p[3], d[3];
                if (splinepath::pointAt(g.path, g.dist, p, d)) {
                    g.pos = {p[0], p[1], p[2]};
                    V3 nose{d[0], d[1], d[2]};
                    if (g.ground) nose.y = 0.0;
                    if (len(nose) > 1e-6) g.rot = noseRot(nose);
                }
            }
        }
        g.clock += dt;
        if (!editMode && g.loose) layCrumb(g);
        else g.trail.clear();
        const bool leaderMoved = g.lastSet && (len(g.pos - g.lastPos) > 1e-4 || !sameRot(g.rot, g.lastRot));
        g.drawPts.clear();
        for (Member& m : g.members) {
            u32 flock = 0;
            const std::vector<u32> objs = worldspawn::objectsOfId(m.id, &flock);
            const u32 obj = flock ? flock : (objs.empty() ? 0u : objs.front());
            V3 p;
            Rot r;
            if (!obj || !poseOf(obj, p, r)) {
                if (editMode && !pending && !worldspawn::idPending(m.id)) m.gone++;
                continue;
            }
            m.gone = 0;
            // a cutscene has it (its MOVE or the scrub holds it as a puppet, or it let it go): its spot stays
            if (worldspawn::isPuppet(obj) || std::find(s_released.begin(), s_released.end(), m.id) != s_released.end()) {
                m.fly.live = false;
                for (Member::Crew& k : m.crew) k.fly.live = false;
                letGoHere(&objs);  // (the cutscene's now: not pinned where the group had it)
                g.drawPts.push_back(p);
                continue;
            }
            worldspawn::FollowPath fp;
            // (it rides a path of its own: that wins; not while the playing cutscene uses it: the group has it
            //  meanwhile, and its own path waits for the cutscene's end, then starts back where it stood;
            //  2026-12-10: after the intro the convoy must fly as in PLAY)
            if (worldspawn::followOf(obj, fp) && !fp.path.empty() && !cutscene::uses(m.id)) {
                if (!m.warned) logf("group", "%s: member %u rides path %s of its own, not the group", g.name.c_str(), m.id, fp.path.c_str());
                m.warned = true;
                letGoHere(&objs);
                g.drawPts.push_back(p);
                continue;
            }
            // its fighters, if it is a flight group (OBJflock): they go along by the same step
            std::vector<u32> extras;
            if (flock)
                for (const u32 o : objs)
                    if (o != flock) extras.push_back(o);
            if (editMode) {
                if (leaderMoved && m.have) {
                    const V3 to = g.pos + toWorld(g.rot, m.off);
                    const Rot turn = rotToWorld(g.rot, m.rot);
                    putPose(obj, to, turn);
                    for (const u32 o : extras) carryObj(o, p, r, to, turn);
                    p = to;
                } else {  // (moved on its own, or just tagged: its spot in the group is where it is now)
                    m.off = toLocal(g.rot, p - g.pos), m.rot = rotToLocal(g.rot, r), m.have = true;
                }
                g.drawPts.push_back(p);
                continue;
            }
            // play: held (awake, so its engine sounds and animates; pinned, so its own AI doesn't fight the move), on
            // its spot or easing after it
            if (!m.have) m.off = toLocal(g.rot, p - g.pos), m.rot = rotToLocal(g.rot, r), m.have = true;
            holdHere(c, obj);
            for (const u32 o : extras) holdHere(c, o);
            V3 to = g.pos + toWorld(g.rot, m.off);
            Rot want = rotToWorld(g.rot, m.rot);
            const auto onGround = [&](V3& at, Rot& turn) {
                if (!g.ground) return;
                double gy = 0;
                if (worldspawn::groundHeight(c, at.x, at.z, gy)) at.y = gy;
                V3 nose = turn.n;
                nose.y = 0.0;
                if (len(nose) > 1e-6) turn = noseRot(nose);
            };
            if (g.loose) flyLoose(g, m.fly, m.id, m.off, m.rot, p, r, dt, to, want);
            onGround(to, want);
            if (!g.ground) keepClear(c, to);
            for (const u32 o : extras)  // (its fighters' spots: taken once, the first play frame, as they stand)
                if (V3 op; std::none_of(m.crew.begin(), m.crew.end(), [&](const Member::Crew& k) { return k.obj == o; }))
                    if (Rot orr; poseOf(o, op, orr)) m.crew.push_back({o, toLocal(r, op - p), rotToLocal(r, orr)});
            if (finite(to)) {
                putPose(obj, to, want);
                pace(obj, p, to, dt);
                if (!g.ground && !flock) flySpeed(obj, p, to, dt);
                for (Member::Crew& k : m.crew) {
                    if (std::find(extras.begin(), extras.end(), k.obj) == extras.end()) continue;  // (no longer its fighter)
                    V3 kt = to + toWorld(want, k.off);
                    Rot kw = rotToWorld(want, k.rot);
                    if (g.loose) {  // (its own spot in the group, flown after on its own)
                        const V3 offC = m.off + toWorld(m.rot, k.off);
                        const Rot rotC = rotToWorld(m.rot, k.rot);
                        kt = g.pos + toWorld(g.rot, offC), kw = rotToWorld(g.rot, rotC);
                        V3 kp = kt;
                        Rot kr = kw;
                        if (!k.fly.live) poseOf(k.obj, kp, kr);
                        flyLoose(g, k.fly, k.obj, offC, rotC, kp, kr, dt, kt, kw);
                        onGround(kt, kw);
                    }
                    if (!finite(kt)) continue;
                    V3 was;
                    Rot wasRot;
                    const bool had = poseOf(k.obj, was, wasRot);
                    if (!g.ground) keepClear(c, kt);
                    putPose(k.obj, kt, kw);
                    if (!g.ground && had) flySpeed(k.obj, was, kt, dt);
                }
                p = to;
            }
            g.drawPts.push_back(p);
        }
        // members whose object is gone for good (deleted in the editor)
        if (editMode)
            std::erase_if(g.members, [&](const Member& m) {
                if (m.gone < kGoneFrames) return false;
                logf("group", "%s: member %u is gone (untagged)", g.name.c_str(), m.id);
                return true;
            });
        g.lastSet = true, g.lastPos = g.pos, g.lastRot = g.rot;
    }
}

// ---- saved with the level (level.json "groups", custom_level.cpp) ------------------------------------------------
nlohmann::json groupsJson() {
    std::lock_guard lk(s_mu);
    const auto r1 = [](double v) { return std::round(v * 10.0) / 10.0; };
    const auto r4 = [](double v) { return std::round(v * 10000.0) / 10000.0; };
    const auto rot9 = [&](const Rot& m) {
        return nlohmann::json::array({r4(m.r.x), r4(m.r.y), r4(m.r.z), r4(m.u.x), r4(m.u.y), r4(m.u.z), r4(m.n.x), r4(m.n.y), r4(m.n.z)});
    };
    nlohmann::json list = nlohmann::json::array();
    for (const Group& g : s_groups) {
        // (during a play: where it was placed)
        const V3 pos = !s_wasEdit && g.homeSet ? g.homePos : g.pos;
        const Rot rot = !s_wasEdit && g.homeSet ? g.homeRot : g.rot;
        nlohmann::json o = nlohmann::json::object();
        o["name"] = g.name;
        o["pos"] = {r1(pos.x), r1(pos.y), r1(pos.z)};
        o["rot"] = rot9(rot);
        if (!g.path.empty()) o["path"] = g.path;
        o["speed"] = r1(g.speed);
        o["mode"] = g.loose ? "loose" : "strict";
        o["loose"] = r4(g.looseness);
        if (g.ground) o["ground"] = true;
        if (g.volume != 1.0) o["volume"] = r4(g.volume);
        nlohmann::json ms = nlohmann::json::array();
        for (const Member& m : g.members) {
            if (!m.have) continue;
            ms.push_back({{"id", m.id}, {"off", {r1(m.off.x), r1(m.off.y), r1(m.off.z)}}, {"rot", rot9(m.rot)}});
        }
        o["members"] = ms;
        list.push_back(o);
    }
    return list;
}
int loadGroups(const nlohmann::json& list) {
    std::lock_guard lk(s_mu);
    s_groups.clear(), s_sel.clear();
    if (!list.is_array()) return 0;
    const auto v3 = [](const nlohmann::json& o, const char* k, V3& out) {
        if (!o.contains(k) || !o[k].is_array() || o[k].size() != 3) return false;
        double a[3];
        for (int i = 0; i < 3; i++) {
            if (!o[k][i].is_number()) return false;
            a[i] = o[k][i].get<double>();
        }
        out = {a[0], a[1], a[2]};
        return finite(out);
    };
    const auto rot9 = [](const nlohmann::json& o, const char* k, Rot& out) {
        if (!o.contains(k) || !o[k].is_array() || o[k].size() != 9) return false;
        double a[9];
        for (int i = 0; i < 9; i++) {
            if (!o[k][i].is_number()) return false;
            a[i] = o[k][i].get<double>();
        }
        const Rot m{{a[0], a[1], a[2]}, {a[3], a[4], a[5]}, {a[6], a[7], a[8]}};
        if (!finite(m.r) || !finite(m.u) || !finite(m.n)) return false;
        out = orthonormal(m);
        return true;
    };
    for (const nlohmann::json& o : list) {
        if (s_groups.size() >= kMaxGroups) break;
        if (!o.is_object() || !o.contains("name") || !o["name"].is_string()) continue;
        Group g;
        g.name = o["name"].get<std::string>();
        if (g.name.empty() || find(g.name) || !v3(o, "pos", g.pos)) continue;
        rot9(o, "rot", g.rot);
        if (o.contains("path") && o["path"].is_string()) g.path = o["path"].get<std::string>();
        if (o.contains("speed") && o["speed"].is_number()) g.speed = std::clamp(o["speed"].get<double>(), 0.0, 5000.0);
        if (o.contains("mode") && o["mode"].is_string()) g.loose = o["mode"].get<std::string>() == "loose";
        if (o.contains("loose") && o["loose"].is_number()) g.looseness = std::clamp(o["loose"].get<double>(), 0.0, 1.0);
        if (o.contains("ground") && o["ground"].is_boolean()) g.ground = o["ground"].get<bool>();
        if (o.contains("volume") && o["volume"].is_number()) g.volume = std::clamp(o["volume"].get<double>(), 0.0, 2.0);
        if (o.contains("members") && o["members"].is_array())
            for (const nlohmann::json& mj : o["members"]) {
                if (g.members.size() >= kMaxMembers) break;
                if (!mj.is_object() || !mj.contains("id") || !mj["id"].is_number_integer()) continue;
                Member m;
                m.id = mj["id"].get<u32>();
                if (!m.id || groupOfId(m.id)) continue;
                m.have = v3(mj, "off", m.off) && rot9(mj, "rot", m.rot);
                g.members.push_back(m);
            }
        s_groups.push_back(std::move(g));
    }
    s_wasEdit = true;
    return int(s_groups.size());
}

// ---- the cutscene player's hold (group_ctrl.h) --------------------------------------------------------------------
std::vector<std::string> names() {
    std::lock_guard lk(s_mu);
    std::vector<std::string> out;
    for (const Group& g : s_groups) out.push_back(g.name);
    return out;
}
bool members(const std::string& name, std::vector<Spot>& out, bool* ground, bool* loose) {
    std::lock_guard lk(s_mu);
    out.clear();
    const Group* g = find(name);
    if (!g) return false;
    if (ground) *ground = g->ground;
    if (loose) *loose = g->loose;
    for (const Member& m : g->members) {
        if (!m.have) continue;
        Spot s{m.id, {m.off.x, m.off.y, m.off.z}, {m.rot.r.x, m.rot.r.y, m.rot.r.z, m.rot.u.x, m.rot.u.y, m.rot.u.z, m.rot.n.x, m.rot.n.y, m.rot.n.z}};
        out.push_back(s);
    }
    return true;
}
std::string groupOf(u32 id) {
    std::lock_guard lk(s_mu);
    const Group* g = id ? groupOfId(id) : nullptr;
    return g ? g->name : std::string();
}
double volumeOfId(u32 id) {
    std::lock_guard lk(s_mu);
    const Group* g = id ? groupOfId(id) : nullptr;
    return g ? g->volume : 1.0;
}
bool pose(const std::string& name, double pos[3], double rot[9]) {
    std::lock_guard lk(s_mu);
    const Group* g = find(name);
    if (!g) return false;
    pos[0] = g->pos.x, pos[1] = g->pos.y, pos[2] = g->pos.z;
    const V3 rows[3] = {g->rot.r, g->rot.u, g->rot.n};
    for (int i = 0; i < 3; i++) rot[3 * i] = rows[i].x, rot[3 * i + 1] = rows[i].y, rot[3 * i + 2] = rows[i].z;
    return true;
}
bool place(const std::string& name, const double pos[3], const double rot[9]) {
    std::lock_guard lk(s_mu);
    Group* g = find(name);
    const V3 p{pos[0], pos[1], pos[2]};
    Rot m = orthonormal({{rot[0], rot[1], rot[2]}, {rot[3], rot[4], rot[5]}, {rot[6], rot[7], rot[8]}});
    if (!g || !finite(p) || !finite(m.n)) return false;
    if (g->ground) {
        V3 nose = m.n;
        nose.y = 0.0;
        if (len(nose) > 1e-6) m = noseRot(nose);
    }
    g->pos = p, g->rot = m, g->held = 2;
    return true;
}
std::string selectedName() {
    std::lock_guard lk(s_mu);
    return s_sel;
}
void release(u32 id, bool on) {
    std::lock_guard lk(s_mu);
    std::erase(s_released, id);
    if (on && groupOfId(id)) s_released.push_back(id);
}
int objectFreed(u32 lo, u32 hi) {
    // (marked 0, not erased: a loop over these lists may be running when the game frees a block; the lists' own
    //  checks drop 0 entries)
    int n = 0;
    for (std::vector<u32>* v : {&s_heldHere, &s_paced})
        for (u32& obj : *v)
            if (obj >= lo && obj < hi) obj = 0, n++;
    return n;
}
void releaseAll() {
    std::lock_guard lk(s_mu);
    s_released.clear();
}
}  // namespace rt::groupctl

// ---- Lua -----------------------------------------------------------------------------------------------------------
namespace rt::lua::groupctl {
namespace {
using namespace rt::groupctl;
using Res = std::tuple<sol::object, sol::object>;
Res fail(sol::this_state ts, const std::string& why) { return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)}; }
Res okv(sol::this_state ts, sol::object v) { return {v, sol::make_object(ts, sol::lua_nil)}; }

bool goodName(const std::string& n) {
    if (n.empty() || n.size() > 32) return false;
    for (const char ch : n)
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_') return false;
    return true;
}
sol::table entry(sol::state_view lv, const Group& g) {
    sol::table t = lv.create_table();
    t["name"] = g.name;
    t["x"] = g.pos.x, t["y"] = g.pos.y, t["z"] = g.pos.z;
    t["yaw"] = yawOf(g.rot);
    t["path"] = g.path;
    t["speed"] = g.speed;
    t["mode"] = g.loose ? "loose" : "strict";
    t["loose"] = g.looseness;
    t["ground"] = g.ground;
    t["volume"] = g.volume;
    sol::table ids = lv.create_table();
    int i = 1;
    for (const Member& m : g.members) ids[i++] = double(m.id);
    t["members"] = ids;  // their placed ids
    return t;
}
// fields from a Lua table onto a group: x, y, z, yaw, path ("" none), speed, mode ("strict" / "loose"), loose, ground
void apply(Group& g, const sol::table& t) {
    if (const sol::optional<double> v = t["x"]; v && std::isfinite(*v)) g.pos.x = *v;
    if (const sol::optional<double> v = t["y"]; v && std::isfinite(*v)) g.pos.y = *v;
    if (const sol::optional<double> v = t["z"]; v && std::isfinite(*v)) g.pos.z = *v;
    if (const sol::optional<double> v = t["yaw"]; v && std::isfinite(*v)) g.rot = yawRot(*v);
    if (const sol::optional<std::string> v = t["path"]; v) g.path = *v, g.dist = 0;
    if (const sol::optional<double> v = t["speed"]; v && std::isfinite(*v)) g.speed = std::clamp(*v, 0.0, 5000.0);
    if (const sol::optional<std::string> v = t["mode"]; v) g.loose = *v == "loose";
    if (const sol::optional<double> v = t["loose"]; v && std::isfinite(*v)) g.looseness = std::clamp(*v, 0.0, 1.0);
    if (const sol::optional<bool> v = t["ground"]; v) g.ground = *v;
    if (const sol::optional<double> v = t["volume"]; v && std::isfinite(*v)) g.volume = std::clamp(*v, 0.0, 2.0);
}
}  // namespace

void bind(sol::state& lua) {
    sol::table grp = lua.create_named_table("group");
    // group.add{name, x, y, z, yaw} -> name, or nil and why: an empty group (a green diamond in the editor)
    grp["add"] = [](sol::table t, sol::this_state ts) -> Res {
        std::lock_guard lk(s_mu);
        if (s_groups.size() >= kMaxGroups) return fail(ts, "too many groups (32)");
        std::string name = t.get_or("name", std::string());
        if (name.empty()) {
            int n = 1;
            while (find("group_" + std::to_string(n))) n++;
            name = "group_" + std::to_string(n);
        }
        if (!goodName(name)) return fail(ts, "a name is letters, digits and _ (1-32)");
        if (find(name)) return fail(ts, "there is a group called " + name + " already");
        Group g;
        g.name = name;
        apply(g, t);
        s_groups.push_back(std::move(g));
        logf("group", "%s added", name.c_str());
        return okv(ts, sol::make_object(ts, name));
    };
    // group.remove(name): the group goes (its members stay where they are, untagged)
    grp["remove"] = [](const std::string& name) {
        std::lock_guard lk(s_mu);
        const size_t was = s_groups.size();
        std::erase_if(s_groups, [&](const Group& g) { return g.name == name; });
        if (s_sel == name) s_sel.clear();
        return s_groups.size() != was;
    };
    // group.set(name, {x, y, z, yaw, path, speed, mode, loose, ground}) -> true, or false and why
    grp["set"] = [](const std::string& name, sol::table t) -> std::tuple<bool, sol::optional<std::string>> {
        std::lock_guard lk(s_mu);
        Group* g = find(name);
        if (!g) return {false, std::string("no group called ") + name};
        if (const sol::optional<std::string> n = t["name"]; n && *n != name) {  // (a new name)
            if (!goodName(*n)) return {false, std::string("a name is letters, digits and _ (1-32)")};
            if (find(*n)) return {false, std::string("there is a group called ") + *n + " already"};
            if (s_sel == name) s_sel = *n;
            g->name = *n;
        }
        apply(*g, t);
        return {true, sol::nullopt};
    };
    grp["get"] = [](const std::string& name, sol::this_state ts) -> sol::object {
        std::lock_guard lk(s_mu);
        const Group* g = find(name);
        return g ? sol::make_object(ts, entry(sol::state_view(ts), *g)) : sol::make_object(ts, sol::lua_nil);
    };
    grp["list"] = [](sol::this_state ts) {
        std::lock_guard lk(s_mu);
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        int i = 1;
        for (const Group& g : s_groups) out[i++] = entry(lv, g);
        return out;
    };
    // group.tag(name, handle or object) -> true, or false and why: it follows the group from where it is now (out of
    // any other group first). A flight group's fighter tags its flight group.
    grp["tag"] = [](const std::string& name, double target) -> std::tuple<bool, sol::optional<std::string>> {
        const u32 id = ::rt::worldspawn::placedId(target);
        std::lock_guard lk(s_mu);
        Group* g = find(name);
        if (!g) return {false, std::string("no group called ") + name};
        if (!id) return {false, std::string("only placed objects can be tagged")};
        if (Group* was = groupOfId(id); was == g) return {false, std::string("it is in this group already")};
        if (g->members.size() >= kMaxMembers) return {false, std::string("a group holds 64 at most")};
        dropId(id);
        Member m;
        m.id = id;  // (its spot in the group: read next frame, where it stands)
        g->members.push_back(m);
        logf("group", "%s: placed object %u tagged", name.c_str(), id);
        return {true, sol::nullopt};
    };
    // group.untag(handle or object) -> true if it was in a group
    grp["untag"] = [](double target) {
        const u32 id = ::rt::worldspawn::placedId(target);
        std::lock_guard lk(s_mu);
        if (!id || !groupOfId(id)) return false;
        dropId(id);
        logf("group", "placed object %u untagged", id);
        return true;
    };
    // group.release(handle or object[, on]) -> true if it is in a group: let go of its group in play (on, the default:
    // its own AI flies it, not pinned on its spot; a script such as DEFEND drives it) or back in it (false). As a
    // cutscene's WAKE does; a cutscene ending puts every one back, so a script that keeps one calls it again.
    grp["release"] = [](double target, sol::optional<bool> on) {
        const u32 id = ::rt::worldspawn::placedId(target);
        {
            std::lock_guard lk(s_mu);
            if (!id || !groupOfId(id)) return false;
        }
        ::rt::groupctl::release(id, on.value_or(true));
        return true;
    };
    // group.of(handle or object) -> the name of the group it is in, or nil
    grp["of"] = [](double target, sol::this_state ts) -> sol::object {
        const u32 id = ::rt::worldspawn::placedId(target);
        std::lock_guard lk(s_mu);
        const Group* g = id ? groupOfId(id) : nullptr;
        return g ? sol::make_object(ts, g->name) : sol::make_object(ts, sol::lua_nil);
    };
    // group.set_selected(name or nil) / group.get_selected() -> name or nil: the editor's selected group
    grp["set_selected"] = [](sol::optional<std::string> name) {
        std::lock_guard lk(s_mu);
        s_sel = name && find(*name) ? *name : std::string();
        return !s_sel.empty();
    };
    // group.get_picked() -> a count that grows with each click on a diamond (the level editor opens FLIGHT GROUP then)
    grp["get_picked"] = [] {
        std::lock_guard lk(s_mu);
        return s_picked;
    };
    grp["get_selected"] = [](sol::this_state ts) -> sol::object {
        std::lock_guard lk(s_mu);
        return s_sel.empty() ? sol::make_object(ts, sol::lua_nil) : sol::make_object(ts, s_sel);
    };
    // group.show(on): drawn in the editor view (and pickable); no argument: whether it is
    grp["show"] = [](sol::optional<bool> on) {
        std::lock_guard lk(s_mu);
        if (on) s_show = *on;
        return s_show;
    };
}
}  // namespace rt::lua::groupctl
