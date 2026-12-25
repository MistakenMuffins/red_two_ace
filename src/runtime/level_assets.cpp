// Level assets from other levels: see level_assets.h (and API\research\spawning\ANY-LEVEL-ASSETS.md).
#include "level_assets.h"
#include "control.h"
#include "coop.h"

#include "custom_mission.h"
#include "game_sky.h"
#include "camera_api.h"
#include "model_nodes.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "hi_detail.h"
#include "mods.h"
#include "runtime.h"
#include "tunables.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

namespace rt::assets {
namespace {

// ---- the game's functions and data (main.dol, 2026-12-01; names in debug\functionNames.txt) ----------------
// (f_ symbols directly, so this file does not wait for game_funcs.h to be regenerated)
constexpr auto& HeapAlloc_ = gfn::HeapAlloc;                 // (size, flags) the game's heap (hle: the heap extension when full)
constexpr auto& ResourceRegisterTexPools = gfn::ResourceRegisterTexPools;   // (pack node, directory, prefix 0) "<x>_tpi" + "<x>_tpd" -> texture pools
constexpr auto& ResourceRegisterModels = gfn::ResourceRegisterModels;     // (pack node, directory, prefix 0) "<folder>/<name>_su" -> model packages
constexpr auto& ResourceUnload = gfn::ResourceUnload;             // (alias) unregisters the pack's items, frees its buffer and node
constexpr auto& TexPoolSetHashCallback = gfn::TexPoolSetHashCallback;     // (fn) called for the watched hashes in a pool being registered
constexpr auto& TexPoolWatchHash = gfn::TexPoolWatchHash;           // (hash) adds a hash to the watched four
constexpr gaddr::GameAddr kSpecialTexCallback{0x7FD59908u};          // what the loader passes TexPoolSetHashCallback
constexpr gaddr::GameAddr kSpecialTex1{0x8005DF38u}, kSpecialTex2{0x8005DF4Cu};  // the two hashes the loader watches
constexpr gaddr::GameAddr kPackList{0x800962A8u};         // [r13 - 0x4AF8 on the USA disc]: the loaded packs
constexpr gaddr::GameAddr kModelRegistry{0x7FDE9AD0u};               // model registry: +0x3400 the registered list (+0 name[32], +0x20 next)
constexpr u32 kPackNodeSize = 0x938;                     // as the loader allocates it (items from +0x38, 0x24 each, 64 at most)
constexpr int kMaxItems = 60;                            // models + texture pools in one donor pack (64 fit)
// donor packs at once: engine_scripts\spawn.json (2026-12-05, To DO item 10: "too many donor packs this level" in a
// busy custom level). Was 8 for the game's 32 texture pool slots; the pool table now has 512 (texture pools below).
// Read when a pack is made, so a change is live. 128 since 2026-12-06: a pack something was made from stays for the
// whole level (see Pack.made), so a long editor session (TAKE PICTURES: ~90 classes) needs room for them all
RT_TUNE(kMaxPacksF, "spawn", "max_donor_packs", 128.f, 1.f, 128.f, 1.f,
        "donor packs (other levels' models/textures) one level may hold at once (texture pools: 512 slots since 2026-12-05)");
int maxPacks() { return int(kMaxPacksF + 0.5f); }
// entries of the game's model registry (128 models a level, see opkgFree) donor packs leave free: the player's craft, its
// wingmen and the game's own later loads register theirs after a custom level's objects were made (2026-12-18: a level
// whose objects took all 128 crashed at TEST FLIGHT, the X-wing's models refused; the X-wing and its wingmen took 4-5)
RT_TUNE(kRegistryReserveF, "spawn", "model_registry_reserve", 16.f, 0.f, 64.f, 1.f,
        "of the game's 128 model registry entries a level has, how many other levels' models leave free (the player's craft, wingmen)");
int registryReserve() { return int(kRegistryReserveF + 0.5f); }
constexpr int kIndexVersion = 1;

u32 be32(const u8* p) { return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | p[3]; }
void put32(u8* p, u32 v) { p[0] = u8(v >> 24), p[1] = u8(v >> 16), p[2] = u8(v >> 8), p[3] = u8(v); }
std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(u8(ch)));
    return s;
}
bool endsWithI(const std::string& s, const char* suf) {
    const size_t n = strlen(suf);
    return s.size() > n && lower(s.substr(s.size() - n)) == suf;
}


// ---- the disc: its files, the level resources -----------------------------------------------------------------
struct DiscFile {
    u64 off = 0;
    u32 size = 0;
};
std::map<std::string, DiscFile> s_files;  // "Rogue2/lvlPack03.dat" -> where
std::mutex s_discMu;

bool loadFst() {
    if (!s_files.empty()) return true;
    u8 hdr[0x440];
    if (!discRead(0, hdr, sizeof hdr)) return false;
    const u32 fstOff = be32(hdr + 0x424), fstSize = be32(hdr + 0x428);
    if (!fstSize || fstSize > (8u << 20)) return false;
    std::vector<u8> fst(fstSize);
    if (!discRead(fstOff, fst.data(), fstSize)) return false;
    const u32 n = be32(&fst[8]);
    if (u64(n) * 12 > fstSize) return false;
    const char* names = reinterpret_cast<const char*>(&fst[n * 12]);
    std::vector<std::pair<std::string, u32>> dirs{{"", n}};
    for (u32 i = 1; i < n; i++) {
        while (dirs.size() > 1 && i >= dirs.back().second) dirs.pop_back();
        const u8* e = &fst[i * 12];
        const u32 nameOff = be32(e) & 0xFFFFFF;
        if (n * 12 + nameOff >= fstSize) continue;
        const std::string path = dirs.back().first + (names + nameOff);
        if (e[0]) dirs.push_back({path + "/", be32(e + 8)});
        else s_files[path] = {be32(e + 4), be32(e + 8)};
    }
    return !s_files.empty();
}

// a level resource: lNN/PP of Rogue2/lvlPackKK.dat
struct ResRow {
    int level = -1, part = -1;
    u64 off = 0;  // on the disc
    u32 len = 0;
};
std::vector<ResRow> s_rows;
// every resource of the level packs by its lower-case name ("l09/01c01": the cutscene pieces too): disc offset, length
std::map<std::string, std::pair<u64, u32>> s_packRows;

bool loadRows() {
    if (!s_rows.empty()) return true;
    if (!loadFst()) return false;
    for (int k = 0; k < 16; k++) {
        char dn[64], an[64];
        snprintf(dn, sizeof dn, "Rogue2/lvlPack%02d.dir", k);
        snprintf(an, sizeof an, "Rogue2/lvlPack%02d.dat", k);
        auto d = s_files.find(dn), a = s_files.find(an);
        if (d == s_files.end() || a == s_files.end() || d->second.size > (1u << 20)) continue;
        std::string text(d->second.size, '\0');
        if (!discRead(d->second.off, text.data(), d->second.size)) continue;
        std::istringstream in(text);
        std::string line;
        std::getline(in, line);  // (the header)
        while (std::getline(in, line)) {
            char name[96];
            unsigned long long off = 0, len = 0;
            unsigned attrib = 0, depth = 0;
            if (sscanf(line.c_str(), "%95s %llu %llu %u %u", name, &off, &len, &attrib, &depth) != 5 || depth != 1 || attrib != 0)
                continue;
            if (off + len <= a->second.size && len) s_packRows[lower(name)] = {a->second.off + off, u32(len)};
            // "lNN/PP" (the cutscene pieces lNN/PPcQQ are not level parts)
            int l = -1, p = -1;
            char tail = 0;
            if (sscanf(name, "l%d/%d%c", &l, &p, &tail) != 2 || strlen(name) != 6) continue;
            if (off + len > a->second.size || !len) continue;
            s_rows.push_back({l, p, a->second.off + off, u32(len)});
        }
    }
    std::sort(s_rows.begin(), s_rows.end(), [](const ResRow& x, const ResRow& y) { return x.level != y.level ? x.level < y.level : x.part < y.part; });
    return !s_rows.empty();
}
const ResRow* row(int level, int part) {
    for (const ResRow& r : s_rows)
        if (r.level == level && r.part == part) return &r;
    return nullptr;
}

bool inflateAll(const std::vector<u8>& in, std::vector<u8>& out) {
    z_stream z{};
    if (inflateInit(&z) != Z_OK) return false;
    out.resize(std::max<size_t>(in.size() * 3, 1 << 20));
    z.next_in = const_cast<Bytef*>(in.data());
    z.avail_in = uInt(in.size());
    int rc = Z_OK;
    while (rc != Z_STREAM_END) {
        if (z.total_out >= out.size()) out.resize(out.size() * 2);
        z.next_out = out.data() + z.total_out;
        z.avail_out = uInt(out.size() - z.total_out);
        rc = inflate(&z, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) break;
        if (rc == Z_BUF_ERROR && z.avail_in == 0) break;
    }
    out.resize(z.total_out);
    inflateEnd(&z);
    return rc == Z_STREAM_END;
}

