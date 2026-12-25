// Rebel Strike models and sounds from the player's own disc: see rs_import.h.
#include "rs_import.h"

#include "game_paths.h"
#include "gfx/tex_dump.h"

#include <nlohmann/json.hpp>
#include <png.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <unordered_map>

#ifndef RS_IMPORT_STANDALONE
#include "custom_sound.h"
#include "mods.h"
#include "runtime.h"
#include "weapon_models.h"
#endif

namespace rt::rsimport {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s16 = std::int16_t;

constexpr int kVersion = 2;  // (in the cache stamp: a new converter makes the files again; 2: sounds at their RS volume, 2026-12-09)
const char* const kDataDat = "Rogue3/data.dat";
const char* const kDataDir = "Rogue3/data.dir";
const char* const kBData = "Rogue3/bData.pool";
const char* const kTexPool = "Rogue3/gTexPool.cData";

std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}
fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }

bool validName(const std::string& n) {
    if (n.empty() || n.size() > 96 || n[0] == '.') return false;
    for (char c : n)
        if (!(std::isalnum(u8(c)) || c == '_' || c == '-' || c == '.' || c == '@' || c == '#')) return false;
    return true;
}

// big-endian reads that give 0 past the end
struct Be {
    const u8* d = nullptr;
    size_t n = 0;
    u8 b(size_t o) const { return o < n ? d[o] : 0; }
    u16 h(size_t o) const { return o + 2 <= n ? u16(d[o] << 8 | d[o + 1]) : 0; }
    u32 w(size_t o) const { return o + 4 <= n ? u32(d[o]) << 24 | u32(d[o + 1]) << 16 | u32(d[o + 2]) << 8 | d[o + 3] : 0; }
    float f(size_t o) const {
        const u32 v = w(o);
        float r;
        std::memcpy(&r, &v, 4);
        return r;
    }
    std::string str(size_t o, size_t max) const {
        std::string s;
        for (size_t i = 0; i < max && o + i < n && d[o + i]; i++) s += char(d[o + i]);
        return s;
    }
};

std::string hex(const u8* p, size_t n) {
    static const char* k = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) s += k[p[i] >> 4], s += k[p[i] & 15];
    return s;
}

bool writeFile(const fs::path& out, const std::vector<u8>& bytes, std::string& why) {
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    const fs::path tmp = out.parent_path() / (out.filename().native() + fs::path(".tmp").native());
    {
        std::ofstream f(tmp, std::ios::binary);
        f.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        if (!f) return why = "could not write " + utf8Of(tmp), false;
    }
    fs::rename(tmp, out, ec);
    if (ec) return why = "could not write " + utf8Of(out), false;
    return true;
}

// ---- the disc: files, data.dir / lvlPack .dir listings, zlib resources ----

bool readPart(const std::string& file, u64 off, u64 len, std::vector<u8>& out, std::string& why) {
    if (len > 0x10000000) return why = file + ": part too big", false;
    out.resize(size_t(len));
    return len == 0 || gamepaths::rsReadPart(file, off, u32(len), out.data(), why);
}

// one zlib stream at d: its bytes and its compressed length; false when it is not one
bool inflateAt(const u8* d, size_t n, std::vector<u8>& out, size_t& used) {
    z_stream z{};
    if (inflateInit(&z) != Z_OK) return false;
    out.clear();
    z.next_in = const_cast<u8*>(d);
    z.avail_in = uInt(std::min<size_t>(n, 0x40000000));
    u8 buf[1 << 16];
    int r = Z_OK;
    while (r != Z_STREAM_END) {
        z.next_out = buf, z.avail_out = sizeof buf;
        r = inflate(&z, Z_NO_FLUSH);
        if (r != Z_OK && r != Z_STREAM_END) break;
        out.insert(out.end(), buf, buf + (sizeof buf - z.avail_out));
        if (out.size() > 0x8000000 || (r == Z_OK && z.avail_in == 0 && z.avail_out != 0)) {
            r = Z_DATA_ERROR;
            break;
        }
    }
    used = size_t(z.total_in);
    inflateEnd(&z);
    return r == Z_STREAM_END;
}

// every zlib stream in d of at least 32 bytes (rs_formats.zlib_streams): f(offset in d, compressed length, bytes)
void eachStream(const std::vector<u8>& d, const std::function<void(size_t, size_t, std::vector<u8>&)>& f) {
    std::vector<u8> out;
    for (size_t p = 0; p + 2 <= d.size();) {
        const u8 b = d[p + 1];
        size_t used = 0;
        if (d[p] == 0x78 && (b == 0x01 || b == 0x5E || b == 0x9C || b == 0xDA) && inflateAt(&d[p], d.size() - p, out, used) &&
            out.size() >= 32) {
            f(p, used, out);
            p += std::max<size_t>(used, 1);
        } else {
            p++;
        }
    }
}

// a resource's chunk table (header-first: its size, then 20-byte entries {name offset, offset from the header's end,
// size, 0, ?}): name -> (offset, size) in the resource
using Chunks = std::map<std::string, std::pair<size_t, size_t>>;
bool chunksOf(const std::vector<u8>& r, Chunks& out) {
    out.clear();
    const Be B{r.data(), r.size()};
    const u32 hsize = B.w(0);
    if (r.size() < 24 || hsize < 24 || hsize > r.size()) return false;
    for (size_t k = 4; k + 20 <= hsize; k += 20) {
        const u32 nm = B.w(k), off = B.w(k + 4), size = B.w(k + 8);
        if (nm == 0 || nm >= hsize || u64(hsize) + off + size > r.size() + 32 || u64(hsize) + off > r.size()) break;
        const std::string name = B.str(nm, hsize - nm);
        if (name.empty() || std::any_of(name.begin(), name.end(), [](char c) { return u8(c) < 32 || u8(c) > 126; })) break;
        out[name] = {hsize + off, std::min<size_t>(size, r.size() - (hsize + off))};
    }
    return !out.empty();
}

struct Res {  // one resource: its bytes and chunks
    std::vector<u8> bytes;
    Chunks chunks;
    Be chunk(const std::string& name) const {
        const auto it = chunks.find(name);
        return it == chunks.end() ? Be{} : Be{bytes.data() + it->second.first, it->second.second};
    }
};

struct Loc {  // a zlib stream on the disc
    std::string file;
    u64 off = 0;
    u64 len = 0;
};
bool readRes(const Loc& l, Res& r, std::string& why) {
    std::vector<u8> raw;
    if (!readPart(l.file, l.off, l.len, raw, why)) return false;
    size_t used = 0;
    if (!inflateAt(raw.data(), raw.size(), r.bytes, used) || !chunksOf(r.bytes, r.chunks))
        return why = l.file + ": the resource at " + std::to_string(l.off) + " does not read", false;
    return true;
}

// a .dir listing ("name offset length attrib depth" lines; attrib 128 = a folder): its files
struct DirEntry {
    std::string name;
    u64 off = 0, len = 0;
};
bool readDir(const std::string& dirFile, std::vector<DirEntry>& out, std::string& why) {
    std::vector<u8> t;
    if (!gamepaths::rsRead(dirFile, t, why)) return false;
    std::istringstream in(std::string(t.begin(), t.end()));
    std::string line;
    std::getline(in, line);  // (the column names)
    while (std::getline(in, line)) {
        std::istringstream l(line);
        DirEntry e;
        int attrib = 0;
        if (l >> e.name >> e.off >> e.len >> attrib && !(attrib & 128)) out.push_back(e);
    }
    return !out.empty() || (why = dirFile + " lists nothing", false);
}

// every resource in a part of a disc file: f(its place, the resource)
void eachRes(const std::string& file, u64 off, u64 len, const std::function<void(const Loc&, Res&)>& f) {
    std::vector<u8> raw;
    std::string why;
    if (!readPart(file, off, len, raw, why)) return;
    Res r;
    eachStream(raw, [&](size_t p, size_t used, std::vector<u8>& bytes) {
        r.bytes.swap(bytes);
        if (chunksOf(r.bytes, r.chunks)) f(Loc{file, off + p, used}, r);
        r.bytes.swap(bytes);
    });
}

// data.dat's files that hold resources (not the audio, the gallery pictures, the Game Boy file)
bool dataDatParts(std::vector<DirEntry>& out, std::string& why) {
    std::vector<DirEntry> all;
    if (!readDir(kDataDir, all, why)) return false;
    for (const DirEntry& e : all)
        if (e.name.rfind("audio", 0) != 0 && e.name.rfind("frontendGal", 0) != 0 && e.name != "gameboy") out.push_back(e);
    return true;
}

// ---- the cache folder: stamp (disc image size + time), indexes ----

std::string stampOf() {
    const std::string disc = gamepaths::path(gamepaths::Game::RebelStrike);
    std::error_code ec;
    const fs::path p = pathOf(disc);
    std::ostringstream st;
    st << "rs_import " << kVersion << " " << fs::file_size(p, ec) << " " << fs::last_write_time(p, ec).time_since_epoch().count();
    return st.str();
}

