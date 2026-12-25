-- Level scripts (leveleditor\scripts, 2026-12-05): scripts the custom levels' objects follow.
-- Each controller is its own file here, loaded with require. Today: default_ai.lua, the controller every placed
-- object gets in a play test (PLAY SCENE / FLY); land_takeoff.lua, the LAND / TAKE OFF object script (
-- 2026-12-09); triggers.lua runs the trigger zones' actions; cutscene_actions.lua the cutscene graphs' ACTION events;
-- drop_cargo.lua the landers' DROP AT-AT / DROP AT-ST SLOW / FAST (2026-12-16; both shuttle scripts ride the
-- IN > NODE > END paths of core.shuttle_paths).

require("default_ai")
require("land_takeoff")  -- (the LAND / TAKE OFF object script: shuttles on their IN > NODE > END path, woken by scripts / RUN ACTION SCRIPT zones)
require("defend")  -- (the DEFEND object script: a flight group circles what it guards, 2026-12-10)
require("damaged")  -- (DAMAGED SHIP / FIRE DAMAGE: fires on a damaged ship's hull, 2026-12-10)
require("unit_watch")  -- (which placed units were there and are destroyed: the objective cards and the EVENT cards, 2026-12-24)
require("attack")  -- (the ATTACK object script: Ison's TIE waves, path -> hunter's turn -> targets, 2026-12-10)
require("wave")  -- (WAVE zones: flight groups made when sent, 2026-12-10)
require("battle_when")  -- (the level editor's battle cards: when their ships come; unit_when: WHEN cards on placed units, 2026-12-24)
require("train")  -- (the level's trains: rails and cars on a path, set off by CALL / a TRAIN zone, 2026-12-15)
require("triggers")  -- (the trigger zones' actions in a test flight: out of bounds, kill zone, send a flight group)
require("core.zones")()  -- (the sky / fog / light zones by height in every played custom level: leveleditor\_lib\zones.lua)
require("challenge")  -- (challenge maps: SURVIVAL waves from SURVIVAL WAVE zones defending OBJECTIVE objects, 2026-12-12)
require("drop_cargo")  -- (the landers' DROP AT-AT / DROP AT-ST SLOW / FAST from their IN > NODE > END path, 2026-12-16)
require("extras")  -- (EXTRAS: an object's own lamps / beams / fires switched on, off by default in custom levels, 2026-12-16)
require("track_player")  -- (TRACK PLAYER: an Academy searchlight follows the player within its range, 2026-12-16)
require("craft_swap")  -- (CRAFT SWAP: a pickup cone the player flies through changes their craft, the original swap points, 2026-12-22)
require("hardpoints")  -- (HARD POINT: objects riding other objects, world.attach, edit mode and play, 2026-12-16)
require("shield")  -- (placeable shields: SET AS SHIELD, their LINK and shot hits, 2026-12-17)
require("cutscene_actions")  -- (the cutscene graphs' ACTION events: core.actions' action scripts, 2026-12-15)
require("wingman_orders")  -- (the d-pad wingman menu's ATTACK pages for either side + the Imperial pilots' order voices in custom levels, 2026-12-18)
require("objectives")  -- (a regular custom mission's objectives and lose rules, fail reasons on the end screen: core.objectives, 2026-12-18)
require("respawn_points")  -- (RESPAWN POINT objects: a death brings the player back at the closest one of the running sequence, 2026-12-23)