// A resource's bytes (decompressed). The last few stay in memory.
using Bytes = std::shared_ptr<const std::vector<u8>>;
std::vector<std::pair<std::pair<int, int>, Bytes>> s_resCache;  // (under s_discMu)
Bytes readResource(int level, int part) {
    std::lock_guard lk(s_discMu);
    for (auto& e : s_resCache)
        if (e.first == std::make_pair(level, part)) return e.second;
    if (!loadRows()) return nullptr;
    const ResRow* r = row(level, part);
    if (!r) return nullptr;
    std::vector<u8> raw(r->len);
    if (!discRead(r->off, raw.data(), r->len)) return nullptr;
    auto out = std::make_shared<std::vector<u8>>();
    if (raw.size() >= 2 && raw[0] == 0x78) {
        if (!inflateAll(raw, *out)) return nullptr;
    } else {
        *out = std::move(raw);
    }
    s_resCache.insert(s_resCache.begin(), {{level, part}, out});
    if (s_resCache.size() > 3) s_resCache.pop_back();
    return out;
}

// ---- a resource's container: files back to back, a directory of 48-byte entries at the end -----------------------
//   name[32], +0x20 offset, +0x24 length, +0x28 attrib (0x80 folder), +0x2C byte offset (from the directory's
//   start) of the end of the level it is in (a folder: of its own contents). Last 4 bytes: the directory's size.
struct Entry {
    std::string name, path;  // path: "folder/sub/name"
    u32 off = 0, len = 0;
    bool folder = false;
    int parent = -1;  // index of its folder
};
std::vector<Entry> parseContainer(const std::vector<u8>& d) {
    std::vector<Entry> out;
    if (d.size() < 52) return out;
    const u32 size = be32(&d[d.size() - 4]);
    if (size < 48 || size > d.size() || size % 16) return out;
    const size_t base = d.size() - size;
    std::vector<std::pair<int, u32>> stack;  // folder index, its end (directory offset)
    for (size_t q = base, i = 0; q + 48 <= d.size() - 4; q += 48, i++) {
        const char* nm = reinterpret_cast<const char*>(&d[q]);
        const size_t nl = strnlen(nm, 32);
        if (!nl) break;
        Entry e;
        e.name.assign(nm, nl);
        e.off = be32(&d[q + 32]), e.len = be32(&d[q + 36]);
        e.folder = (be32(&d[q + 40]) & 0x80) != 0;
        const u32 end = be32(&d[q + 44]);
        while (!stack.empty() && u32(i * 48) >= stack.back().second) stack.pop_back();
        e.parent = stack.empty() ? -1 : stack.back().first;
        e.path = e.parent >= 0 ? out[size_t(e.parent)].path + "/" + e.name : e.name;
        if (!e.folder && (u64(e.off) + e.len > base)) return {};
        out.push_back(e);
        if (e.folder) stack.push_back({int(out.size() - 1), end});
    }
    return out;
}
const Entry* findFile(const std::vector<Entry>& es, const std::string& path) {
    const std::string p = lower(path);
    for (const Entry& e : es)
        if (!e.folder && lower(e.path) == p) return &e;
    return nullptr;
}

// ---- the disc index -------------------------------------------------------------------------------------------
std::mutex s_indexMu;
std::vector<RecordRef> s_records;
std::vector<ModelRef> s_models;
std::atomic<int> s_indexState{0};  // 0 none, 1 building, 2 ready, 3 failed
std::string s_indexError;

std::string cachePath() {
    std::string dir = mods::userDir();
    if (dir.empty()) dir = "./";
    return dir + "debug/asset_index.txt";
}
u64 discSignature() {  // the level resources' places on the disc
    u64 h = 1469598103934665603ull;
    for (const ResRow& r : s_rows) h = (h ^ (r.off * 31 + r.len + u64(r.level) * 1000 + u64(r.part))) * 1099511628211ull;
    return h;
}

bool readCache(u64 sig) {
    const std::string path = cachePath();
    std::ifstream f(std::filesystem::path(std::u8string(path.begin(), path.end())));
    if (!f) return false;
    std::string line;
    if (!std::getline(f, line)) return false;
    int ver = 0;
    unsigned long long s = 0;
    if (sscanf(line.c_str(), "r2assets %d %llx", &ver, &s) != 2 || ver != kIndexVersion || s != sig) return false;
    std::vector<RecordRef> recs;
    std::vector<ModelRef> mods;
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string kind;
        in >> kind;
        if (kind == "record") {
            RecordRef r;
            std::string m;
            in >> std::hex >> r.cls >> std::dec >> r.level >> r.part >> r.index >> r.size >> m;
            if (!in) continue;
            r.model = m == "-" ? "" : m;
            recs.push_back(r);
        } else if (kind == "model") {
            ModelRef m;
            in >> m.name >> m.level >> m.part >> m.folder;
            if (in) mods.push_back(m);
        }
    }
    if (recs.empty() || mods.empty()) return false;
    std::lock_guard lk(s_indexMu);
    s_records = std::move(recs);
    s_models = std::move(mods);
    return true;
}
void writeCache(u64 sig) {
    std::error_code ec;
    const std::string path = cachePath();
    const std::filesystem::path p(std::u8string(path.begin(), path.end()));
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::trunc);
    if (!f) return;
    char b[64];
    snprintf(b, sizeof b, "r2assets %d %llx", kIndexVersion, (unsigned long long)sig);
    f << b << "\n# Red Two level asset index (level_assets.cpp): rebuilt when missing or from another disc\n";
    std::lock_guard lk(s_indexMu);
    for (const ModelRef& m : s_models) f << "model " << m.name << " " << m.level << " " << m.part << " " << m.folder << "\n";
    for (const RecordRef& r : s_records) {
        snprintf(b, sizeof b, "record %X %d %d %u %u ", r.cls, r.level, r.part, r.index, r.size);
        f << b << (r.model.empty() ? "-" : r.model) << "\n";
    }
}

// a level record's model name (as the level loader relocates +0x4C: unless bit 2 of +0x3C)
std::string recordModel(const u8* rec, u32 size) {
    if (size < 0x50) return "";
    if (be32(rec + 0x3C) & 2) return "";
    const u32 o = be32(rec + 0x4C);
    if (!o || o >= size) return "";
    const char* s = reinterpret_cast<const char*>(rec + o);
    const size_t n = strnlen(s, std::min<size_t>(32, size - o));
    std::string name(s, n);
    for (char ch : name)
        if (!std::isalnum(u8(ch)) && ch != '_') return "";
    return name;
}

void buildIndex() {
    std::vector<RecordRef> recs;
    std::vector<ModelRef> mods;
    {
        std::lock_guard lk(s_discMu);
        if (!loadRows()) {
            s_indexError = "the disc's level packs could not be read";
            s_indexState = 3;
            return;
        }
    }
    const u64 sig = discSignature();
    if (readCache(sig)) {
        logf("assets", "level asset index from %s", cachePath().c_str());
        s_indexState = 2;
        return;
    }
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<ResRow> rows;
    {
        std::lock_guard lk(s_discMu);
        rows = s_rows;
    }
    for (const ResRow& rr : rows) {
        const Bytes b = readResource(rr.level, rr.part);
        if (!b) continue;
        const std::vector<Entry> es = parseContainer(*b);
        for (const Entry& e : es) {
            if (e.folder || e.parent < 0 || !endsWithI(e.name, "_su")) continue;
            // (folders starting with '_' are terrain tiles: the loader registers none of them)
            const Entry* top = &e;
            while (top->parent >= 0) top = &es[size_t(top->parent)];
            if (!top->name.empty() && top->name[0] == '_') continue;
            mods.push_back({e.name.substr(0, e.name.size() - 3), rr.level, rr.part, es[size_t(e.parent)].path});
        }
        if (const Entry* dat = findFile(es, "dat"); dat && dat->len >= 0x58) {
            const u8* d = b->data() + dat->off;
            const u32 cnt = be32(d + 0x50), tab = be32(d + 0x54);
            if (cnt < 8192 && u64(tab) + u64(cnt) * 4 <= dat->len)
                for (u32 i = 0; i < cnt; i++) {
                    const u32 r = be32(d + tab + i * 4);
                    if (u64(r) + 12 > dat->len) continue;
                    const u32 size = std::min(be32(d + r + 8), dat->len - r);
                    recs.push_back({be32(d + r) >> 16, rr.level, rr.part, i + 1, size, recordModel(d + r, size)});
                }
        }
    }
    if (mods.empty() || recs.empty()) {
        s_indexError = "no models or records found in the level packs";
        s_indexState = 3;
        return;
    }
    {
        std::lock_guard lk(s_indexMu);
        s_records = std::move(recs);
        s_models = std::move(mods);
    }
    writeCache(sig);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    logf("assets", "level asset index built in %.0f ms: %zu level resources (%s)", ms, rows.size(), cachePath().c_str());
    s_indexState = 2;
}

