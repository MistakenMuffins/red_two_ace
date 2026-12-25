// The placed objects' 3D sounds in a custom level: the nearest 3 engine loops of a kind, VOLUME (sound_limit.h).
#include "sound_limit.h"
#include "game_addrs.h"

#include "camera_rig.h"
#include "group_ctrl.h"
#include "objects.h"
#include "play_mode.h"
#include "runtime.h"
#include "world_spawn.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace rt::sndlimit {
namespace {

constexpr gaddr::GameAddr kLoopAdd{0x800221D8u}, kLoopAddEnd{0x80022234u};  // the engine loops' wrapper of SndEmitterAddEx
constexpr int kLoud = 3;             // loops of one kind that play
constexpr double kFade = 0.3;        // seconds to fade in / out
constexpr double kPick = 0.25;       // seconds between picks
constexpr double kForget = 2.0;      // an emitter not updated for this long is gone
constexpr size_t kMax = 512;


struct Em {
    u32 uid = 0, obj = 0, lead = 0;  // its placed id, the object it is in, that id's own object (a flight group's)
    u64 kind = 0;          // the owner's vtable and the emitter's place in it
    bool loop = false;
    double pos[3] = {0, 0, 0};
    double fade = 1.0, want = 1.0;
    u64 seenTb = 0;
};
std::unordered_map<u32, Em> s_ems;
u64 s_pickTb = 0;

double seconds(u64 dtb) { return double(dtb) / double(kTbClock); }

bool readPos(u32 p, double out[3]) {
    if (!guestPtr(p)) return false;
    for (u32 i = 0; i < 3; i++) out[i] = pkf(p + 4 * i);
    return std::isfinite(out[0] + out[1] + out[2]);
}

// what its owner's VOLUME and its flight group's make it (1 = as the game plays it)
double userVolume(const Em& e) {
    double v = objects::soundVolume(e.obj);
    if (v == 1.0 && e.lead != e.obj) v = objects::soundVolume(e.lead);  // (a flight group's EDIT STATS: on the group)
    if (v == 1.0 && e.uid) v = objects::soundVolume(worldspawn::objectOfId(e.uid));  // (... or on its first fighter)
    return v * (e.uid ? groupctl::volumeOfId(e.uid) : 1.0);
}

// the loops of each kind nearest the camera play, the rest fade out
void pick(u64 now) {
    std::erase_if(s_ems, [&](const auto& kv) { return seconds(now - kv.second.seenTb) > kForget; });
    camrig::Pose cam;
    if (!camrig::currentPose(cam)) return;
    const double eye[3] = {cam.m[9], cam.m[10], cam.m[11]};
    std::unordered_map<u64, std::vector<std::pair<double, Em*>>> kinds;
    for (auto& [em, e] : s_ems) {
        if (!e.loop) continue;
        double d = 0;
        for (int i = 0; i < 3; i++) d += (e.pos[i] - eye[i]) * (e.pos[i] - eye[i]);
        kinds[e.kind].push_back({d, &e});
    }
    for (auto& [kind, list] : kinds) {
        std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (size_t i = 0; i < list.size(); i++) list[i].second->want = i < size_t(kLoud) ? 1.0 : 0.0;
    }
}

u32 scaled(u32 v, double k) { return u32(std::clamp(std::lround(double(v) * k), 0L, 127L)); }

}  // namespace

void added(u32 em, u32 posPtr, u32 lr, u32& maxVol, u32& minVol) {
    if (!playmode::inLevel()) {
        s_ems.clear();
        return;
    }
    u32 uid = 0, obj = 0;
    if (!guestPtr(em) || !worldspawn::soundOwner(em, uid, obj)) return;  // (not a placed object's)
    if (s_ems.size() >= kMax && !s_ems.count(em)) return;
    Em e;
    e.uid = uid, e.obj = obj;
    worldspawn::objectsOfId(uid, &e.lead);
    e.loop = lr > kLoopAdd && lr < kLoopAddEnd;
    e.kind = (u64(pk32(obj + 0x80)) << 32) | (em - obj);
    readPos(posPtr, e.pos);
    e.seenTb = tbNow();
    if (e.loop) {  // (a new loop starts as loud as the others of its kind would let it: picked at the next pick)
        const auto same = std::count_if(s_ems.begin(), s_ems.end(), [&](const auto& kv) { return kv.second.loop && kv.second.kind == e.kind && kv.second.want > 0; });
        e.fade = e.want = same < kLoud ? 1.0 : 0.0;
    }
    s_ems[em] = e;
    const double k = userVolume(e) * e.fade;
    maxVol = scaled(maxVol, k), minVol = scaled(minVol, k);
}

void update(u32 em, u32 posPtr, u32& vol) {
    if (s_ems.empty()) return;
    const auto it = s_ems.find(em);
    if (it == s_ems.end()) return;
    Em& e = it->second;
    const u64 now = tbNow();
    const double dt = std::min(seconds(now - e.seenTb), 0.25);
    e.seenTb = now;
    readPos(posPtr, e.pos);
    if (seconds(now - s_pickTb) >= kPick) {
        s_pickTb = now;
        pick(now);
    }
    if (e.fade != e.want) e.fade = e.want > e.fade ? std::min(e.want, e.fade + dt / kFade) : std::max(e.want, e.fade - dt / kFade);
    vol = scaled(vol, userVolume(e) * e.fade);
}

}  // namespace rt::sndlimit