// the cache as made from this disc (a different disc or converter: its files removed first)
void freshCache(const fs::path& dir) {
    const std::string stamp = stampOf();
    std::string old;
    {
        std::ifstream f(dir / "stamp.txt");
        std::getline(f, old);
    }
    if (old == stamp) return;
    std::error_code ec;
    for (const char* sub : {"models", "sounds"}) fs::remove_all(dir / sub, ec);
    for (const char* f : {"models.txt", "textures.txt"}) fs::remove(dir / f, ec);
    fs::create_directories(dir, ec);
    std::ofstream(dir / "stamp.txt") << stamp << "\n";
}

// an index file: lines of tab-separated fields
using Rows = std::vector<std::vector<std::string>>;
bool readRows(const fs::path& p, Rows& rows) {
    std::ifstream f(p);
    if (!f) return false;
    std::string line;
    while (std::getline(f, line)) {
        std::vector<std::string> row;
        std::istringstream l(line);
        std::string v;
        while (std::getline(l, v, '\t')) row.push_back(v);
        if (!row.empty()) rows.push_back(std::move(row));
    }
    return true;
}
void writeRows(const fs::path& p, const Rows& rows) {
    std::ostringstream o;
    for (const auto& row : rows) {
        for (size_t i = 0; i < row.size(); i++) o << (i ? "\t" : "") << row[i];
        o << "\n";
    }
    const std::string s = o.str();
    std::string why;
    writeFile(p, std::vector<u8>(s.begin(), s.end()), why);
}

// model name -> its resource: data.dat (its files) and bData.pool, first one wins (models.txt)
bool modelIndex(const fs::path& dir, std::map<std::string, Loc>& out, std::string& why) {
    Rows rows;
    if (!readRows(dir / "models.txt", rows)) {
        std::vector<DirEntry> parts;
        if (!dataDatParts(parts, why)) return false;
        std::map<std::string, Loc> found;
        auto add = [&](const Loc& l, Res& r) {
            for (const auto& [n, at] : r.chunks)
                if (n.size() > 3 && n.compare(n.size() - 3, 3, "_ge") == 0) found.emplace(n.substr(0, n.size() - 3), l);
        };
        for (const DirEntry& e : parts) eachRes(kDataDat, e.off, e.len, add);
        u64 size = 0;
        if (gamepaths::rsFileSize(kBData, size)) eachRes(kBData, 0, size, add);
        if (found.empty()) return why = "no models found on the disc", false;
        for (const auto& [n, l] : found) rows.push_back({n, l.file, std::to_string(l.off), std::to_string(l.len)});
        writeRows(dir / "models.txt", rows);
    }
    try {
        for (const auto& r : rows)
            if (r.size() == 4) out[r[0]] = Loc{r[1], std::stoull(r[2]), std::stoull(r[3])};
    } catch (const std::exception&) {  // (a damaged index: made again next time)
        std::error_code ec;
        fs::remove(dir / "models.txt", ec);
        return why = "the model index was damaged (removed)", false;
    }
    return !out.empty() || (why = "the model index is empty", false);
}

// ---- textures: SMMJ _tpi / _tpd pairs, gTexPool.cData for the top mips ----

u32 texSize(u32 w, u32 h, u32 fmt) {
    u32 bw = 4, bh = 4, bpp = 16;
    switch (fmt) {
    case 0: case 8: case 14: bw = 8, bh = 8, bpp = 4; break;
    case 1: case 2: case 9: bw = 8, bh = 4, bpp = 8; break;
    case 6: bpp = 32; break;
    default: break;
    }
    return ((w + bw - 1) / bw * bw) * ((h + bh - 1) / bh * bh) * bpp / 8;
}

struct TexRef {  // a material's texture (ABME slot 0)
    u32 w = 0, h = 0, mips = 0, fmt = 0;
    std::string hash;
};
struct TexHit {  // a texture's data in a _tpd: at A * 32, B >> 24 = the top levels left out; nextA: the next entry's
    Loc loc;     // (empty file: the model's own resource)
    std::string tpd;
    u32 A = 0, B = 0, nextA = 0xFFFFFFFFu;
};
void tpiEntries(const Loc& loc, const Res& r, const std::function<void(const std::string&, const TexHit&)>& f) {
    for (const auto& [n, at] : r.chunks) {
        if (n.size() < 5 || n.compare(n.size() - 4, 4, "_tpi") != 0) continue;
        const Be t = r.chunk(n);
        if (t.n < 8 || std::memcmp(t.d, "SMMJ", 4) != 0) continue;
        const u32 count = std::min<u32>(t.w(4), u32((t.n - 8) / 28));
        std::vector<u32> as;
        for (u32 i = 0; i < count; i++) as.push_back(t.w(8 + 28 * i + 20));
        std::vector<u32> sorted = as;
        std::sort(sorted.begin(), sorted.end());
        sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
        for (u32 i = 0; i < count; i++) {
            TexHit hit{loc, n.substr(0, n.size() - 4) + "_tpd", as[i], t.w(8 + 28 * i + 24)};
            const auto nx = std::upper_bound(sorted.begin(), sorted.end(), as[i]);
            if (nx != sorted.end()) hit.nextA = *nx;
            f(hex(t.d + 8 + 28 * i, 20), hit);
        }
    }
}

struct TexPool {  // gTexPool.cData: 'ctp0', N, N x {key, off, csizeA, csizeB}, N x {outA, outB, hash[20]}
    bool loaded = false;
    struct E {
        u32 off, ca, cb, oa, ob;
    };
    std::vector<E> entries;
    std::unordered_map<std::string, size_t> byHash;
    void load() {
        if (loaded) return;
        loaded = true;
        std::vector<u8> head;
        std::string why;
        if (!readPart(kTexPool, 0, 8, head, why) || std::memcmp(head.data(), "ctp0", 4) != 0) return;
        const u32 n = Be{head.data(), 8}.w(4);
        std::vector<u8> tab;
        if (n > 200000 || !readPart(kTexPool, 8, u64(n) * 44, tab, why)) return;
        const Be t{tab.data(), tab.size()};
        for (u32 i = 0; i < n; i++) {
            const size_t r = size_t(n) * 16 + size_t(i) * 28;
            entries.push_back({t.w(16 * i + 4), t.w(16 * i + 8), t.w(16 * i + 12), t.w(r), t.w(r + 4)});
            byHash.emplace(hex(tab.data() + r + 8, 20), i);
        }
    }
};

// the pool's LZ streams (decoder 0x7F3E9FFC in the game): u32 header (low byte 0 short / 1 long form), then ops
bool lzDecode(const u8* d, size_t n, size_t outSize, std::vector<u8>& out) {
    if (n == outSize) return out.assign(d, d + n), true;  // (stored)
    if (n < 4 || d[3] > 1) return false;
    const bool longForm = d[3] == 1;
    out.clear();
    out.reserve(outSize);
    for (size_t i = 4; i < n;) {
        const u8 c = d[i];
        if (c < 0x80) {
            if (i + 2 + c > n) return false;
            out.insert(out.end(), d + i + 1, d + i + 2 + c);
            i += size_t(c) + 2;
            continue;
        }
        size_t len, dist;
        if (longForm) {
            if (i + 3 > n) return false;
            len = (c & 0x7F) + 4, dist = (size_t(d[i + 1]) << 8 | d[i + 2]) + 1, i += 3;
        } else {
            if (i + 2 > n) return false;
            len = ((c >> 3) & 15) + 3, dist = (size_t(c & 7) << 8 | d[i + 1]) + 1, i += 2;
        }
        if (dist > out.size()) return false;
        for (size_t k = 0, s = out.size() - dist; k < len; k++) out.push_back(out[s + k]);
    }
    return out.size() == outSize;
}

class Textures {
public:
    Textures(const fs::path& dir, const Res& ownRes) : dir_(dir), ownRes_(ownRes) {
        tpiEntries(Loc{}, ownRes, [&](const std::string& h, const TexHit& t) { ownHits_[h].push_back(t); });
    }
    // RGBA rows of the texture (full size when gTexPool.cData has its top levels), or false
    bool fetch(const TexRef& t, std::vector<u8>& rgba, u32& w, u32& h) {
        if (const auto it = ownHits_.find(t.hash); it != ownHits_.end() && pick(t, it->second, rgba, w, h)) return true;
        loadGlobal();
        const auto it = global_.find(t.hash);
        return it != global_.end() && pick(t, it->second, rgba, w, h);
    }

private:
    fs::path dir_;
    const Res& ownRes_;
    std::map<std::string, std::vector<TexHit>> ownHits_, global_;
    bool globalLoaded_ = false;
    std::map<std::string, std::shared_ptr<Res>> resCache_;  // other resources read for their _tpd (file@offset)
    TexPool pool_;

