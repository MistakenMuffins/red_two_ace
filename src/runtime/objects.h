// Object stat files (objects.cpp). Plan: API\research\object-json\OBJECT-JSON.md.
//
// One JSON file per object class in objects\ next to red_two.exe (2026-12-02: they are the game's
// default values). Every level load (PlayerConfigInitAll, hooked):
//   - the first one of a session reads the game's own values and rewrites objects\_original\*.json, and
//     writes objects\*.json for any class that has no file yet (an edited file is never touched);
//   - the files are read again and applied, in layers (later wins, a layer only names what it changes):
//       game -> objects\<id>.json -> <mod>\objects\<id>.json (each enabled mod, loader order)
//            -> <custom level folder>\objects\<id>.json -> Lua stats.set
// Covered: the 15 player crafts (playercraft_*.json: their config record; their weapons in weapons\laser_<craft>.json and
// weapons\secondary_<craft>.json, named by the craft's WeaponPrimary / WeaponSecondary, the craft keeping only overrides),
// the AI laser table (weapons\ai_laser_NN.json, shared by every class that fires that entry), the AI missile table
// (weapons\ai_missile_NN.json) and every AI class
// (aicraft_ / capital_ / turret_ / ground_ / prop_*.json: Health as a fallback, a fire rate scale).
// The cheats (cheats.cpp) scale on top of what the files set.
// One object (stats.set_object, live, this mission only): its health and team now, its own fire rate scale and AI
// laser numbers (width, length, speed, damage) over its class's; the player's craft: its health now, the rest is its
// craft's stats.set values. Cleared at every level load.
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <nlohmann/json.hpp>

#include <array>
#include <string>
#include <vector>

