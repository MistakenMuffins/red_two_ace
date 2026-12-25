// .r2mod packages: checking and installing them into a mods folder (mod_package.h).
#include "mod_package.h"

#include "lang.h"
#include "mod_list.h"
#include "mods.h"
#include "runtime.h"

#include <nlohmann/json.hpp>
#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>

namespace rt::modpkg {
namespace fs = std::filesystem;

namespace {

// ---- limits ----------------------------------------------------------------------------------
constexpr uint64_t kMaxPackageBytes = uint64_t(512) << 20;  // the .r2mod file itself
constexpr uint64_t kMaxFileBytes = uint64_t(64) << 20;      // one unpacked file
constexpr uint64_t kMaxTotalBytes = uint64_t(512) << 20;    // every unpacked file together
constexpr uint64_t kMaxLuaBytes = uint64_t(1) << 20;        // a script (the Lua loader's own limit)
constexpr uint64_t kMaxManifestBytes = 256 * 1024;          // mod.json (mod_list.cpp's limit)
constexpr size_t kMaxFiles = 4096;
constexpr size_t kMaxNameLen = 200;
constexpr int kMaxDepth = 12;
constexpr size_t kMaxResults = 32;

// The whitelist: file kinds a package may hold (lower case, with the dot)
// (data the engine reads itself, for missions packs and objects\sounds: .s8 ground heights, .r2t texture paint,
//  .movie a mission's preview, .wav a custom sound)
const std::set<std::string> kAllowedExt = {".lua", ".json", ".png", ".glb", ".txt", ".md", ".s8", ".r2t", ".movie", ".wav"};
// ... and these names without an extension
const std::set<std::string> kAllowedBare = {"readme", "license", "licence", "changelog", "credits"};

// ---- paths and text --------------------------------------------------------------------------
fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string nowText() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", &tm);
    return buf;
}

std::string sizeText(uint64_t b) {
    char buf[32];
    if (b >= (uint64_t(1) << 20)) std::snprintf(buf, sizeof buf, "%.1f MiB", double(b) / double(1 << 20));
    else if (b >= 1024) std::snprintf(buf, sizeof buf, "%.1f KiB", double(b) / 1024.0);
    else std::snprintf(buf, sizeof buf, "%llu bytes", static_cast<unsigned long long>(b));
    return buf;
}

// ---- the log: the session log (tag r2mod) and debug\r2mod.log ---------------------------------
// The source tree above the user folder (CMakeLists.txt + src\runtime), as lua_core.cpp finds it.
fs::path sourceRoot() {
    static bool searched = false;
    static fs::path root;
    if (searched) return root;
    searched = true;
    std::string user = mods::userDir();
    if (user.empty()) user = "./";
    std::error_code ec;
    fs::path p = fs::absolute(pathOf(user), ec);
    for (int i = 0; i < 8 && !ec && !p.empty(); i++) {
        if (fs::exists(p / "CMakeLists.txt", ec) && fs::exists(p / "src" / "runtime", ec)) return root = p;
        if (p == p.parent_path()) break;
        p = p.parent_path();
    }
    return root;
}

fs::path logPath() {
    const fs::path root = sourceRoot();
    return (root.empty() ? pathOf(mods::userDir()) : root) / "debug" / "r2mod.log";
}

std::mutex s_logMu;
void plog(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    logf("r2mod", "%s", buf);
    std::lock_guard lk(s_logMu);
    std::error_code ec;
    const fs::path p = logPath();
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::app);
    if (f) f << nowText() << "  " << buf << "\n";
}

// ---- results ---------------------------------------------------------------------------------
std::mutex s_resMu;
std::vector<Result> s_results;
void addResult(const Result& r) {
    std::lock_guard lk(s_resMu);
    s_results.push_back(r);
    if (s_results.size() > kMaxResults) s_results.erase(s_results.begin());
}

// ---- reading the zip ---------------------------------------------------------------------------
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

struct Entry {
    std::string raw;   // the name as stored
    std::string name;  // inside the mod's folder ("scripts/ui.lua"), after the top folder is taken off
    uint16_t method = 0, flags = 0;
    uint32_t crc = 0;
    uint64_t compSize = 0, size = 0, localOffset = 0;
    bool dir = false;
};

struct Zip {
    std::ifstream f;
    uint64_t fileSize = 0;

    bool open(const fs::path& p, std::string& err) {
        std::error_code ec;
        fileSize = fs::file_size(p, ec);
        if (ec) return err = lang::text("MODPKG_NO_SIZE", {ec.message()}), false;
        if (fileSize > kMaxPackageBytes) return err = lang::text("MODPKG_TOO_BIG", {sizeText(fileSize)}), false;
        f.open(p, std::ios::binary);
        if (!f) return err = lang::text("MODPKG_CANNOT_OPEN"), false;
        return true;
    }
    bool readAt(uint64_t off, void* dst, size_t n) {
        if (off + n > fileSize) return false;
        f.clear();
        f.seekg(std::streamoff(off));
        f.read(static_cast<char*>(dst), std::streamsize(n));
        return f.gcount() == std::streamsize(n);
    }