    // every SMMJ _tpi in data.dat and the level packs (textures.txt; built the first time a model needs it)
    void loadGlobal() {
        if (globalLoaded_) return;
        globalLoaded_ = true;
        Rows rows;
        if (!readRows(dir_ / "textures.txt", rows)) {
            std::vector<std::pair<std::string, DirEntry>> parts;
            std::string why;
            std::vector<DirEntry> dd;
            if (dataDatParts(dd, why))
                for (const DirEntry& e : dd) parts.push_back({kDataDat, e});
            for (int k = 0; k < 100; k++) {
                char b[64];
                std::snprintf(b, sizeof b, "Rogue3/lvlPack%02d", k);
                std::vector<DirEntry> le;
                u64 size = 0;
                if (!gamepaths::rsFileSize(std::string(b) + ".dat", size)) continue;
                if (readDir(std::string(b) + ".dir", le, why))
                    for (const DirEntry& e : le) parts.push_back({std::string(b) + ".dat", e});
            }
            for (const auto& [file, e] : parts)
                eachRes(file, e.off, e.len, [&](const Loc& l, Res& r) {
                    tpiEntries(l, r, [&](const std::string& hh, const TexHit& t) {
                        rows.push_back({hh, l.file, std::to_string(l.off), std::to_string(l.len), t.tpd, std::to_string(t.A),
                                        std::to_string(t.B), std::to_string(t.nextA)});
                    });
                });
            writeRows(dir_ / "textures.txt", rows);
        }
        try {
            for (const auto& r : rows)
                if (r.size() == 8)
                    global_[r[0]].push_back(TexHit{Loc{r[1], std::stoull(r[2]), std::stoull(r[3])}, r[4], u32(std::stoul(r[5])),
                                                   u32(std::stoul(r[6])), u32(std::stoul(r[7]))});
        } catch (const std::exception&) {  // (a damaged index: made again next time)
            global_.clear();
            std::error_code ec;
            fs::remove(dir_ / "textures.txt", ec);
        }
    }
    Be tpdOf(const TexHit& t) {
        if (t.loc.file.empty()) return ownRes_.chunk(t.tpd);
        const std::string key = t.loc.file + "@" + std::to_string(t.loc.off);
        auto& r = resCache_[key];
        if (!r) {
            r = std::make_shared<Res>();
            std::string why;
            if (!readRes(t.loc, *r, why)) r->chunks.clear();
        }
        return r->chunk(t.tpd);
    }
    // the dropped top level from gTexPool.cData (pool A = level 0 when 2 levels are dropped, B = level drop - 1)
    bool fromPool(const TexRef& t, u32 drop, std::vector<u8>& out) {
        if (drop != 1 && drop != 2) return false;
        pool_.load();
        const auto it = pool_.byHash.find(t.hash);
        if (it == pool_.byHash.end()) return false;
        const TexPool::E& e = pool_.entries[it->second];
        std::vector<u32> lv, have;
        for (u32 l = 0; l < drop; l++) lv.push_back(texSize(std::max(t.w >> l, 1u), std::max(t.h >> l, 1u), t.fmt));
        for (u32 x : {e.oa, e.ob})
            if (x) have.push_back(x);
        if (lv != have) return false;
        const u64 bo = (u64(e.ca) + 31) & ~u64(31);
        std::vector<u8> raw;
        std::string why;
        if (!readPart(kTexPool, e.off, bo + e.cb, raw, why)) return false;
        if (drop == 2) return e.ca && lzDecode(raw.data(), e.ca, e.oa, out);
        return lzDecode(raw.data() + bo, e.cb, e.ob, out);
    }
    bool pick(const TexRef& t, const std::vector<TexHit>& hits, std::vector<u8>& rgba, u32& w, u32& h) {
        const TexHit* best = nullptr;
        std::pair<bool, int> bestKey{false, 0};
        Be bestTpd;
        for (const TexHit& c : hits) {
            const u32 drop = (c.B >> 24) & 0xFF, cw = t.w >> drop, ch = t.h >> drop;
            if (cw < 1 || ch < 1) continue;
            const Be tpd = tpdOf(c);
            if (u64(c.A) * 32 + texSize(cw, ch, t.fmt) > tpd.n) continue;
            u64 total = 0;
            for (u32 l = drop; l < std::max(t.mips, drop + 1); l++) total += texSize(std::max(t.w >> l, 1u), std::max(t.h >> l, 1u), t.fmt);
            const bool verified = c.nextA != 0xFFFFFFFFu ? (u64(c.nextA - c.A) * 32 == total || u64(c.nextA - c.A) * 32 == (total + 31) / 32 * 32)
                                                         : u64(c.A) * 32 + total <= tpd.n;
            const std::pair<bool, int> key{verified, -int(drop)};
            if (!best || key > bestKey) best = &c, bestKey = key, bestTpd = tpd;
        }
        if (!best) return false;
        u32 drop = (best->B >> 24) & 0xFF;
        w = t.w >> drop, h = t.h >> drop;
        std::vector<u8> top;
        const u8* data = bestTpd.d + size_t(best->A) * 32;
        if (drop && fromPool(t, drop, top) && top.size() >= texSize(t.w, t.h, t.fmt)) w = t.w, h = t.h, data = top.data();
        return gfx::texdump::decodeRgba(t.fmt, w, h, data, 0, nullptr, 0, rgba);
    }
};

// ---- models: _ge render lists and packets, _su nodes, _si materials ----