// ---- donor packs ----------------------------------------------------------------------------------------------
struct Built {
    int ticket = 0;
    double waitingSince = 0;  // (frame) waiting for room since
    std::vector<u8> data;              // the container, directory counts already converted (as the loader does)
    u32 dirOff = 0;                    // where its directory starts
    std::vector<std::string> models;  // what it holds
    std::string alias, error;
};
struct Pack {
    std::string alias;
    std::vector<std::string> models;
    u32 bytes = 0, buffer = 0, node = 0;
    double usedAt = 0;  // (steady seconds) when a model of it was last in use
    // an object was made from it: it stays until the level ends. Class code keeps pointers into the first pack it was
    // made from (2026-12-06: the AT-ST's walk clips; a 2nd AT-ST, from a new pack after the 1st was unloaded, crashed
    // in AnimPlayClip? on the freed one)
    bool made = false;
};
ModelInUse s_inUse = nullptr;
constexpr double kPackIdle = 1.0;     // seconds unused before a pack may make room (the deleted object is gone by then)
constexpr double kPackWaitMax = 4.0;  // a built pack waits this long for room before it fails
double nowSec() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
std::mutex s_packMu;
std::vector<Built> s_built;  // built, waiting for the game thread
std::vector<Pack> s_packs;   // registered (game thread)
std::map<int, std::pair<Ticket, std::string>> s_tickets;
std::map<int, std::vector<std::string>> s_ticketModels;  // the models a data pack holds (requestDataPack)
int s_nextTicket = 1;
std::atomic<int> s_serial{0};

// the container out of these files ("folder/name" -> bytes), folders as the paths say
struct OutNode {
    std::string name;
    bool folder = false;
    std::vector<u8> data;
    std::vector<OutNode> kids;
};
OutNode* child(OutNode& n, const std::string& name, bool folder) {
    for (OutNode& k : n.kids)
        if (k.name == name && k.folder == folder) return &k;
    n.kids.push_back({name, folder, {}, {}});
    return &n.kids.back();
}
void addFile(OutNode& root, const std::string& path, std::vector<u8> data) {
    OutNode* n = &root;
    size_t at = 0;
    for (size_t slash; (slash = path.find('/', at)) != std::string::npos; at = slash + 1) n = child(*n, path.substr(at, slash - at), true);
    child(*n, path.substr(at), false)->data = std::move(data);
}
size_t countNodes(const OutNode& n) {
    size_t c = 0;
    for (const OutNode& k : n.kids) c += 1 + (k.folder ? countNodes(k) : 0);
    return c;
}
// files: 32-aligned, then the directory; returns the directory's offset. Counts (+0x2C) as the loader leaves them:
// (end - entry) / 48, so a folder's spans itself and its contents and a file's what is left of its level.
u32 writeContainer(const OutNode& root, std::vector<u8>& out) {
    struct Row {
        const OutNode* n;
        u32 off, len, end;  // end: directory byte offset
    };
    std::vector<Row> rows;
    std::function<void(const OutNode&, u32)> walk = [&](const OutNode& n, u32 levelEnd) {
        for (const OutNode& k : n.kids) {
            const size_t me = rows.size();
            rows.push_back({&k, 0, 0, levelEnd});
            if (k.folder) {
                const u32 end = u32((me + 1 + countNodes(k)) * 48);
                rows[me].end = end;
                walk(k, end);
            }
        }
    };
    walk(root, u32(countNodes(root) * 48));
    out.clear();
    for (Row& r : rows) {
        if (r.n->folder) continue;
        while (out.size() % 32) out.push_back(0);
        r.off = u32(out.size()), r.len = u32(r.n->data.size());
        out.insert(out.end(), r.n->data.begin(), r.n->data.end());
    }
    // a folder's place: its first file, its length: up to its last file
    for (size_t i = rows.size(); i-- > 0;) {
        if (!rows[i].n->folder) continue;
        u32 lo = ~0u, hi = 0;
        for (size_t j = i + 1; j < rows.size() && u32(j * 48) < rows[i].end; j++)
            if (!rows[j].n->folder) lo = std::min(lo, rows[j].off), hi = std::max(hi, rows[j].off + rows[j].len);
        rows[i].off = lo == ~0u ? 0 : lo, rows[i].len = hi > lo ? hi - lo : 0;
    }
    while (out.size() % 32) out.push_back(0);
    const u32 dirOff = u32(out.size());
    const u32 dirSize = u32((rows.size() + 1) * 48);
    out.resize(out.size() + dirSize, 0);
    for (size_t i = 0; i < rows.size(); i++) {
        u8* e = &out[dirOff + i * 48];
        strncpy(reinterpret_cast<char*>(e), rows[i].n->name.c_str(), 31);
        put32(e + 32, rows[i].off);
        put32(e + 36, rows[i].len);
        put32(e + 40, rows[i].n->folder ? 0x80 : 0);
        put32(e + 44, (rows[i].end - u32(i * 48)) / 48);  // (converted, as ResourceLoadInto does after reading)
    }
    put32(&out[out.size() - 4], dirSize);
    return dirOff;
}

// the textures a set of _si files use: the pool's entries whose 20-byte hash appears in one of them
struct Pool {
    std::string name;  // "tpool00"
    const u8* tpi = nullptr;
    u32 tpiLen = 0;
    const u8* tpd = nullptr;
    u32 tpdLen = 0;
};
// `have`: the hashes already taken (a texture found in an earlier pool is not taken twice)
void addTextures(const Pool& p, const std::vector<const std::vector<u8>*>& sis, const std::string& outName, OutNode& root, u32& texCount,
                 std::set<std::string>& have) {
    if (p.tpiLen < 8 || memcmp(p.tpi, "SMMJ", 4)) return;
    const u32 n = be32(p.tpi + 4);
    if (8 + u64(n) * 24 > p.tpiLen) return;
    std::vector<u32> offs(n);
    for (u32 i = 0; i < n; i++) offs[i] = be32(p.tpi + 8 + i * 24 + 20) & 0x01FFFFFF;
    std::vector<u32> sorted = offs;
    std::sort(sorted.begin(), sorted.end());
    std::vector<u8> tpi(8), tpd;
    memcpy(tpi.data(), "SMMJ", 4);
    u32 kept = 0;
    for (u32 i = 0; i < n; i++) {
        const u8* h = p.tpi + 8 + i * 24;
        const std::string key(reinterpret_cast<const char*>(h), 20);
        if (have.count(key)) continue;
        bool used = false;
        for (const auto* si : sis)
            if (std::search(si->begin(), si->end(), h, h + 20) != si->end()) {
                used = true;
                break;
            }
        if (!used) continue;
        const u32 off = offs[i];
        auto next = std::upper_bound(sorted.begin(), sorted.end(), off);
        const u32 end = next == sorted.end() ? p.tpdLen : *next;
        if (off >= p.tpdLen || end > p.tpdLen || end <= off) continue;
        while (tpd.size() % 32) tpd.push_back(0);
        const u32 at = u32(tpd.size());
        tpd.insert(tpd.end(), p.tpd + off, p.tpd + end);
        tpi.insert(tpi.end(), h, h + 20);
        u8 w[4];
        put32(w, at | (be32(p.tpi + 8 + i * 24 + 20) & ~0x01FFFFFFu));
        tpi.insert(tpi.end(), w, w + 4);
        have.insert(key);
        kept++;
    }
    if (!kept) return;
    put32(&tpi[4], kept);
    addFile(root, outName + "_tpi", std::move(tpi));
    addFile(root, outName + "_tpd", std::move(tpd));
    texCount += kept;
}