    // the central directory
    bool list(std::vector<Entry>& out, std::string& err) {
        const uint64_t tail = std::min<uint64_t>(fileSize, 65536 + 22);
        if (tail < 22) return err = lang::text("MODPKG_ZIP_TOO_SMALL"), false;
        std::vector<uint8_t> t(static_cast<size_t>(tail));
        if (!readAt(fileSize - tail, t.data(), t.size())) return err = lang::text("MODPKG_CANNOT_READ_END"), false;
        int64_t eocd = -1;
        for (int64_t i = int64_t(tail) - 22; i >= 0; i--)
            if (le32(&t[size_t(i)]) == 0x06054b50) {
                eocd = i;
                break;
            }
        if (eocd < 0) return err = lang::text("MODPKG_ZIP_NO_END"), false;
        const uint8_t* e = &t[size_t(eocd)];
        const uint16_t disk = le16(e + 4), count = le16(e + 10);
        const uint32_t cdSize = le32(e + 12), cdOffset = le32(e + 16);
        plog("  zip: %u entries, central directory %u bytes at %u", unsigned(count), unsigned(cdSize), unsigned(cdOffset));
        if (disk != 0) return err = lang::text("MODPKG_ZIP_SPLIT"), false;
        if (count == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu)
            return err = lang::text("MODPKG_ZIP64"), false;
        if (count > kMaxFiles) return err = lang::text("MODPKG_TOO_MANY_FILES", {std::to_string(kMaxFiles)}), false;
        if (uint64_t(cdOffset) + cdSize > fileSize) return err = lang::text("MODPKG_ZIP_DIR_PAST_END"), false;
        std::vector<uint8_t> cd(cdSize);
        if (!readAt(cdOffset, cd.data(), cd.size())) return err = lang::text("MODPKG_ZIP_DIR_UNREADABLE"), false;
        for (size_t p = 0, i = 0; i < count; i++) {
            if (p + 46 > cd.size() || le32(&cd[p]) != 0x02014b50) return err = lang::text("MODPKG_ZIP_DIR_DAMAGED_ENTRY", {std::to_string(i)}), false;
            Entry en;
            en.flags = le16(&cd[p + 8]);
            en.method = le16(&cd[p + 10]);
            en.crc = le32(&cd[p + 16]);
            en.compSize = le32(&cd[p + 20]);
            en.size = le32(&cd[p + 24]);
            const uint16_t nameLen = le16(&cd[p + 28]), extraLen = le16(&cd[p + 30]), commentLen = le16(&cd[p + 32]);
            en.localOffset = le32(&cd[p + 42]);
            if (p + 46 + nameLen > cd.size()) return err = lang::text("MODPKG_ZIP_DIR_DAMAGED_NAME"), false;
            en.raw.assign(reinterpret_cast<const char*>(&cd[p + 46]), nameLen);
            if (en.compSize == 0xFFFFFFFFu || en.size == 0xFFFFFFFFu || en.localOffset == 0xFFFFFFFFu)
                return err = lang::text("MODPKG_FILE_ZIP64", {en.raw}), false;
            en.name = en.raw;
            for (char& c : en.name)
                if (c == '\\') c = '/';
            en.dir = !en.name.empty() && en.name.back() == '/';
            p += 46 + size_t(nameLen) + extraLen + commentLen;
            out.push_back(std::move(en));
        }
        return true;
    }

    // One entry, checked against its CRC, into memory (toMem) or a file (toFile).
    bool extract(const Entry& en, std::string* toMem, const fs::path* toFile, std::string& err) {
        uint8_t lh[30];
        if (!readAt(en.localOffset, lh, 30) || le32(lh) != 0x04034b50) return err = lang::text("MODPKG_FILE_NO_HEADER", {en.name}), false;
        const uint64_t dataAt = en.localOffset + 30 + le16(lh + 26) + le16(lh + 28);
        if (dataAt + en.compSize > fileSize) return err = lang::text("MODPKG_FILE_PAST_END", {en.name}), false;
        std::ofstream out;
        if (toFile) {
            std::error_code ec;
            fs::create_directories(toFile->parent_path(), ec);
            out.open(*toFile, std::ios::binary | std::ios::trunc);
            if (!out) return err = lang::text("MODPKG_CANNOT_WRITE", {utf8Of(*toFile)}), false;
        }
        uint64_t written = 0;
        uLong crc = crc32(0, nullptr, 0);
        const auto put = [&](const uint8_t* d, size_t n) -> bool {
            written += n;
            if (written > en.size) return false;  // (more than it said: a zip bomb or damage)
            crc = crc32(crc, d, uInt(n));
            if (toMem) toMem->append(reinterpret_cast<const char*>(d), n);
            if (toFile) out.write(reinterpret_cast<const char*>(d), std::streamsize(n));
            return true;
        };
        std::vector<uint8_t> in(256 * 1024), buf(256 * 1024);
        uint64_t left = en.compSize, at = dataAt;
        bool ok = true;
        if (en.method == 0) {
            while (left && ok) {
                const size_t n = size_t(std::min<uint64_t>(left, in.size()));
                ok = readAt(at, in.data(), n) && put(in.data(), n);
                at += n;
                left -= n;
            }
        } else {
            z_stream z{};
            ok = inflateInit2(&z, -15) == Z_OK;
            int rc = Z_OK;
            while (ok && rc != Z_STREAM_END) {
                if (!z.avail_in) {
                    const size_t n = size_t(std::min<uint64_t>(left, in.size()));
                    if (!n || !readAt(at, in.data(), n)) {
                        ok = false;
                        break;
                    }
                    at += n;
                    left -= n;
                    z.next_in = in.data();
                    z.avail_in = uInt(n);
                }
                z.next_out = buf.data();
                z.avail_out = uInt(buf.size());
                rc = inflate(&z, Z_NO_FLUSH);
                if (rc != Z_OK && rc != Z_STREAM_END) {
                    ok = false;
                    break;
                }
                ok = put(buf.data(), buf.size() - z.avail_out);
            }
            inflateEnd(&z);
        }
        if (toFile) {
            out.close();
            if (!out) ok = false;
        }
        if (!ok) return err = lang::text("MODPKG_FILE_DAMAGED", {en.name}), false;
        if (written != en.size) return err = lang::text("MODPKG_FILE_SIZE_WRONG", {en.name, std::to_string(written), std::to_string(en.size)}), false;
        if (crc != en.crc) {
            char got[16], want[16];
            std::snprintf(got, sizeof got, "%08lx", static_cast<unsigned long>(crc));
            std::snprintf(want, sizeof want, "%08x", unsigned(en.crc));
            return err = lang::text("MODPKG_FILE_CRC", {en.name, got, want}), false;
        }
        return true;
    }
};

