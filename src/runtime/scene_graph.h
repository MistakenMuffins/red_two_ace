// The scene graph (scene_graph.cpp: its data; 2026-12-07): the cutscene editor's timeline of one scene, in seconds. Each
// object the scene uses is a row (a flight group is one row); its events sit on it at their time: MOVE (follow a
// spline path at a speed) and FIRE (its guns, straight ahead or at another object) are bars with a length; BOOM
// (explode / crash), WAKE / FREEZE (its AI on / off), SHOW / HIDE and FREEZE+HIDE (both: not in the scene yet; a MOVE
// or FIRE starting shows and wakes it) are marks. Special units (2026-12-07; shuttle.cpp's ai.land / ai.takeoff /
// ai.land_wings / ai.drop_cargo / ai.flyby_drop): LAND (on the ground below it, or at a path's end; a Lambda folds its
// wings, a dropship lowers its gear, an X-wing closes its S-foils), TAKE OFF, DROP CARGO (land, drop, an AT-ST out,
// take off; or a FLY-BY DROP over a path's end) are bars; WINGS (up = the landing pose / down = flight) is a mark. A
// scene with a camera TARGET has a TARGET row under the CAMERA row: TARGET MOVE bars (2026-12-07: "only move on a
// specific keyframe") take the target along a path, start to end, over the bar. 2026-12-07 (mid-game cutscenes):
// SPAWN (a mark on the + row: a unit made then, at a spot or a path's start; it gets its own row for later events),
// TEXT bars on the TEXT row (overlay text, the subtitles' look), CUT (a mark on the CAMERA row: another scene's camera
// from then on) and SHAKE (a bar on the CAMERA row). 2026-12-08 ("how do I get a camera to follow an object (or
// path, or something)"): CAM PATH (the camera rides a path over the bar) and CAM CHASE (the camera flies with an
// object or a flight group at an offset in its frame) are bars on the CAMERA row too. A flight group controller (group_ctrl.h; 2026-12-08) is a
// GROUP row: its MOVE takes the controller along a path (its members follow, STRICT / LOOSE as in play), its other
// events work on every member; WHICH OBJECT lists the level's groups. A recorded puppet's track and the scene
// camera's track are bars too. The playhead on the ruler scrubs the scene (the puppets, the MOVE objects and the mini
// camera go to that time while it is dragged). 2026-12-10 (the Ison Corridor remake: "how do I spawn in the objects
// if they come in on hyperspace during a cutscene"): HYPERSPACE IN, a bar: the object is not there before it (hidden,
// far behind), jumps in along its nose at the bar's start and eases to a stop at the spot where it stands when the
// scene starts (where it was placed) by the bar's end, as Ison's intro brings in its transports. REMOVE (
// 2026-12-10: "copy/paste a object I want, puppet it, do my move on the cutscene, then add-event remove"), a mark: the
// object is gone for good from then in a real mission (despawned); in the editor it is only hidden until the
// cutscene ends, so the level keeps it. SPIN (2026-12-10: Ison's debris "flies straight over the camera, then
// approx. 1 or 2s later it flips around"), a bar: the object turns about its own axes over the bar, eased, by `spin`
// degrees of FLIP (nose over), ROLL (about its nose) and TURN (about its up) at once (2026-12-10: "the spin/roll
// cant be combined": one tumble about the axis they make together); on top of a MOVE (or where it stands), and it
// stays turned after.
//
// THE MISSION GRAPH (2026-12-10: "a graph editor but for the level itself, mission timer. for example, at 2s (of
// starting, NOT for the cutscene timer) play a audio, or spawn ties, or destroy x y"): the same window on the level's
// own clock (View::mission; the level editor's MISSION button in level edit). Its 0 s is when the player gets control
// (the chosen option: the entrance cutscene and the fly-in over); it stands still while a cutscene plays or the game is
// paused. Its events: TEXT, VOICE, SOUND, MUSIC (a song, faded in), WIN / LOSE (the mission ends), PLAY CUTSCENE (one
// of the level's cutscenes), SEND WAVE (a WAVE trigger zone's flight groups come) on the TEXT row; SPAWN (the unit stays); BOOM, REMOVE, SHOW / HIDE, WAKE / FREEZE on an
// object's row. No camera, MOVE or FIRE (a cutscene's). cutscene.cpp keeps them in cutscenes\mission.json.
// ON DAMAGE (2026-12-10: "scripts for onHit damage, like if a transport is hit, and the script is set to 50%
// health, play a voice line"): the mission graph has more timelines than MISSION START. WHEN (its title line) picks
// one or makes one: ON DAMAGE of a placed object (a flight group: its fighters together) at a health % (75, 50, 25, 10)
// or DESTROYED; its 0 s is the moment that object's health first drops to it (once a mission), and its events are the
// mission graph's, on its own clock from then (paused as the mission clock is).
//
// cutscene.cpp owns the events (a scene's "events" in its cutscene file), plays them on the scene's clock and makes
// the graph's View each frame; a window draws it (the ImGui frame) and posts the edits back (Cmd), which the game
// thread applies on its next frame.
//
// Threads: publish / take on the game thread; published / state / set / post on any.
#pragma once
#include "ctx.h"

