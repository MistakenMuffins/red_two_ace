// The custom cutscene player's data (cutscene.cpp; cutscene.h has the what): its types, the level's cutscenes and
// mission graph, and the helpers that pose and place their objects, for code built on top of the player (the scene
// graph's feed, tools on ext.h's cutscene hooks). Everything here belongs to the game thread.
#pragma once
#include "camera_api.h"
#include "ctx.h"
#include "lua_core.h"
#include "scene_graph.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace rt::cutscene::detail {
using json = nlohmann::ordered_json;
namespace sg = ::rt::scenegraph;

constexpr double kMaxLength = 600.0;  // a scene's longest length (seconds)
constexpr double kPi = 3.14159265358979323846;
constexpr int kMissionCut = -1;       // the mission graph, as a cutscene number (its scene 1: MISSION START, 2..: s_cues)

// ---- the cutscenes and their scenes ---------------------------------------------------------------------------------
struct Cam {
    double x = 0, y = 0, z = 0, yaw = 0, pitch = 0, roll = 0;  // degrees (roll is kept, not shown yet)
    double fov = 0;                                           // vertical degrees, 0 = the game's
    double sway = 0;  // (viewAt only) the HANDHELD roll, degrees: shown (the scene's own roll still isn't)
};
// a puppet's pose: place and turn (a unit quaternion x, y, z, w of its +0x84 rows, made proper: see quatOf)
struct Pose {
    float pos[3] = {0, 0, 0};
    float q[4] = {0, 0, 0, 1};
};
struct PKey {
    double t;  // seconds on the scene's clock
    Pose p;
};
// a puppet of a scene (2026-12-07: PUPPET in cutscene mode; its track: recorded by the old RECORD, played): a placed object by its
// placed-object id (world_spawn.h placedId), the pose it starts the scene in, and its track (empty: it holds its start)
struct HKey {  // a walker's head: degrees, body-relative
    double t, yaw, pitch;
};
// R2 SMOOTHING of a REC FLIGHT take (2026-12-18: "off, then fine tune it"): non-destructive (the samples stay),
// off by default (nothing set: the samples played as recorded). Sliders 0-100: PATH (position), TURN (heading and
// pitch), ROLL, SPEED (the pace along the path): centred filters (no lag) over up to +-1.5 s at 100. ROLL MODE: 0 as
// recorded, 1 AUTO (banked into its turns, up to maxBank degrees), 2 MIX (half way). The trimmed span's first and last
// poses stay where they were. The file's "smooth": {path, turn, roll, speed, roll_mode, max_bank}
struct Smooth {
    double path = 0, turn = 0, roll = 0, speed = 0;
    double maxBank = 45;
    int rollMode = 0;
    bool on() const { return path > 0 || turn > 0 || roll > 0 || speed > 0 || rollMode != 0; }
};
// KEYFRAMES (2026-12-20: "a new graph Keyframe which allows the object to be manipulated the same way blender,
// g s r keys. Scrub the bar to another time, rotate with r, it smooth transitions to the new angle"): a pose at a time
// on the scene's clock. ease: how it goes on to the next key: 0 SMOOTH (a curve through the keys, eased at the first
// and last), 1 LINEAR, 2 HOLD (stays, then jumps). The file's "keys": [{t, pos, rot, ease}]
struct KKey {
    double t = 0;
    Pose p;
    int ease = 0;
};
struct Actor {
    u32 id = 0;
    Pose start;
    // its keyframes, by time. REPLACE (keysMode 0): they win over its recorded track and its MOVEs from its first key to
    // its last; outside that span the track / MOVE has it, else it holds the nearest key. ON PATH (keysMode 1, 2026-12-20,
    // "how do I adjust/keyframe while still letting it ride its movement path"): each key is an offset from where
    // its take / MOVE / group path / spot puts it then (pos: right, up, forward of that pose; q: a turn about its own
    // axes), eased in from nothing kKeyBlend s before the first key and back out after the last. -1: not chosen yet
    // (its first key picks: ON PATH when something moves it in the scene). The file's "keys_mode": "add" / "replace"
    std::vector<KKey> keys;
    int keysMode = -1;
    std::vector<PKey> track;
    std::vector<HKey> head;  // a walker's head turns (recorded while driven; 2026-12-07: it froze looking about)
    // TRIM (2026-12-18, REC FLIGHT takes): seconds cut off the track's start / end, the samples kept (the graph's bar
    // edges drag them back out). The puppet holds the pose at the trimmed start before it and the trimmed end after it.
    double trimStart = 0, trimEnd = 0;
    Smooth smooth;
    // (not saved) the smoothed samples, made again when the track, its trim or its smoothing change (smoothedOf)
    mutable std::shared_ptr<const std::vector<PKey>> smoothed;
    mutable u64 smoothSig = 0;
};
struct CKey {
    double t;
    struct {
        double x, y, z, yaw, pitch, fov;
    } c;
};
// a scene camera's TARGET (2026-12-07): the camera keeps its place (or its recorded track) and always looks at it,
// roll level. It stands at pos, or rides a spline path from its start on the scene's clock (a smooth tilt with the
// camera in one spot), or follows a placed object.
struct Target {
    bool on = false;
    double pos[3] = {0, 0, 0};  // where it stands (no path / object to follow)
    std::string path;           // it rides this spline path ("" none)
    double speed = 0;           // along it, world units a second (0: the whole path over the scene's length, eased)
    u32 follow = 0;             // it is this placed object (its id; 0 none; gone: pos)
};
// a flight group of a scene (PUPPET on a group, 2026-12-08: "isn't viewable in cutscene mode to puppet it"): its
// GROUP row is in the scene's graph, and while the scene plays its controller holds this pose (its members on their
// spots) until a MOVE of its own takes it
struct GroupStart {
    std::string name;
    double pos[3] = {0, 0, 0};
    double rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // (rows right, up, nose)
};
struct Scene {  // one camera cut; its number is its place in its cutscene (1, 2, ...)
    double length = 10.0, fadeIn = 0.5, fadeOut = 0.5, gap = 0.0;  // (a new scene: 10 s, 2026-12-08)
    std::string music = "keep";  // "keep", "none" or a music name (music.name)
    bool letterbox = true;
    bool freeze = false;         // WORLD "freeze" (else "run")
    bool reset = false;          // START "reset" (else "continue")
    double handheld = 0.0;       // HANDHELD (2026-12-14): the whole scene's camera sways as if held by hand (0 off, 1 a
                                 // steady hand, up to 3); the graph's HANDHELD bars add to it
    // PILOT IN COCKPIT (the graph's ship rows): placed ids (a GROUP row's id: its members) whose hi-detail hangar model
    // gets the pilot in its seat while this scene shows (hi_detail.h; the file's "pilots")
    std::vector<u32> pilots;
    Cam cam;
    Target target;
    std::vector<Actor> actors;    // its puppets
    std::vector<GroupStart> groups;  // its flight groups
    std::vector<CKey> camTrack;   // the camera's moves (the old RECORD's: played); empty: it stays at cam
    std::vector<sg::Event> events;  // the scene graph's events (2026-12-07), in the order they were made
    json otherEvents = json::array();  // events of kinds this player doesn't know: written back as they were
    json file = json::object();  // as read: fields the player doesn't know are written back as they were
};
struct Cut {
    int n = 0;  // its number for good: cutscene_NN.json
    std::string name;
    bool entrance = false;  // PLAY AT LEVEL START
    std::vector<Scene> scenes;
    json file = json::object();
};