// ---- the checks --------------------------------------------------------------------------------
// One path inside the package: why it is refused, or empty
std::string badPath(const std::string& name) {
    if (name.empty()) return lang::text("MODPKG_PATH_EMPTY");
    if (name.size() > kMaxNameLen) return lang::text("MODPKG_PATH_TOO_LONG", {std::to_string(kMaxNameLen)});
    if (name[0] == '/') return lang::text("MODPKG_PATH_ROOT");
    if (name.find(':') != std::string::npos) return lang::text("MODPKG_PATH_DRIVE");
    for (unsigned char c : name)
        if (c < 0x20 || c == 0x7F) return lang::text("MODPKG_PATH_CONTROL");
    int depth = 0;
    std::istringstream in(name);
    for (std::string part; std::getline(in, part, '/');) {
        if (part.empty()) return lang::text("MODPKG_PATH_EMPTY_FOLDER");
        if (part == "." || part == "..") return lang::text("MODPKG_PATH_LEAVES");
        if (part[0] == '.') return lang::text("MODPKG_PATH_HIDDEN");
        if (part.back() == ' ' || part.back() == '.') return lang::text("MODPKG_PATH_ENDS_BADLY");
        if (++depth > kMaxDepth) return lang::text("MODPKG_PATH_TOO_DEEP", {std::to_string(kMaxDepth)});
    }
    return {};
}

// A file kind the whitelist allows: empty, else why not
std::string badKind(const std::string& name) {
    const size_t slash = name.rfind('/');
    const std::string base = lower(slash == std::string::npos ? name : name.substr(slash + 1));
    const size_t dot = base.rfind('.');
    if (dot == std::string::npos) {
        if (kAllowedBare.count(base)) return {};
        return lang::text("MODPKG_KIND_NO_EXTENSION");
    }
    const std::string ext = base.substr(dot);
    if (kAllowedExt.count(ext)) return {};
    return lang::text("MODPKG_KIND_NOT_ALLOWED", {ext});
}

// The mod's id: the manifest's, else the package's file name without a version ("cheats-1.0.0")
std::string cleanId(std::string s) {
    std::string out;
    for (char c : lower(std::move(s)))
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') out += c;
        else if (c == ' ' || c == '.') out += '_';
    while (!out.empty() && (out[0] == '_' || out[0] == '-')) out.erase(0, 1);
    if (out.size() > 64) out.resize(64);
    return out;
}
std::string idFromFileName(const std::string& stem) {
    std::string s = stem;
    for (size_t i = 0; i + 1 < s.size(); i++)
        if ((s[i] == '-' || s[i] == '_') && (std::isdigit(static_cast<unsigned char>(s[i + 1])) ||
                                              ((s[i + 1] == 'v' || s[i + 1] == 'V') && i + 2 < s.size() &&
                                               std::isdigit(static_cast<unsigned char>(s[i + 2]))))) {
            s.resize(i);
            break;
        }
    return cleanId(s);
}

std::string jsonString(const nlohmann::json& j, std::initializer_list<const char*> keys) {
    for (const char* k : keys) {
        auto it = j.find(k);
        if (it == j.end()) continue;
        if (it->is_string()) return it->get<std::string>();
        if (it->is_number()) return it->dump();
        if (it->is_array()) {
            std::string out;
            for (const auto& v : *it)
                if (v.is_string()) out += (out.empty() ? "" : ", ") + v.get<std::string>();
            return out;
        }
    }
    return {};
}