using Mat4 = std::array<double, 16>;  // row-major
Mat4 mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            for (int k = 0; k < 4; k++) r[i * 4 + j] += a[i * 4 + k] * b[k * 4 + j];
    return r;
}
Mat4 trs(const double t[3], const double q[4], const double s[3]) {
    double x = q ? q[0] : 0, y = q ? q[1] : 0, z = q ? q[2] : 0, w = q ? q[3] : 1;
    double n = std::sqrt(x * x + y * y + z * z + w * w);
    if (!(n > 0)) n = 1;
    x /= n, y /= n, z /= n, w /= n;
    const double r[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
                            {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
                            {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
    Mat4 m{};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) m[i * 4 + j] = r[i][j] * (s ? s[j] : 1);
        m[i * 4 + 3] = t ? t[i] : 0;
    }
    m[15] = 1;
    return m;
}
Mat4 euler(const double e[3]) {  // XYZ (radians), X applied first
    const double cx = std::cos(e[0]), sx = std::sin(e[0]), cy = std::cos(e[1]), sy = std::sin(e[1]), cz = std::cos(e[2]), sz = std::sin(e[2]);
    const Mat4 rx{1, 0, 0, 0, 0, cx, -sx, 0, 0, sx, cx, 0, 0, 0, 0, 1};
    const Mat4 ry{cy, 0, sy, 0, 0, 1, 0, 0, -sy, 0, cy, 0, 0, 0, 0, 1};
    const Mat4 rz{cz, -sz, 0, 0, sz, cz, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    return mul(rz, mul(ry, rx));
}

// _su: model-space matrices of the nodes whose packets are stored in their joint's space; empty when the model has no
// joints (rs_formats.node_matrices: node table +0x00 / count +0x1C, locators +0x2C / +0x30 (0x6C bytes), joints
// +0x34 / +0x38 (0x54 bytes))
std::map<u32, Mat4> nodeMatrices(const Be& su) {
    std::map<u32, Mat4> world;
    if (su.n < 0x40) return world;
    const u32 tab = su.w(0), count = su.w(0x1C), nloc = su.w(0x2C), locOff = su.w(0x30), nj = su.w(0x34), jOff = su.w(0x38);
    if (!nj || !count || u64(tab) + 4ull * count > su.n || u64(jOff) + u64(nj) * 0x54 > su.n) return world;
    std::map<u32, std::pair<u32, u32>> nodes;  // node (from 1) -> (parent, record)
    std::vector<u32> cur;
    for (size_t o = tab; nodes.size() < count && o + 2 <= su.n; o += 2) {
        const u32 v = su.h(o);
        if (v == 0xFFFF) break;
        cur.push_back(v);
        if (!(v & 0x8000)) {
            nodes[u32(nodes.size()) + 1] = {cur[0] & 0x7FFF, v};
            cur.clear();
        }
    }
    std::map<u32, std::optional<Mat4>> memo;
    const std::function<std::optional<Mat4>(u32, int)> get = [&](u32 n, int depth) -> std::optional<Mat4> {
        if (const auto it = memo.find(n); it != memo.end()) return it->second;
        const auto it = nodes.find(n);
        if (it == nodes.end() || depth > 64) return std::nullopt;
        const auto [par, r] = it->second;
        const std::optional<Mat4> pm = par ? get(par, depth + 1) : std::nullopt;
        std::optional<Mat4> m;
        auto F = [&](size_t base, int i) { return double(su.f(base + size_t(i) * 4)); };
        if ((r & 0x4000) && (r & 0xFFF) < nj) {
            const size_t b = jOff + size_t(r & 0xFFF) * 0x54;
            double w[20];
            for (int i = 0; i < 20; i++) w[i] = F(b, i);
            const Mat4 local = mul(trs(w + 17, w + 10, w + 14), mul(trs(nullptr, w + 3, nullptr), mul(euler(w + 7), trs(nullptr, nullptr, w))));
            m = pm ? mul(*pm, local) : local;
        } else if ((r & 0xFFF) < nloc) {
            // Maya-style: T * rotatePivotTranslate * rotatePivot * R * rotatePivot^-1 * scalePivotTranslate * scalePivot * S * scalePivot^-1
            const size_t b = locOff + size_t(r & 0xFFF) * 0x6C;
            double w[25];
            for (int i = 0; i < 25; i++) w[i] = F(b, i);
            const double rp[3] = {-w[9], -w[10], -w[11]}, sp[3] = {-w[0], -w[1], -w[2]};
            Mat4 local = trs(w + 22, nullptr, nullptr);
            for (const Mat4& step : {trs(w + 19, nullptr, nullptr), trs(w + 9, nullptr, nullptr), trs(nullptr, w + 12, nullptr), euler(w + 16),
                                     trs(rp, nullptr, nullptr), trs(w + 6, nullptr, nullptr), trs(w, nullptr, nullptr), trs(nullptr, nullptr, w + 3),
                                     trs(sp, nullptr, nullptr)})
                local = mul(local, step);
            m = pm ? mul(*pm, local) : local;
        } else {
            m = pm;
        }
        memo[n] = m;
        return m;
    };
    for (const auto& [n, v] : nodes)
        if (const auto m = get(n, 0)) world[n] = *m;
    return world;
}

struct Attr {
    char kind;  // 'p' position, 'u' uv, other: skipped
    int size;   // index bytes
};
// a packet's vertex layout (Rogue Leader's, flags without 0x48000000; 0x40000000 adds an 8-bit index before the uv)
std::vector<Attr> layoutOf(u32 flags) {
    const u32 f = flags & ~0x48000000u;
    std::vector<Attr> L{{'p', (f & 0x10000) ? 2 : 1}};
    const int ns = (f & 0x20000) ? 2 : 1;
    for (int i = 0; i < ((f & 0x10000000) ? 3 : 1); i++) L.push_back({'n', ns});
    if (flags & 0x40000000) L.push_back({'c', 1});
    if (f & 0x80000000u) L.push_back({'u', (f & 0x80000) ? 2 : 1});
    return L;
}

struct Vtx {
    u32 pos;
    int uv;  // -1: none
};
// the display list's triangles (false: it does not parse with this layout, or an index past npos)
bool trianglesOf(const Be& dl, const std::vector<Attr>& L, u32 npos, std::vector<std::array<Vtx, 3>>& tris) {
    size_t stride = 0;
    for (const Attr& a : L) stride += size_t(a.size);
    for (size_t p = 0; p < dl.n;) {
        const u8 c = dl.d[p];
        if (c == 0) {
            p++;
            continue;
        }
        const u8 prim = c & 0xF8;
        if ((prim != 0x80 && prim != 0x90 && prim != 0x98 && prim != 0xA0 && prim != 0xA8 && prim != 0xB0 && prim != 0xB8) || p + 3 > dl.n)
            return false;
        const size_t n = dl.h(p + 1);
        p += 3;
        if (n == 0 || p + n * stride > dl.n) return false;
        std::vector<Vtx> vs(n);
        for (size_t i = 0; i < n; i++) {
            size_t q = p + i * stride;
            Vtx v{0, -1};
            for (const Attr& a : L) {
                const u32 x = a.size == 1 ? dl.d[q] : dl.h(q);
                if (a.kind == 'p') v.pos = x;
                else if (a.kind == 'u') v.uv = int(x);
                q += size_t(a.size);
            }
            if (v.pos >= std::max(npos, 1u)) return false;
            vs[i] = v;
        }
        p += n * stride;
        if (prim == 0x90)
            for (size_t i = 0; i + 2 < n; i += 3) tris.push_back({vs[i], vs[i + 1], vs[i + 2]});
        else if (prim == 0x98)
            for (size_t i = 0; i + 2 < n; i++) tris.push_back(i % 2 == 0 ? std::array<Vtx, 3>{vs[i], vs[i + 1], vs[i + 2]} : std::array<Vtx, 3>{vs[i + 1], vs[i], vs[i + 2]});
        else if (prim == 0xA0)
            for (size_t i = 1; i + 1 < n; i++) tris.push_back({vs[0], vs[i], vs[i + 1]});
        else if (prim == 0x80)
            for (size_t i = 0; i + 3 < n; i += 4) tris.push_back({vs[i], vs[i + 1], vs[i + 2]}), tris.push_back({vs[i], vs[i + 2], vs[i + 3]});
    }
    return true;
}

// the packet's positions: floats, or s16 fixed point with 0-14 fraction bits, whichever fits its bounds best
bool positionsOf(const Be& ge, u32 at, u32 npos, const double center[3], double radius, std::vector<std::array<double, 3>>& out) {
    double bestScore = 1e30;
    std::vector<std::array<double, 3>> pts;
    auto consider = [&]() {
        if (pts.empty()) return;
        double mn[3] = {1e30, 1e30, 1e30}, mx[3] = {-1e30, -1e30, -1e30};
        for (const auto& p : pts)
            for (int i = 0; i < 3; i++) {
                if (!(std::fabs(p[i]) <= 1e6)) return;
                mn[i] = std::min(mn[i], p[i]), mx[i] = std::max(mx[i], p[i]);
            }
        double ext = std::max({mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]});
        if (!(ext > 0)) ext = 1e-6;
        double score = 0;
        for (int i = 0; i < 3; i++) score += std::fabs((mn[i] + mx[i]) / 2 - center[i]);
        score /= ext;
        if (radius > 0) score += std::fabs(ext / 2 - radius) / std::max(radius, ext) * 0.5;
        if (score < bestScore) bestScore = score, out = pts;
    };
    if (u64(at) + u64(npos) * 12 <= ge.n) {
        pts.clear();
        for (u32 i = 0; i < npos; i++) pts.push_back({ge.f(at + i * 12), ge.f(at + i * 12 + 4), ge.f(at + i * 12 + 8)});
        consider();
    }
    if (u64(at) + u64(npos) * 6 <= ge.n)
        for (int frac = 0; frac < 15; frac++) {
            const double s = 1.0 / double(1 << frac);
            pts.clear();
            for (u32 i = 0; i < npos; i++)
                pts.push_back({s16(ge.h(at + i * 6)) * s, s16(ge.h(at + i * 6 + 2)) * s, s16(ge.h(at + i * 6 + 4)) * s});
            consider();
        }
    return bestScore <= 0.5;
}

struct Corner {
    float p[3], uv[2];
};
// (pass, material) -> triangles (corners), the most detailed LOD only (rs_formats.decode_model)
std::map<std::pair<int, int>, std::vector<Corner>> decodeModel(const Be& ge, const std::map<u32, Mat4>& nodes) {
    struct Entry {
        int pass, mat;
        u32 pk, node;
    };
    std::vector<Entry> rl;
    for (int pass = 0; pass < 2; pass++) {
        const u32 root = ge.w(4 + 4 * size_t(pass));
        if (!root || u64(root) + 8 > ge.n) continue;
        std::set<u32> seen;
        for (u32 g = ge.w(root + 4); g && !seen.count(g) && u64(g) + 12 <= ge.n; g = ge.w(g)) {
            seen.insert(g);
            std::set<u32> seen2;
            for (u32 e = ge.w(g + 8); e && !seen2.count(e) && u64(e) + 12 <= ge.n; e = ge.w(e)) {
                seen2.insert(e);
                const u32 pk = ge.w(e + 4);
                if (u64(pk) + 64 <= ge.n) rl.push_back({pass, int(ge.h(g + 4)), pk, ge.h(e + 10)});
            }
        }
    }
    u32 keep = 0xFFFFFFFFu;
    for (const Entry& e : rl) keep = std::min(keep, ge.w(e.pk + 4) & 0xFFFF);
    std::map<std::pair<int, int>, std::vector<Corner>> prims;
    for (const Entry& e : rl) {
        u32 w[16];
        for (int i = 0; i < 16; i++) w[i] = ge.w(e.pk + 4 * size_t(i));
        if ((w[1] & 0xFFFF) != keep) continue;
        const u32 flags = w[1], npos = w[2] & 0xFFFF, nuv = w[3] & 0xFFFF, pos = w[6], uvAt = w[9], bnd = w[10], dl = w[11], dls = w[12];
        if (!(dl > 0 && dl < ge.n && u64(dl) + dls <= ge.n)) continue;
        std::vector<std::array<Vtx, 3>> tris;
        if (!trianglesOf(Be{ge.d + dl, dls}, layoutOf(flags), npos, tris)) continue;
        double center[3];
        for (int i = 0; i < 3; i++) {
            float f;
            std::memcpy(&f, &w[13 + i], 4);
            center[i] = f;
        }
        const double radius = u64(bnd) + 0x10 <= ge.n ? double(ge.f(bnd + 0x0C)) : 0.0;
        std::vector<std::array<double, 3>> pts;
        if (!positionsOf(ge, pos, npos, center, std::isfinite(radius) ? radius : 0.0, pts)) continue;
        if (const auto m = nodes.find(e.node); m != nodes.end()) {
            const Mat4& M = m->second;
            for (auto& p : pts) {
                const double x = p[0], y = p[1], z = p[2];
                for (int i = 0; i < 3; i++) p[i] = M[i * 4] * x + M[i * 4 + 1] * y + M[i * 4 + 2] * z + M[i * 4 + 3];
            }
        }
        std::vector<std::array<float, 2>> uvs;
        for (u32 i = 0; uvAt && i < nuv && u64(uvAt) + 4ull * i + 4 <= ge.n; i++)
            uvs.push_back({s16(ge.h(uvAt + 4 * i)) / 2048.f, s16(ge.h(uvAt + 4 * i + 2)) / 2048.f});
        std::vector<Corner>& out = prims[{e.pass, e.mat}];
        for (const auto& t : tris) {
            bool ok = true;
            Corner cs[3];
            for (int k = 0; k < 3 && ok; k++) {
                if (t[k].pos >= pts.size()) ok = false;
                else {
                    for (int i = 0; i < 3; i++) cs[k].p[i] = float(pts[t[k].pos][size_t(i)]);
                    const bool hasUv = t[k].uv >= 0 && size_t(t[k].uv) < uvs.size();
                    cs[k].uv[0] = hasUv ? uvs[size_t(t[k].uv)][0] : 0.f;
                    cs[k].uv[1] = hasUv ? uvs[size_t(t[k].uv)][1] : 0.f;
                }
            }
            if (ok) out.insert(out.end(), cs, cs + 3);
        }
    }
    for (auto it = prims.begin(); it != prims.end();) it = it->second.empty() ? prims.erase(it) : std::next(it);
    return prims;
}

struct Material {
    std::string name;
    u8 colour[4] = {204, 204, 204, 255};
    bool hasTex = false;
    TexRef tex;
};
std::vector<Material> materialsOf(const Be& si) {  // ABME: 288-byte materials
    std::vector<Material> mats;
    if (si.n < 8 || std::memcmp(si.d, "ABME", 4) != 0) return mats;
    for (u32 i = 0, n = si.w(4); i < n && 8 + size_t(i + 1) * 288 <= si.n; i++) {
        const size_t m = 8 + size_t(i) * 288;
        Material mt;
        mt.name = si.str(m, 16);
        for (int c = 0; c < 4; c++) mt.colour[c] = si.b(m + 0x20 + size_t(c));
        mt.tex = {si.h(m + 0x34), si.h(m + 0x36), si.b(m + 0x38), si.b(m + 0x39), hex(si.d + m + 0x68, 20)};
        mt.hasTex = si.b(m + 0x30) && mt.tex.w && mt.tex.h;
        mats.push_back(mt);
    }
    return mats;
}

void pngWrite(png_structp png, png_bytep data, size_t n) {
    auto* v = static_cast<std::vector<u8>*>(png_get_io_ptr(png));
    v->insert(v->end(), data, data + n);
}
void pngFlush(png_structp) {}
bool encodePng(const std::vector<u8>& rgba, u32 w, u32 h, std::vector<u8>& out) {
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) return false;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_write_struct(&png, nullptr);
        return false;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        return false;
    }
    png_set_write_fn(png, &out, pngWrite, pngFlush);
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGB_ALPHA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (u32 y = 0; y < h; y++) png_write_row(png, const_cast<png_bytep>(rgba.data() + size_t(y) * w * 4));
    png_write_end(png, nullptr);
    png_destroy_write_struct(&png, &info);
    return true;
}