#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace rt::scenegraph {
enum class Kind { Move, Fire, Boom, Wake, Freeze, Show, Hide, FreezeHide, Land, TakeOff, Wings, Drop, TargetMove, Spawn, Text, Cut, Shake,
                  CamPath, CamChase, Hyper, Remove, Spin, Voice, Sound, Music, Win, Lose, PlayCut, Wave, Call, Objective, Zoom, Action };
constexpr int kKinds = 33;
const char* kindName(Kind k);  // "move", "fire", "boom", "wake", "freeze", "show", "hide", "freeze_hide", "land", "takeoff", "wings", "drop",
                               // "target_move", "spawn", "text", "cut", "shake", "cam_path", "cam_chase", "hyperspace", "remove",
                               // "spin", "voice", "sound", "music", "win", "lose", "cutscene", "wave", "call", "objective", "zoom",
                               // "action" (the file's and Lua's)
constexpr u32 kTargetRow = 0xFFFFFFFFu;  // the TARGET row's id: a TARGET MOVE's (no object)
constexpr u32 kTextRow = 0xFFFFFFFEu;    // the TEXT row's id: a TEXT's
constexpr u32 kSpawnIds = 0x40000000u;   // SPAWN units' placed ids are above this (never a level's own 1, 2, ...)
constexpr u32 kGroupIds = 0x30000000u;   // a GROUP row's id: kGroupIds + n (cutscene.cpp names them; files: the group's name)
inline bool groupRow(u32 id) { return id > kGroupIds && id < kSpawnIds; }
// the camera's own events (the CAMERA row, id 0) and the TEXT / TARGET rows': no object
// the TEXT row's events (no object): TEXT, VOICE, SOUND and the mission graph's MUSIC, WIN, LOSE, PLAY CUTSCENE
inline bool textRow(Kind k) {
    return k == Kind::Text || k == Kind::Voice || k == Kind::Sound || k == Kind::Music || k == Kind::Win || k == Kind::Lose || k == Kind::PlayCut ||
           k == Kind::Wave || k == Kind::Call || k == Kind::Objective;
}
inline bool noObject(Kind k) {
    return k == Kind::TargetMove || k == Kind::Cut || k == Kind::Shake || k == Kind::CamPath || k == Kind::CamChase || k == Kind::Zoom ||
           textRow(k);
}
// the row a no-object event sits on (kTargetRow, kTextRow, or 0: the CAMERA row)
inline u32 ownRow(Kind k) { return k == Kind::TargetMove ? kTargetRow : textRow(k) ? kTextRow : 0u; }
bool kindOf(const std::string& name, Kind& out);
// an event's "how" in the file and Lua: BOOM "explode" / "crash", WINGS "up" / "down", DROP "land" / "flyby" (nullptr:
// the kind has none); howOf: false = not one of its kind's
const char* howName(Kind k, int how);
bool howOf(Kind k, const std::string& name, int& out);