// ON DAMAGE (2026-12-10: "scripts for onHit damage, like if a transport is hit, and the script is set to 50%
// health, play a voice line"): more mission graph timelines, each watching one placed object (a flight group: its
// fighters together). Its 0 s is the moment that object's health first drops to `pct` % of what it had when the
// mission clock started (0: it is destroyed or gone), once a mission; its events then go off on the mission clock from
// that moment. Saved in mission.json "on_damage": [{id, health, events}]. The graph names them as scenes 2.. of the
// mission graph (1: MISSION START).
// ON FRIENDLY FIRE (2026-12-10): a Cue with `ff`: its 0 s is the moment the player's shot hits an object of the
// player's side (`id` 0: any; else that placed object, a flight group: any of its fighters). `again` seconds after it
// went off it may go off again (its timeline starts over); 0: once a mission. Saved in mission.json
// "on_friendly_fire": [{id, again, events}].
// ON WAVE DESTROYED (2026-12-11: "an event when all ties for the wave are destroyed"): a Cue with `wave`: its 0 s
// is when every flight group with an ATTACK script of that WAVE number is shot down (scripts\attack.lua tells us:
// cutscene.wave_destroyed), once a mission. Saved in mission.json "on_wave_destroyed": [{wave, events}].
// ON CHALLENGE WAVE START / END (2026-12-18): a Cue with `wave` and `cw` 1 / 2: its 0 s is when a challenge map's
// wave n starts (WAVE n shown, its enemies sent) / ends (every enemy of it down, or skipped); scripts\challenge.lua
// tells us: cutscene.challenge_wave(n, "start" | "end"). Once a play each. Saved in mission.json
// "on_challenge_wave": [{wave, at = "start" | "end", events}].
// ON OBJECTIVE LOST (2026-12-23, "objective lost (1,2,3 etc) -> play sound"): a Cue with `lost` n and `card` (an objective
// card's own number, core.objectives "key"): its 0 s is when n of that card's ships are gone; scripts\objectives.lua tells
// us: cutscene.objective_lost(card, n). Once a play. Saved in mission.json "on_objective_lost": [{card, lost, events}].
// SEQUENCES (2026-12-22, "the seq 1 mission graph will still run even in seq 2"): a mission in parts (the level scripts'
// core.sequences; cutscene.set_sequence says which one runs / the editor shows). `seq` n: this timeline runs in sequence n
// only and stops when it ends; 0: in every one. MISSION START runs in sequence 1 only (s_missionAll: in every one).
// SEQ n START: a Cue with `first`: its 0 s is when the player has control in sequence n (2 and up). Saved as "seq" in the
// timeline's entry, "on_sequence_start": [{seq, events}] and "every_sequence": true (MISSION START's).
struct Cue {
    int seq = 0;
    bool first = false;
    u32 id = 0;
    int pct = 50;
    bool ff = false;    // ON FRIENDLY FIRE (else ON DAMAGE)
    int wave = 0;       // ON WAVE DESTROYED: that ATTACK wave (else 0); with cw: the challenge wave
    int cw = 0;         // (with wave) 0 ON WAVE DESTROYED, 1 ON CHALLENGE WAVE START, 2 ON CHALLENGE WAVE END
    int lost = 0;       // ON OBJECTIVE LOST: this many of card's ships gone (else 0)
    int card = 0;       // (with lost) the card
    int again = 0;      // (ON FRIENDLY FIRE) seconds before it may go off again, 0 once
    // (2026-12-18, mission graph step 5) ON ALL DESTROYED: `all` its objects (placed ids / flight groups); it goes off
    // when every one of them was seen and is gone or dead. ON ALL OBJECTIVES DONE: when every shown objective is done
    bool allOf = false;
    std::vector<u32> all;
    bool objs = false;
    Scene scene;        // its events (t: seconds after it fires)
    double start = -1;  // (play) the mission clock when it fired, -1 not yet
    int64_t full = 0;   // (play) its health when first seen: 100 %
    int tenth = 10;     // (play) the last tenth of its health the log named (it names each tenth it drops to)
    std::vector<char> seen;  // (play, ON ALL DESTROYED) each object seen alive (one put away since: not)
};