// ---- effect textures: a plain texture chunk in data.dat ("explo", "glwBlue", "shockwave"; Rebel Strike loads them by
// name, FXTextures_Load? 7F56A514): u16 w, u16 h, u16 kind (0x0C CMPR, 0x0B RGBA8), u16 ?, u16 frames, u16 mips, the
// texels from +0x20, one frame after another (each with its mips) ----

struct Rgba {
    std::vector<u8> px;
    u32 w = 0, h = 0;
};
// the texture chunk named (staticGame/us first)
bool textureChunk(const std::string& name, std::vector<u8>& chunk, std::string& why) {
    std::vector<DirEntry> parts;
    if (!dataDatParts(parts, why)) return false;
    std::stable_partition(parts.begin(), parts.end(), [](const DirEntry& e) { return e.name == "staticGame/us"; });
    chunk.clear();
    for (const DirEntry& e : parts) {
        eachRes(kDataDat, e.off, e.len, [&](const Loc&, Res& r) {
            if (const Be c = r.chunk(name); chunk.empty() && c.n >= 0x20) chunk.assign(c.d, c.d + c.n);
        });
        if (!chunk.empty()) break;
    }
    if (chunk.empty()) return why = "no texture \"" + name + "\" on the Rebel Strike disc", false;
    return true;
}
bool packTexture(const std::string& name, u32 frame, Rgba& out, std::string& why) {
    std::vector<u8> chunk;
    if (!textureChunk(name, chunk, why)) return false;
    const Be B{chunk.data(), chunk.size()};
    const u32 w = B.h(0), h = B.h(2), kind = B.h(4), frames = std::max<u32>(1, B.h(8)), mips = std::max<u32>(1, B.h(10));
    // (RS kinds: 0x0C CMPR, 0x0B RGBA8, 0-5 the GX formats I4, I8, IA4, IA8, RGB565, RGB5A3: the HUD arrows are IA4)
    const u32 fmt = kind == 0x0C ? 14 : kind == 0x0B ? 6 : kind <= 5 ? kind : 0xFF;
    if (fmt == 0xFF || !w || !h || w > 1024 || h > 1024) return why = name + ": not a texture this reads (kind " + std::to_string(kind) + ")", false;
    if (frame >= frames) return why = name + " has " + std::to_string(frames) + " frame(s)", false;
    u64 step = 0;
    for (u32 l = 0; l < mips; l++) step += texSize(std::max(w >> l, 1u), std::max(h >> l, 1u), fmt);
    const u64 at = 0x20 + step * frame;
    if (at + texSize(w, h, fmt) > chunk.size()) return why = name + ": frame " + std::to_string(frame) + " is cut short", false;
    out.w = w, out.h = h;
    return gfx::texdump::decodeRgba(fmt, w, h, chunk.data() + at, 0, nullptr, 0, out.px) || (why = name + ": does not decode", false);
}

// glb bytes from its JSON and binary buffer
void glbOf(const json& j, std::vector<u8> bin, std::vector<u8>& glb) { glbBytes(j.dump(), std::move(bin), glb); }

// a flat square, -1 .. 1 on X and Y facing +Z, with one texture (the glows: Rebel Strike draws them as camera-facing
// quads, PDLGlowManager::DrawParticle 7F565914)
bool quadGlb(const Rgba& tex, std::vector<u8>& glb, std::string& why) {
    std::vector<u8> png;
    if (!encodePng(tex.px, tex.w, tex.h, png)) return why = "the texture does not encode", false;
    const float pos[] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, -1, 0, 1, 1, 0, -1, 1, 0};
    const float uv[] = {0, 1, 1, 1, 1, 0, 0, 1, 1, 0, 0, 0};
    std::vector<u8> bin(reinterpret_cast<const u8*>(pos), reinterpret_cast<const u8*>(pos) + sizeof pos);
    bin.insert(bin.end(), reinterpret_cast<const u8*>(uv), reinterpret_cast<const u8*>(uv) + sizeof uv);
    const size_t pngAt = bin.size();
    bin.insert(bin.end(), png.begin(), png.end());
    const json j = {
        {"asset", {{"version", "2.0"}, {"generator", "red_two rs_import (from the player's Rebel Strike disc)"}}},
        {"scene", 0},
        {"scenes", {{{"nodes", {0}}}}},
        {"nodes", {{{"name", "quad"}, {"mesh", 0}}}},
        {"meshes", {{{"name", "quad"}, {"primitives", {{{"attributes", {{"POSITION", 0}, {"TEXCOORD_0", 1}}}, {"material", 0}, {"mode", 4}}}}}}},
        {"materials", {{{"name", "quad"}, {"doubleSided", true},
                        {"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}, {"baseColorFactor", {1.0, 1.0, 1.0, 1.0}},
                                                  {"metallicFactor", 0.0}, {"roughnessFactor", 1.0}}}}}},
        {"images", {{{"bufferView", 2}, {"mimeType", "image/png"}}}},
        {"textures", {{{"source", 0}}}},
        {"accessors", {{{"bufferView", 0}, {"componentType", 5126}, {"count", 6}, {"type", "VEC3"}, {"min", {-1, -1, 0}}, {"max", {1, 1, 0}}},
                       {{"bufferView", 1}, {"componentType", 5126}, {"count", 6}, {"type", "VEC2"}}}},
        {"bufferViews", {{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", sizeof pos}, {"target", 34962}},
                         {{"buffer", 0}, {"byteOffset", sizeof pos}, {"byteLength", sizeof uv}, {"target", 34962}},
                         {{"buffer", 0}, {"byteOffset", pngAt}, {"byteLength", png.size()}}}},
        {"buffers", {{{"byteLength", (bin.size() + 3) & ~size_t(3)}}}}};
    glbOf(j, std::move(bin), glb);
    return true;
}