Built build(int ticket, const std::vector<std::string>& names, int preferLevel, const std::vector<PartFile>& extra = {},
            int preferPart = -1) {
    Built out;
    out.ticket = ticket;
    const int id = ++s_serial;  // (names the pack and its texture pools)
    // which resource each model comes from
    std::map<std::pair<int, int>, std::vector<ModelRef>> from;
    for (const std::string& nm : names) {
        const std::vector<ModelRef> ms = models(nm, preferLevel, preferPart);
        if (ms.empty()) {
            out.error = "no level on the disc has a model \"" + nm + "\"";
            return out;
        }
        auto& v = from[{ms[0].level, ms[0].part}];
        if (std::none_of(v.begin(), v.end(), [&](const ModelRef& m) { return lower(m.folder) == lower(ms[0].folder); })) v.push_back(ms[0]);
    }
    OutNode root;
    u32 texCount = 0, files = 0;
    std::set<std::string> registered;
    std::set<std::string> haveTex;  // texture hashes taken so far
    // every _si of every model taken, by level: a level's shared part (00) is searched for textures the model's own
    // part doesn't have (2026-12-02: the Mon Calamari cruiser, l09/01, keeps most of its textures in l09/00's pool and
    // came out magenta)
    std::map<int, std::deque<std::vector<u8>>> siByLevel;
    int poolN = 0;
    auto addPools = [&](const std::vector<Entry>& es, const std::vector<u8>& bytes, int level, int part,
                        const std::vector<const std::vector<u8>*>& sis) {
        for (const Entry& e : es) {
            if (e.folder || e.parent >= 0 || !endsWithI(e.name, "_tpi")) continue;
            const std::string base = e.name.substr(0, e.name.size() - 4);
            const Entry* d = findFile(es, base + "_tpd");
            if (!d) continue;
            Pool p{base, bytes.data() + e.off, e.len, bytes.data() + d->off, d->len};
            const u32 before = texCount;
            char nm[40];
            snprintf(nm, sizeof nm, "r2a%d_l%02d_%02d_%d", id, level, part, poolN);
            addTextures(p, sis, nm, root, texCount, haveTex);
            if (texCount != before) poolN++;  // (only pools that gave textures become items)
        }
    };
    for (auto& [res, list] : from) {
        const Bytes b = readResource(res.first, res.second);
        if (!b) {
            out.error = "level resource could not be read";
            return out;
        }
        const std::vector<Entry> es = parseContainer(*b);
        // the resource's model folders we take, and every _si in them (for the textures)
        std::deque<std::vector<u8>>& siCopies = siByLevel[res.first];
        const size_t siFirst = siCopies.size();
        for (const ModelRef& m : list) {
            const std::string pre = lower(m.folder) + "/";
            for (const Entry& e : es) {
                if (e.folder || lower(e.path).rfind(pre, 0) != 0) continue;
                std::vector<u8> data(b->begin() + e.off, b->begin() + e.off + e.len);
                if (endsWithI(e.name, "_si")) siCopies.push_back(data);
                if (endsWithI(e.name, "_su")) {
                    const std::string model = e.name.substr(0, e.name.size() - 3);
                    if (registered.insert(lower(model)).second) out.models.push_back(model);
                }
                addFile(root, e.path, std::move(data));
                files++;
            }
        }
        std::vector<const std::vector<u8>*> sis;
        for (size_t i = siFirst; i < siCopies.size(); i++) sis.push_back(&siCopies[i]);
        // its texture pools (root files <x>_tpi / <x>_tpd): only the textures those materials name
        addPools(es, *b, res.first, res.second, sis);
    }
    // the loose files asked for, as they are (none is a model or a texture pool: nothing registers them)
    std::set<std::string> taken;
    for (const PartFile& f : extra) {
        if (taken.count(lower(f.path))) continue;  // (the first resource that has it)
        const Bytes b = readResource(f.level, f.part);
        if (!b) continue;
        const std::vector<Entry> es = parseContainer(*b);
        const Entry* e = findFile(es, f.path);
        if (!e) continue;
        taken.insert(lower(f.path));
        addFile(root, e->path, std::vector<u8>(b->begin() + e->off, b->begin() + e->off + e->len));
        files++;
    }
    // then each level's shared part (00), for the textures still missing
    // (also when a model came from 00 itself: that search was for its own textures only. 2026-12-14: Ison's sky02_nb,
    // l02/01, lost two of its textures to the sky02 from l02/00 in the same pack; the ones taken are skipped)
    for (auto& [level, copies] : siByLevel) {
        const Bytes b = readResource(level, 0);
        if (!b) continue;
        std::vector<const std::vector<u8>*> sis;
        for (const auto& s : copies) sis.push_back(&s);
        const u32 before = texCount;
        addPools(parseContainer(*b), *b, level, 0, sis);
        if (texCount != before) logf("assets", "donor pack: %u more textures from l%02d/00 (shared)", texCount - before, level);
    }
    if (out.models.empty() && files == 0) {  // (loose files alone make a pack too: liquid.cpp's lava / water textures)
        out.error = "the model folders were empty";
        return out;
    }
    if (int(out.models.size()) + poolN > kMaxItems) {
        out.error = "too many models for one pack (" + std::to_string(out.models.size()) + ")";
        return out;
    }
    out.dirOff = writeContainer(root, out.data);
    char alias[32];
    snprintf(alias, sizeof alias, "r2a.%d", id);
    out.alias = alias;
    logf("assets", "donor pack %s built: %zu models (%s%s), %u files, %u textures, %zu KiB", alias, out.models.size(), out.models.empty() ? "none" : out.models[0].c_str(),
         out.models.size() > 1 ? ", ..." : "", files, texCount, out.data.size() >> 10);
    return out;
}

// ---- whole data.dat resources (menu_ship.cpp: the hangar ships, "plCraft/xwing_ha") --------------------------
// Rogue2/data.dir has the same rows as the level packs' .dir files (name offset length attrib depth). The resource
// is taken whole, renamed: every folder F (a model) becomes prefix + F, the files in it prefix + their name, and
// the texture pools at the root prefix + "_tpi" / "_tpd" (+ a number from the second). With its own names the pack
// never meets the game's: a level that loads the same resource (a hangar) registers its own copy as usual.
struct DataRow {
    u64 off = 0;  // on the disc
    u32 len = 0;
};
std::map<std::string, DataRow> s_dataRows;  // lower-case name -> where (under s_discMu)

bool loadDataRows() {
    if (!s_dataRows.empty()) return true;
    if (!loadFst()) return false;
    auto d = s_files.find("Rogue2/data.dir"), a = s_files.find("Rogue2/data.dat");
    if (d == s_files.end() || a == s_files.end() || d->second.size > (1u << 20)) return false;
    std::string text(d->second.size, '\0');
    if (!discRead(d->second.off, text.data(), d->second.size)) return false;
    std::istringstream in(text);
    std::string line;
    std::getline(in, line);  // (the header)
    while (std::getline(in, line)) {
        char name[96];
        unsigned long long off = 0, len = 0;
        unsigned attrib = 0, depth = 0;
        if (sscanf(line.c_str(), "%95s %llu %llu %u %u", name, &off, &len, &attrib, &depth) != 5 || attrib != 0 || !len) continue;
        if (off + len > a->second.size) continue;
        s_dataRows[lower(name)] = {a->second.off + off, u32(len)};
    }
    return !s_dataRows.empty();
}

Bytes readDataResource(const std::string& name) {
    std::lock_guard lk(s_discMu);
    if (!loadDataRows()) return nullptr;
    auto it = s_dataRows.find(lower(name));
    if (it == s_dataRows.end()) return nullptr;
    std::vector<u8> raw(it->second.len);
    if (!discRead(it->second.off, raw.data(), it->second.len)) return nullptr;
    auto out = std::make_shared<std::vector<u8>>();
    if (raw.size() >= 2 && raw[0] == 0x78) {
        if (!inflateAll(raw, *out)) return nullptr;
    } else {
        *out = std::move(raw);
    }
    return out;
}

Built buildData(int ticket, const std::string& res, const std::string& prefix) {
    Built out;
    out.ticket = ticket;
    const Bytes b = readDataResource(res);
    if (!b) {
        out.error = "data.dat has no resource \"" + res + "\" (or it could not be read)";
        return out;
    }
    const std::vector<Entry> es = parseContainer(*b);
    if (es.empty()) {
        out.error = "\"" + res + "\" is not a container";
        return out;
    }
    OutNode root;
    int pools = 0;
    u32 files = 0;
    std::map<std::string, int> num;  // a pool's name (without _tpi / _tpd) -> its number
    for (const Entry& e : es) {
        if (e.folder) continue;
        std::string path;
        if (e.parent < 0) {
            if (endsWithI(e.name, "_tpi") || endsWithI(e.name, "_tpd")) {
                // a pool pair: the same number for its _tpi and _tpd (by the name before the suffix)
                const std::string base = lower(e.name.substr(0, e.name.size() - 4));
                auto it = num.find(base);
                const int n = it != num.end() ? it->second : (num[base] = pools++);
                path = prefix + (n ? std::to_string(n) : "") + e.name.substr(e.name.size() - 4);
            } else {
                path = e.name;
            }
        } else {
            // folder/.../file: each folder and each file in one gets the prefix
            std::vector<std::string> parts;
            for (int k = e.parent; k >= 0; k = es[size_t(k)].parent) parts.insert(parts.begin(), prefix + es[size_t(k)].name);
            path.clear();
            for (const std::string& p : parts) path += p + "/";
            path += prefix + e.name;
            if (endsWithI(e.name, "_su")) out.models.push_back(prefix + e.name.substr(0, e.name.size() - 3));
        }
        addFile(root, path, std::vector<u8>(b->begin() + e.off, b->begin() + e.off + e.len));
        files++;
    }
    if (out.models.empty()) {
        out.error = "\"" + res + "\" holds no model";
        return out;
    }
    out.dirOff = writeContainer(root, out.data);
    char alias[32];
    snprintf(alias, sizeof alias, "r2a.%d", ++s_serial);
    out.alias = alias;
    logf("assets", "data pack %s built from %s: %zu models (%s), %u files, %zu KiB", alias, res.c_str(), out.models.size(),
         out.models[0].c_str(), files, out.data.size() >> 10);
    return out;
}

