// The scene graph's data (scene_graph.h has the what and the threads): the event kinds' names, the View, the edits
// and the switches handed between the game thread and the window that draws it.
#include "scene_graph.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <mutex>
#include <utility>

namespace rt::scenegraph {
namespace {

std::mutex s_mu;
View s_view;
std::vector<Cmd> s_cmds;
State s_state;

constexpr const char* kNames[kKinds] = {"move", "fire", "boom", "wake", "freeze", "show", "hide", "freeze_hide",
                                             "land", "takeoff", "wings", "drop", "target_move", "spawn", "text", "cut", "shake",
                                             "cam_path", "cam_chase", "hyperspace", "remove", "spin", "voice", "sound",
                                             "music", "win", "lose", "cutscene", "wave", "call", "objective", "zoom",
                                             "action"};

}  // namespace

const char* howName(Kind k, int how) {
    switch (k) {
    case Kind::Boom: return how == 1 ? "crash" : "explode";
    case Kind::Wings: return how == 1 ? "down" : "up";
    case Kind::Fire: return how == 2 ? "torpedo" : how == 1 ? "ion" : "lasers";
    case Kind::Drop: return how == 1 ? "flyby" : "land";
    case Kind::Spawn: return how == 1 ? "stay" : "remove";
    case Kind::Text: return how == 2 ? "top" : how == 1 ? "middle" : "bottom";
    case Kind::Shake: return how == 2 ? "handheld" : how == 1 ? "fade" : "even";
    case Kind::Objective: return how == 2 ? "hidden" : how == 1 ? "done" : "shown";
    default: return nullptr;
    }
}
bool howOf(Kind k, const std::string& name, int& out) {
    for (int h = 0; h < 3; h++)
        if (const char* n = howName(k, h); n && name == n) return out = h, true;
    return false;
}
const char* kindName(Kind k) { return kNames[std::clamp(int(k), 0, kKinds - 1)]; }
bool kindOf(const std::string& name, Kind& out) {
    for (int i = 0; i < kKinds; i++)
        if (name == kNames[i]) return out = Kind(i), true;
    return false;
}

void publish(View v) {
    std::lock_guard lk(s_mu);
    s_view = std::move(v);
}
std::vector<Cmd> take() {
    std::lock_guard lk(s_mu);
    return std::exchange(s_cmds, {});
}
void post(const Cmd& c) {
    std::lock_guard lk(s_mu);
    if (s_cmds.size() < 256) s_cmds.push_back(c);
}
State state() {
    std::lock_guard lk(s_mu);
    return s_state;
}
void set(const State& s) {
    std::lock_guard lk(s_mu);
    s_state = s;
}
View published() {
    std::lock_guard lk(s_mu);
    return s_view;
}

}  // namespace rt::scenegraph