struct Event {
    double t = 0;         // its start, seconds on the scene's clock
    Kind kind = Kind::Boom;
    u32 id = 0;           // the object: its placed-object id (world_spawn.h placedId)
    std::string path;     // MOVE: the spline path it follows (from its start); LAND / DROP: where (its end; "" below it);
                          // TARGET MOVE: the path the target rides, start to end over the bar
    double speed = 0;     // MOVE: world units a second along it (0: a ground unit's walk speed, else 200)
    double dur = 1;       // MOVE / FIRE: seconds
    u32 at = 0;           // FIRE: aimed at this placed id (0: straight ahead); CAM CHASE: the one it flies with (a placed
                          // id or a GROUP row)
    int how = 0;          // BOOM: 0 explode, 1 crash; WINGS: 0 up (landing pose), 1 down; DROP: 0 land, 1 fly-by;
                          // TARGET MOVE, CAM PATH: 0 eased in and out, 1 even (the file's and Lua's "ease": true / false);
                          // SPAWN: 0 removed at the cutscene's end, 1 stays (AFTER); TEXT: 0 bottom, 1 middle, 2 top;
                          // SHAKE: 0 even, 1 dying away, 2 HANDHELD (2026-12-14: a movie camera's slow sway, not a quake);
                          // ZOOM: 0 eased in and out, 1 even (the file's and Lua's "ease")
    double rate = 6;      // FIRE: shots a second
    // LAND / DROP CARGO: the height of what it sets down on (world y; NaN: found there, the ray down and the placed
    // objects' boxes, worldspawn::surfaceHeight). The file's "height" (2026-12-08: it went through the platform)
    double height = std::numeric_limits<double>::quiet_NaN();
    // SPAWN: the unit (its class), a fighter's flight group size, where (no path: pos facing yaw; a path: its start,
    // riding it at speed when ride)
    u32 unit = 0;
    int count = 1;
    double pos[3] = {0, 0, 0};
    double yaw = 0;
    bool ride = false;
    // TEXT: the words (a line break starts a new line), a speaker's name before them, colours 0xRRGGBB, size (the
    // subtitles' 1.2), fade in / out seconds
    std::string text, speaker;
    u32 colour = 0xFFFFFF, speakerColour = 0x78C8FF;
    double size = 1.2, fade = 0.3;
    double strength = 1.5;  // SHAKE: degrees (HANDHELD: its amount, 1 = a steady hand)
    // ZOOM (2026-12-14, the CAMERA row: "zoom in on another target while still locked on ship 1"): over the bar the
    // camera's fov goes from where it was to `fov` (vertical degrees), or with `fit` > 0 to the fov that makes `at`
    // (0: the scene's TARGET FOLLOW object) fill that share of the screen's height (and keeps it framed as it moves);
    // fov 0 and fit 0 = ZOOM BACK to the scene camera's own fov. Holds after its end. A FIT with look 1 (TURN TO IT,
    // 2026-12-14) also turns the camera to it over the bar (and keeps it aimed there after); BACK turns it back
    double fov = 0, fit = 0;
    double spin[3] = {180, 0, 0};  // SPIN: degrees of flip (nose over), roll (about its nose), turn (about its up), at once
    int shot = 0;           // CUT: the scene whose camera it cuts to (its place in the cutscene, from 1); PLAY CUTSCENE:
                            // the cutscene's number (cutscene_NN)
    // MUSIC (the mission graph): the song by its music name (music.name; in `text`), faded in over `fade` seconds
    // SEND WAVE (the mission graph, 2026-12-10): the WAVE trigger zone named in `text` is sent (its flight groups
    // made: leveleditor\scripts\wave.lua, through events.on("send_wave", name))
    // VOICE (the TEXT row, 2026-12-10 "need to do the voice/sound for the graph"): the game's voice line `line`
    // (its script id 1 - 3947, as voice.play; 0 none picked yet) is queued then, as a mission script's "voice N".
    // SOUND: the game's sound effect `line` (0 - 521, as sfx.play) plays then, at `volume` (0 - 127)
    // OBJECTIVE (the mission graph, 2026-12-11): the pause screen's objective `shot` (1 - 5) gets the words `text`
    // ("": its words stay) and how 0 shown, 1 done, 2 hidden (custom_level.h setObjective; the file's "objective")
    // ACTION (2026-12-15, the action scripts): at its time the Lua event "cutscene_action" goes off with the object,
    // the action's name (`text`), `at`'s object (0 none: a second object, e.g. targeted fire's target) and `opts`
    // ("key=value, key=value": the action's options); leveleditor\scripts\cutscene_actions.lua runs it (core.actions).
    // The names the graph offers come from Lua (cutscene.set_actions); the engine knows none of them
    std::string opts;
    int line = 0;
    int volume = 64;
    // CAM CHASE: the camera's place in the followed one's frame (right, up, nose; all 0: taken from the view when it
    // is added), how far its place lags (0 none .. 1 most)
    double off[3] = {0, 0, 0};
    double smooth = 0.3;
    int look = 0;           // CAM PATH: 0 at the scene's target (none: ahead), 2 ahead along the path; CAM CHASE: 0 at
                            // the one it flies with, 1 at the scene's target, 2 the way that one faces; ZOOM FIT: 1 turns to it
    u32 key = 0;          // (not saved) names it while it is edited
    // FIRE made by a REC FLIGHT take (2026-12-18; the file's "take": true): the player's shots on its ship's row. It
    // slides with the ship's track, fires only inside the track's trimmed span, and a new take / UNDO TAKE replaces it
    bool take = false;
    bool bar() const {
        return kind == Kind::Move || kind == Kind::Fire || kind == Kind::TargetMove || kind == Kind::Text || kind == Kind::Shake ||
               kind == Kind::CamPath || kind == Kind::CamChase || kind == Kind::Hyper || kind == Kind::Spin || kind == Kind::Zoom || action();
    }
    bool action() const { return kind == Kind::Land || kind == Kind::TakeOff || kind == Kind::Drop; }  // (a unit's own move)
};