// "1.2.10" against "1.10": <0, 0, >0 (numbers compared as numbers; anything else as text)
}  // namespace
int compareVersions(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        std::string pa, pb;
        while (i < a.size() && a[i] != '.' && a[i] != '-') pa += a[i++];
        while (j < b.size() && b[j] != '.' && b[j] != '-') pb += b[j++];
        if (i < a.size()) i++;
        if (j < b.size()) j++;
        const auto digits = [](const std::string& x) {
            return !x.empty() && std::all_of(x.begin(), x.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
        };
        if (digits(pa) && digits(pb)) {  // (as numbers: leading zeros off, then the longer is bigger)
            pa.erase(0, std::min(pa.find_first_not_of('0'), pa.size() - 1));
            pb.erase(0, std::min(pb.find_first_not_of('0'), pb.size() - 1));
            if (pa.size() != pb.size()) return pa.size() < pb.size() ? -1 : 1;
            if (pa != pb) return pa < pb ? -1 : 1;
        } else if (pa != pb) {
            return pa < pb ? -1 : 1;
        }
    }
    return 0;
}
namespace {

struct Checked {
    std::vector<Entry> files;  // the files to unpack (folders left out), names inside the mod's folder
    nlohmann::json manifest;
    std::string mainFile;
};

// Every check (see mod_package.h). Logs as it goes.
bool examine(Zip& zip, const fs::path& pkg, Result& r, Checked& c, std::string& err) {
    std::vector<Entry> all;
    if (!zip.list(all, err)) return false;
    if (all.empty()) return err = lang::text("MODPKG_EMPTY"), false;

    // one top folder they all share ("cheats/mod.json"), unless mod.json is at the very top
    std::string top;
    const bool jsonAtTop = std::any_of(all.begin(), all.end(), [](const Entry& e) { return lower(e.name) == "mod.json"; });
    if (!jsonAtTop) {
        const size_t slash = all[0].name.find('/');
        if (slash != std::string::npos) top = all[0].name.substr(0, slash + 1);
        for (const Entry& en : all)
            if (en.name.compare(0, top.size(), top) != 0) top.clear();
        if (!top.empty()) plog("  everything is inside one top folder \"%s\": taken off", top.c_str());
    }

    std::set<std::string> seen;
    uint64_t total = 0;
    for (Entry& en : all) {
        en.name.erase(0, top.size());
        if (en.name.empty() || en.dir) continue;  // (folders: made as needed)
        if (const std::string why = badPath(en.name); !why.empty()) return err = lang::text("MODPKG_FILE_WHY", {en.raw, why}), false;
        if (const std::string why = badKind(en.name); !why.empty()) return err = lang::text("MODPKG_FILE_WHY", {en.name, why}), false;
        if (en.flags & 1) return err = lang::text("MODPKG_FILE_ENCRYPTED", {en.name}), false;
        if (en.method != 0 && en.method != 8)
            return err = lang::text("MODPKG_FILE_METHOD", {en.name, std::to_string(en.method)}), false;
        if (!seen.insert(lower(en.name)).second) return err = lang::text("MODPKG_FILE_TWICE", {en.name}), false;
        if (en.size > kMaxFileBytes) return err = lang::text("MODPKG_FILE_TOO_BIG", {en.name, sizeText(en.size)}), false;
        const std::string lname = lower(en.name);
        if (lname.size() > 4 && lname.compare(lname.size() - 4, 4, ".lua") == 0 && en.size > kMaxLuaBytes)
            return err = lang::text("MODPKG_FILE_SCRIPT_TOO_BIG", {en.name}), false;
        total += en.size;
        if (total > kMaxTotalBytes) return err = lang::text("MODPKG_TOO_BIG_UNPACKED"), false;
        plog("  file %-40s %10llu bytes (%s, %s, crc %08x)", en.name.c_str(), static_cast<unsigned long long>(en.size),
             sizeText(en.compSize).c_str(), en.method == 8 ? "deflate" : "stored", unsigned(en.crc));
        c.files.push_back(en);
    }
    if (c.files.size() > kMaxFiles) return err = lang::text("MODPKG_TOO_MANY_FILES", {std::to_string(kMaxFiles)}), false;
    r.files = c.files.size();
    r.bytes = total;
    plog("  %zu files, %s unpacked (%s packed): every name and kind allowed", c.files.size(), sizeText(total).c_str(),
         sizeText(zip.fileSize).c_str());

    // mod.json
    auto mj = std::find_if(c.files.begin(), c.files.end(), [](const Entry& e) { return lower(e.name) == "mod.json"; });
    if (mj == c.files.end()) return err = lang::text("MODPKG_NO_MANIFEST"), false;
    if (mj->size > kMaxManifestBytes) return err = lang::text("MODPKG_MANIFEST_TOO_BIG"), false;
    std::string text;
    if (!zip.extract(*mj, &text, nullptr, err)) return false;
    c.manifest = nlohmann::json::parse(text, nullptr, false);
    if (c.manifest.is_discarded() || !c.manifest.is_object()) return err = lang::text("MODPKG_MANIFEST_NOT_JSON"), false;
    r.name = jsonString(c.manifest, {"name", "title"});
    r.version = jsonString(c.manifest, {"version"});
    r.author = jsonString(c.manifest, {"author", "authors", "maker"});
    std::string id = jsonString(c.manifest, {"id"});
    if (id.empty()) {
        id = idFromFileName(utf8Of(pkg.stem()));
        plog("  mod.json has no \"id\": using \"%s\" from the file name", id.c_str());
    } else if (cleanId(id) != id) {
        plog("  mod.json id \"%s\" has characters a folder name should not: using \"%s\"", id.c_str(), cleanId(id).c_str());
        id = cleanId(id);
    }
    if (id.empty()) return err = lang::text("MODPKG_NO_ID"), false;
    r.id = id;
    if (r.name.empty()) r.name = id;
    plog("  mod.json: id \"%s\", name \"%s\", version \"%s\", author \"%s\", game_version \"%s\", api_version \"%s\"",
         id.c_str(), r.name.c_str(), r.version.c_str(), r.author.c_str(),
         jsonString(c.manifest, {"game_version", "gameVersion"}).c_str(), jsonString(c.manifest, {"api_version"}).c_str());
    if (r.version.empty()) plog("  warning: mod.json has no \"version\"");
    if (r.author.empty()) plog("  warning: mod.json has no \"author\"");

    // the main script
    for (const std::string& f : {std::string("mod.lua"), id + ".lua"})
        if (seen.count(lower(f))) {
            c.mainFile = f;
            break;
        }
    if (c.mainFile.empty()) return err = lang::text("MODPKG_NO_MAIN", {id}), false;
    plog("  main script: %s; thumbnail.png: %s", c.mainFile.c_str(), seen.count("thumbnail.png") ? "yes" : "no");
    return true;
}

std::string readMarkerVersion(const fs::path& dir) {
    std::ifstream f(dir / kMarkerFile, std::ios::binary);
    if (!f) return {};
    std::ostringstream ss;
    ss << f.rdbuf();
    const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
    return j.is_object() ? jsonString(j, {"version"}) : std::string();
}

// The package to _packages\ (or _packages\failed\ with a note): out of the way of the next scan
void movePackage(const fs::path& pkg, const fs::path& root, bool ok, const std::string& why) {
    std::error_code ec;
    const fs::path dir = root / "_packages" / (ok ? "" : "failed");
    fs::create_directories(dir, ec);
    const fs::path dest = dir / pkg.filename();
    fs::remove(dest, ec);
    fs::rename(pkg, dest, ec);
    if (ec) {
        plog("  could not move %s to %s (%s): it will be tried again", utf8Of(pkg.filename()).c_str(), utf8Of(dir).c_str(), ec.message().c_str());
        return;
    }
    plog("  package moved to %s", utf8Of(dest).c_str());
    if (!ok) {
        fs::path note = dest;
        note += ".txt";
        std::ofstream f(note, std::ios::binary | std::ios::trunc);
        if (f)
            f << "This package was not installed (" << nowText() << "):\n" << why
              << "\n\nFix it and drop it in the mods folder again. Details: debug\\r2mod.log\n";
    }
}

// One package in `root`: check, unpack, put in place
void installOne(const fs::path& pkg, const fs::path& root) {
    Result r;
    r.package = utf8Of(pkg.filename());
    r.root = utf8Of(root);
    r.when = nowText();
    plog("--- %s (in %s) ---", r.package.c_str(), r.root.c_str());
    std::string err;
    Zip zip;
    Checked c;
    std::error_code ec;
    const fs::path tmpRoot = root / "_r2mod_tmp";
    bool ok = zip.open(pkg, err) && examine(zip, pkg, r, c, err);
    fs::path target, staging;
    if (ok) {
        target = root / pathOf(r.id);
        staging = tmpRoot / pathOf(r.id);
        if (fs::exists(target, ec)) {
            if (!fs::exists(target / kMarkerFile, ec)) {
                err = lang::text("MODPKG_FOLDER_TAKEN", {r.id});
                ok = false;
            } else {
                const std::string old = readMarkerVersion(target);
                const int cmp = compareVersions(r.version, old);
                plog("  replaces the installed %s %s with %s%s", r.id.c_str(), old.empty() ? "(no version)" : old.c_str(),
                     r.version.empty() ? "(no version)" : r.version.c_str(),
                     cmp < 0 ? "  (warning: OLDER than the installed one)" : cmp == 0 ? "  (the same version again)" : "");
            }
        }
    }
    if (ok) {  // unpack to the side, every file CRC-checked
        fs::remove_all(staging, ec);
        fs::create_directories(staging, ec);
        if (ec) err = lang::text("MODPKG_CANNOT_MAKE", {utf8Of(staging), ec.message()}), ok = false;
        for (size_t i = 0; ok && i < c.files.size(); i++) {
            const fs::path dest = staging / pathOf(c.files[i].name);
            ok = zip.extract(c.files[i], nullptr, &dest, err);
        }
        if (ok) {
            nlohmann::json mk = {{"package", r.package},  {"installed", r.when}, {"id", r.id},
                                 {"name", r.name},        {"version", r.version}, {"author", r.author},
                                 {"files", nlohmann::json::array()}, {"bytes", r.bytes}};
            for (const Entry& e : c.files) mk["files"].push_back(e.name);
            std::ofstream f(staging / kMarkerFile, std::ios::binary | std::ios::trunc);
            f << mk.dump(2) << "\n";
            if (!f) err = lang::text("MODPKG_CANNOT_WRITE", {std::string(kMarkerFile)}), ok = false;
        }
        if (ok) plog("  unpacked and checked in %s", utf8Of(staging).c_str());
    }
    zip.f.close();  // (before the package is moved)
    if (ok) {  // into place: the old folder aside, the new one in, the old one away
        const fs::path old = tmpRoot / pathOf(r.id + ".old");
        fs::remove_all(old, ec);
        const bool hadOld = fs::exists(target, ec);
        if (hadOld) {
            fs::rename(target, old, ec);
            if (ec) err = lang::text("MODPKG_CANNOT_MOVE_OLD", {r.id, ec.message()}), ok = false;
        }
        if (ok) {
            fs::rename(staging, target, ec);
            if (ec) {
                err = lang::text("MODPKG_CANNOT_PLACE", {r.id, ec.message()});
                ok = false;
                if (hadOld) {
                    std::error_code ec2;
                    fs::rename(old, target, ec2);
                    plog("  put the old folder back: %s", ec2 ? ec2.message().c_str() : "ok");
                }
            }
        }
        if (ok && hadOld) fs::remove_all(old, ec);
    }
    fs::remove_all(staging, ec);
    if (fs::is_empty(tmpRoot, ec)) fs::remove(tmpRoot, ec);

    r.ok = ok;
    if (ok) {
        const std::string named = r.version.empty() ? r.name : r.name + " " + r.version;
        r.message = r.author.empty() ? lang::text("MODPKG_INSTALLED", {named, r.id, std::to_string(r.files), sizeText(r.bytes)})
                                     : lang::text("MODPKG_INSTALLED_BY", {named, r.author, r.id, std::to_string(r.files), sizeText(r.bytes)});
        plog("  OK: %s", r.message.c_str());
        if (!modlist::enabled(r.id)) plog("  note: %s is switched off in mods_disabled.txt (it stays off)", r.id.c_str());
    } else {
        r.message = err;
        plog("  REFUSED: %s", err.c_str());
    }
    movePackage(pkg, root, ok, err);
    addResult(r);
}

// ---- writing a package (exportMission) -------------------------------------------------------
// A zip as the reader above takes it: deflate (stored when that is no smaller), UTF-8 names, no zip64.
struct ZipWriter {
    std::ofstream out;
    struct Central {
        std::string name;
        uint32_t crc, comp, size, offset;
        uint16_t method;
    };
    std::vector<Central> entries;
    uint64_t at = 0;
    uint16_t dosTime = 0, dosDate = 0;