// The game's model registry (opkg, kModelRegistry): 128 entries of 0x68 (+0 name[32], +0x20 next, +0x24 prev), one per
// model a registered pack holds (opkgRegisterStaticPackage 7FC0FE10, from ResourceRegisterModels: a name already in it
// takes none); +0x3400 the used list, +0x3404 the free list, then the draw state (+0x3418) and the model instance
// tables (+0x3424 pointers, +0x3428 serials). opkgInit 7FC0FA80 ends its free list one entry late (it clears entry
// 128's next, i.e. +0x3420): entry 127 links to +0x3400, the registry's own header. A level of the game never fills it;
// donor packs did, and the 129th model was handed the header as its entry: +0x3424 cleared, its name written over the
// list heads. Every model instance then resolved to garbage, and the next ObjectAddModel? / pose update read or wrote
// through it (BUGS-AND-FIXES 4.j1: a searchlight's crash, broken gun lists, HEAP BROKEN).
constexpr u32 kOpkgEntry = 0x68;
constexpr int kOpkgEntries = 128;
constexpr u32 kOpkgHeader = kOpkgEntry * kOpkgEntries;  // (0x3400)
bool opkgEntry(u32 e) { return e >= u32(kModelRegistry) && e < u32(kModelRegistry + kOpkgHeader) && (e - u32(kModelRegistry)) % kOpkgEntry == 0; }
// The registry is in the game's virtual memory, its entries on several 4 KiB pages: read with rd32 (a page the game has
// not touched yet is paged in, as for the game), not pk32 (0 there: 2026-12-18, the free list seemed to end after 3).
// Game thread only.
// free entries left; the free list is cut where it leaves the entries (its late end)
int opkgFree() {
    u32 link = kModelRegistry + (kOpkgHeader + 4);
    int n = 0;
    for (u32 e = rd32(link); e && n <= kOpkgEntries; link = e + 0x20, e = rd32(link)) {
        if (!opkgEntry(e)) {
            wr32(link, 0);
            break;
        }
        n++;
    }
    return n;
}
// how many of these models would take a registry entry (the game compares the names as they are, 32 characters)
int opkgNeeded(const std::vector<std::string>& names) {
    std::set<std::string> have, want;
    u32 e = rd32(kModelRegistry + kOpkgHeader);
    for (int i = 0; opkgEntry(e) && i < kOpkgEntries; i++, e = rd32(e + 0x20)) {
        char b[33] = {};
        for (u32 k = 0; k < 32; k++) b[k] = char(rd8(e + k));
        have.insert(b);
    }
    for (const std::string& n : names)
        if (!have.count(n.substr(0, 32))) want.insert(n.substr(0, 32));
    return int(want.size());
}

// A model still in use in the registry: opkgUnregisterPackage 7FC102A0 (ResourceUnload) frees an entry only while its
// counts +0x28 and +0x40 (s16, instances made from it?) are 0 (7FC10150); else the entry stays, pointing into the pack's
// buffer that ResourceUnload frees all the same. Such a pack is not unloaded to make room.
bool opkgInUse(const std::vector<std::string>& names) {
    u32 e = rd32(kModelRegistry + kOpkgHeader);
    for (int i = 0; opkgEntry(e) && i < kOpkgEntries; i++, e = rd32(e + 0x20)) {
        if (!rd16(e + 0x28) && !rd16(e + 0x40)) continue;
        char b[33] = {};
        for (u32 k = 0; k < 32; k++) b[k] = char(rd8(e + k));
        for (const std::string& n : names)
            if (n.substr(0, 32) == b) return true;
    }
    return false;
}

// register a built pack the way ResourceLoadInto registers a resource it read (flags 1, no 8).
// Its buffer and node come from the heap extension first (heapExtFirst, runtime.h: 232 MiB), so
// mod ships leave the level's own 24 MiB heap alone.
bool registerPack(Ctx& c, Built& b, std::string& why, bool donor = true) {
    // (the free list is cut at its late end first: the game then refuses a model past the 128th instead of taking the
    // header; a pack with too many new models isn't registered at all, as its objects would be made without them)
    // (a donor pack leaves engine_scripts\spawn.json model_registry_reserve free; a level's own trimmed part may use them)
    if (const int need = opkgNeeded(b.models), left = opkgFree(), keep = donor ? registryReserve() : 0; need > left - keep) {
        why = "the game's model registry is full (" + std::to_string(kOpkgEntries) + " models a level: " + std::to_string(left) +
              " free, " + std::to_string(keep) + " kept for the player's craft; this pack has " + std::to_string(need) + " new)";
        return false;
    }
    const u32 size = u32(b.data.size());
    heapExtFirst(true);
    const u32 buf = ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = size, t.r[4] = 0x20000; }, HeapAlloc_);
    const u32 node = guestPtr(buf) ? ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kPackNodeSize, t.r[4] = 0x20000; }, HeapAlloc_) : 0;
    heapExtFirst(false);
    if (!guestPtr(buf) || !isMem1(buf) || !isMem1(buf + size - 1)) {
        why = "the game's heap has no room for " + std::to_string(size >> 10) + " KiB";
        return false;
    }
    memcpy(hp(buf), b.data.data(), size);
    if (!guestPtr(node) || !isMem1(node)) {
        why = "the game's heap has no room for the pack's node";
        return false;  // (buf stays: tiny next to a failed level; logged)
    }
    memset(hp(node), 0, kPackNodeSize);
    const u32 listHead = kPackList;
    for (size_t i = 0; i < b.alias.size() && i < 31; i++) wr8(node + 0x18 + u32(i), u8(b.alias[i]));
    wr32(node + 0x04, buf + b.dirOff);  // directory
    wr32(node + 0x0C, buf);             // data
    wr8(node + 0x10, 0);                // the buffer is the pack's: ResourceUnload frees it
    wr8(node + 0x11, 0);                // not loading
    wr32(node + 0x00, rd32(listHead));
    wr32(listHead, node);
    // textures, then models (ResourceLoadInto 7FD59F90..7FD59FF4)
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kSpecialTexCallback; }, TexPoolSetHashCallback);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kSpecialTex1; }, TexPoolWatchHash);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = kSpecialTex2; }, TexPoolWatchHash);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = node, t.r[4] = buf + b.dirOff, t.r[5] = 0; }, ResourceRegisterTexPools);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = 0; }, TexPoolSetHashCallback);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = node, t.r[4] = buf + b.dirOff, t.r[5] = 0; }, ResourceRegisterModels);
    const u32 items = rd32(node + 0x14);
    if (!donor) return true;  // (loadTrimmed: the game's own resource, the game's LevelUnload takes it out)
    s_packs.push_back({b.alias, b.models, size, buf, node, nowSec()});
    logf("assets", "donor pack %s registered at %08X (%u KiB, %u items: models and texture pools; model registry: %d of %d free)", b.alias.c_str(), buf,
         size >> 10, items, opkgFree(), kOpkgEntries);
    return true;
}


// ---- texture pools without the game's 32 (2026-12-05: "remake the texture slots") ------------------------
// The game keeps every registered texture pool (a level part's or a donor pack's "<x>_tpi" index + "<x>_tpd" data)
// in one table of 32 slots (0x7FE0B948, 0x50 each: +0 used, +4 ?, +8 data, +0xC index, +0x10 name). Only four
// functions touch it (whole DOL checked): TexPoolsInit 7FD40CF0, TexPoolRegister 7FD40D34, TexPoolUnregister
// 7FD40DF8, TexPoolFindHash 7FD40E68 (hle, hooks.txt); callers keep the slot number (1 - 32) as a word. Here the
// same four work on a table of kPoolSlots in the heap extension, made at the first TexPoolRegister (boot, so save
// states always have it). An index entry is 0x18 bytes from +8: a 20-byte hash, then a word whose low 25 bits are the
// texture's offset in the data and bit 0x02000000 the flag FindHash reports.
constexpr gaddr::GameAddr kGamePools{0x7FE0B948u};
constexpr int kGamePoolSlots = 32;
constexpr int kPoolSlots = 512;
constexpr u32 kPoolEntry = 0x50;
u32 s_poolTable = 0;  // (0: the game's own table, 32)
int s_poolsUsedPeak = 0;

int poolSlots() { return s_poolTable ? kPoolSlots : kGamePoolSlots; }
u32 poolAt(int i) { return (s_poolTable ? s_poolTable : u32(kGamePools)) + u32(i) * kPoolEntry; }
}  // namespace