// What the graph shows (game thread, each frame while it is on)
struct Row {
    u32 id = 0;              // its placed id (0: the CAMERA row)
    std::string label;
    bool here = false;       // its object is there now
    bool track = false;      // a recorded track, from .. to (seconds)
    u32 caps = 0;            // what its object can do besides the common events (kFlies ...)
    double from = 0, to = 0;
    double rawFrom = 0, rawTo = 0;  // a puppet's track: its samples' whole span (from / to: what its TRIM shows of it)
    double smooth[6] = {0, 0, 0, 0, 45, 0};  // its take's R2 SMOOTHING: path, turn, roll, speed, max bank, roll mode
    // its KEYFRAMES (2026-12-20): their times and eases (0 smooth, 1 linear, 2 hold); the ANIMATION (KEYED) bar spans them
    std::vector<double> keyTimes;
    std::vector<int> keyEase;
    bool keyOnPath = false;  // its keys are ON PATH offsets (or will be: its first key picks)
    bool pilot = false;      // PILOT IN COCKPIT: its hi-detail model has the pilot in this scene (caps kSeat)
};
constexpr u32 kFlies = 1;   // a craft: LAND / TAKE OFF
constexpr u32 kWings = 2;   // the Lambda's wings, an X-wing's S-foils: WINGS UP / DOWN
constexpr u32 kParts = 8;   // a Star Destroyer: its parts (shield generators, bridge, ion cannons, guns) DESTROY A PART can name
constexpr u32 kLander = 4;  // the Imperial landers 0xA1 / 0xA2: GEAR (WINGS UP / DOWN) and DROP CARGO
constexpr u32 kSeat = 16;   // a craft whose hi-detail hangar model has a pilot seat: PILOT IN COCKPIT (hi_detail.h)
struct Unit {  // a unit SPAWN can make (the level editor's UNITS lists: cutscene.set_units)
    std::string side, kind, label;
    u32 cls = 0;
};
struct ActionDef {  // an action ACTION can pick (cutscene.set_actions: core.actions' list)
    std::string name, label, opts;  // opts: its options with their defaults, "key=value, ..." (shown as a hint)
    bool target = false;            // it wants a second object (AT)
    bool world = false;             // the whole level, not its object: runs once with object 0, even with none left
};
struct Line {  // a voice line or a sound effect VOICE / SOUND can pick
    int id = 0;
    double secs = 0;          // a voice line's length (0: not known)
    std::string who, text;    // a voice line's speaker (may be empty) and words; a sound's category and name
    u32 levels = 0;           // a voice line's missions (bit n: level ln; text\voice_levels.txt), for the SOUND BROWSER
    std::string label;        // shown instead of text when set (a song's name: "Dogfight Action")
    std::string tag;          // what a voice line is for: "DEATH", "FRIENDLY_FIRE", "TAKING_DAMAGE" ("" an ordinary line)
};
struct View {
    bool show = false;       // a scene of the edited cutscene is active (and nothing plays)
    int cut = 0, scene = 0;
    double length = 0;
    std::vector<Row> rows;   // the CAMERA row first
    std::vector<Event> events;
    std::vector<std::string> paths;
    std::vector<Unit> units;
    std::vector<ActionDef> actions;  // ACTION's list (cutscene.set_actions)
    // VOICE / SOUND's lists (cutscene.cpp loads them once): the voice lines with their text (the subtitles mod's
    // text\en.lua: id, seconds, speaker, words) and the named sound effects (game_constants.h kSoundNames)
    std::shared_ptr<const std::vector<Line>> voices, sounds;
    // the mission graph (MISSION in level edit, not a scene): its songs (id: the song, who: its kind, text: its music
    // name) and the level's cutscenes (id: its number, text: its name) for MUSIC and PLAY CUTSCENE
    bool mission = false;
    std::shared_ptr<const std::vector<Line>> songs;
    std::vector<Line> cuts;
    // its timelines (WHEN): id its number (1 MISSION START, 2.. ON DAMAGE / ON FRIENDLY FIRE), secs its health % (0:
    // destroyed), who the watched object's placed id (as text), text its label; `scene` is the one shown. An ON FRIENDLY
    // FIRE one has who "ff" and secs its AGAIN AFTER seconds (0: once)
    // (an ON WAVE DESTROYED one: who "wave", secs its wave number)
    // (an ON ALL DESTROYED one: who "all", secs its object count; an ON ALL OBJECTIVES DONE one: who "objs")
    // (an ON OBJECTIVE LOST one: who "lost", secs how many)
    // (a sequence's own START timeline: who "start")
    std::vector<Line> whens;
    int seq = 0;                // the sequence shown (0: the mission has one: no sequences here)
    int whenSeq = 0;            // the shown timeline runs in this sequence only (0: in every one)
    // lines across the MISSION START timeline (2026-12-21; the level editor's cards, cutscene.set_mission_marks): secs
    // its time, text its label, who its colour ("red" a TIME LIMIT card, "green" a SURVIVE card, else amber)
    std::vector<Line> marks;
    std::vector<Row> whenObjs;  // the shown ON ALL DESTROYED timeline's objects (id, label)
    bool missionLua = false;    // the level runs scripts\mission.lua too (its logic is not on the graph)
    std::vector<std::string> waves;  // the level's WAVE trigger zones (SEND WAVE picks one)
    std::vector<std::string> hiddens;  // the CALL names of placed objects HIDDEN FOR CUTSCENE (SPAWN > HIDDEN picks one)
    std::vector<Row> groups; // the level's flight groups (id, label): WHICH OBJECT lists them
    int shots = 0;           // the cutscene's scenes (CUT picks one)
    double head = -1;        // the scrub's time (-1 none)
    u32 selectedId = 0;      // the editor's selected object's placed id, or its selected flight group's row (0 none): its row lit
    std::string selectedLabel;
    bool picking = false;    // a new event waits for a click on an object in the world
    // the mission graph shown for one object (2026-12-18, right-click > EVENTS): only its row and its events; a
    // click on the + NEW row is a new event of it. 0: the whole mission
    u32 focus = 0;
    std::string focusLabel;
    std::string keyClip;  // KEYFRAMES: whose animation COPY ANIMATION holds ("" none; PASTE onto another row)
};
// An edit (drawWindow -> the game thread)
struct Cmd {
    enum class Op { Add, Change, Remove, ShiftTrack, TrimTrack, SetSmooth, SmoothShow, KeySet, KeyRemove, KeyRetime, KeyEase,
                    KeyCopy, KeyPaste, KeyPanel, KeyMode, KeyLook, KeyFrameCam, Scrub, ScrubEnd, Pick, PickCancel, SpawnHere, Hear,
                    When, AddWhen, SetWhen, RemoveWhen, AddFriendly, AddWaveDone, AddAllDone, AddObjDone, SetWhenSeq, SetPilot } op = Op::Add;
    int cut = 0, scene = 0;
    Event ev;      // Add / Pick (its object picked in the world) / Change (ev.key names it); Remove, SpawnHere (a SPAWN
                   // where the view looks): ev.key; Hear: a VOICE / SOUND played now (its kind, line, volume: the TEST
                   // button)
    u32 id = 0;    // ShiftTrack: the row (0: the camera)
    double t = 0;  // Scrub: the time; ShiftTrack: seconds later (< 0 earlier); TrimTrack: seconds off its start
    double t2 = 0; // TrimTrack: seconds off its end (its samples kept: a puppet's track, row id)
    // SetSmooth: row id's take smoothing as Row::smooth; SmoothShow: row id's take drawn in the world, raw and smoothed
    // (id 0: none)
    double smooth[6] = {0, 0, 0, 0, 45, 0};
    // KEYFRAMES on row id: KeySet a key at t from where its object stands now; KeyRemove / KeyEase (ev.how) the keys at
    // `times` (none: all); KeyRetime them by t seconds; KeyCopy its animation (the clipboard); KeyPaste the clipboard onto
    // it (ev.how 1 from its own pose, 0 exact); KeyPanel its keyframe graph opens (id 0: closes; auto-key, the path in the
    // world); KeyMode its keys ON PATH offsets (ev.how 1) or REPLACE (0), turned so it stays put; KeyLook the view
    // through the scene camera and back; KeyFrameCam the view framing it
    std::vector<double> times;
    // the mission graph's timelines: When shows timeline `id` (1 MISSION START); AddWhen makes an ON DAMAGE timeline
    // for placed id ev.id at ev.line % (0 destroyed) and shows it; SetWhen sets the shown one's % (ev.line);
    // RemoveWhen deletes the shown one (its events too); AddFriendly makes an ON FRIENDLY FIRE timeline for placed id ev.id
    // (0: any object of the player's side) and shows it; on one of those SetWhen sets its AGAIN AFTER seconds (ev.line, 0 once)
    // AddWaveDone makes an ON WAVE DESTROYED timeline for ATTACK wave ev.line; on one of those SetWhen sets the wave
    // AddAllDone makes an ON ALL DESTROYED timeline with placed id ev.id; on one of those SetWhen adds ev.id (ev.how 1)
    // or takes it out (ev.how 2). AddObjDone opens the ON ALL OBJECTIVES DONE timeline (made if there is none)
    // SetWhenSeq: the shown timeline runs in the shown sequence only (ev.how 1) or in every one (0)
    // SetPilot: row id's PILOT IN COCKPIT in this scene on (ev.how 1) or off (0)
};