    static void put16(std::string& b, uint32_t v) { b += char(v & 0xFF), b += char(v >> 8 & 0xFF); }
    static void put32(std::string& b, uint32_t v) { put16(b, v & 0xFFFF), put16(b, v >> 16); }

    bool open(const fs::path& p) {
        out.open(p, std::ios::binary | std::ios::trunc);
        const std::time_t now = std::time(nullptr);
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &now);
#else
        localtime_r(&now, &tm);
#endif
        dosTime = uint16_t(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2);
        dosDate = uint16_t(std::max(tm.tm_year - 80, 0) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday);
        return bool(out);
    }
    bool add(const std::string& name, const std::string& data, std::string& err) {
        const uint32_t crc = uint32_t(crc32(0L, reinterpret_cast<const Bytef*>(data.data()), uInt(data.size())));
        std::string packed;
        uint16_t method = 0;
        z_stream z{};
        if (deflateInit2(&z, 9, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
            packed.resize(deflateBound(&z, uLong(data.size())));
            z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
            z.avail_in = uInt(data.size());
            z.next_out = reinterpret_cast<Bytef*>(packed.data());
            z.avail_out = uInt(packed.size());
            const int rc = deflate(&z, Z_FINISH);
            packed.resize(z.total_out);
            deflateEnd(&z);
            if (rc == Z_STREAM_END && packed.size() < data.size()) method = 8;
        }
        const std::string& body = method == 8 ? packed : data;
        if (at + body.size() + name.size() + 30 > 0xFFFFFFF0ull) return err = lang::text("MODPKG_OVER_4GIB"), false;
        std::string h;
        put32(h, 0x04034b50), put16(h, 20), put16(h, 0x0800), put16(h, method), put16(h, dosTime), put16(h, dosDate);
        put32(h, crc), put32(h, uint32_t(body.size())), put32(h, uint32_t(data.size()));
        put16(h, uint16_t(name.size())), put16(h, 0);
        h += name;
        entries.push_back({name, crc, uint32_t(body.size()), uint32_t(data.size()), uint32_t(at), method});
        out.write(h.data(), std::streamsize(h.size()));
        out.write(body.data(), std::streamsize(body.size()));
        at += h.size() + body.size();
        if (!out) return err = lang::text("MODPKG_WRITE_FAILED"), false;
        return true;
    }
    bool finish(std::string& err) {
        std::string cd;
        for (const Central& e : entries) {
            put32(cd, 0x02014b50), put16(cd, 20), put16(cd, 20), put16(cd, 0x0800), put16(cd, e.method);
            put16(cd, dosTime), put16(cd, dosDate), put32(cd, e.crc), put32(cd, e.comp), put32(cd, e.size);
            put16(cd, uint16_t(e.name.size())), put16(cd, 0), put16(cd, 0), put16(cd, 0), put16(cd, 0), put32(cd, 0);
            put32(cd, e.offset);
            cd += e.name;
        }
        std::string end;
        put32(end, 0x06054b50), put16(end, 0), put16(end, 0), put16(end, uint16_t(entries.size()));
        put16(end, uint16_t(entries.size())), put32(end, uint32_t(cd.size())), put32(end, uint32_t(at)), put16(end, 0);
        out.write(cd.data(), std::streamsize(cd.size()));
        out.write(end.data(), std::streamsize(end.size()));
        out.close();
        if (!out) return err = lang::text("MODPKG_FINISH_FAILED"), false;
        return true;
    }
};

bool readFile(const fs::path& p, std::string& data) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    data = ss.str();
    return bool(f) || f.eof();
}

