// The custom award screen (award_screen.cpp): where a custom level goes when it is won or lost (Lua level.win() /
// level.lose(), custom_level.h finish), in place of the game's own mission result screens.
//
// It is the game's Mission Complete screen (28, MissionCompleteScreen::Enter 7FD7381C) rewritten in C++, keeping
// only the screen itself:
//   kept:    the red background movie (ResultScreenRedMovie? 7FD7D4C8), the jingle (Level Complete when won,
//            Mission Failed when lost, as screen 29 MissionFailedScreen::Enter 7FD74D44 plays it), the result
//            screens' 3D backdrop (TitleScreenSetup 0x1E, 0x0A, 0x18) and a new background clip (MenuVideoSet 0x15).
//   removed: every game text (the MISSION COMPLETE banner, the tally of 30), the medal ranking (MedalRank 7FD765F4),
//            the stats (MissionResults 7FD76514), the unlocks (SetUnlockFlag 7FD588C0), the pilot upgrades, the
//            memory card save, and the timed hop to screen 30 (menu +0x00 = 0x1E after 4 s).
//   added:   the mod's own title and lines (level.win / level.lose's table: its stats, its words), and one row, the way back: BACK TO CUSTOM MISSIONS (the Custom Missions room), BACK TO MISSION SELECT
//            (the game's mission grid) or BACK TO <the menu page>, where the level was opened from (nav.h;
//            level.set_return changes it). A / START / B / a click on it go back, as screen 30's A.
//
// How it is reached: finish() sets main mode 6 (the front end) and the screen byte to 28, and leaves the level as
// the pause menu's QUIT does. TitleObjectsCreate 7FD6942C then opens screen 28 (TitleScreenChange), whose Enter
// and Update (through __ptmf_scall, lua_menu.cpp hle_PtmfScall) come here while armed. The game's own Mission
// Complete screen (an official mission won) is untouched: it only comes here after arm().
//
// Threads: the game's thread.
#pragma once
#include "ctx.h"
#include "nav.h"

#include <string>
#include <vector>

namespace rt::award {

// What a mod shows on the screen (Lua level.win{...} / level.lose{...}): a title in gold over everything, then
// lines of text, each one text in the middle or a label on the left with its value on the right (a stat).
struct Line {
    std::string left, right;  // right empty: `left` alone, centred
};
// The richer end screen (2026-12-18, thread "Design the medal system" M4): a panel drawn over the screen (gfx/menu.cpp,
// ImGui) in place of the lines: the reason a mission failed, the medal (its picture), the objectives with a tick or a
// cross, the stats in the colour of the medal each one made, and a NEXT line (the ACE teaser). The title stays the
// game's text, the row too.
struct Goal {
    std::string text;
    int state = 0;       // 1 done, 2 failed, 0 not done / missed
    bool bonus = false;
};
struct Stat {
    std::string label, value;
    int tier = 0;        // the medal this value made: 0 none, 1 bronze, 2 silver, 3 gold, 4 ACE
};
struct Info {
    std::string title;
    std::vector<Line> lines;
    // the panel (any of these set: the panel shows and the lines don't)
    std::string reason;  // why it failed, big and red ("Failed to kill all Rebels")
    std::string next;    // a dim line at the foot ("NEXT: ???")
    int medal = -1;      // -1 the level gives no medals; 0 none earned; 1 bronze .. 4 ACE
    bool newBest = false;
    std::vector<Goal> goals;
    std::vector<Stat> stats;
    bool rich() const { return medal >= 0 || !reason.empty() || !goals.empty() || !stats.empty(); }
};
// The panel to draw now (any thread: gfx/menu.cpp each frame): false none. `since`: seconds it has shown (fade in)
// (2026-12-18: the panel draws its own title and BACK button; the game's title and row texts are left out)
struct Panel {
    bool won = false;
    Info info;
    std::string back;  // the way back's words ("BACK TO CUSTOM MISSIONS")
    float since = 0.f;
};
bool panel(Panel& out);
// the panel's BACK button was clicked (render thread): the next Update leaves as A does
void pressBack();
// At most this many lines (the screen has 15 text slots: the row, the title, then a stat takes two)
constexpr int kMaxLines = 8;

// The game screen the award screen is shown on (Mission Complete)
constexpr int kScreen = 28;

// A custom level was won / lost and is leaving: the next screen 28 is the award screen, with the mod's texts.
// `ret` is where its row goes (nav.h: the Custom Missions room, the game's mission select, or a menu page).
void arm(bool won, const nav::Place& ret, const std::string& levelId, const Info& info);
// lua_menu.cpp hle_PtmfScall, before anything else, when a screen's Enter is about to run: true = it was the award
// screen and is built (the game's own Enter must not run). Any other screen opening drops an arm left over.
bool enter(Ctx& c, u32 menu, int screen);
// ... and each frame of a screen's Update: true = the award screen's frame was run (not the game's own Update)
bool update(Ctx& c, u32 menu, int screen);
// The award screen shows (from its Enter until another screen opens)
bool shown();

}  // namespace rt::award