void publish(View v);
std::vector<Cmd> take();
void post(const Cmd& c);

// GRAPH (the Lua editor's button: on) shown while the editor is in cutscene mode (visible); in level edit (mission)
// MISSION (missionOn) shows the mission graph instead
struct State {
    bool on = false;
    bool visible = false;
    bool mission = false;
    bool missionOn = false;
    u32 focus = 0;  // the mission graph shows only this placed object's events (cutscene.graph{focus = id}; 0 all)
    bool shows() const { return visible && (mission ? missionOn : on); }
};
State state();
void set(const State& s);

// The View published last (any thread): what a window drawing the graph shows
View published();

// ---- the SOUND BROWSER (2026-12-18: "a new gui for the sound voice line selection") -------------------------
// One browser for every place that picks a voice line, a sound or a song: the mission / cutscene graph's VOICE, SOUND
// and MUSIC settings and ui.pick (the level editor's ADD EVENT, a scene's MUSIC, a trigger zone's SOUND / SONG). Tabs,
// FIND (words, speaker or number), SPEAKER and MISSION filters, FAVOURITES and RECENT (kept in the user folder's
// sound_browser.ini), a play / stop button and the length on every row, the row playing lit orange, and the picked
// row's whole text with PLAY / STOP / USE under the list. Render thread, inside the caller's ImGui window.
// (gfx/sound_browser.cpp: outside editor\, since ui.pick needs it in every build)
struct BrowseTab {
    std::string name;                     // the tab's title (VOICE, SOUND, MUSIC ...)
    std::string kind;                     // "voice" (MISSION filter), "sound", "music" or "": FAVOURITES / RECENT's key
    const std::vector<Line>* rows = nullptr;
    int numbers = 0;                      // the number column: 0 none, 1 decimal, 2 hex
    int current = -1;                     // the row in use now (lit and scrolled to when it opens), -1 none
};
struct BrowseOut {
    enum class Op { None, Hear, Use, Stop } op = Op::None;  // Hear: play the row; Use: take it; Stop: stop the playing
    int tab = 0, row = -1;
};
// key: the caller's own state (its tab, filters, FIND, the row picked); fresh: it just opened (the state starts again
// on the tab and row given, startTab); canHear: rows can be played
BrowseOut browse(const std::string& key, const std::vector<BrowseTab>& tabs, bool fresh, bool canHear, int startTab = 0);
}  // namespace rt::scenegraph
