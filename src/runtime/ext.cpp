// Extension hooks (ext.h): the lists, constant-initialized, and the few hooks with logic of their own.
#include "ext.h"

#include <mutex>
#include <set>

namespace rt::ext {

Event<int, char**> startup;
Event<Ctx&, double> gameFrame;
Event<> vblank;
Event<> stateLoaded;
Event<> launcherOpen;

Event<bool, bool> draw;
Event<ImGuiIO&> fonts;
Event<> settingsRows[int(Page::Count)];
Event<std::vector<std::array<float, 4>>&> overlayRects;
List<std::string (*)()> statusText;

List<Hotkey, 32> hotkeys;
Query<> typing;
Query<> pointerTaken;
Event<PadPress&> padScript;
Event<u16> padPoll;
Query<> screenTaken;

Query<> developer;
Query<const char*> logFlag;
Query<> bootShortcut;
List<int (*)()> launchLevel;

Event<int, u32, u32, const char*> sound;
Event<const ScriptRun&> scriptRun;
Query<> watchingScripts;
Query<u32> holdScript;
Event<u32, u32, double, double, u32> cameraSetup;
Query<> watchingCameras;
Event<u32> craftDestroy;
Event<u32, u32, u32> weaponInit;
Event<u32, u32, u32, const u32*, int> areaTriggers;
Query<> watchingAreaTriggers;
Event<Ctx&, bool> statsObject;
Event<const PlayerHit&> playerHit;
Event<Ctx&, u32, u32> heapAlloc;
Event<Ctx&, u32> heapFree;
Event<u32> aiGunUpdate;
Event<> worldHit;
Event<const char*, const char*> problem;

List<std::string (*)(u32, u32)> objectNames;
Query<unsigned, VoiceEdit&> voiceEdit;
Event<lua_State*> luaBind;
Event<> luaStarted;

Event<double, u32> camInput;
Event<Ctx&, double, u32> camToolFrame;
Query<const freecam::ToolKey&> camToolKey;
Query<const freecam::ToolMouse&> camToolMouse;
Event<freecam::ToolDraw&> camToolDraw;
Event<> camPanelRows;
List<ViewKey, 48> viewKeys;

Event<> cutsceneBegin;
Event<bool> cutsceneEnd;
Event<Ctx&, bool> cutsceneFrame;
Query<float&, float&> overlayWanted;
Event<const ImDrawList&, float, float> overlayDrawn;
Query<double&> frameStep;
Query<> muteGame;
Query<> mixWanted;
Event<const short*, unsigned, unsigned> audioMix;
Event<Ctx&> frameEnd;
Query<> secondView;
Query<> secondViewOpen;
Event<bool> secondViewClose;
Event<const DisplayCopy&> displayCopy;

Query<> editorPresent;
Query<> pauseCovered;

std::string statusLines() {
    std::string out;
    for (int i = 0; i < statusText.n; i++) {
        const std::string t = statusText.fns[i]();
        if (t.empty()) continue;
        if (!out.empty()) out += '\n';
        out += t;
    }
    return out;
}

int takeLaunchLevel() {
    for (int i = 0; i < launchLevel.n; i++)
        if (const int lv = launchLevel.fns[i](); lv >= 0) return lv;
    return -1;
}

std::string objectName(u32 vtable, u32 cls) {
    for (int i = 0; i < objectNames.n; i++)
        if (std::string nm = objectNames.fns[i](vtable, cls); !nm.empty()) return nm;
    return {};
}

namespace {
std::mutex& requestMu() {
    static std::mutex m;
    return m;
}
std::set<std::string>& requests() {
    static std::set<std::string> s;
    return s;
}
}  // namespace

void request(const char* name) {
    std::lock_guard lk(requestMu());
    requests().insert(name);
}

bool takeRequest(const char* name) {
    std::lock_guard lk(requestMu());
    return requests().erase(name) != 0;
}

}  // namespace rt::ext
