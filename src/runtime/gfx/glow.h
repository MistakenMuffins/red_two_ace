// Glow masks (gfx/glow.cpp, Aurora patch 0040): textures can mark spots that light themselves -
// Home One's windows, cockpit lights, runway lamps. A mask is a PNG named after the texture it
// belongs to plus "_glow" (tex1_<w>x<h>[_m]_<hash>[_<palette>]_<fmt>_glow.png: the name
// R2_TEX_DUMP writes for that texture). The mask's colour x gain is the light the spot gives off;
// its alpha marks the spots and makes them solid where the texture is see-through (a mask with no
// alpha uses its brightness). The renderer adds the light after the lighting, so lit spots stay
// bright on a hull's shadow side and fog still covers them far away; the bloom (bloom.h) spreads
// it into a halo.
//
// Where masks are read from: the loaded texture packs (any folder in them), and each enabled mod's
// or built-in tool's assets\glow folder (mods\<mod>\assets\glow\...). glow.json in any of those
// folders sets the strength per texture (comments allowed):
//   { "default_gain": 1.5,
//     "tex1_256x256_m_0123456789abcdef_14": { "gain": 2.5, "color": [1.0, 0.9, 0.7] } }
// graphics.json: "glow_masks": false turns them all off, "glow_gain" multiplies every gain.
// Lua: glow.set / get / reset / list / bloom (lua: rt::lua::glow, LUA-API.md "Glow masks").
// Doc: API\research\glow\GLOW.md.
#pragma once
#include "../ctx.h"
#include "../lua_core.h"

#include <string>

namespace rt::gfx::glow {

struct Bind {
    u32 mask = 0;  // Aurora mask id, 0 = none
    float r = 0, g = 0, b = 0;  // colour x gain
    bool operator==(const Bind&) const = default;
};

// The texture's glow (game thread, gx_bridge.cpp prepareTextures): `level0` its first level's
// bytes; `id` / `version` the bridge's texture identity, so the hash is worked out once.
Bind lookup(u32 fmt, u32 w, u32 h, const u8* level0, u32 bytes, u32 id, u32 version);
bool any();     // masks found or file masks asked for (and switched on): the bridge looks textures up at all, the bloom runs
// A mask from a PNG file no game texture is named for (custom models' emission, weapon_models.cpp): its Aurora id, the
// same for the same file, kept over reload; 0 when masks are off (graphics.json glow_masks). Game thread
u32 fileMask(const std::string& path);
void reload();  // find the masks again (texture packs loaded / unloaded, Lua (re)started)

}  // namespace rt::gfx::glow

namespace rt::lua::glow {
void bind(sol::state& lua);  // glow.set / get / reset / list; also finds the masks again
void reset();                // Lua stopping: drop the mods' glow.set overrides
}  // namespace rt::lua::glow