// ---- the player -----------------------------------------------------------------------------------------------------
enum class Phase { Off, Resetting, Scene, Gap };
struct Step {
    int cut;    // the cutscene's number
    int scene;  // its scene, from 1
};
struct Run {
    Phase phase = Phase::Off;
    std::vector<Step> list;  // the scenes to play, in order (one cutscene, or the entrance cutscenes one after another)
    size_t at = 0;           // list[at] plays now
    double t = 0;            // seconds in the scene (Scene) or the gap (Gap)
    int cut = 0;             // the cutscene playing now (cutscene_start sent for it; 0: none yet)
    int scene = 0;           // its scene showing (0: none, in a gap)
    bool musicPaused = false;  // a scene's MUSIC "none" paused the music (it resumes after the cutscene)
};

// ---- the level's cutscenes (cutscene.cpp) ---------------------------------------------------------------------------
extern std::vector<Cut> s_cuts;   // in number order
extern int s_edit;                // the cutscene being edited: the free camera's shots are its scenes (0: none)
extern bool s_loaded;             // a custom level's cutscenes are loaded (its folder)
extern Scene s_mission;           // the mission graph's events (MISSION START)
extern std::vector<Cue> s_cues;   // its other timelines (ON DAMAGE / ON FRIENDLY FIRE / ON WAVE DESTROYED)
extern int s_seq, s_seqs;         // the sequence that runs (playing) or shows (editing), and how many there are
extern bool s_missionAll;         // MISSION START's events run in every sequence (else in sequence 1)
inline bool inSequence(const Cue& q) { return !q.seq || q.seq == s_seq; }
int startTimeline();              // the shown sequence's START timeline, as s_missionShow (1 MISSION START)
extern int s_missionShow;         // the mission graph's timeline shown (1 MISSION START, 2.. s_cues[n - 2])
extern std::vector<std::pair<int, std::string>> s_lossCards;  // the cards' names (cutscene.set_loss_cards), for the labels
extern bool s_missionLua;         // the level has scripts\mission.lua (the graph says so: its logic isn't shown there)
extern Run s_run;                 // what plays now
extern std::vector<Step> s_request;  // cutscene.play*: started on the next frame
extern std::vector<sg::Unit> s_units;  // the units SPAWN lists (cutscene.set_units)
extern std::vector<sg::ActionDef> s_actions;  // the actions ACTION lists (cutscene.set_actions: core.actions')
// VOICE / SOUND's lists (loadLines makes them once)
extern std::shared_ptr<const std::vector<sg::Line>> s_voiceList, s_soundList;