// ---- a level resource without its mission's models (loadTrimmed, level_assets.h) -------------------------------
bool loadTrimmed(Ctx& c, int level, int part, const std::string& alias, const DropFolder& drop, std::string& why, std::string& summary) {
    const Bytes b = readResource(level, part);
    if (!b) {
        why = "the resource could not be read from the disc";
        return false;
    }
    const std::vector<Entry> es = parseContainer(*b);
    if (es.empty()) {
        why = "the resource is not a container";
        return false;
    }
    // the top folders and the models (_su files) in each
    std::map<int, std::vector<std::string>> modelsIn;  // top folder index -> its models
    auto top = [&](int i) {
        while (i >= 0 && es[size_t(i)].parent >= 0) i = es[size_t(i)].parent;
        return i;
    };
    for (size_t i = 0; i < es.size(); i++) {
        const Entry& e = es[i];
        if (e.folder && e.parent < 0) modelsIn[int(i)];
        if (!e.folder && e.parent >= 0 && endsWithI(e.name, "_su")) modelsIn[top(int(i))].push_back(e.name.substr(0, e.name.size() - 3));
    }
    std::set<int> dropped;
    std::string droppedNames;
    for (const auto& [i, models] : modelsIn)
        if (!models.empty() && drop(es[size_t(i)].name, models)) {
            dropped.insert(i);
            droppedNames += (droppedNames.empty() ? "" : " ") + es[size_t(i)].name;
        }
    Built out;
    out.alias = alias;
    OutNode root;
    u32 files = 0;
    for (size_t i = 0; i < es.size(); i++) {
        const Entry& e = es[i];
        if (e.folder || dropped.count(top(int(i)))) continue;
        addFile(root, e.path, std::vector<u8>(b->begin() + e.off, b->begin() + e.off + e.len));
        files++;
        if (e.parent >= 0 && endsWithI(e.name, "_su")) out.models.push_back(e.name.substr(0, e.name.size() - 3));
    }
    out.dirOff = writeContainer(root, out.data);
    if (!registerPack(c, out, why, false)) return false;
    char line[160];
    snprintf(line, sizeof line, "%u of %zu files, %zu KiB of %zu; %zu model folder(s) left out", files,
             std::count_if(es.begin(), es.end(), [](const Entry& e) { return !e.folder; }), out.data.size() >> 10, b->size() >> 10,
             dropped.size());
    summary = std::string(line) + (droppedNames.empty() ? "" : ": " + droppedNames);
    return true;
}

// ---- index API --------------------------------------------------------------------------------------------------
void startIndex() {
    int expect = 0;
    if (!s_indexState.compare_exchange_strong(expect, 1)) return;
    std::thread([] { buildIndex(); }).detach();
}
bool indexReady() {
    if (s_indexState == 0) startIndex();
    return s_indexState == 2;
}
std::string indexError() { return s_indexState == 3 ? s_indexError : std::string(); }

std::vector<RecordRef> records(u32 cls) {
    std::vector<RecordRef> v;
    if (s_indexState != 2) return v;
    std::lock_guard lk(s_indexMu);
    for (const RecordRef& r : s_records)
        if (r.cls == cls) v.push_back(r);
    const int now = cmission::gameLevel();
    std::stable_sort(v.begin(), v.end(), [&](const RecordRef& a, const RecordRef& b) { return (a.level == now) > (b.level == now); });
    return v;
}
std::vector<RecordRef> levelRecords(int level) {
    std::vector<RecordRef> v;
    if (s_indexState != 2) return v;
    std::lock_guard lk(s_indexMu);
    for (const RecordRef& r : s_records)
        if (r.level == level) v.push_back(r);
    return v;
}
bool recordAt(int level, int part, u32 index, RecordRef& out) {
    if (s_indexState != 2) return false;
    std::lock_guard lk(s_indexMu);
    for (const RecordRef& r : s_records)
        if (r.level == level && r.part == part && r.index == index) {
            out = r;
            return true;
        }
    return false;
}

namespace {
// a texture of a resource's pools by its hash (poolTexture, packPoolTexture)
std::vector<u8> poolTextureIn(const Bytes& b, const u8* hash, u32 bytes) {
    if (!b) return {};
    const std::vector<Entry> es = parseContainer(*b);
    for (const Entry& e : es) {
        if (e.folder || !endsWithI(e.name, "_tpi") || e.len < 8) continue;
        const Entry* d = findFile(es, e.path.substr(0, e.path.size() - 4) + "_tpd");
        const u8* tpi = b->data() + e.off;
        if (!d || memcmp(tpi, "SMMJ", 4)) continue;
        const u32 n = be32(tpi + 4);
        if (8 + u64(n) * 24 > e.len) continue;
        for (u32 i = 0; i < n; i++) {
            const u8* h = tpi + 8 + i * 24;
            if (memcmp(h, hash, 20)) continue;
            const u32 off = be32(h + 20) & 0x01FFFFFF;
            if (u64(off) + bytes > d->len) return {};
            return std::vector<u8>(b->data() + d->off + off, b->data() + d->off + off + bytes);
        }
    }
    return {};
}
// any resource of the level packs by name, decompressed (not cached)
Bytes readPackResource(const std::string& name) {
    std::lock_guard lk(s_discMu);
    if (!loadRows()) return nullptr;
    auto it = s_packRows.find(lower(name));
    if (it == s_packRows.end()) return nullptr;
    std::vector<u8> raw(it->second.second);
    if (!discRead(it->second.first, raw.data(), it->second.second)) return nullptr;
    auto out = std::make_shared<std::vector<u8>>();
    if (raw.size() >= 2 && raw[0] == 0x78) {
        if (!inflateAll(raw, *out)) return nullptr;
    } else {
        *out = std::move(raw);
    }
    return out;
}
}  // namespace

std::vector<u8> poolTexture(int level, int part, const u8* hash, u32 bytes) { return poolTextureIn(readResource(level, part), hash, bytes); }
std::vector<u8> packPoolTexture(const std::string& resource, const u8* hash, u32 bytes) {
    return poolTextureIn(readPackResource(resource), hash, bytes);
}
std::vector<ModelRef> models(const std::string& name, int preferLevel, int preferPart) {
    std::vector<ModelRef> v;
    if (s_indexState != 2) return v;
    const std::string n = lower(name);
    std::lock_guard lk(s_indexMu);
    for (const ModelRef& m : s_models)
        if (lower(m.name) == n) v.push_back(m);
    // its own level first (and in it the part asked for), then shared data (part 00) before parts
    std::stable_sort(v.begin(), v.end(), [&](const ModelRef& a, const ModelRef& b) {
        if ((a.level == preferLevel) != (b.level == preferLevel)) return a.level == preferLevel;
        const bool ap = a.level == preferLevel && a.part == preferPart, bp = b.level == preferLevel && b.part == preferPart;
        if (ap != bp) return ap;
        return a.part < b.part;
    });
    return v;
}
std::vector<ModelRef> levelModels(int level) {
    std::vector<ModelRef> v;
    if (s_indexState != 2) return v;
    std::lock_guard lk(s_indexMu);
    for (const ModelRef& m : s_models)
        if (m.level == level) v.push_back(m);
    return v;
}
std::vector<u32> classes() {
    std::set<u32> s;
    if (s_indexState == 2) {
        std::lock_guard lk(s_indexMu);
        for (const RecordRef& r : s_records) s.insert(r.cls);
    }
    return {s.begin(), s.end()};
}

std::vector<u8> recordBytes(const RecordRef& r) {
    const Bytes b = readResource(r.level, r.part);
    if (!b) return {};
    const std::vector<Entry> es = parseContainer(*b);
    const Entry* dat = findFile(es, "dat");
    if (!dat || dat->len < 0x58) return {};
    const u8* d = b->data() + dat->off;
    const u32 cnt = be32(d + 0x50), tab = be32(d + 0x54);
    if (r.index < 1 || r.index > cnt || u64(tab) + u64(cnt) * 4 > dat->len) return {};
    const u32 at = be32(d + tab + (r.index - 1) * 4);
    if (u64(at) + r.size > dat->len) return {};
    return std::vector<u8>(d + at, d + at + r.size);
}

std::vector<u8> partFile(int level, int part, const std::string& path) {
    const Bytes b = readResource(level, part);
    if (!b) return {};
    const std::vector<Entry> es = parseContainer(*b);
    const Entry* e = findFile(es, path);
    if (!e) return {};
    return std::vector<u8>(b->data() + e->off, b->data() + e->off + e->len);
}

std::vector<u8> dataFile(const std::string& resource, const std::string& path) {
    const Bytes b = readDataResource(resource);
    if (!b) return {};
    const std::vector<Entry> es = parseContainer(*b);
    const Entry* e = findFile(es, path);
    if (!e) return {};
    return std::vector<u8>(b->data() + e->off, b->data() + e->off + e->len);
}

bool modelLoaded(const std::string& name) {
    const std::string n = lower(name);
    // (rd32, not pk32: the registry's entries are on virtual memory pages the game may not have touched yet, which
    // pk32 reads as 0: a registered model then seemed missing, "is not registered after loading" (see opkgFree))
    u32 p = rd32(kModelRegistry + 0x3400);
    for (int i = 0; guestPtr(p) && i < 4096; i++, p = rd32(p + 0x20)) {
        char b[33] = {};
        for (int k = 0; k < 32; k++) b[k] = char(rd8(p + u32(k)));
        if (lower(b) == n) return true;
    }
    return false;
}