// A .glb made from a game's files on this PC (rs_import / rs1_import / rl_import write their name as the glTF
// generator): those are never shipped (the mod names "rs:<name>", "rl:<model>" instead). Empty: fine.
std::string otherGame(const std::string& name, const std::string& data) {
    const std::string l = lower(name);
    if (l.size() < 4 || l.compare(l.size() - 4, 4, ".glb") != 0 || data.size() < 20 || data.compare(0, 4, "glTF") != 0) return {};
    const size_t len = std::min<size_t>(le32(reinterpret_cast<const uint8_t*>(data.data()) + 12), data.size() - 20);
    const std::string_view js(data.data() + 20, len);
    for (const char* tag : {"rs_import", "rs1_import", "rl_import"})
        if (js.find(tag) != std::string_view::npos) return lang::text("MODPKG_OTHER_GAME", {tag});
    return {};
}

// "mods/<mod>/mod.json" inside a mission: the mod's folder name, else ""
std::string shippedMod(const std::string& rel) {
    const std::string l = lower(rel);
    if (l.rfind("mods/", 0) != 0) return {};
    const size_t end = l.find('/', 5);
    return end != std::string::npos && l.substr(end) == "/mod.json" ? rel.substr(5, end - 5) : std::string();
}

// The missions pack's mod.lua: runs each mission's scripts\mission.lua (as leveleditor\_templates\my_missions)
constexpr const char* kPackScript =
    "-- A missions pack exported by Red Two: each mission is a folder in levels\\ (level.json, scripts, assets),\n"
    "-- listed in the Custom Missions room. A mission's own script, levels\\<folder>\\scripts\\mission.lua, returns a\n"
    "-- function that runs when the mission starts.\n"
    "\n"
    "events.on(\"level_start\", function(lv)\n"
    "    if lv.mod ~= mod.name then return end\n"
    "    local ok, run = pcall(require, \"levels.\" .. lv.folder .. \".scripts.mission\")\n"
    "    if not ok then return end  -- (no script)\n"
    "    if type(run) == \"function\" then run(lv) end\n"
    "end)\n";