// ---- helpers (cutscene.cpp) -----------------------------------------------------------------------------------------
std::string lower(std::string s);
Cut* cutOf(int n);                  // by its number, nullptr none
std::vector<Step> stepsOf(const Cut& k);
// flight groups as graph rows (sg::kGroupIds + n) and the placed objects behind an id (a group: its members)
u32 groupId(const std::string& name);
std::string groupName(u32 id);
std::vector<u32> idsOf(u32 id);
// poses: the object's matrix +0x84 and place +0xA8
cam::Pose poseOf(const Cam& c);
Cam camOf(const cam::Pose& p, double roll);
void quatOf(const float in[9], float q[4]);
Pose poseNow(u32 obj);
void putAt(u32 obj, const Pose& p);
Pose poseAt(const Actor& a, double t);
double trackFrom(const Actor& a);  // its track's first shown time (the first key + its start trim)
double trackTo(const Actor& a);    // its last shown time (the last key - its end trim)
// TRIM: the seconds cut off placed id's recorded track's start / end in s (its samples stay: dragged back out, they
// show again; at least 0.1 s stays shown). false: it has no track there
bool trimTrack(Scene& s, u32 id, double start, double end);
// R2 SMOOTHING: placed id's take in s gets these settings (clamped). false: no recorded track there
bool setSmooth(Scene& s, u32 id, const Smooth& sm);
// the samples a puppet plays: smoothed (cached), or nullptr when it isn't smoothed (its track as recorded)
std::shared_ptr<const std::vector<PKey>> smoothedOf(const Actor& a);
bool moves(const Actor& a);
// KEYFRAMES: t is within its REPLACE keys' span (they drive it there; ON PATH keys never do)
bool keyedAt(const Actor& a, double t);
// ON PATH keys: their offset at t (none outside the span and its blends: the identity pose); base turned / moved by an
// offset; placed id's base pose at t in s (its MOVE, take or spot without its keys; false: not known, a group path)
constexpr double kKeyBlend = 0.5;
Pose offsetAt(const Actor& a, double t);
Pose addOffset(const Pose& base, const Pose& off);
bool basePose(Ctx& c, const Scene& s, u32 id, double t, Pose& out);
// p (placed id's base pose at t) gets its ON PATH keys' offset
void applyKeys(const Scene& s, u32 id, double t, Pose& p);
// placed id's keys mode in s (-1 not chosen yet: picked now, ON PATH when a take / MOVE moves it there)
bool keysOnPath(Scene& s, u32 id);
// a key at t on placed id from an edit: `before` its pose at t then (as shown), `after` the edited one. ON PATH: the
// offset that turns its base pose (before without its offset) into after; REPLACE: after itself
void keyFromEdit(Scene& s, u32 id, double t, const Pose& before, const Pose& after, int ease);
// placed id's keys mode in s: c given, its keys turned into the other kind so it stays where it is; else read anew
void setKeysMode(Ctx* c, Scene& s, u32 id, bool onPath);
// the object the editor is moving / turning now (0 none): the scene's MOVEs, takes, keys, SPINs and HYPERs leave it be
// while the scrub re-poses the rest (2026-12-20: R on a MOVEd ship snapped back to its path each frame)
void holdForEdit(u32 obj);
const Actor* actorOf(const Scene& s, u32 id);
// a key at t on placed id's puppet in s (one within 1 ms: replaced; ease < 0: the replaced one's, else SMOOTH); the
// puppet is made if it has none (its start: p)
void setKey(Scene& s, u32 id, double t, const Pose& p, int ease);
int removeKeys(Scene& s, u32 id, const std::vector<double>& times);  // the keys at those times (within 1 ms) go; how many
// the keys at those times move by dt (all keys: times empty); kept in 0..kMaxLength and in order
void retimeKeys(Scene& s, u32 id, const std::vector<double>& times, double dt);
void easeKeys(Scene& s, u32 id, const std::vector<double>& times, int ease);
// placed id `to`'s keys in dst become `keys` (relative: moved and turned as a whole so the first key is at `at`, the
// target's pose then); false: none to paste
bool pasteKeys(Scene& dst, u32 to, std::vector<KKey> keys, int mode, bool relative, const Pose& at);  // (mode: keysMode; ON PATH never relative)         // it has a recorded track (or head turns)
bool targetAt(const Scene& s, double t, double out[3]);
void aim(Cam& c, const double p[3]);
Cam camAt(const Scene& s, double t);
Cam viewAt(int cutN, const Scene& s, double t);  // the scene camera at t (its CUT / CAM PATH / CHASE bars too)
double yawOf(const double d[3]);
// the scene's events at time t
void publishTexts(const Scene* s, double t);  // the TEXT overlays shown (nullptr: none)
void loadLines();                   // VOICE / SOUND's lists (once)
std::shared_ptr<const std::vector<sg::Line>> songList();  // MUSIC's songs (once)
void hear(const sg::Event& e);      // a VOICE / SOUND / MUSIC event played now
const sg::Event* activeMove(const Scene& s, u32 id, double t);
bool boomed(const Scene& s, u32 id, double t);
bool dead(u32 obj);                 // destroyed while the cutscene plays
bool movePose(Ctx& c, const sg::Event& e, u32 obj, int k, double t, Pose& out);
void placeMoves(Ctx& c, const Scene& s, double t, bool live, bool hold);
void placeHypers(Ctx& c, const Scene& s, double t, bool live);
void placeSpins(const Scene& s, double t);
void releasePaced();
void hyperReset();
void chaseOffset(const Scene& s, sg::Event& e);
// special units (LAND / TAKE OFF / WINGS / DROP)
u32 unitCaps(u32 obj);
u32 capsOfClass(u32 cls);
std::string unitName(u32 cls);
void spotOf(const sg::Event& e, u32 obj, int k, double& x, double& z, double& yaw);
double foundHeight(Ctx& c, const sg::Event& e);
}  // namespace rt::cutscene::detail

namespace rt::cutscene {
detail::Scene* sceneAt(const detail::Step& st);  // a cutscene's scene or a mission graph timeline, nullptr none
std::string objectLabel(u32 id);                 // "AT-ST #3", "GROUP CONVOY (4)", "#4 (gone)"
std::string readyEvent(scenegraph::Event& e);    // checked and clamped for a scene: "" or why not
// adds e to s: "" (index: its place, from 0) or why not
std::string addEvent(detail::Scene& s, scenegraph::Event e, size_t* index = nullptr);
double contentEnd(const detail::Scene& s);       // where its last event or track ends
void viewPoint(Ctx& c, double out[3]);           // where the view looks: the ground its line meets, else 300 ahead
}  // namespace rt::cutscene

namespace rt::lua::cutscene {
// Lua's way to name them (cutscene.cpp): a cutscene by its number or its name (any case), nullptr none; scene s (from
// 1) of k, else 0
::rt::cutscene::detail::Cut* cutOf(const sol::object& o);
int placeOf(const ::rt::cutscene::detail::Cut& k, double s);
}  // namespace rt::lua::cutscene
