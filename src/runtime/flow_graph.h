// The mission's node graph (2026-12-21, John: "change the mission graph from timeline to a blender, a node based
// visual setup"): the level editor's MISSION window. Boxes (nodes) for the parts of the mission, left to right in the
// order it runs: MISSION START, an OBJECTIVES box per sequence holding its cards, COMPLETE (the sequence's end
// cutscene, then the next one), FAIL IF (red cards), FAIL (a fail cutscene), MISSION WON / MISSION FAILED, EVENTS and
// WHEN boxes (the mission graph's timelines). Plan: https://claude.ai/artifact/Jwfkjmg1ujVqrKx8cbMMFz (phase N1).
//
// The level editor's Lua (leveleditor\level_editor\flow.lua) builds what it shows from the level's data and hands it
// over (cutscene.flow_set); this window only draws it (editor\flow_graph_ui.cpp, the ImGui frame) and hands back what
// the pointer did (cutscene.flow_take): pan (middle or left drag on empty canvas), zoom (wheel), HOME fits all, drag a
// box to move it, click / double-click / right-click a box or one of its rows.
//
// Lua (bound into the cutscene table by cutscene_edit.cpp's bind):
//   cutscene.flow_set{title, status, nodes = { {id, title, kind, x, y, picked, input, tip, outs = { {text, color, key} },
//                     rows = { {text, color, chip, key, tip} } } }, wires = { {from, port, to, color, dashed} },
//                     buttons = { {id, text, active, tip} }, detail = {node, title, help, rows = { {text, color, key, tip} }} }
//       menu (the set's: the empty canvas; a box's own): what a right click opens, { {text, key, tip, items = { ... }} }
//       (items: a submenu, any depth; no key and no items: greyed words). A pick comes back as "menu" with its key as row
//       detail: the window in front with what box `node` holds (a row with a key can be clicked; nil: none open)
//       kind: "start" | "goal" | "complete" | "failif" | "fail" | "won" | "lost" | "events" | "when" (its colour);
//       color: "red" | "green" | "amber" | "quiet" | "" (plain); port: the output's number from 1 (0: a dashed tie from
//       the box's foot onto the other box's top: "watches while it runs"); key: what a click on that row / output names
//   cutscene.flow_show(on)    the window shows (the editor says when: level edit, not flying)
//   cutscene.flow_fit()       the view frames every box again
//   cutscene.flow_take()      what happened since: { {what = "click" | "double" | "right" | "moved" | "button" |
//                             "close" | "nodes" | "detail" | "detail_close" | "menu", node, row (the row's key), button, x, y}, ... }
//       "detail": a row of the detail window clicked; "detail_close": its X (or Esc)
//       "nodes": the timeline's NODES button (back from a timeline to the node graph)
#pragma once

struct lua_State;

namespace rt::flowgraph {
// the mission graph's timeline asks for the node graph back (scene_graph_ui.cpp's NODES button; any thread)
void postNodes();
// binds cutscene.flow_* (cutscene_edit.cpp's bind, once the cutscene table is there)
void bindLua(lua_State* L);
}  // namespace rt::flowgraph