std::mutex s_installMu;
std::set<std::string> s_waitLogged;  // (packages still being copied: logged once)

}  // namespace

// ---- mod_package.h ---------------------------------------------------------------------------
// every package waiting in one mods folder (caller holds s_installMu)
static int installFrom(const fs::path& root) {
    int handled = 0;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return 0;
    std::vector<fs::path> pkgs;
    for (const auto& e : fs::directory_iterator(root, ec)) {
        if (!e.is_regular_file(ec)) continue;
        if (lower(utf8Of(e.path().extension())) == std::string(".") + kExtension) pkgs.push_back(e.path());
    }
    std::sort(pkgs.begin(), pkgs.end());
    for (const fs::path& p : pkgs) {
        // a file written in the last 2 seconds may still be copying: next time
        const auto stamp = fs::last_write_time(p, ec);
        if (!ec && fs::file_time_type::clock::now() - stamp < std::chrono::seconds(2)) {
            if (s_waitLogged.insert(utf8Of(p)).second) plog("%s: just written, waiting for the copy to finish", utf8Of(p).c_str());
            continue;
        }
        s_waitLogged.erase(utf8Of(p));
        installOne(p, root);
        handled++;
    }
    return handled;
}

int installPending() {
    std::lock_guard lk(s_installMu);
    int handled = 0;
    std::vector<fs::path> roots = modlist::roots();
    if (const fs::path map = modlist::mapRoot(); !map.empty()) roots.push_back(map);  // (the running custom level's own)
    for (const fs::path& root : roots) handled += installFrom(root);
    if (handled) plog("%d package(s) handled", handled);
    return handled;
}

int installIn(const std::string& folder) {
    std::lock_guard lk(s_installMu);
    return installFrom(pathOf(folder));
}

std::vector<Result> results() {
    std::lock_guard lk(s_resMu);
    return s_results;
}

bool check(const std::string& packagePath, Result& info) {
    const fs::path pkg = pathOf(packagePath);
    info = {};
    info.package = utf8Of(pkg.filename());
    info.when = nowText();
    plog("--- check %s ---", packagePath.c_str());
    Zip zip;
    Checked c;
    std::string err;
    info.ok = zip.open(pkg, err) && examine(zip, pkg, info, c, err);
    info.message = info.ok ? lang::text("MODPKG_FINE") : err;
    plog("  %s", info.message.c_str());
    return info.ok;
}