namespace rt::objects {
// The objects folder (UTF-8), "" when the program's folder is unknown.
std::string folder();
// level.save (editor level_save.cpp): writes the level editor's unsaved stats.set_map changes for the running custom
// level into <levelDir>\objects\ (changed fields only, added to a file already there). "" done or nothing to do, else why.
std::string saveLevelEdits(const std::string& levelDir);
// A player craft's config (PLAYERconfigEntry; craft index 0-14: 5 the Y-wing, 8 the TIE fighter), 0 before the configs exist
u32 craftConfigOf(int craft);
// An AI class's object file id ("turret_death_star_turret"), its file kind ("gunturret", "starship", "capital",
// "ground", "prop") and its constant name ("DEATH_STAR_TURRET"); "" for classes with no file (menus, cutscenes, markers).
std::string classFileId(u32 cls);
std::string classGroup(u32 cls);
std::string className(u32 cls);
// A player craft's file MaxSpeed / the game's (1 when unchanged): the cheats' chase camera keeps up with it.
double speedScale(u32 craft);
// An ion craft (B-wing, Y-wing, T-16) whose file says "IonGlow": false: its charged ion shots fly as plain ion bolts,
// without the big blue WPNIonRearFX glow ball that AiIonBoltFire 7FC6EF8C adds (bolt_pool.cpp). Gives the craft
// config's bolt accel / max (+0x134 / +0x138) for LaserBoltFire, and the look to fire: 2 (ion blue), or the custom look
// of its "IonColour" (a colour as LaserLooks takes it, e.g. "#1428D2"). Game thread.
bool plainIon(u32 craft, float* accel, float* max, int* look);
// A custom look 5-7 that is an IonColour: its bolts still hit as ion shots (bolt_end.cpp LaserBoltUpdate).
bool ionLook(int look);
// The hold-B charged shot (charged_shot.cpp, thread "Make the hold-B ion shot hookable", 2026-12-20; doc
// API\research\charged-shot\CHARGED-SHOT.md). Per player craft, from its file:
//   "ChargedShot": "native" (the game's own ion cannon; the B-wing, Y-wing and T-16's default), "ion" (any other craft:
//     a generic charged ion shot from its SecondaryHardpoints, else its nose), "none" (the other crafts' default: hold
//     does nothing, as in the game), "lua" (charges and hums, fires nothing: a mod takes the release, charge_release)
//   "ChargeTime" (s to full, default the game's 1.5), "ChargeStart" (hold before charging starts, s, 0.3),
//   "ChargeNeedsFull" (true: let go before full fires nothing, as the game), the shot's numbers blended min -> max by the
//   charge: "ChargeAMin"/"ChargeAMax" (bolt length 10 -> 80), "ChargeBMin"/"ChargeBMax" (width 1.5 -> 6),
//   "ChargeSpeedMin"/"ChargeSpeedMax" (400 -> 700), "ChargeDamageMin"/"ChargeDamageMax" (20 -> 100) (on the native crafts
//   these are their config's, as before), "ChargeBolts" (generic shot from the nose: 2), "ChargeBoltSpacing" (1.5),
//   "ChargeSound" / "ChargeFireSound" (generic: the Y-wing's 0x38 hum loop / 0x39; -1 none)
enum ChargeMode { kChargeNative = 0, kChargeIon = 1, kChargeNone = 2, kChargeLua = 3 };
struct ChargedShot {
    int mode = kChargeNone;
    bool native = false;  // the craft has the game's own ion cannon (B-wing, Y-wing, T-16)
    double time = 1.5, start = 0.3;
    bool needsFull = true;
    double aMin = 10, aMax = 80, bMin = 1.5, bMax = 6, speedMin = 400, speedMax = 700, damageMin = 20, damageMax = 100;
    int bolts = 2;
    double spacing = 1.5;
    s32 sound = 0x38, fireSound = 0x39;
};
// A player craft's (its index +0x368 and config +0x37C); false: not a player craft. Game thread.
bool chargedShot(u32 craft, ChargedShot& out);
// A model node's posed matrix (3x4 rows, model space: the translation in column 3) for object obj (its model handle
// +0xC8 -> the model table -> [model +0xC +0x14C] + (node - 1) x 48, as ModelNodePose? 8000AB40 reads it), or 0: no
// model, node 0 (the object itself) or past 255, or not a sensible node (past the model's nodes reads other data)
u32 nodePose(u32 obj, int node);
// The model instance of object obj (its handle +0xC8 through the model table), or 0
u32 modelOf(u32 obj);
// A player craft's laser shot from fire matrix `matrix` (LaserBoltFire r3), shaped by its files (cheats.cpp
// laserBoltFire, hle LaserBoltFire 7FC6F1D0; game thread). The muzzle is found by where the shot leaves the craft: top
// left, top right, bottom left, bottom right. look (r4 = bolt+3 = the GX texmap its streak is drawn with: the game's
// 0 green, 1 red, 2 ion blue, 3 pink, 4 large pink, 2026-12-06; ours 5-7, custom colours, bolt_tex.cpp): the
// LaserLooks entry for that muzzle. Hardpoints (H1): a muzzle named there fires its weapon file's Damage and LaserSpeed /
// Width / Length (as factors of the craft's own, so the speed cheats still apply) and its LaserLooks.
// Custom weapons C1 (thread "Add custom weapons", 2026-12-06): what a point's weapon file fires. "Fires":
// "laser" | "ion" | "proton" | "cluster" | "bomb" | "none", else its Base when that is proton / cluster / bomb. Anything but
// laser / ion leaves through the game's own launcher (hardpoints.cpp fire): ProtonTorpedoFire 7FC70A6C (a dumb torpedo),
// ClusterMissileLaunch 7FC71FEC (one self-seeking cluster missile), BombDrop 7FC73664 (one bomb, blast radius native).
enum class Fires : int { Laser = 0, Ion, Proton, Cluster, Bomb, None };  // (None: the point fires nothing)
// Custom models M3 (weapon_models.h): a projectile drawn with objects\models\<name>.glb: a weapon file's "Model",
// "ModelScale" (1), "ModelRotate" [x, y, z] degrees (turns the model to fly along its +Z), "Spin" degrees / s round its
// flight line, "Trail": false (no smoke trail behind a torpedo / missile; the default with a Model, true without)
struct ModelRef {
    std::string name;  // "": the game's own model
    double scale = 1, rot[3] = {0, 0, 0}, spin = 0;
    bool trail = true;  // "Trail": false drops a torpedo / missile's smoke trail
    u32 trailRgba = 0;  // "TrailColor": its smoke trail's colour 0xRRGGBBFF (0: the game's white)
    double offset[3] = {0, 0, 0};  // m along the object's own (left, up, forward); the player skin (weapon_models attachPlayer)
};
struct Shot {
    int look = -1;  // r4 (-1: the game's own)
    s32 damage = 0;  // r5
    double width = 0, length = 0, speed = 0;  // f1, f2, f3
    // C1: a projectile instead of the bolt (fires != Laser / Ion): its damage above, speed (0: the game's), BlastRadius
    // (bombs; 0: the game's), Cooldown (s between two from this point), slot (the point: gun 0-3, extras 4+)
    Fires fires = Fires::Laser;
    double radius = 0, cooldown = 0;
    int slot = 0;
    // C2: Count shots each time (1 = one), each turned at random up to Spread degrees off the aim (lasers and
    // projectiles); BlastDamage at the centre of a torpedo / cluster missile's BlastRadius (0: its Damage)
    int count = 1;
    double spread = 0, blastDamage = 0;
    // The imploder (2026-12-06): a torpedo that flies straight StopAfter s, hangs HoldTime s, explodes, then pulls
    // every fighter (not capital ships, not the shooter) within PullRadius into its centre over PullTime s, at up to
    // PullSpeed (units / s, speeding up), and destroys each one that gets within KillRadius (hardpoints.cpp).
    struct Implode {
        bool on = false;
        double stopAfter = 1.5, hold = 1.0, radius = 300, pullTime = 2.5, pullSpeed = 250, killRadius = 25;
        double burstSpeed = 260;  // the caught TIEs' broken pieces fly out this fast at the end (0: they just drift)
        // E1: its effect files (HoldEffect / ExplodeEffect / PullEffect / EndEffect; "": none)
        std::string holdFx = "imploder_hold", explodeFx = "imploder_explode", pullFx = "imploder_pull", endFx = "imploder_end";
        std::string launchFx;  // LaunchEffect: played where it leaves the craft (the sonic mine's: sonic_release)
        // The sonic mine (Rebel Strike's WPNsonicMine, ported in sonic_mine.cpp; RS-WEAPONS.md 2c): "Shockwave": {...}
        // in the weapon file makes it one (on as well). After StopAfter s it vanishes, charges RS's 0.74 s and bursts:
        // a band from r to 2r grows, r from StartRadius to EndRadius over Time s (t^2); every object whose bound sphere
        // touches it within Thickness / 2 (plus its radius) of the plane of the craft's wings at release is hit once:
        // Damage to fighters, StaticDamage to the rest (turrets, buildings, capital ships, ground units); LineOfSight:
        // only if a ray from the centre reaches it; Friendly: the shooter's side too (default false: the shooter's team
        // is spared; the shooter always is). Shape "sphere": no plane, all round. HoldTime is not used (RS's timing).
        bool shell = false, los = true, friendly = false, disc = true;
        double shellStart = 4, shellEnd = 800, shellTime = 4, shellThick = 10, shellDamage = 1000, shellStatic = 10000;
        // "Duck": {Down, Hold, Up, Level}: the game's own music and sounds fade to Level over Down s when the charge
        // starts, stay until the boom (+ Hold s), come back over Up s (custom sound files are not ducked: the boom stays loud)
        double duckDown = 0, duckHold = 0, duckUp = 0, duckLevel = 0;
    } implode;
    // E1: the effect file (objects\effects\) played where a projectile ends: its weapon file's "Effect" (default "blast"
    // for a torpedo / missile with a BlastRadius); "": the game's own explosion only
    std::string effect;
    ModelRef model;  // M3: its projectile's model
};
void shapeShot(u32 craft, u32 matrix, Shot& s);
// Hardpoints H2: the extra points ("node:N" / "body" with an Offset) that fire with the gun this shot left from
// (`raw`: the shot as the game passed it, before shapeShot): each one's world position and its shot. Game thread.
struct ExtraShot {
    float pos[3];
    Shot shot;
};
void extraShots(u32 craft, u32 matrix, const Shot& raw, std::vector<ExtraShot>& out);
// Hardpoints H4: where a player craft's torpedoes / missiles leave from (SecondaryHardpoints, world positions now;
// empty: the game's own place) and whether every point fires each shot (true, "linked") or the next one ("alternate").
// hardpoints.cpp (hle ProtonTorpedoFire / ProtonTorpedoFireHoming / ClusterMissileLaunch). Game thread.
bool secondaryPoints(u32 craft, std::vector<std::array<float, 3>>& out);
// C1: what a player craft's own secondary fires instead of the game's (its WeaponSecondary file's "Fires"; Laser =
// not swapped; lasers from a secondary are not supported: logged), with BlastRadius; hardpoints.cpp. Game thread.
Fires secondaryFires(u32 craft, double* radius);
// C2: a player craft's WeaponSecondary file's Count / Spread / BlastRadius / BlastDamage (count 1, 0s: none).
// Rebel Strike's missile flight (RS-WEAPONS.md 2b; 2026-12-09 "Put that new missile on the a-wing"): a weapon
// file's "Pattern" makes each torpedo / missile weave on its way (hardpoints.cpp): "corkscrew" spirals round its flight
// line (PatternSize = radius, PatternSpeed = degrees / s, random direction), "jinks" eases from one random point to the
// next within PatternSize of the line (PatternSpeed = units / s of a hop). It starts on the line and widens over the first
// FadeIn units flown, and narrows to nothing within FadeOut of the nearest object (its target, as it closes in).
// "TrailEffect": an effect file (objects\effects\) played behind it every TrailEvery s while it flies (with "Trail":
// false: a smoke trail instead of the game's white streak).
struct Weave {
    int mode = 0;  // 0 none, 1 corkscrew, 2 jinks
    double size = 15, speed = 50, fadeIn = 15, fadeOut = 5;
    std::string trailFx;
    double trailEvery = 0.04;
    bool on() const { return mode != 0 || !trailFx.empty(); }
};
// Rebel Strike's hold-to-lock missiles (RS-WEAPONS.md 2d, WPNplayerLockingRocket / TargetComp; locking_rocket.cpp,
// target_comp.cpp): a weapon file's "LockOn": true. Hold B: the enemy fighter nearest the aim locks (red arrows), up to
// MaxLocks (RS 4) and the ammo; let go: one missile at each lock, 0.1 s apart, flying VolleyPattern ("none" RS's
// straight homing, "corkscrew" / "jinks" with the file's PatternSize ...). A tap (no locks) fires one missile flying
// the file's Pattern after 0.5 s. The ammo comes back one every AmmoRegen s (RS 10).
struct LockOn {
    bool on = false;
    int volleyMode = 0;            // VolleyPattern: 0 none, 1 corkscrew, 2 jinks (objects::Weave modes)
    bool volleyRs = false;         // VolleyPattern was one of RS's numbers 1-7: these are its size / speed / fades;
    double volleySize = 0, volleySpeed = 0, volleyFadeIn = 0, volleyFadeOut = 0;  // else the file's PatternSize ...
    int maxLocks = 4;              // MaxLocks 1-8
    double range = 2000;           // LockOnRange (also the game's own lock range, cfg +0x15C)
    double regen = 10;             // AmmoRegen s, 0: none
    std::string lockSound;         // LockSound: a sound file each lock plays ("rs:targeting_computer_lockon")
    std::string launchSound;       // LaunchSound: each missile, outside views
    std::string launchSoundCockpit;  // LaunchSoundCockpit: each missile, in the cockpit (default: LaunchSound)
    bool allTargets = false;       // LockTargets: "fighters" (RS, the default) or "all" (every live enemy: ground, turrets, ships)
};
struct SecondaryExtras {
    LockOn lockOn;          // LockOn (RS A-wing)
    int count = 1;
    double spread = 0, radius = 0, blastDamage = 0;
    Shot::Implode implode;  // (torpedoes only)
    Weave weave;            // Pattern / TrailEffect
    std::string effect;     // E1: its Effect file
    ModelRef model;         // M3: its Model
};
SecondaryExtras secondaryExtras(u32 craft);
// The player craft's own weapons beside the game's (2026-12-15, the TIE bomber, craft variants): its WeaponPrimary file
// with "LockOn": true makes the primary trigger RS hold-to-lock homing missiles (A no longer reaches the game: no
// lasers), launched as the A-wing RS missile (hardpoints::fireLockedAs) with the file's Ammo (-1 unlimited), Damage,
// Speed, Model, trail, Pattern, BlastRadius, Effect (as a LockOn secondary's); its WeaponSecondary file's Fires (bomb /
// proton / cluster) on a craft the game gave no secondary: a bomb on the TIE fighter is the Y-wing's bomb weapon
// (bomb_bay.cpp), the rest are launched by locking_rocket.cpp from the secondary trigger: Ammo, Damage, Cooldown,
// AmmoRegen, LaunchSound / LaunchSoundCockpit, DropOffset.
struct OwnWeapons {
    SecondaryExtras primary;   // its LockOn, Pattern, Model, BlastRadius, Effect (primary.lockOn.on: the primary is missiles)
    int primaryAmmo = -1;
    double primaryDamage = 0, primarySpeed = 0;
    Fires secondary = Fires::Laser;  // Laser: none of ours
    int secondaryAmmo = -1;
    double secondaryDamage = 0, secondaryCooldown = 0.5;
    double secondaryRegen = 0;       // AmmoRegen: one back every this many s up to Ammo (RS's TIE bomber: 4.5), 0 none
    std::string secondarySound, secondarySoundCockpit;  // LaunchSound / LaunchSoundCockpit ("" the game's own)
    double dropOffset[3] = {0, -3, 0};  // DropOffset (bombs): from the craft's middle, its own axes right, up, forward
};
OwnWeapons ownWeapons(u32 craft);
// What else a player craft's files say about its flight and guns (2026-12-22, the V-wing), all off when left out:
struct CraftExtras {
    double boost = 0;      // BoostMultiplier: the top of its burst (the snowspeeder's own 1.5; boostUpdate), 0 the game's
    u32 boostTrail = 0;    // BoostTrail: 0xRRGGBBFF, the trails behind its model's "_glow" engines while it boosts (ship_parts.h)
    // LaserMuzzles: its bolts and flashes leave from its model's "_muzzle" markers, every one each shot ("linked") or one
    // after the other ("alternate"), instead of the base craft's guns
    enum class Muzzles { None, Linked, Alternate } muzzles = Muzzles::None;
    // its WeaponPrimary file's HeatTime / CoolTime: seconds of held fire until the lasers overheat (0: never), and from
    // there until they are cool and fire again
    double heatTime = 0, coolTime = 0;
};
CraftExtras craftExtras(u32 craft);
// A player craft's camera views from its file (2026-12-15, the TIE bomber; read where the craft's camera setup is hooked,
// the TIE fighter's PLAYERcamManTie so far): "CameraChase" / "CameraCockpit": { "Eye": [x, y, z], "Look": [x, y, z],
// "Value": n } (view def +0x04 eye, +0x10 look, +0x1C the view value: the TIE's chase 216, cockpit 270; its meaning, FOV or
// distance, is not decoded). A part left out stays the game's. view 0 chase, 1 cockpit; false: the file has none.
struct CameraView {
    bool eye = false, look = false, value = false;
    float eyeAt[3] = {}, lookAt[3] = {}, valueIs = 0;
};
bool craftCamera(int craft, int view, CameraView& out);
// Craft variants (craft_variant.h): a player craft can fly with another craft file's values while a variant of it is
// flown. addCraftFile registers file `id` (objects\<id>.json) as a variant file of craft `base`: a field it leaves out is
// the base file's. When the folder has no such file it is written at the next level load from the base's values, with
// `flightFrom`'s speeds and handling when >= 0, then `fields` on top; `weapons` are written to weapons\ the same way
// (only when missing). setCraftFile puts its values on craft `base` now ("" the craft's own file again). Game thread.
void addCraftFile(const std::string& id, int base, int flightFrom = -1, const nlohmann::json& fields = {},
                  const std::vector<std::pair<std::string, nlohmann::json>>& weapons = {});
void setCraftFile(int base, const std::string& id);
// weapon file `file`'s imploder / sonic mine fields (its "Implode" / "Shockwave"; on = false when it has neither)
Shot::Implode weaponImplode(const std::string& file);
// The game's own numbers for a launcher, read from the crafts that carry it (proton: X-wing, cluster: Vader's TIE,
// bomb: Y-wing): speed, damage, blast radius and fuse (bombs), when a weapon file leaves them out. Game thread.
struct LaunchDefaults {
    double speed = 0, radius = 0, fuse = 0;
    s32 damage = 0;
    double width = 0, length = 0;  // (Ion: the Y-wing's bolt, its LaserWidth / LaserLength; 2026-12-11 weapon.launch)
};
LaunchDefaults launchDefaults(Fires f);
// a craft's model nodes and where they sit on it (craft space: right, up, forward; Lua stats.nodes)
struct NodeInfo {
    int node;
    float x, y, z;
};
std::vector<NodeInfo> craftNodes(u32 craft);
// A custom look's colour (LaserLooks "#RRGGBB" or a colour name): 0xRRGGBB for looks 5-7 in use, else -1. bolt_tex.cpp
// recolours the red bolt texture with it; the bolt lights can use it too. Any thread.
int lookColour(int look);
// A class's own speed for riding a spline path (spline_path.cpp, 2026-12-03: "the object (if its a x-wing) has its
// own speed"): an AI fighter with a player version (X-wing, Y-wing, A-wing, B-wing, TIE fighter, ...) flies at that
// craft's MaxSpeed (its file, mods, stats.set); other AI fighters 200 (AI flight speeds aren't decoded yet); 0 for
// everything that doesn't fly (walkers, props: the path's default or the object's own path speed).
double cruiseSpeed(u32 cls);
// Laser bolt end effects (bolt_end.cpp): a shooter's LaserEnd fields in use (its file, mods, the custom level,
// stats.set). Player crafts by their craft index (player = the bolt's player flag), AI objects by their class (its own
// file's LaserEnd, or with "weapon" its WeaponLaser file's). Game thread.
struct LaserEnd {
    enum : int { kPuff = 1, kSpark = 2 };
    int effect = 0;  // kPuff | kSpark, 0 none
    std::string file;  // E1: an effect file instead (LaserEnd naming objects\effects\<name>.json; scale = LaserEndScale)
    double scale = 1.0;
    bool onHit = false, sound = false;
    double chance = 1.0;  // LaserEndChance: share of bolt ends that play it (0..1; random per bolt)
};
LaserEnd laserEnd(u32 owner, bool player);
// AiGunUpdate (hle_AiGunUpdate, before the cheats): a class's WeaponROFScale on the gun's countdown (an object's own,
// stats.set_object, wins over its class's).
void aiGunUpdate(u32 gun, double dt);
// AiLaserBoltFire 7FC6F0F0 (world_spawn.cpp hle, which holds held objects' bolts first): runs `orig` with the
// firing object's own laser numbers (stats.set_object LaserWidth / LaserLength / LaserSpeed / Damage) in its laser
// entry for the call, then puts the entry back. Owner = handle r6 (obj +0x14).
void aiBoltFire(Ctx& c, void (*orig)(Ctx&));
// FireSound (a gun file's key, or stats.set_object): an AI object's shot sound. While one of its guns fires (a
// FireScope round AiGunFire / AiLaserBoltFire: the object, or its handle), SoundPlay (object_track.cpp) asks fireSound:
// true = handled (the game sound id it named played instead, its sound file played at the shot's muzzle, or none).
struct FireScope {
    FireScope(u32 obj, u32 handle);
    ~FireScope();
    FireScope(const FireScope&) = delete;
    FireScope& operator=(const FireScope&) = delete;
    u32 obj_, handle_;
};
bool fireSound(Ctx& c, void (*orig)(Ctx&));
// AiIonBoltFire? 7FC6EF8C (bolt_pool.cpp hle; look r4, damage r5, owner r6, f1 width, f2 length, f3 speed): the Star
// Destroyer guns' and turrets' bolts take one object's own numbers (stats.set_object) as AiLaserBoltFire's do
void aiIonBoltArgs(Ctx& c);
// AiLaserNozzleCreate 7FC6F7FC (hle): an AI gun's muzzle flash takes its ai_laser file's MuzzleFlashLook / Size /
// Offset / Drift / Time, then the object's own (stats.set_object MuzzleFlashLook, else its LaserLook; Size, Time)
void aiNozzleCreate(Ctx& c, void (*orig)(Ctx&));
// LaserBlastAdd 7FC757FC (hle): the blast sprite at the muzzle of the AI bolt just fired takes its ai_laser file's
// MuzzleBlastLook / MuzzleBlastSize, then the shooter's own (MuzzleBlastLook, else its LaserLook; MuzzleBlastSize)
void aiBlastAdd(Ctx& c, void (*orig)(Ctx&));
// an AI shot world.set_weapons_on stopped (world_spawn.cpp / bolt_pool.cpp; its matrix): aiBlastAdd skips its flash
void blockedShot(u32 mtx);
// Your guns' flash (API 2.0 phase 2 G9, 2026-12-11): LaserBoltFire (hle_game.cpp) notes each bolt's matrix, so the
// LaserBlastAdd that follows (r4 = matrix +0x24) takes your playercraft file's MuzzleBlastLook / MuzzleBlastSize;
// LaserImageCreate 7FC6F694 (hle) takes its MuzzleFlashLook / MuzzleFlashSize / MuzzleFlashTime.
void notePlayerShot(u32 mtx);
void playerImageCreate(Ctx& c, void (*orig)(Ctx&));
// LaserChargeUpdate 7FC39198 (hle): the laser block of your craft (the power bar, +0x14 charge 0..1) is noted for
// player.get_laser_power / set_laser_power, and its charge climbs LaserChargeRate times as fast (playercraft file).
void laserChargeUpdate(Ctx& c, void (*orig)(Ctx&));
// Lasers with a HeatTime have no charge: the power bar is what is left before they overheat (full: cool), and while they
// cool down they don't fire. shipparts::gunHeat smokes for them.
u32 playerLaserBlock();  // (0: none seen for your craft yet)
// PLAYERcraftSnowspeeder::BoostUpdate 7FC60120 (hle): the burst's speed multiplier, craft +0x484 (1 -> 1.5 -> 1 over
// 4.5 s), up to the craft file's BoostMultiplier instead
void boostUpdate(Ctx& c, void (*orig)(Ctx&));
// HomingMissileLaunch 7FC71584 (hle): the shooter's MissileSpeed / MissileDamage / MissileTurnRate, weapon_fire (G11)
void homingMissileLaunch(Ctx& c, void (*orig)(Ctx&));
// BombDrop 7FC73664 from an AI (hardpoints.cpp hle, before the game's code): the shooter's BombSpeed / BombDamage /
// BombRadius, weapon_fire "bomb". false: world.set_weapons_on stopped its bombs (no drop)
bool aiBombDrop(Ctx& c);
// stats.set_object DeathStyle (API 2.0 G12): 0 the game's way, 1 explode, 2 crash (fighters dive burning, AT-STs fall
// over, capital ships are kept for a Lua mod (mods\capital_crash) when any world.set_keep_on_death is set). Read at the
// killing hit (object_track.cpp hle_ObjectDamage) and by the capital ships' Killed hook (lua_player.cpp keepOnDeath).
int deathStyle(u32 obj);
// stats.set_object IonPoints / IonStunTime (API 2.0 G14): an ion hit just stunned obj (object_track.cpp hle_ObjectDamage)
void ionStunned(u32 obj);
// a capital ship (class 40 Star Destroyer, 100-106 frigates, blockade runners, transports, Mon Cals): an ion stun only
// stops its guns, it doesn't tumble or leave its path (object_track.cpp hle_AiStunnedUpdate, spline_path.cpp; 2026-12-22)
bool isCapital(u32 obj);
// API 2.0 G13: the AI wingmen and a fallen AT-AT set their own health after ObjectBaseInit. WingmanRegister
// (wingmen_ext.cpp hle) -> wingmanRegistered: the class file's Health by the same rules as every AI object, and the
// wingman's full health (its mover +0x110, what WingmenUpdate? reports damage against) to match. AtatFall /
// OBJatatCreate (hle) -> atatFallen: the class file's FallenHealth instead of the game's 200.
void wingmanRegistered(u32 obj);
void atatFallen(u32 obj);
// The AT-AT class file's rules (lua_atat.cpp): StandingDamage, FallStyle (-1 the game's random pick, 0 up, 1 collapse,
// 2 side), FallenHitParts "any" (else the game's head parts only)
struct AtatRules {
    bool standingDamage = false;
    int fallStyle = -1;
    bool fallenAnyPart = false;
};
AtatRules atatRules();
// "up" 0, "collapse" 1, "side" 2, else -1
int atatStyleOf(const std::string& name);
s32 wingmanMaxHealth(u32 obj);  // (0: not a wingman)
void setWingmanMaxHealth(u32 obj, s32 hp);
// An object's EDIT STATS changes (stats.set_object), carried over when the level editor makes the object again: STOP
// SCENE and the end of FLY remake the layout (world_spawn.cpp playEnd), PLAY SCENE's stand-in for a lone fighter
// (2026-12-05: "any and all changes made in a level editor need to be saved and reset when stop scene or flying
// is done"). A flight group's are its first member's, and go back to every member. Game thread.
struct StatsCopy {
    bool any = false;
    bool hasHealth = false;
    s32 health = 0;
    u32 team = 0;  // 0: not changed
    bool hasRof = false;
    double rof = 1.0;
    bool hasLaser[4] = {};
    double laser[4] = {};
    bool hasWalk = false;
    double walk = 0.0;
    bool hasVolume = false;
    double volume = 100.0;  // Volume, %
    int death = 0;          // DeathStyle (0 the game's, 1 explode, 2 crash)
    bool noRadar = false;   // HideFromRadar
    bool hasGun[9] = {};    // Gun* keys (GunStat order: range, cone, burst, shot gap, burst gap, random, ammo, aim, lead)
    double gun[9] = {};
    std::string weapon;     // Weapon: its guns' weapon file ("" = its own)
    std::string gun_;       // Gun: its gun file (MAKE NEW GUN; "" none)
};
StatsCopy statsOf(u32 obj);
// AI gun stats (API 2.0 phase 3 / 2.5): one number of a gun block (guns.h), as Lua sees it. Range +0x8C, cone +0x88
// (stored as a cos, here degrees), burst +0x94 (u8), shot gap +0x9C / burst gap +0xA0 (s), random extra wait +0xA4,
// ammo +0x98 (s16, -1 unlimited), aim assist +0xB0 (stored rad, here degrees: AiGunAimFix? 7FCDF0E8), lead = the
// owner turret's +0x230 (LeadPoint? 7FC0BBE4; turrets only, else 0). Used by weapon.get_/set_gun_stats and the Gun*
// stats keys (stats.set_object, EDIT STATS, level save "guns"). Game thread.
enum GunStat { kGunRange, kGunCone, kGunBurst, kGunShotGap, kGunBurstGap, kGunRandom, kGunAmmo, kGunAimAssist, kGunLead, kGunStatN };
extern const char* const kGunStatKeys[kGunStatN];   // "GunRange", ...  (stats keys)
extern const char* const kGunStatNames[kGunStatN];  // "range", ...     (weapon.get_gun_stats fields, level save)
double gunStat(u32 gun, u32 owner, int k);
void setGunStat(u32 gun, u32 owner, int k, double v);
// an object's AI guns with their owners: its own, then a blockade runner's two gun mounts' (their own objects,
// runner +0x454 / +0x458 handles)
std::vector<std::pair<u32, u32>> gunsOf(u32 obj);
void applyStats(u32 obj, const StatsCopy& s);
// An object's own side (1 rebel, 2 imperial, 3 neutral) in place of its host's: a custom entity's JSON "Side". The
// stats panel's default and what a reset goes back to. true when no side was chosen for it (EDIT STATS / applyStats):
// then the caller puts it on that side (worldspawn::setTeam); false = the chosen side stays.
bool setOwnTeam(u32 obj, u32 team);
// whether weapon file `id` (objects\weapons, any layer) is one an AI gun can fire (its Base: laser, ion_charged,
// homing_rocket, proton, cluster, bomb): EDIT STATS WEAPON, an entity's "Fire". Any thread.
bool aiWeaponFile(const std::string& id);
// A ground unit's walking / driving speed on a spline path (spline_path.cpp), units / s: its EDIT STATS WALK SPEED,
// else its walker's default (AT-ST 22, AT-PT 16, AT-AT 4), else the speed its AI had (+0xC0), else 25. Game thread.
double walkSpeed(u32 obj);
// Its 3D sounds' loudness, from its EDIT STATS VOLUME (0..200 %; 2026-12-08: "the ties are much louder"): 1 = as
// the game plays them (sound_limit.cpp). Game thread.
double soundVolume(u32 obj);
}  // namespace rt::objects

namespace rt::lua::objects {
// Lua table stats (objects is taken by the class constants): list / get / live / original / default /
// source / set / reset / folder, and one object's live stats: object / set_object / reset_object
// (mods\object_stats and the level editor's EDIT STATS, leveleditor\_lib\stats_panel.lua) (lua_core.cpp start)
void bind(sol::state& lua);
}  // namespace rt::lua::objects
