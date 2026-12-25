// Game-native models made from our own meshes (thread "Swap the pause screen emblem natively", 2026-12-14): a _ge
// (geometry) file the game's model code reads, draws, lights and culls like its own, so a mesh from a .glb can stand in
// for a game model with that model's materials (_si) and nodes (_su) kept. Format: research\pause-medal\NATIVE-MODEL.md
// (GeRelocate? 7FD27EDC, MeshVtxFormatSetup? 7FD28640, MeshCullTest? 7FD2934C).
// No game state: any thread.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace rt::native {

// One packet: triangles of one material (an index into the model's _si)
struct Part {
    std::uint16_t material = 0;
    std::vector<float> pos, nrm, uv;  // per vertex: 3, 3, 2 floats (uv empty: none); normals unit length
    std::vector<std::uint32_t> idx;   // triangles
};

// A _ge holding `parts` (one node, one mesh, every part opaque), the header's fields it does not set copied from
// `templateGe` (a one-node game model's _ge, e.g. RebelsymbolPause's). Vertex format: f32 positions, s8 normals (x 64),
// s16 uvs (x 256: -128..128). False + why: a part has more than 65535 vertices, an index past its vertices, uvs
// outside -128..128, or the template is too short.
bool buildGe(const std::vector<std::uint8_t>& templateGe, const std::vector<Part>& parts, std::vector<std::uint8_t>& out,
             std::string& why);

}  // namespace rt::native