bool exportMission(const ExportRequest& rq, ExportResult& res, std::string& err) {
    res = {};
    plog("--- export %s (%s) ---", rq.folder.c_str(), rq.levelDir.c_str());
    const fs::path dir = pathOf(rq.levelDir);
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return err = lang::text("MODPKG_EXPORT_FOLDER_GONE"), plog("  %s", err.c_str()), false;
    const std::string id = cleanId(rq.id.empty() ? rq.folder : rq.id);
    const std::string folder = rq.folder;
    if (id.empty() || folder.empty() || !badPath(folder).empty() || folder.find('/') != std::string::npos)
        return err = lang::text("MODPKG_EXPORT_NO_NAME"), plog("  %s", err.c_str()), false;

    // the files: the mission's folder (as tools\pack_r2mod.py: no "_" or "." folders), then the extra ones
    struct File {
        std::string zipName;
        fs::path host;
    };
    std::vector<File> files;
    std::set<std::string> names;
    const std::string base = "levels/" + folder + "/";
    for (auto it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string leaf = utf8Of(it->path().filename());
        if (it->is_directory(ec)) {
            if (!leaf.empty() && (leaf[0] == '_' || leaf[0] == '.')) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        std::string rel = utf8Of(fs::relative(it->path(), dir, ec));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        if (!leaf.empty() && leaf[0] == '.') continue;
        if (std::string why = badPath(base + rel); !why.empty()) {
            res.notes.push_back(lang::text("MODPKG_LEFT_OUT", {rel, why}));
            continue;
        }
        if (std::string why = badKind(rel); !why.empty()) {
            res.notes.push_back(lang::text("MODPKG_LEFT_OUT", {rel, why}));
            continue;
        }
        files.push_back({base + rel, it->path()});
        names.insert(lower(base + rel));
    }
    if (ec) return err = lang::text("MODPKG_EXPORT_FOLDER_UNREADABLE", {ec.message()}), plog("  %s", err.c_str()), false;
    for (const ExportFile& x : rq.extra) {
        const std::string zn = base + x.zipPath;
        if (names.count(lower(zn))) continue;
        if (!badPath(zn).empty() || !badKind(zn).empty()) {
            res.notes.push_back(lang::text("MODPKG_LEFT_OUT", {x.zipPath, lang::text("MODPKG_NOT_ALLOWED_FILE")}));
            continue;
        }
        files.push_back({zn, pathOf(x.hostPath)});
        names.insert(lower(zn));
    }
    // a mod in its mods\ without a mod.json gets one (written from its folder: shippedMod below)
    for (size_t i = 0, n = files.size(); i < n; i++) {
        const std::string rel = files[i].zipName.substr(base.size());
        const std::string json = rel.substr(0, rel.rfind('/') == std::string::npos ? 0 : rel.rfind('/')) + "/mod.json";
        if (shippedMod(json).empty() || !names.insert(lower(base + json)).second) continue;
        const fs::path host = files[i].host.parent_path() / "mod.json";
        files.push_back({base + json, host});
    }
    if (!names.count(lower(base + "level.json"))) return err = lang::text("MODPKG_EXPORT_NO_LEVEL"), plog("  %s", err.c_str()), false;
    if (files.size() + 3 > kMaxFiles) return err = lang::text("MODPKG_TOO_MANY_FILES", {std::to_string(kMaxFiles)}), plog("  %s", err.c_str()), false;

    // mod.json
    nlohmann::json mj = nlohmann::json::object();
    mj["name"] = rq.name.empty() ? folder : rq.name;
    mj["id"] = id;
    mj["type"] = "missions";
    mj["version"] = rq.version.empty() ? "1.0.0" : rq.version;
    if (!rq.author.empty()) mj["author"] = rq.author;
    mj["description"] = rq.description;
    mj["game_version"] = rq.gameVersion;
    mj["api_version"] = rq.apiVersion;
    mj["dependencies"] = nlohmann::json::array();
    if (!rq.needs.empty()) mj["needs"] = rq.needs;

    const fs::path outDir = pathOf(mods::userDir()) / "exports";
    fs::create_directories(outDir, ec);
    std::string ver = mj["version"].get<std::string>();
    for (char& c : ver)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-' && c != '_') c = '_';
    const fs::path out = outDir / pathOf(id + "-" + ver + "." + kExtension);
    fs::path part = out;
    part += ".part";

    ZipWriter zw;
    if (!zw.open(part)) return err = lang::text("MODPKG_CANNOT_WRITE", {utf8Of(part)}), plog("  %s", err.c_str()), false;
    bool ok = zw.add("mod.json", mj.dump(2) + "\n", err) && zw.add("mod.lua", kPackScript, err);
    uint64_t total = 0;
    bool thumb = false;
    for (const File& f : files) {
        if (!ok) break;
        // (a mod the mission ships, mods\<mod>\mod.json: complete, as a package's own is)
        const std::string mod = shippedMod(f.zipName.substr(base.size()));
        std::string data = mod.empty() ? std::string() : modlist::completeManifest(f.host.parent_path(), mod);
        if (data.empty() && !readFile(f.host, data)) {
            res.notes.push_back(lang::text("MODPKG_LEFT_OUT", {f.zipName.substr(base.size()), lang::text("MODPKG_UNREADABLE")}));
            continue;
        }
        const std::string rel = f.zipName.substr(base.size());
        if (std::string why = otherGame(rel, data); !why.empty()) {
            res.notes.push_back(lang::text("MODPKG_LEFT_OUT", {rel, why}));
            continue;
        }
        if (data.size() > kMaxFileBytes) {
            res.notes.push_back(lang::text("MODPKG_LEFT_OUT", {rel, lang::text("MODPKG_BIGGER_64")}));
            continue;
        }
        if (lower(rel).size() > 4 && lower(rel).compare(rel.size() - 4, 4, ".lua") == 0 && data.size() > kMaxLuaBytes) {
            res.notes.push_back(lang::text("MODPKG_LEFT_OUT", {rel, lang::text("MODPKG_SCRIPT_BIGGER_1")}));
            continue;
        }
        if ((total += data.size()) > kMaxTotalBytes) {
            ok = false, err = lang::text("MODPKG_EXPORT_TOO_BIG");
            break;
        }
        ok = zw.add(f.zipName, data, err);
        res.files++;
        if (ok && lower(rel) == "thumbnail.png" && !thumb) ok = zw.add("thumbnail.png", data, err), thumb = true;
    }
    ok = ok && zw.finish(err);
    if (!ok) {
        zw.out.close();
        fs::remove(part, ec);
        plog("  FAILED: %s", err.c_str());
        return false;
    }
    fs::remove(out, ec);
    fs::rename(part, out, ec);
    if (ec) return err = lang::text("MODPKG_EXPORT_PLACE_FAILED", {ec.message()}), plog("  %s", err.c_str()), false;
    res.path = utf8Of(out);
    res.bytes = total;
    for (const std::string& n : res.notes) plog("  note: %s", n.c_str());
    // the package as an installer would see it
    Result seen;
    if (!check(res.path, seen)) {
        err = lang::text("MODPKG_EXPORT_CHECK_FAILED", {seen.message});
        fs::remove(out, ec);
        res.path.clear();
        return false;
    }
    plog("  OK: %s (%zu files of the mission, %s)", res.path.c_str(), res.files, sizeText(total).c_str());
    return true;
}

std::string logFile() { return utf8Of(logPath()); }

}  // namespace rt::modpkg
