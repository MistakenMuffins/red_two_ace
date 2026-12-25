// The game's GX command stream rendered with Aurora (gx_bridge.cpp).
#pragma once
#include <memory>
#include <string>
#include <vector>

#include "../ctx.h"

namespace rt::gfx {
// window + renderer; registers the GX command sink. disc: the image the game starts with (""
// if none was found); without a usable one the launcher asks for it and disc is its choice.
// discNote: why there is none (shown on the launcher's disc page).
bool init(int argc, char** argv, std::string& disc, const std::string& discNote);
// Skyboxes from files (skybox_files.cpp): a cube around the camera, drawn where the game's stream
// has the BP marker 0x7E000000 | kSkyMagic | skyQueue's number. Game thread.
constexpr u32 kSkyMagic = 0x5C5240;  // (64 values)
struct SkyRequest {
    const u8* face[6] = {};  // px nx py ny pz nz: GX RGBA8, size x size, kept until gpuDrain
    u32 texId[6] = {};       // newTextureId, one per picture
    u32 size = 0;
    float rot[9] = {};       // world -> camera rotation, row by row
    float dist = 0.f;        // half the cube's edge (between the near and far planes)
    // the horizon blend (sky.h setHorizon): a band of this colour over the cube, solid below the horizon and fading out
    // meltTop radians above it, at meltAmount (0 = none) opacity
    u32 meltRgb = 0;
    float meltAmount = 0.f;
    float meltTop = 0.f;
};
u32 newTextureId();
u32 skyQueue(const SkyRequest& r);
// Sky tint (sky.cpp): the sky drawn between 0x7E000000 | kSkyTintMagic | skyTintQueue's number and
// 0x7E000000 | kSkyTintEnd is mixed toward the colour by amount (0..1). Game thread.
constexpr u32 kSkyTintMagic = 0x5C5280;  // (16 values)
constexpr u32 kSkyTintEnd = 0x5C5290;
u32 skyTintQueue(u8 r, u8 g, u8 b, float amount);
// The game's sky draw (sky.cpp, OBJsky::Draw and an added sky): between 0x7E000000 | kSkyDrawMagic (open) and
// 0x7E000000 | kSkyDrawMagic | 1 (close). Nothing inside casts a sun shadow. Game thread.
constexpr u32 kSkyDrawMagic = 0x5C5230;  // (2 values)
// Draws that cast no sun shadow: between 0x7E000000 | kNoShadowMagic (open) and | 1 (close). Game thread.
constexpr u32 kNoShadowMagic = 0x5C5390;  // (2 values)
// Many copies of a model at once (the debris field, gfx_settings.cpp): the draws between 0x7E000000 | kInstanceMagic |
// instanceQueue's number (open) and 0x7E000000 | kInstanceEnd (close) are drawn once for each matrix queued (model ->
// view, 3 rows of 4) instead of with the one they load; its 3x3 stands in for the normal and the reflection matrix too.
// Only the picture: no shadow, no picking. Game thread.
constexpr u32 kInstanceMagic = 0x5C5700;  // (256 values, a ring like kWireMagic's)
constexpr u32 kInstanceEnd = 0x5C5394;
u32 instanceQueue(const std::vector<float>& matrices);
// a model in the space zone seen from under the clouds (terrain.cpp hle_ModelDraw): open (| 0) / close (| 1). Inside,
// the light filter (environment.cpp: night, dusk) is left off, so space ships aren't darkened from the ground
constexpr u32 kSpaceLightMagic = 0x5C5310;  // (2 values)
// The ground trees of a custom level (trees.cpp depthWindow, round GroundPropsDrawItems): open (| 0) / close (| 1).
// Inside, a depth-tested draw also writes depth (BP 0x40 update on) and a draw without an alpha test gets one (alpha
// over 0x18), so packed trees hide each other and what stands behind them. The game's own trees don't write depth
// (Yavin hides it with walls of raised ground; 2026-12-12). Game thread.
constexpr u32 kDepthWriteMagic = 0x5C5360;  // (2 values)
// A front-end ship card's draw (lua_menu.cpp hle_OBJfrontendFlashyDraw): open (| 0) / close (| 1). Nothing drawn
// inside is taken for a widescreen menu background tile (tileDraw), so a card's pieces are never repeated into the
// sides (the menu B-wing's "extra arm", 2026-12-12). Game thread.
constexpr u32 kMenuCardMagic = 0x5C5370;  // (2 values)
// Scene light filter (environment.cpp): from the marker 0x7E000000 | kLightMagic | lightQueue's number on, the game's
// sun-like lights (no distance attenuation) and ambient colours are multiplied by sun / ambient (r, g, b; 1 = as is).
constexpr u32 kLightMagic = 0x5C52A0;  // (16 values)
u32 lightQueue(const float sun[3], const float ambient[3]);
// Weather particles (weather.cpp): quads in camera space (xyz per corner, 4 corners each) with a colour per corner
// (r g b a) and a texture coordinate (st) into the bridge's 128 x 128 particle picture (a 4 x 4 grid of 32 x 32
// cells: 0 rain streak, 1 snowflake, 2 fog puff, 3 water drop, 4 the Rebel Strike style cloud wisp, 5 solid white),
// drawn where the stream has 0x7E000000 | kParticleMagic |
// particleQueue's number: with the game's projection and fog, depth tested, not depth written, alpha blended, the
// colours times the scene's light (ambient + sun, through the light filter) and lit by the frame's point lights
// (laser bolts, explosions).
// texture 1 / 2 instead: the bridge's 512 x 512 tiling cloud deck (cumulus seen from above) / cirrus pictures
// (repeating, made once), opaque where the picture's green is over cover and soft over the next 64 levels (as Rebel
// Strike's decks: API\research\rebel-strike-sky\RS-HOTH-SKY.md).
// Real stars (stars_draw.cpp): drawn at the batch's marker before its quads, when on
struct StarField {
    bool on = false;
    float amount = 0;          // 0..1 (fades in over the cloud layer)
    float size = 1, brightness = 1, count = 1;  // times the default (count 1 = 7000 stars)
    float time = 0;            // seconds (the twinkle)
    float rot[9] = {};         // world -> view, rows
    float galaxy = 1;          // the star band: its share of the stars and its haze (0 = none, 1 = default)
    float tilt = 1.047f;       // the band's tilt from the horizon (radians)
    float galaxyColour[3] = {0.7f, 0.74f, 1.f};  // the band's haze
    // the sky nebula (stars_draw.cpp nebulaDraw; Ison remake 2026-12-09): 0 = none, 1 = Ison's look
    float nebula = 0;
    float nebulaDir[3] = {0.f, 0.17f, 0.985f};   // its middle (world, unit)
    float nebulaSize = 1.22f;                    // radians from the middle to its soft edge
    float nebulaColour[3] = {0.31f, 0.63f, 0.38f};   // the wisps
    float nebulaColour2[3] = {0.89f, 0.95f, 0.9f};   // the bright cores
    float nebulaHole = 0.85f;                     // the dark eye in the middle (0 none .. 1)
    float nebulaSwirl = 1.f;                     // how much the wisps curl round the middle
    float nebulaSeed = 1.f;                      // another pattern
    float nebulaMotion = 0.f;                    // how fast the wisps drift (0 still, 1 slow)
};
void starsDraw(const StarField& s);  // stars_draw.cpp (needs Aurora's GX state brought up to here)
// A second view of the world is being drawn into its offscreen pass now (kSecondViewMagic; at the stream's position):
// our ground, stars and planet draw there too (they skip other offscreen passes)
bool secondView();
struct ParticleBatch {
    StarField stars;
    std::vector<float> xyz;
    std::vector<u32> rgba;
    std::vector<float> st;
    u8 texture = 0;   // 0 the particle pictures (kParticleAtlas cells), 1 the cloud deck, 2 the cirrus (weather.cpp), 3 pic
    // (texture 3: the caller's own square picture, GX RGBA8 (picSize x picSize, a power of two, one level), kept alive
    // with the batch; picId from newTextureId, picVersion: bump it when the pixels change; big_bolt.cpp's superlaser art)
    std::shared_ptr<const std::vector<u8>> pic;
    u32 picSize = 0, picId = 0, picVersion = 1;
    float cover = 0;  // (textures 1 and 2: the green level, 0 - 255, where the cloud starts; the gaps below it)
    float softness = 1;  // (textures 1 and 2: the edges, 1 = Rebel Strike's alpha ramp 4 x (green - cover), 2 = half as steep)
    float streaks = 1;   // (texture 2: the cirrus fibres' length, 0 = patchy, 1 = default, 2 = long)
    float light[3] = {1.f, 1.f, 1.f};  // the level's light on it (environment.cpp's filter: 1 = the map's own)
    float lit = 1;                     // how much of that light it takes (0 = drawn in its own colour)
    bool additive = false;             // added onto the picture (glows: bolt_glow.cpp), not alpha blended
};
constexpr u32 kParticleMagic = 0x5C52C0;  // (16 values)
u32 particleQueue(ParticleBatch&& b);
// A model part's triangles kept on the GPU (Aurora patch 0047, BUGS-AND-FIXES 2.172): uploaded on its first draw,
// freed once nothing else holds it, when it was not drawn for a while, or at residentFreeAll. vtx: its vertices in
// the draw's own stream format, big-endian as GX streams are (XYZ f32, the normal f32 when nrm, RGBA8, ST f32), model
// space; idx: triangles. Never changed once made (a new shape is a new mesh, key from newResidentKey).
struct ResidentMesh {
    u32 key = 0;
    bool nrm = true;
    u32 vtxCount = 0;
    std::vector<u8> vtx;
    std::vector<u16> idx;
};
u32 newResidentKey();
// every resident mesh freed at the end of the bridge's frame (a new level: wmodels::levelChanged). Game thread
void residentFreeAll();
// One draw of a resident mesh: its matrices this frame and how it is coloured (as MeshBatch's own vertices would be:
// weapon_models.cpp addModel)
struct ResidentDraw {
    std::shared_ptr<const ResidentMesh> mesh;
    float mtx[12];     // model space -> camera space, 3 x 4 rows
    float nrmMtx[9];   // normals model space -> camera space (any length: unit when drawn), rows
    float colour[4];   // the part's colour (r, g, b, a 0..1); an effect model's: x its tint
    float emissive = 0, brightness = 1;
    float sun[3] = {0, 1, 0};  // towards the sun, camera space, unit
    // 0 lit by the sun and ambient (the level's light; a full bright batch: not), 1 its vertex colours x the light,
    // 2 an effect model (unlit: colour as it is)
    u8 kind = 0;
};
// Custom models (weapon_models.cpp): textured triangles in camera space (3 vertices each), depth tested and written,
// drawn where the stream has the BP marker 0x7E000000 | kMeshMagic | meshQueue's number. tex: a GX RGBA8 texture
// (texW x texH, powers of two) that stays alive with the batch; texId from newTextureId. resident: whole model parts
// drawn from the GPU with the same texture and state, after the vertices here (either may be empty).
struct MeshBatch {
    std::vector<float> xyz;
    std::vector<u32> rgba;  // the vertex colour (its shading), x the level's light at the craft
    std::vector<float> st;
    // optional (empty, or 3 floats a vertex): unit normals, view space (as xyz). Sent with the draw (solid only), so the
    // lighting engine's per-pixel lights shade the mesh by them instead of a face normal from the depth. The sun's
    // shading is the caller's, in rgba
    std::vector<float> nrm;
    // optional (empty, or 3 floats a vertex): lit here, x the scene light. d: how much the vertex faces the
    // sun (0..1; < 0: rgba is already shaded, the old scene light), e: emissive share (0..1), k: brightness. Colour =
    // rgba x ((0.45 ambient + 0.6 sun x d) x k x (1 - e) + e), each part through the level's light filter (solid only)
    std::vector<float> lit;
    std::shared_ptr<std::vector<u8>> tex;
    u32 texW = 0, texH = 0, texId = 0;
    u32 texLevels = 1;  // mip levels in tex (each after the one before, as GX keeps them): over 1, drawn mipmapped
    // effect models (sonic_mine.cpp: Rebel Strike's shockwave ring, pillar, columns, glows): 1 alpha blended, 2 added on
    // top (source alpha x 1); depth tested but not written, the vertex colour as it is (not the level's light). 0: solid
    // 3: depth only (written, no colour: wireframe.cpp's hidden faces)
    u8 fx = 0;
    bool anyView = false;  // drawn in an orthographic view too (the menus' flat pass: wireframe.cpp); else perspective only
    bool noDepth = false;  // no depth test (wireframe.cpp's backdrop layer)
    // solid: not x the light measured at the craft (custom levels: their light filter alone, as in the editor. The measure
    // is only right while the game draws the craft itself in rain; else it reads whatever draw came last, often near black)
    bool levelLight = false;
    bool fullBright = false;  // solid: the vertex colour as it is, not x the level's light (emissive parts: a lamp's lens)
    // solid only (fx 0): > 0 = alpha test, a pixel whose texture x vertex alpha is at or under this (0-255) isn't drawn
    // (nor its depth written): cut-out leaves (a glTF material's alphaMode MASK: weapon_models.cpp; sprite trees)
    u8 alphaRef = 0;
    // solid only: a glow mask (gfx/glow.h fileMask; 0 none) on the texture, its light glow[] (r, g, b, x gain): the lit
    // spots added after the lighting and spread by the bloom (a custom model's emission)
    u32 glowMask = 0;
    float glow[3] = {0, 0, 0};
    std::vector<ResidentDraw> resident;
};
constexpr u32 kMeshMagic = 0x5C5400;  // (256 values, 0x5C5400-FF; the ring is that long because a marker can run late: a
                                      // world pass recorded into a display list runs at its CALL_DL, maybe more than once,
                                      // after more batches were queued (RS1 crafts broken in official missions, 2026-12-08).
                                      // History: 0x5C5340 = kSecondViewMagic (slots 0 / 1 read as its open / close);
                                      // 0x5C5380 with 16 slots
// (b gets back the batch whose slot it takes: its vectors keep their room for the next frame's batch)
u32 meshQueue(MeshBatch&& b);
// A second view of the world (ext::frameEnd): a tool draws the world again between 0x7E000000 | kSecondViewMagic (open)
// and 0x7E000000 | kSecondViewMagic | 1 (close), into the offscreen pass it opens (ext::secondViewOpen / Close); inside,
// texture copies are dropped (the main view's shadow maps, glow and screen copies stay), no shadow casters, hull or
// lighting engine; our ground, stars and planet are drawn. Game thread.
constexpr u32 kSecondViewMagic = 0x5C5340;  // (2 values)
// The player's craft as drawn (weather.cpp: splashes on the hull): the triangles of its opaque draws (depth written)
// between 0x7E000000 | kHullMagic (open) and 0x7E000000 | kHullMagic + 1 (close), in camera space, 9 floats a
// triangle in the order the game draws them. serial counts the captures that held triangles. Game thread.
constexpr u32 kHullMagic = 0x5C52D0;  // (2 values)
// 0x7E000000 | kAddedFogMagic (open) .. | 1 (close): the game's additive sprites between them get black fog
constexpr u32 kAddedFogMagic = 0x5C53E0;  // (2 values)
struct Hull {
    std::vector<float> tri;
    std::vector<float> mtx;  // (the pick only: each triangle's position matrix, camera space 3x4 rows, 12 floats a triangle)
    u64 serial = 0;
};
const Hull& playerHull();
// Model looks (model_look.h, gfx/wireframe.cpp; backlog 57, 2026-12-12): a model's draws between
// 0x7E000000 | kWireMagic | wireQueue's number (open) and 0x7E000000 | kWireEnd (close) aren't drawn as they are: their
// triangles are kept (camera space) and drawn at the close as glowing lines along the model's outline and creases, with
// an optional see-through fill. Game thread (wireQueue); the bridge reads the style when the marker runs.
struct WireStyle {
    float rgb[3] = {0.35f, 0.85f, 1.f};  // the lines' colour (0..1)
    float alpha = 1.f;                   // the lines' brightness (0..1; flicker is worked out on the game thread)
    float width = 1.5f;                  // line width in pixels of the 640-wide picture
    float crease = 25.f;                 // degrees: edges between faces turned less than this get no line
    float fill = 0.f;                    // 0..1: the faces as a see-through tint of the colour (0 none)
    bool hidden = false;                 // the faces hide the lines behind them (depth only)
    bool backdrop = false;               // no depth at all, no hidden faces; and in the menus under the video: a
                                         // model drawn after it that frame has its lines drawn just before the next
                                         // frame's video (kMovieMagic)
};
// lua_menu.cpp hle_MovieDraw: the menu's video (MovieDraw? 7FD30D98) is drawn next
constexpr u32 kMovieMagic = 0x5C53B0;
constexpr u32 kWireMagic = 0x5C5500;  // (256 values, 0x5C5500-FF: a ring like kMeshMagic's)
constexpr u32 kWireEnd = 0x5C53A0;
u32 wireQueue(const WireStyle& s);
// The Ship Editor's hull pick (ship_nodes.h): the same capture for one chosen object, between 0x7E000000 |
// kPickHullMagic (open) and 0x7E000000 | kPickHullMagic + 1 (close). An object draws in more than one call, so a
// frame's brackets all add up; the frame's triangles show from the next frame on. pickHullFrame: the frame they were
// drawn in (frames()). Game thread.
constexpr u32 kPickHullMagic = 0x5C5350;  // (2 values; it was 0x5C52E0, terrain.h kTerrainMagic's: the bridge took the pick's
                                          //  markers for the ground's and the pick never got a triangle, 2026-12-11)
const Hull& pickHull();
u64 pickHullFrame();
// Scorch marks (scorch.h, gfx/scorch_draw.cpp; 2026-12-20): an object with marks has its model draws between
// 0x7E000000 | kScorchMagic | scorchQueue's number (open) and 0x7E000000 | kScorchEnd (close). They are drawn as they
// are; the bridge also keeps their solid triangles (camera space), and at the close draws the marks over the ones near
// each spot: a dark burn picture projected along the spot's normal, alpha blended, depth tested (not written), pulled a
// hair toward the camera. The spots are in the same camera space (the game's view x the object's place, worked out on
// the game thread as the model is drawn). Game thread (scorchQueue); the bridge reads the set when the marker runs.
struct ScorchSpot {
    float c[3] = {0, 0, 0};  // the middle (camera space)
    float n[3] = {0, 0, 1};  // out of the hull (camera space, unit)
    float size = 4.f;        // half width (world units)
    float alpha = 1.f;       // 0..1 how dark
    float heat = 0.f;        // 0..1 the glow of a fresh burn (added on top)
    float glow[3] = {1.f, 0.42f, 0.08f};  // that glow's colour (0..1; default orange; fx.scorch glow_colour, 2026-12-20)
    float angle = 0.f;       // the picture's turn round the normal (radians)
    u8 variant = 0;          // which of the 4 burn pictures
};
// A point asked onto the drawn hull (scorch.h snapAsk): the close answers with the nearest point of the kept triangles
struct HullSnap {
    u32 id = 0;
    float c[3] = {0, 0, 0};    // the point asked, in the answer the one on the hull (camera space)
    float o[3], rows[9];       // the object's place and axes as drawn (camera space; the asker's, handed back)
};
struct ScorchSet {
    std::vector<ScorchSpot> spots;
    std::vector<HullSnap> snaps;
    float rgb[3] = {0.24f, 0.2f, 0.17f};  // the soot's colour at the burn's rim (its middle is darker: x 0.25)
};
constexpr u32 kScorchMagic = 0x5C5600;  // (256 values, 0x5C5600-FF: a ring like kWireMagic's)
constexpr u32 kScorchEnd = 0x5C53D0;  // (not 0x5C53C0-C3: hyperspace.h kHyperMagic's, checked first by the bridge)
u32 scorchQueue(ScorchSet&& s);
std::vector<HullSnap> hullSnapAnswers();  // the answers since the last call (any thread)
void vblank();                     // once per emulated retrace (keeps the window responsive)
u64 frames();                      // frames presented
// the next presented frame's every command written to build\gx_frame_<n>.txt under the working folder (the level
// free camera panel's DUMP GPU FRAME button; R2_GX_DUMP does the same at start-up)
void dumpNextFrame();
std::string stats();               // Aurora's per-frame statistics

// menu.cpp: the settings menu (F1 or the controller's Back/Select button)
void menuEvent(const void* sdlEvent);  // every SDL event (opens/closes the menu)
void menuDraw();                       // inside a frame, before it ends (ImGui)
void cleanViewFrame();                 // after every ImGui draw of the frame: the clean view hides them (hud_panels.h)
// menu.cpp: the startup screen while shaders compile and textures prefetch (inside a frame)
void drawShaderProgress(u32 done, u32 total, u64 texDone, u64 texTotal, u64 texBytes);
void applyDisplaySettings();           // resolution, aspect, fullscreen, frame rate -> Aurora/VI
// gx_bridge.cpp: the Window size setting (settings::WindowSize). windowStartSize: the size for it on
// that display (0: the primary one), fitted to the screen; applyWindowSize: resize the window now
// (nothing in fullscreen)
void windowStartSize(u32 display, int& w, int& h);
void applyWindowSize();
int uberShaderMode();                  // AuroraSetUberShaders' mode: 0 off, 1 hybrid (R2_UBER overrides)
int displayRefreshHz();                // gx_bridge.cpp: the refresh rate of the window's display, rounded (0: unknown)
unsigned maxTextureSize();             // gx_bridge.cpp: the GPU's largest 2D texture side (8192 until known)
double retraceHz();                    // gx_bridge.cpp: the retrace rate to play at (rt::frameRateHz)
void menuImGuiInit(const void* windowSize);  // Aurora's ImGui init callback: fonts and style
// menu.cpp: the launcher - the settings menu before the game boots (gx_bridge.cpp runLauncher)
void launcherOpen();
bool launcherFrame();  // one frame, inside an ImGui frame; true: the player started the game
void launcherSetDisc(const std::string& path, const std::string& note);  // the disc found at start (also in game)
std::string launcherDisc();  // the disc chosen (the launcher only starts the game with a usable one)
}  // namespace rt::gfx