// one model -> glb bytes: one primitive per (pass, material), positions and uvs per corner, PNGs embedded; swap: every
// textured material takes this texture instead (an alternate texture, as the shocksphere's)
bool modelGlb(const std::string& name, const Res& res, const fs::path& dir, std::vector<u8>& glb, std::string& why,
              const Rgba* swap = nullptr) {
    const Be ge = res.chunk(name + "_ge");
    if (!ge.n) return why = name + "_ge is not in its resource", false;
    const auto prims = decodeModel(ge, nodeMatrices(res.chunk(name + "_su")));
    if (prims.empty()) return why = name + ": no triangles decoded", false;
    const std::vector<Material> mats = materialsOf(res.chunk(name + "_si"));
    Textures texs(dir, res);
    std::vector<u8> bin;
    json bufferViews = json::array(), accessors = json::array(), materials = json::array(), images = json::array(),
         textures = json::array(), primitives = json::array();
    const auto view = [&](const void* data, size_t n, int target) {
        while (bin.size() % 4) bin.push_back(0);
        json bv = {{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", n}};
        if (target) bv["target"] = target;
        bin.insert(bin.end(), static_cast<const u8*>(data), static_cast<const u8*>(data) + n);
        bufferViews.push_back(bv);
        return int(bufferViews.size()) - 1;
    };
    std::map<std::string, int> texDone;  // hash -> glTF texture (-1: not found)
    for (const auto& [key, cs] : prims) {
        std::vector<float> pos, uv;
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (const Corner& c : cs) {
            for (int a = 0; a < 3; a++) pos.push_back(c.p[a]), lo[a] = std::min(lo[a], c.p[a]), hi[a] = std::max(hi[a], c.p[a]);
            uv.push_back(c.uv[0]), uv.push_back(c.uv[1]);
        }
        accessors.push_back({{"bufferView", view(pos.data(), pos.size() * 4, 34962)}, {"componentType", 5126}, {"count", cs.size()},
                             {"type", "VEC3"}, {"min", {lo[0], lo[1], lo[2]}}, {"max", {hi[0], hi[1], hi[2]}}});
        const int posAcc = int(accessors.size()) - 1;
        accessors.push_back({{"bufferView", view(uv.data(), uv.size() * 4, 34962)}, {"componentType", 5126}, {"count", cs.size()}, {"type", "VEC2"}});
        const int uvAcc = int(accessors.size()) - 1;
        const Material* m = key.second >= 0 && size_t(key.second) < mats.size() ? &mats[size_t(key.second)] : nullptr;
        json pbr = {{"metallicFactor", 0.0}, {"roughnessFactor", 0.85}};
        int tex = -1;
        if (m && m->hasTex && swap) {
            auto it = texDone.find("swap");
            if (it == texDone.end()) {
                std::vector<u8> png;
                int made = -1;
                if (encodePng(swap->px, swap->w, swap->h, png)) {
                    images.push_back({{"bufferView", view(png.data(), png.size(), 0)}, {"mimeType", "image/png"}, {"name", m->name}});
                    textures.push_back({{"source", int(images.size()) - 1}});
                    made = int(textures.size()) - 1;
                }
                it = texDone.emplace("swap", made).first;
            }
            tex = it->second;
        } else if (m && m->hasTex) {
            auto it = texDone.find(m->tex.hash);
            if (it == texDone.end()) {
                std::vector<u8> rgba, png;
                u32 w = 0, h = 0;
                int made = -1;
                if (texs.fetch(m->tex, rgba, w, h) && encodePng(rgba, w, h, png)) {
                    images.push_back({{"bufferView", view(png.data(), png.size(), 0)}, {"mimeType", "image/png"}, {"name", m->name}});
                    textures.push_back({{"source", int(images.size()) - 1}});
                    made = int(textures.size()) - 1;
                }
                it = texDone.emplace(m->tex.hash, made).first;
            }
            tex = it->second;
        }
        if (tex >= 0) pbr["baseColorTexture"] = {{"index", tex}}, pbr["baseColorFactor"] = {1.0, 1.0, 1.0, 1.0};
        else if (m) pbr["baseColorFactor"] = {m->colour[0] / 255.0, m->colour[1] / 255.0, m->colour[2] / 255.0, 1.0};
        else pbr["baseColorFactor"] = {0.8, 0.8, 0.8, 1.0};
        materials.push_back({{"name", m ? m->name : "mat" + std::to_string(key.second)}, {"pbrMetallicRoughness", pbr}, {"doubleSided", true}});
        primitives.push_back({{"attributes", {{"POSITION", posAcc}, {"TEXCOORD_0", uvAcc}}}, {"material", int(materials.size()) - 1}, {"mode", 4}});
    }
    while (bin.size() % 4) bin.push_back(0);
    json j = {{"asset", {{"version", "2.0"}, {"generator", "red_two rs_import (from the player's Rebel Strike disc)"}}},
              {"scene", 0},
              {"scenes", {{{"nodes", {0}}}}},
              {"nodes", {{{"name", name}, {"mesh", 0}}}},
              {"meshes", {{{"name", name}, {"primitives", primitives}}}},
              {"materials", materials},
              {"accessors", accessors},
              {"bufferViews", bufferViews},
              {"buffers", {{{"byteLength", bin.size()}}}}};
    if (!images.empty()) j["images"] = images, j["textures"] = textures;
    glbOf(j, std::move(bin), glb);
    return true;
}

// the model's resource: data.dat's staticGame/us first (the weapons, effects and HUD models), else the index
bool findModel(const std::string& name, const fs::path& dir, Loc& loc, Res& res, std::string& why) {
    std::vector<DirEntry> parts;
    if (!readDir(kDataDir, parts, why)) return false;
    for (const DirEntry& e : parts) {
        if (e.name != "staticGame/us") continue;
        bool found = false;
        eachRes(kDataDat, e.off, e.len, [&](const Loc& l, Res& r) {
            if (!found && r.chunks.count(name + "_ge")) found = true, loc = l, res = r;
        });
        if (found) return true;
    }
    std::map<std::string, Loc> index;
    if (!modelIndex(dir, index, why)) return false;
    const auto it = index.find(name);
    if (it == index.end()) return why = "no model or sound \"" + name + "\" on the Rebel Strike disc", false;
    loc = it->second;
    return readRes(loc, res, why);
}

// ---- sounds: data.dat's audio/data (header: +0x04 projects, +0x10 events, +0x18 names; MusyX proj / pool / sdir /
// samples per project, as Rogue Leader's sound_memory.cpp reads them) ----

class Audio {
public:
    bool open(std::string& why) {
        std::vector<DirEntry> all;
        if (!readDir(kDataDir, all, why)) return false;
        for (const DirEntry& e : all)
            if (e.name == "audio/data") base_ = e.off, size_ = e.len;
        if (!size_) return why = "no audio/data in data.dir", false;
        std::vector<u8> w0;
        if (!readPart(kDataDat, base_, 4, w0, why)) return false;
        const u32 hsize = Be{w0.data(), 4}.w(0);
        if (hsize < 0x20 || hsize > 0x400000 || hsize > size_) return why = "audio/data has no header", false;
        if (!readPart(kDataDat, base_, hsize, head_, why)) return false;
        const Be H = hb();
        const u32 ev = H.w(0x10), np = H.w(0x04);
        names_ = H.w(0x18);
        for (u32 i = 0, n = H.w(ev); i < n && i < 100000; i++) events_[H.str(names_ + H.w(ev + 4 + 12 * i + 4), 128)] = H.w(ev + 4 + 12 * i + 8);
        for (u32 k = 0, n = H.w(np); k < n && k < 4096; k++) projects_.push_back(H.w(np + 4 + 4 * k));
        if (events_.empty() || projects_.empty()) return why = "audio/data lists no sounds", false;
        return true;
    }
    std::vector<std::string> names() const {
        std::vector<std::string> v;
        for (const auto& [n, d] : events_) v.push_back(n);
        return v;
    }
    bool has(const std::string& name) const { return events_.count(name) != 0; }

    // the event's first layer's sfx, as 16-bit stereo at 32 kHz (a MusyX layer mixes its macros, panned)
    bool render(const std::string& name, std::vector<s16>& out, std::string& why) {
        const Be H = hb();
        const u32 d = events_.at(name);
        const u32 sfxId = H.w(d + 8) >> 16;  // (24-byte layers {?, its bank list, sfx << 16 | ?, volume?, range, ?})
        u32 k = 0, e = 0;
        if (!findSfx(sfxId, k, e)) return why = name + ": its sfx " + std::to_string(sfxId) + " is in no project", false;
        const Be P = proj(k);
        const u32 define = P.h(e + 2), key = P.b(e + 8);
        // the volume RS plays it at: the event layer's low byte (player_awing_missile_ext 90, _int 95,
        // targeting_computer_lockon 50, generic_xplo_small 113, sonic mine xplo 127 / release 80) x the sfx entry's
        // default volume (+6, 127 in all of those), both of 127; taken as linear gains (MusyX's curve not decoded).
        // 2026-12-09: the RS sounds were "slightly too loud" made at full scale.
        const double level = double(std::min<u32>(H.w(d + 8) & 0xFF, 127)) / 127.0 * double(std::min<u32>(P.b(e + 6), 127)) / 127.0;
        struct Part {
            u32 macro;
            int transpose;
            double vol;
            u32 pan;
        };
        std::vector<Part> parts;
        if (define & 0x8000) {
            const Be L = poolObj(k, define);
            for (u32 i = 0, n = L.w(8); L.n && i < n && 12 + size_t(i + 1) * 12 <= L.n; i++) {
                const size_t q = 12 + size_t(i) * 12;
                parts.push_back({L.h(q), int(std::int8_t(L.b(q + 4))), std::int8_t(L.b(q + 5)) / 127.0, L.b(q + 8)});
            }
        } else if (!(define & 0x4000)) {
            parts.push_back({define, 0, 1.0, 0x40});
        }
        constexpr double kOut = 32000;
        std::vector<double> mix;
        for (const Part& p : parts) {
            std::vector<s16> pcm;
            u32 rate = 0, base = 60;
            int note = int(key) + p.transpose;
            if (!voice(k, p.macro, note, pcm, rate, base, 0) || pcm.empty() || !rate) continue;
            const double step = rate * std::pow(2.0, (note - int(base)) / 12.0) / kOut;
            const size_t n = size_t(pcm.size() / step);
            const double pan = std::min<u32>(p.pan, 127) / 127.0 * 3.14159265358979 / 2;
            const double gl = p.vol * std::cos(pan), gr = p.vol * std::sin(pan);
            if (mix.size() < n * 2) mix.resize(n * 2, 0.0);
            for (size_t i = 0; i < n; i++) {
                const double x = i * step;
                const size_t j = size_t(x);
                const double f = x - double(j), s = pcm[j] * (1 - f) + (j + 1 < pcm.size() ? pcm[j + 1] : 0) * f;
                mix[i * 2] += s * gl, mix[i * 2 + 1] += s * gr;
            }
        }
        if (mix.empty()) return why = name + ": no sample found for its sfx " + std::to_string(sfxId), false;
        double peak = 1;
        for (double v : mix) peak = std::max(peak, std::fabs(v));
        const double g = std::min(1.0, 32767 / peak) * level;
        out.resize(mix.size());
        for (size_t i = 0; i < mix.size(); i++) out[i] = s16(std::lround(mix[i] * g));
        return true;
    }

private:
    u64 base_ = 0, size_ = 0;
    u32 names_ = 0;
    std::vector<u8> head_;
    std::map<std::string, u32> events_;
    std::vector<u32> projects_;
    std::map<u32, std::vector<u8>> proj_, pool_, sdir_;

    Be hb() const { return Be{head_.data(), head_.size()}; }
    // a project's proj / pool / sdir ((offset, size) pairs at +0 / +8 / +0x10 of its 0x34-byte entry; +0x18 samples)
    Be part(std::map<u32, std::vector<u8>>& cache, u32 k, u32 at) {
        auto it = cache.find(k);
        if (it == cache.end()) {
            const Be H = hb();
            const u32 p = projects_[k], off = H.w(p + at), len = H.w(p + at + 4);
            std::vector<u8> b;
            std::string why;
            if (!len || u64(off) + len > size_ || !readPart(kDataDat, base_ + off, len, b, why)) b.clear();
            it = cache.emplace(k, std::move(b)).first;
        }
        return Be{it->second.data(), it->second.size()};
    }
    Be proj(u32 k) { return part(proj_, k, 0x00); }
    Be pool(u32 k) { return part(pool_, k, 0x08); }
    Be sdir(u32 k) { return part(sdir_, k, 0x10); }

    // the first project with sfx id in an sfx group (proj groups: {end, u16 id, u16 type (1 = sfx), ..., +0x1C sfx table}; the
    // table: u16 count, then 10-byte entries {u16 sfx, u16 macro / layer, prio, voices, velocity, pan, key, -})
    bool findSfx(u32 id, u32& k, u32& entry) {
        for (k = 0; k < projects_.size(); k++) {
            const Be P = proj(k);
            for (u32 g = 0, n = 0; P.n && g + 0x20 <= P.n && n < 256; n++) {
                const u32 end = P.w(g);
                if (P.h(g + 6) == 1) {
                    const u32 t = P.w(g + 0x1C);
                    for (u32 i = 0, c = P.h(t); i < c && t + 4 + size_t(i + 1) * 10 <= P.n; i++)
                        if (P.h(t + 4 + 10 * i) == id) return entry = t + 4 + 10 * i, true;
                }
                if (end == 0 || end == 0xFFFFFFFFu || end <= g || end >= P.n) break;
                g = end;
            }
        }
        return false;
    }
    // a macro (pool header +0: the macros) or layer (+0x0C: the layers; ids 0x8000 | n) of project k: {size, u16 id, -, ...}
    Be poolObj(u32 k, u32 id) {
        const Be P = pool(k);
        const u32 sec = P.w((id & 0x8000) ? 12 : 0);
        for (u32 o = sec, n = 0; sec && o + 8 <= P.n && n < 8192; n++) {
            const u32 size = P.w(o);
            if (size == 0 || size == 0xFFFFFFFFu || o + size > P.n) break;
            if (P.h(o + 4) == id) return Be{P.d + o, size};
            o += size;
        }
        return Be{};
    }
    // a macro's first STARTSAMPLE (commands: 8 bytes from +8, op = low byte of the first word): SETNOTE / ADDNOTE before
    // it applied, GOTO (macro << 16, step in the second word) and PLAYMACRO? followed, SPLITRND not taken (its own path)
    bool voice(u32 k, u32 macro, int& note, std::vector<s16>& pcm, u32& rate, u32& base, int depth, u32 step = 0) {
        const Be M = poolObj(k, macro);
        for (size_t o = 8 + size_t(step) * 8; depth < 8 && o + 8 <= M.n; o += 8) {
            const u32 w1 = M.w(o), op = w1 & 0xFF;
            if (op == 0x00 || op == 0x01) break;  // END / STOP
            if (op == 0x19) note = int((w1 >> 8) & 0x7F);  // SETNOTE
            else if (op == 0x18) note += int(std::int8_t((w1 >> 8) & 0xFF));  // ADDNOTE
            else if (op == 0x10) return sample(k, (w1 >> 8) & 0xFFFF, pcm, rate, base);  // STARTSAMPLE
            else if (op == 0x06) return voice(k, w1 >> 16, note, pcm, rate, base, depth + 1, M.w(o + 4) & 0xFFFF);  // GOTO
            else if (op == 0x08) {  // PLAYMACRO?
                int n2 = note + int(std::int8_t((w1 >> 8) & 0xFF));
                if (voice(k, (w1 >> 16) & 0xFFFF, n2, pcm, rate, base, depth + 1)) return note = n2, true;
            }
        }
        return false;
    }
    // sdir: 32-byte entries {u16 id, -, u32 offset, u32 ?, u8 base note, -, u16 rate, u32 format << 24 | samples, loop start,
    // loop length, u32 ADPCM table offset (+8: 16 coefficients)}, 0xFFFF ends; DSP-ADPCM only
    bool sample(u32 k, u32 id, std::vector<s16>& pcm, u32& rate, u32& base) {
        const Be S = sdir(k);
        for (size_t o = 0; o + 32 <= S.n && S.h(o) != 0xFFFF; o += 32) {
            if (S.h(o) != id) continue;
            const u32 off = S.w(o + 4), num = S.w(o + 16) & 0xFFFFFF, fmt = S.w(o + 16) >> 24, parm = S.w(o + 28);
            if (fmt != 0 || !num || num > 48000 * 120 || u64(parm) + 40 > S.n) return false;
            base = S.b(o + 12), rate = S.h(o + 14);
            s16 coef[16];
            for (int i = 0; i < 16; i++) coef[i] = s16(S.h(parm + 8 + size_t(i) * 2));
            const u32 frames = (num + 13) / 14;
            const u64 at = u64(hb().w(projects_[k] + 0x18)) + off;
            std::vector<u8> d;
            std::string why;
            if (at + u64(frames) * 8 > size_ || !readPart(kDataDat, base_ + at, u64(frames) * 8, d, why)) return false;
            pcm.clear();
            int h1 = 0, h2 = 0;
            for (u32 f = 0; f < frames; f++) {
                const u8* p = &d[size_t(f) * 8];
                const int scale = 1 << (p[0] & 15), ci = (p[0] >> 4) & 7;
                for (int i = 0; i < 14 && pcm.size() < num; i++) {
                    int n = (i % 2 == 0) ? (p[1 + i / 2] >> 4) : (p[1 + i / 2] & 15);
                    if (n >= 8) n -= 16;
                    int s = (n * scale * 2048 + coef[ci * 2] * h1 + coef[ci * 2 + 1] * h2 + 1024) >> 11;
                    s = std::clamp(s, -32768, 32767);
                    h2 = h1, h1 = s;
                    pcm.push_back(s16(s));
                }
            }
            return true;
        }
        return false;
    }
};

std::vector<u8> wavOf(const std::vector<s16>& stereo, u32 rate) {
    std::vector<u8> w;
    const auto put = [&](u32 v, int n) {
        for (int i = 0; i < n; i++) w.push_back(u8(v >> (8 * i)));
    };
    const u32 bytes = u32(stereo.size() * 2);
    w.insert(w.end(), {'R', 'I', 'F', 'F'}), put(36 + bytes, 4), w.insert(w.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    put(16, 4), put(1, 2), put(2, 2), put(rate, 4), put(rate * 4, 4), put(4, 2), put(16, 2);
    w.insert(w.end(), {'d', 'a', 't', 'a'}), put(bytes, 4);
    for (s16 s : stereo) put(u16(s), 2);
    return w;
}

}  // namespace

void glbBytes(const std::string& gltfJson, std::vector<u8> bin, std::vector<u8>& glb) {
    while (bin.size() % 4) bin.push_back(0);
    std::string js = gltfJson;
    while (js.size() % 4) js += ' ';
    const auto put32 = [&](u32 v) {
        for (int i = 0; i < 4; i++) glb.push_back(u8(v >> (8 * i)));
    };
    glb.clear();
    put32(0x46546C67u), put32(2), put32(u32(12 + 8 + js.size() + 8 + bin.size()));
    put32(u32(js.size())), put32(0x4E4F534Au);
    glb.insert(glb.end(), js.begin(), js.end());
    put32(u32(bin.size())), put32(0x004E4942u);
    glb.insert(glb.end(), bin.begin(), bin.end());
}

bool pngBytes(const std::vector<u8>& rgba, unsigned w, unsigned h, std::vector<u8>& out) { return encodePng(rgba, w, h, out); }

bool textureFrames(const std::string& name, unsigned wantFrames, std::vector<std::vector<u8>>& frames, unsigned& w, unsigned& h,
                   std::string& why) {
    frames.clear();
    std::vector<u8> chunk;
    if (!textureChunk(name, chunk, why)) return false;
    const Be B{chunk.data(), chunk.size()};
    w = B.h(0), h = B.h(2);
    const u32 kind = B.h(4), own = std::max<u32>(1, B.h(8)), mips = std::max<u32>(1, B.h(10));
    const u32 fmt = kind == 0x0C ? 14 : kind == 0x0B ? 6 : kind <= 5 ? kind : 0xFF;
    if (fmt == 0xFF || !w || !h || w > 1024 || h > 1024) return why = name + ": not a texture this reads (kind " + std::to_string(kind) + ")", false;
    u64 step = 0;
    for (u32 l = 0; l < mips; l++) step += texSize(std::max(w >> l, 1u), std::max(h >> l, 1u), fmt);
    u32 n = own;
    if (own == 1 && wantFrames > 1) {  // (RS's smoke manager 7F584EDC: (size - 0x20) / 20 a frame, whatever the header says)
        n = wantFrames;
        step = (chunk.size() - 0x20) / n;
    } else if (wantFrames) n = std::min(own, u32(wantFrames));
    for (u32 f = 0; f < n; f++) {
        const u64 at = 0x20 + step * f;
        if (at + texSize(w, h, fmt) > chunk.size()) return why = name + ": frame " + std::to_string(f) + " is cut short", false;
        frames.emplace_back();
        if (!gfx::texdump::decodeRgba(fmt, w, h, chunk.data() + at, 0, nullptr, 0, frames.back())) return why = name + ": does not decode", false;
    }
    return true;
}

void namesIn(const std::string& text, std::set<std::string>& out) {
    for (size_t p = text.find("\"rs:"); p != std::string::npos; p = text.find("\"rs:", p + 1)) {
        const size_t s = p + 4, e = text.find('"', s);
        if (e == std::string::npos) break;
        const std::string n = text.substr(s, e - s);
        if (validName(n)) out.insert(n);
    }
}

Made make(const std::string& name, const fs::path& dir) {
    Made m;
    if (!validName(name)) return m.why = "\"" + name + "\" is not a Rebel Strike model or sound name", m;
    std::string why;
    if (!gamepaths::available(gamepaths::Game::RebelStrike, &why)) return m.why = "no Rebel Strike disc: " + why, m;
    freshCache(dir);
    std::error_code ec;
    const fs::path wav = dir / "sounds" / (name + ".wav"), glb = dir / "models" / (name + ".glb");
    if (fs::is_regular_file(wav, ec)) return m.kind = Kind::Sound, m.path = wav, m.cached = true, m;
    if (fs::is_regular_file(glb, ec)) return m.kind = Kind::Model, m.path = glb, m.cached = true, m;
    const bool png = name.compare(0, 4, "png@") == 0;  // "png@<texture>[#frame]": the texture as a PNG (HUD pictures)
    const fs::path pngPath = dir / "textures" / (name.substr(png ? 4 : 0) + ".png");
    if (png && fs::is_regular_file(pngPath, ec)) return m.kind = Kind::Texture, m.path = pngPath, m.cached = true, m;
    Audio audio;
    if (audio.open(why) && audio.has(name)) {
        std::vector<s16> pcm;
        if (!audio.render(name, pcm, m.why) || !writeFile(wav, wavOf(pcm, 32000), m.why)) return m;
        return m.kind = Kind::Sound, m.path = wav, m;
    }
    Loc loc;
    Res res;
    std::vector<u8> bytes;
    if (const size_t at = name.find('@'); at != std::string::npos) {  // "<model>@<texture>[#frame]" / "quad@<texture>"
        const std::string model = name.substr(0, at), rest = name.substr(at + 1);
        const size_t hash = rest.find('#');
        const std::string tex = rest.substr(0, hash);
        u32 frame = 0;
        if (hash != std::string::npos) {
            const std::string f = rest.substr(hash + 1);
            if (f.empty() || f.size() > 3 || !std::all_of(f.begin(), f.end(), [](char c) { return c >= '0' && c <= '9'; }))
                return m.why = "\"" + name + "\": the frame after # is not a number", m;
            frame = u32(std::stoul(f));
        }
        Rgba px;
        if (model.empty() || tex.empty() || !packTexture(tex, frame, px, m.why)) return m.why.empty() ? (m.why = "\"" + name + "\" is not <model>@<texture>", m) : m;
        if (model == "png") {
            if (!encodePng(px.px, px.w, px.h, bytes)) return m.why = name + ": PNG encoding failed", m;
            if (!writeFile(pngPath, bytes, m.why)) return m;
            return m.kind = Kind::Texture, m.path = pngPath, m;
        }
        if (model == "quad") {
            if (!quadGlb(px, bytes, m.why) || !writeFile(glb, bytes, m.why)) return m;
        } else if (!findModel(model, dir, loc, res, m.why) || !modelGlb(model, res, dir, bytes, m.why, &px) || !writeFile(glb, bytes, m.why)) {
            return m;
        }
        return m.kind = Kind::Model, m.path = glb, m;
    }
    if (!findModel(name, dir, loc, res, m.why) || !modelGlb(name, res, dir, bytes, m.why) || !writeFile(glb, bytes, m.why)) return m;
    return m.kind = Kind::Model, m.path = glb, m;
}

bool modelNames(const fs::path& dir, std::vector<std::string>& out, std::string& why) {
    if (!gamepaths::available(gamepaths::Game::RebelStrike, &why)) return false;
    freshCache(dir);
    std::map<std::string, Loc> index;
    if (!modelIndex(dir, index, why)) return false;
    for (const auto& [n, l] : index) out.push_back(n);
    return true;
}

bool soundNames(std::vector<std::string>& out, std::string& why) {
    if (!gamepaths::available(gamepaths::Game::RebelStrike, &why)) return false;
    Audio a;
    if (!a.open(why)) return false;
    out = a.names();
    return true;
}

#ifndef RS_IMPORT_STANDALONE
namespace {
std::mutex s_mu;
std::map<std::string, Made> s_made;  // by name (without "rs:"), made this session
std::set<std::string> s_failed;      // logged once each, while the disc stays the same
std::string s_disc;
}  // namespace

fs::path cacheDir() {
    const std::string user = mods::userDir();
    return user.empty() ? fs::path() : pathOf(user) / "imported" / "rebel_strike";
}

void provide(const std::set<std::string>& names, std::map<std::string, fs::path>& sounds, std::map<std::string, fs::path>& models) {
    std::lock_guard lk(s_mu);
    if (const std::string disc = gamepaths::path(gamepaths::Game::RebelStrike); disc != s_disc) s_disc = disc, s_failed.clear(), s_made.clear();
    const fs::path dir = cacheDir();
    for (const std::string& n : names) {
        if (s_made.count(n) || s_failed.count(n) || dir.empty()) continue;
        Made m = make(n, dir);
        if (m.kind == Kind::None) {
            s_failed.insert(n);
            logf("rs_import", "rs:%s: %s", n.c_str(), m.why.c_str());
            continue;
        }
        logf("rs_import", "rs:%s: %s %s", n.c_str(), m.cached ? "cached" : "made", utf8Of(m.path).c_str());
        s_made[n] = m;
    }
    for (const auto& [n, m] : s_made)
        if (m.kind != Kind::Texture) (m.kind == Kind::Sound ? sounds : models)["rs:" + n] = m.path;
}

Made import(const std::string& name) {
    std::lock_guard lk(s_mu);
    if (const std::string disc = gamepaths::path(gamepaths::Game::RebelStrike); disc != s_disc) s_disc = disc, s_failed.clear(), s_made.clear();
    if (const auto it = s_made.find(name); it != s_made.end()) return it->second;
    if (s_failed.count(name)) return Made{Kind::None, {}, "could not be made (logged before)"};  // (no disc search each time)
    const fs::path dir = cacheDir();
    if (dir.empty()) return Made{Kind::None, {}, "no user folder"};
    Made m = make(name, dir);
    if (m.kind == Kind::Model) wmodels::addExternal("rs:" + name, m.path);
    else if (m.kind == Kind::Sound) csound::addFile("rs:" + name, m.path);
    if (m.kind != Kind::None) s_made[name] = m;
    else s_failed.insert(name);
    logf("rs_import", "rs:%s: %s", name.c_str(), m.kind == Kind::None ? m.why.c_str() : utf8Of(m.path).c_str());
    return m;
}
#endif

}  // namespace rt::rsimport
