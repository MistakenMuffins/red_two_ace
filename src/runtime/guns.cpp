// Gun swaps: see guns.h.
#include "guns.h"
#include "game_addrs.h"

#include "object_track.h"
#include "mods.h"
#include "runtime.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace rt::guns {
namespace {
constexpr gaddr::GameAddr kCodeEnd{0x7FD9E2F0u};
constexpr u32 kCodeStart = 0x7FC00000u;  // the game's code (VT0 + VT1)
constexpr int kMaxGuns = 24;

std::mutex s_mu;
std::map<u32, std::string> s_types;  // fire function -> where it was seen
bool s_loaded = false, s_dirty = false;
std::map<u32, u32> s_orig;           // gun block -> the fire function it had (swapped guns, this mission)
double s_learnTimer = 0;
bool s_inMission = false;

std::string path() { return mods::userDir() + "debug/gun_types.txt"; }

// found in the code (AiGunInit? callers that store a fire function: spawn-anything thread 2026-12-01)
void seed() {
    const std::pair<u32, const char*> known[] = {
        {GA(0x7FCF7E7Cu), "TIE Bomber bombs (class 0x26)"},
        {GA(0x7FD08E64u), "Calamari HQ (OBJcalamariHeadquarter::Fire)"},
        {GA(0x7FD113ACu), "AT-AT (class 0x9B)"},
        {GA(0x7FCF9214u), "init 7FD8E1F0"}, {GA(0x7FD0375Cu), "init 7FD93E6C"}, {GA(0x7FD0655Cu), "init 7FD94D14"},
        {GA(0x7FD08B20u), "init 7FD96304"}, {GA(0x7FD14B90u), "init 7FD996A0"},
    };
    for (const auto& [f, n] : known) s_types.emplace(f, n);
}
void load() {
    if (s_loaded) return;
    s_loaded = true;
    seed();
    std::ifstream in(path());
    std::string line;
    while (std::getline(in, line)) {
        unsigned f = 0;
        char name[200] = {};
        if (line.empty() || line[0] == '#') continue;
        if (std::sscanf(line.c_str(), "%x %199[^\r\n]", &f, name) >= 1 && isFireFunction(f)) s_types[f] = name;
    }
}
void save() {
    std::ofstream out(path(), std::ios::trunc);
    if (!out) return;
    out << "# AI gun fire functions Red Two has seen (guns.cpp): address, then the object it was on. Edit names freely.\n";
    char a[16];
    for (const auto& [f, n] : s_types) {
        std::snprintf(a, sizeof a, "%08X ", f);
        out << a << n << "\n";
    }
    s_dirty = false;
}
}  // namespace

namespace {
struct Launched {
    u32 owner;
    GunLaunch l;
};
std::unordered_map<u32, Launched> s_launch;  // gun block -> its launch (game thread)
}  // namespace

bool isFireFunction(u32 f) { return f >= kCodeStart && f < kCodeEnd && (f & 3) == 0; }

std::vector<Gun> list(u32 obj) {
    std::vector<Gun> v;
    if (!guestPtr(obj)) return v;
    u32 g = rd32(obj + 0xE8);
    for (int i = 0; i < kMaxGuns && guestPtr(g); i++) {
        if (rd32(g + 0x68) != obj) break;  // (not a gun of this object: not a gun list)
        Gun x;
        x.addr = g, x.fire = rd32(g + 0x90), x.ammo = int(s16(u16(rd16(g + 0x98))));
        {
            std::lock_guard lk(s_mu);
            const auto it = s_orig.find(g);
            x.orig = it != s_orig.end() ? it->second : x.fire;
        }
        v.push_back(x);
        g = rd32(g + 0x84);
    }
    return v;
}

bool setFire(u32 obj, int index, u32 fire) {
    const std::vector<Gun> v = list(obj);
    if (index < 1 || index > int(v.size())) return false;
    const Gun& g = v[size_t(index - 1)];
    const u32 to = fire ? fire : g.orig;
    if (!isFireFunction(to)) return false;
    {
        std::lock_guard lk(s_mu);
        if (!s_orig.count(g.addr)) s_orig[g.addr] = g.fire;
        if (to == s_orig[g.addr]) s_orig.erase(g.addr);
    }
    wr32(g.addr + 0x90, to);
    logf("guns", "object %08X gun %d (%08X): fires %s (was %08X)", obj, index, g.addr, label(to).c_str(), g.fire);
    return true;
}

void setLaunch(u32 gun, u32 owner, const GunLaunch& l) {
    if (l.kind == Launch::Own) s_launch.erase(gun);
    else s_launch[gun] = {owner, l};
    logf("guns", "object %08X gun %08X: launches %s", owner, gun, launchName(l.kind));
}

GunLaunch launchOf(u32 gun) {
    const auto it = s_launch.find(gun);
    if (it == s_launch.end()) return {};
    if (rd32(gun + 0x68) != it->second.owner) {  // (the object is gone: its block taken by another)
        s_launch.erase(it);
        return {};
    }
    return it->second.l;
}

const char* launchName(Launch k) {
    switch (k) {
    case Launch::Homing: return "homing";
    case Launch::Proton: return "proton";
    case Launch::Cluster: return "cluster";
    case Launch::Bomb: return "bomb";
    case Launch::Ion: return "ion";
    default: return "laser";
    }
}

std::vector<Type> types() {
    std::lock_guard lk(s_mu);
    load();
    std::vector<Type> v;
    for (const auto& [f, n] : s_types) v.push_back({f, n});
    std::sort(v.begin(), v.end(), [](const Type& a, const Type& b) { return a.from < b.from; });
    return v;
}

std::string label(u32 fire) {
    char a[16];
    std::snprintf(a, sizeof a, "%08X", fire);
    std::lock_guard lk(s_mu);
    load();
    const auto it = s_types.find(fire);
    return it != s_types.end() ? it->second + " (" + a + ")" : std::string(a);
}

void frame(double dt, bool inMission) {
    if (!inMission) {
        if (s_inMission) {
            std::lock_guard lk(s_mu);
            s_orig.clear();
        }
        s_launch.clear();
        s_inMission = false;
        return;
    }
    s_inMission = true;
    if ((s_learnTimer += dt) < 1.0) return;
    s_learnTimer = 0;
    // the guns of the objects around: a new fire function gets the name of the first object seen with it
    std::vector<std::pair<u32, std::string>> found;
    for (const track::ObjectInfo& o : track::trackedObjects()) {
        for (const Gun& g : list(o.ptr)) {
            if (!isFireFunction(g.orig)) continue;
            char c[24];
            std::snprintf(c, sizeof c, "class 0x%02X", o.cls);
            found.emplace_back(g.orig, !o.name.empty() ? o.name + (o.cls ? std::string(" (") + c + ")" : "") : std::string(o.cls ? c : "?"));
        }
    }
    std::lock_guard lk(s_mu);
    load();
    for (const auto& [f, n] : found) {
        const auto it = s_types.find(f);
        if (it == s_types.end() || it->second.rfind("init ", 0) == 0) {  // (a code-only guess gets the real name)
            s_types[f] = n;
            s_dirty = true;
            logf("guns", "new kind of gun: %08X on %s", f, n.c_str());
        }
    }
    if (s_dirty) save();
}
}  // namespace rt::guns