// ---- donor packs ------------------------------------------------------------------------------------------------
int requestModels(const std::vector<std::string>& names, int preferLevel, const std::vector<PartFile>& files, int preferPart) {
    int t;
    {
        std::lock_guard lk(s_packMu);
        t = s_nextTicket++;
        s_tickets[t] = {Ticket::Pending, ""};
    }
    // built on a thread of its own (reading a resource the first time takes a few hundred ms), registered by frame()
    std::thread([t, names, preferLevel, files, preferPart] {
        Built b = build(t, names, preferLevel, files, preferPart);
        std::lock_guard lk(s_packMu);
        if (!b.error.empty()) {
            s_tickets[t] = {Ticket::Failed, b.error};
            logf("assets", "donor pack for %s failed: %s", names.empty() ? "?" : names[0].c_str(), b.error.c_str());
        } else {
            s_built.push_back(std::move(b));
        }
    }).detach();
    return t;
}
bool loadModelsNow(Ctx& c, const std::vector<std::string>& names, int preferLevel, std::string& why) {
    if (!indexReady()) {
        why = "the disc index isn't ready";
        return false;
    }
    Built b = build(0, names, preferLevel);
    if (!b.error.empty()) {
        why = b.error;
        return false;
    }
    if (!registerPack(c, b, why)) return false;
    s_packs.back().made = true;  // (kept until the level ends: never unloaded to make room)
    return true;
}
std::string registerFiles(Ctx& c, const std::vector<std::pair<std::string, std::vector<u8>>>& files, std::string& why) {
    Built b;
    OutNode root;
    for (const auto& [path, data] : files) {
        addFile(root, path, data);
        const size_t slash = path.rfind('/');
        if (slash != std::string::npos && endsWithI(path, "_su")) b.models.push_back(path.substr(slash + 1, path.size() - slash - 4));
    }
    b.dirOff = writeContainer(root, b.data);
    char alias[32];
    snprintf(alias, sizeof alias, "r2a.%d", ++s_serial);
    b.alias = alias;
    if (!registerPack(c, b, why)) return {};
    s_packs.back().made = true;  // (never unloaded to make room: dropPack or the level's end)
    return b.alias;
}

int requestDataPack(const std::string& resource, const std::string& prefix) {
    int t;
    {
        std::lock_guard lk(s_packMu);
        t = s_nextTicket++;
        s_tickets[t] = {Ticket::Pending, ""};
    }
    std::thread([t, resource, prefix] {
        Built b = buildData(t, resource, prefix);
        std::lock_guard lk(s_packMu);
        if (!b.error.empty()) {
            s_tickets[t] = {Ticket::Failed, b.error};
            logf("assets", "data pack %s failed: %s", resource.c_str(), b.error.c_str());
        } else {
            s_ticketModels[t] = b.models;
            s_built.push_back(std::move(b));
        }
    }).detach();
    return t;
}
std::vector<std::string> ticketModels(int t) {
    std::lock_guard lk(s_packMu);
    auto it = s_ticketModels.find(t);
    return it != s_ticketModels.end() ? it->second : std::vector<std::string>{};
}
Ticket ticket(int t, std::string* why) {
    std::lock_guard lk(s_packMu);
    auto it = s_tickets.find(t);
    if (it == s_tickets.end()) return Ticket::Unknown;
    if (why) *why = it->second.second;
    return it->second.first;
}
void keepModels(const std::vector<std::string>& names) {
    for (Pack& p : s_packs)
        for (const std::string& m : p.models)
            if (std::any_of(names.begin(), names.end(), [&](const std::string& n) { return lower(n) == lower(m); })) p.made = true;
}
std::vector<PackInfo> packs() {
    std::vector<PackInfo> v;
    for (const Pack& p : s_packs) v.push_back({p.alias, p.models, p.bytes, p.buffer});
    return v;
}

namespace {
// ResourceUnload of one pack (by its alias, on the guest stack: its scratch room)
void unloadPack(Ctx& c, const Pack& p) {
    const u32 sp = (c.r[1] - 0x400u) & ~0xFu;
    for (size_t i = 0; i <= p.alias.size(); i++) wr8(sp + u32(i), i < p.alias.size() ? u8(p.alias[i]) : 0);
    ::rt::control::guestCall(c, [&](Ctx& t) { t.r[1] = sp - 0x100, t.r[3] = sp; }, ResourceUnload);
    logf("assets", "donor pack %s unloaded (%u KiB; model registry: %d of %d free)", p.alias.c_str(), p.bytes >> 10, opkgFree(), kOpkgEntries);
}
std::vector<Built> s_waiting;  // built, waiting for a pack to make room (game thread)
}  // namespace

void setModelInUse(ModelInUse fn) { s_inUse = fn; }

void dropPack(Ctx& c, const std::string& alias) {
    const auto it = std::find_if(s_packs.begin(), s_packs.end(), [&](const Pack& p) { return p.alias == alias; });
    if (it == s_packs.end()) return;
    unloadPack(c, *it);
    s_packs.erase(it);
}

void frame(Ctx& c) {
    std::vector<Built> todo;
    {
        std::lock_guard lk(s_packMu);
        todo.swap(s_built);
    }
    const double now = nowSec();
    // packs still in use stay fresh
    if (s_inUse)
        for (Pack& p : s_packs)
            if (std::any_of(p.models.begin(), p.models.end(), [](const std::string& m) { return s_inUse(m); })) p.usedAt = now, p.made = true;
    for (Built& b : s_waiting) todo.insert(todo.begin(), std::move(b));
    s_waiting.clear();
    // the pack unused longest, once it has been unused for kPackIdle, nothing ever made from it (none: end)
    auto idlest = [&] {
        auto old = s_packs.end();
        if (!s_inUse) return old;
        for (auto it = s_packs.begin(); it != s_packs.end(); ++it)
            if (!it->made && now - it->usedAt >= kPackIdle && (old == s_packs.end() || it->usedAt < old->usedAt) && !opkgInUse(it->models))
                old = it;
        return old;
    };
    auto makeRoom = [&](const Built& b, const char* forWhat) {
        const auto old = idlest();
        if (old == s_packs.end()) return false;
        logf("assets", "donor pack %s makes room for %s (%s; unused %.1f s)", old->alias.c_str(), b.alias.c_str(), forWhat,
             now - old->usedAt);
        unloadPack(c, *old);
        s_packs.erase(old);
        return true;
    };
    // no room yet: wait (up to kPackWaitMax) for a pack to go unused; true = it waits
    auto wait = [&](Built& b) {
        if (b.waitingSince == 0) b.waitingSince = now;
        if (now - b.waitingSince >= kPackWaitMax) return false;
        s_waiting.push_back(std::move(b));
        return true;
    };
    for (Built& b : todo) {
        std::string why;
        // its models all loaded already (another request's pack, built meanwhile, or the level's own): not registered
        // again, the object is made from those (4.j2: at level load every placed object asked for its own pack, 83
        // gfxHothTurret packs against the 128 cap). The packs that hold them count as used now, so none of them makes
        // room before the object is made
        if (!b.models.empty() && std::all_of(b.models.begin(), b.models.end(), [](const std::string& m) { return modelLoaded(m); })) {
            for (Pack& p : s_packs)
                if (std::any_of(p.models.begin(), p.models.end(), [&](const std::string& m) {
                        return std::any_of(b.models.begin(), b.models.end(), [&](const std::string& x) { return lower(x) == lower(m); });
                    }))
                    p.usedAt = now;
            logf("assets", "donor pack %s not needed: its models are loaded already", b.alias.c_str());
            std::lock_guard lk(s_packMu);
            s_tickets[b.ticket] = {Ticket::Ready, ""};
            continue;
        }
        // full: the pack unused longest makes room
        if (int(s_packs.size()) >= maxPacks() && s_inUse && !makeRoom(b, "too many packs") && wait(b)) continue;
        if (int(s_packs.size()) >= maxPacks()) why = "too many donor packs this level (" + std::to_string(maxPacks()) + ", each kept: something was made from it; engine_scripts\\spawn.json max_donor_packs)";
        // (a model another pack registered meanwhile is simply skipped by the game)
        bool ok = why.empty() && registerPack(c, b, why);
        // the game's heap is full (2026-12-02: the Mon Calamari cruiser after the Medical Frigate) or its model registry
        // (128 models): unused packs make room
        bool waiting = false;
        // (only when the pack's buffer did not fit: nothing was taken from the heap then)
        auto roomy = [](const std::string& w) {
            return (w.rfind("the game's heap has no room for ", 0) == 0 && w.find("node") == std::string::npos) ||
                   w.rfind("the game's model registry is full", 0) == 0;
        };
        while (!ok && roomy(why)) {
            if (!makeRoom(b, why.rfind("the game's model registry", 0) == 0 ? "model registry" : "heap")) {
                waiting = wait(b);
                break;
            }
            why.clear();
            ok = registerPack(c, b, why);
        }
        if (waiting) continue;
        std::lock_guard lk(s_packMu);
        s_tickets[b.ticket] = {ok ? Ticket::Ready : Ticket::Failed, why};
        if (!ok) logf("assets", "donor pack %s not registered: %s", b.alias.c_str(), why.c_str());
    }
}

void unloadAll(Ctx& c) {
    s_waiting.clear();
    if (s_packs.empty()) return;
    for (const Pack& p : s_packs) unloadPack(c, p);
    s_packs.clear();
}
int unloadModels(Ctx& c, const std::vector<std::string>& names) {
    int n = 0;
    for (auto it = s_packs.begin(); it != s_packs.end();) {
        const bool holds = std::any_of(it->models.begin(), it->models.end(), [&](const std::string& m) {
            return std::any_of(names.begin(), names.end(), [&](const std::string& x) { return lower(x) == lower(m); });
        });
        if (!holds) {
            ++it;
            continue;
        }
        logf("assets", "donor pack %s dropped", it->alias.c_str());
        unloadPack(c, *it);
        it = s_packs.erase(it);
        n++;
    }
    return n;
}


}  // namespace rt::assets

namespace rt {
// LevelUnload 0x7FC0284C (hle, hooks.txt): the old level's objects are deleted, then the donor packs their models
// came from go too.
void hle_LevelUnload(Ctx& c) {
    ::rt::hidetail::levelUnloading(c);  // (hi_detail.h: our hangar instances freed while the level still stands)
    coop::levelUnloading(c);           // (coop.h: the partner's pilot in the hangar)
    gamesky::levelUnloading(c);        // (game_sky.h: another level's sky removed under its own level and part)
    gfn::LevelUnload_orig(c);
    gamesky::levelUnloaded();  // (its sky object went with the level's objects: game_sky.h)
    assets::unloadAll(c);
    cam::levelUnloaded();  // (the free camera goes with its level: camera_api.h)
    modelnodes::reset();   // (hidden nodes go with their objects: a model handle is used again in the next level)
}

// opkgInit 0x7FC0FA80 (hle, hooks.txt; a level's start): the model registry's free list, ended at its last entry instead of
// the registry's header (see opkgFree): a 129th model, ours or the game's own (a lent Y-wing's class preload loads
// ywing_wm), is then refused by opkgRegisterStaticPackage instead of taking the header (BUGS-AND-FIXES 4.j1)
void hle_opkgInit(Ctx& c) {
    gfn::opkgInit_orig(c);
    logf("assets", "model registry set up: %d of %d entries free", assets::opkgFree(), assets::kOpkgEntries);
}

// ObjectSystemInit 0x7FC0C2C8 (hle; max objects r3, r4 = 10 x r3, at level start): the game allows 512 objects at
// once (1000 in level 22), counted by ObjectNew / ObjectDelete; with none left ObjectNew hangs (ObjectFreeSpare?
// 7FC0D2CC). The arrays it makes are sized by the count and handles keep a 16-bit index, so a bigger count only costs
// memory (2026-12-05: "I thought we fixed that for unlimited items"). Read at each level start
RT_TUNE(kMaxObjectsF, "spawn", "max_objects", 4096.f, 512.f, 6000.f, 1.f,  // (x 10 must stay a 16-bit count)
        "objects one level may hold at once (the game's own limit is 512; 1000 in level 22). Takes effect at the next level start");
void hle_ObjectSystemInit(Ctx& c) {
    const u32 want = u32(kMaxObjectsF + 0.5f);
    if (c.r[3] < want) {
        logf("assets", "object slots: %u (the game asked for %u)", want, c.r[3]);
        c.r[3] = want, c.r[4] = want * 10;
    }
    heapExtFirst(true);  // (its arrays: the heap extension, the level's own heap left alone)
    gfn::ObjectSystemInit_orig(c);
    heapExtFirst(false);
}

// TexPoolsInit 0x7FD40CF0 (hle; the renderer's init): the game clears its table and the watched hashes; ours too
void hle_TexPoolsInit(Ctx& c) {
    gfn::TexPoolsInit_orig(c);
    using namespace assets;
    if (s_poolTable)
        for (u32 k = 0; k < u32(kPoolSlots) * kPoolEntry; k += 4) wr32(s_poolTable + k, 0);
}

// TexPoolRegister 0x7FD40D34 (hle; name r3, index r4 (tpi), data r5 (tpd)) -> r3 the slot (1..), 0 none: as the game's
void hle_TexPoolRegister(Ctx& c) {
    using namespace assets;
    const u32 name = c.r[3], tpi = c.r[4], tpd = c.r[5];
    static bool s_tried = false;
    if (!s_poolTable && !s_tried) {  // (the first pool, at boot: the table is in every save state)
        s_tried = true;
        heapExtFirst(true);
        const u32 t = ::rt::control::guestCall(c, [&](Ctx& g) { g.r[3] = kPoolSlots * kPoolEntry, g.r[4] = 0x20000; }, HeapAlloc_);
        heapExtFirst(false);
        if (guestPtr(t)) {
            for (u32 k = 0; k < u32(kPoolSlots) * kPoolEntry; k += 4) wr32(t + k, 0);
            s_poolTable = t;
            logf("assets", "texture pools: %d slots at %08X (the game had 32)", kPoolSlots, t);
        } else {
            logf("assets", "texture pools: no room for %d slots, the game's 32 kept", kPoolSlots);
        }
    }
    for (int i = 0; i < poolSlots(); i++) {
        const u32 e = poolAt(i);
        if (rd8(e)) continue;
        wr32(e + 0xC, tpi);
        if (!pk32(tpi + 4)) {  // (an empty index: no slot, as the game)
            c.r[3] = 0;
            return;
        }
        wr32(e + 8, tpd);
        wr8(e, 1);
        wr32(e + 4, 0);
        u32 k = 0;
        for (; k < 0x3F && guestPtr(name & ~3u); k++) {
            const u8 ch = rd8(name + k);
            wr8(e + 0x10 + k, ch);
            if (!ch) break;
        }
        wr8(e + 0x10 + std::min<u32>(k, 0x3F), 0);
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = e; }, gfn::TexPoolRunWatches);  // (the watched hashes: TexPoolSetHashCallback)
        if (i + 1 > s_poolsUsedPeak) {
            s_poolsUsedPeak = i + 1;
            if (s_poolsUsedPeak == kGamePoolSlots + 1 || s_poolsUsedPeak % 64 == 0)
                logf("assets", "texture pools: slot %d in use (the game's limit was 32)", s_poolsUsedPeak);
        }
        c.r[3] = u32(i + 1);
        return;
    }
    logf("assets", "texture pools: all %d slots full", poolSlots());
    c.r[3] = 0;
}

// TexPoolUnregister 0x7FD40DF8 (hle; slot r3): frees its index and data (when +4 says it owns them) and the slot
void hle_TexPoolUnregister(Ctx& c) {
    using namespace assets;
    const u32 slot = c.r[3];
    if (!slot || slot > u32(poolSlots())) return;
    const u32 e = poolAt(int(slot) - 1);
    if (pk32(e + 4)) {
        const u32 data = pk32(e + 8), index = pk32(e + 0xC);
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = data; }, gfn::HeapFree);  // HeapFree
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = index; }, gfn::HeapFree);
    }
    wr8(e, 0);
}

// TexPoolFindHash 0x7FD40E68 (hle; hash20 r3, out flag r4) -> r3 the texture's data, 0 none: every pool in slot order
void hle_TexPoolFindHash(Ctx& c) {
    using namespace assets;
    const u32 hash = c.r[3], out = c.r[4];
    wr8(out, 0);
    u32 want[5];
    for (int k = 0; k < 5; k++) want[k] = (u32(rd8(hash + 4 * k)) << 24) | (u32(rd8(hash + 4 * k + 1)) << 16) |
                                          (u32(rd8(hash + 4 * k + 2)) << 8) | rd8(hash + 4 * k + 3);
    for (int i = 0; i < poolSlots(); i++) {
        const u32 e = poolAt(i);
        if (!rd8(e)) continue;
        const u32 tpi = pk32(e + 0xC), n = pk32(tpi + 4);
        for (u32 k = 0; k < n; k++) {
            const u32 ent = tpi + k * 0x18;
            if (pk32(ent + 8) != want[0] || pk32(ent + 0xC) != want[1] || pk32(ent + 0x10) != want[2] ||
                pk32(ent + 0x14) != want[3] || pk32(ent + 0x18) != want[4])
                continue;
            const u32 flags = pk32(ent + 0x1C);
            if (flags & 0x02000000u) wr8(out, 1);
            {  // (what a custom level takes from the packs: custom_mission.h)
                std::string pool;
                for (u32 q = 0; q < 31 && rd8(e + 0x10 + q); q++) pool += char(rd8(e + 0x10 + q));
                cmission::notePackUse('t', "", pool);
            }
            c.r[3] = pk32(e + 8) + (flags & 0x01FFFFFFu);
            return;
        }
    }
    c.r[3] = 0;
}
}  // namespace rt
