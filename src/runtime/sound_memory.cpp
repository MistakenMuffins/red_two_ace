// Sound with no memory limit: every sound loaded once at boot, samples in an unlimited sample
// memory (sound_memory.h). Read from the game's code (build/windows/gen/code_062.cpp, 2026-12-02):
//
//   audio/data (in Rogue2/data.dat, named by Rogue2/data.dir) starts with a header the game keeps
//   in memory at [kSoundTables] (pointers relocated): +4 the project table (count, then a pointer
//   per project), +8 the load lists (29: boot 0, missions, Music Hall 28; each {groups, projects}).
//   A project (0x34 bytes): +0/+4 proj (file offset, size), +8/+C pool, +0x10/+0x14 sdir,
//   +0x18/+0x1C samples, +0x20/+0x24 optional, +0x28 song count, +0x2C songs (12 bytes each:
//   offset, size, u16 group, u16 song), +0x30 its u16 group ids (0xFFFF ends them).
//   A loaded project is a 0x1C-byte slot at kSoundMixer + n * 0x1C (count: byte kSoundSlotCount):
//   +0 proj, +4 pool, +8 sdir, +0xC optional, +0x10 u16 project, +0x18 its group list.
//   A loaded song is a 12-byte entry at kSongTable (count: kSongCount, room 128): u16 group,
//   u16 song, data, +8 flag (0 boot / resident, 1 level: freed by LevelSoundUnload).
//   sndPushGroup 0x8001CC50(proj, group, samples, sdir, pool) registers a group (MusyX's stack
//   holds 128) and uploads its samples with aramStoreData 0x80026638(src = samples + offset, len).
//
// The samples never go to guest memory here: each project gets a stand-in samples address
// (kSamplesTag + its offset in audio/data, an address no guest memory has), which MusyX only keeps
// and adds sample offsets to; hle_AramStoreData copies from the host's copy of audio/data instead.
// So no project's samples buffer is ever freed under a later push (MusyX's sample directories
// point duplicate samples at the first project that had them: the craft sound bank's garbling).
#include "sound_memory.h"
#include "control.h"

#include "custom_mission.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "hw/musyx_dsp.h"
#include "runtime.h"
#include "savestate.h"

#include <algorithm>

#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>

namespace rt {
namespace soundmem {
namespace {

constexpr u32 kSamplesTag = 0x90000000u;  // stand-in samples address: kSamplesTag + offset in audio/data
constexpr u32 kSampleMax = 64u << 20;     // one upload at most (MusyX's largest sample is far smaller)
constexpr u32 kSlotSize = 0x1C, kSlotRoom = 64, kSongRoom = 128, kGroupRoom = 128;

bool s_resident = false;
std::vector<u8> s_audio;  // audio/data, kept: the samples' source (hle_AramStoreData)
u32 s_sampleTop = 0;      // next free sample memory byte (0: not started)

// Which songs the game itself may start: the ones its own loading would have loaded, so a song it
// asks for that stayed silent on the GameCube stays silent here (2026-12-02: the Sound Test level's
// script cues the end titles, which its load never loaded). The boot set (load list 0) always; the
// running level's songs, worked out as LevelSoundLoad 0x7FD4965C picks them (levelSongs); every
// song while the Music Hall is open. Mods (music.play, a Lua screen's music) can start any song.
constexpr gaddr::GameAddr kLevelPlayType{0x7FDE8284u};  // word: LevelSoundLoad reads the scripts' songs only for 0 and 4
constexpr gaddr::GameAddr kLevelSoundList{0x7FDDB934u};  // u16 per level: its load list (0xFFFF: no sound)
std::unordered_set<u32> s_bootSongs, s_levelSongs;  // group << 16 | song
bool s_hall = false;
u32 s_modSong = 0xFFFFFFFFu;                  // the last song a mod asked for

u32 songKey(u32 group, u32 song) { return (group & 0xFFFF) << 16 | (song & 0xFFFF); }

u32 be32(const u8* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }

// A file on the disc by its path ("Rogue2/data.dat"): the FST (disc header +0x424 / +0x428).
bool discFile(const std::string& path, u64& off, u32& len) {
    u8 h[8];
    if (!discRead(0x424, h, 8)) return false;
    const u32 fstOff = be32(h), fstSize = be32(h + 4);
    if (fstSize < 12 || fstSize > 16u << 20) return false;
    std::vector<u8> fst(fstSize);
    if (!discRead(fstOff, fst.data(), fstSize)) return false;
    const u32 count = be32(&fst[8]);
    if (u64(count) * 12 > fstSize) return false;
    const char* names = reinterpret_cast<const char*>(fst.data()) + count * 12;
    const size_t namesLen = fstSize - count * 12;
    auto name = [&](u32 i) -> std::string {
        const u32 o = be32(&fst[i * 12]) & 0xFFFFFF;
        if (o >= namesLen) return {};
        return std::string(names + o, strnlen(names + o, namesLen - o));
    };
    // walk: a directory entry's +8 is the index after its last child
    u32 i = 1, end = count;
    size_t at = 0;
    while (at <= path.size()) {
        const size_t slash = path.find('/', at);
        const std::string part = path.substr(at, slash == std::string::npos ? std::string::npos : slash - at);
        bool found = false;
        while (i < end) {
            const bool dir = fst[i * 12] != 0;
            const u32 next = dir ? be32(&fst[i * 12 + 8]) : i + 1;
            if (name(i) == part) {
                found = true;
                if (slash == std::string::npos) {
                    if (dir) return false;
                    off = be32(&fst[i * 12 + 4]), len = be32(&fst[i * 12 + 8]);
                    return true;
                }
                if (!dir) return false;
                end = next, i = i + 1;
                break;
            }
            i = next;
        }
        if (!found || slash == std::string::npos) return false;
        at = slash + 1;
    }
    return false;
}

// audio/data from the disc: Rogue2/data.dir (text lines "name offset length attrib depth") names
// its place in Rogue2/data.dat
bool readAudio() {
    u64 datOff = 0, dirOff = 0;
    u32 datLen = 0, dirLen = 0;
    if (!discFile("Rogue2/data.dat", datOff, datLen) || !discFile("Rogue2/data.dir", dirOff, dirLen) || dirLen > 1u << 20) {
        logf("sound", "boot load: Rogue2/data.dat / data.dir not found on the disc");
        return false;
    }
    std::string dir(dirLen, '\0');
    if (!discRead(dirOff, dir.data(), dirLen)) return false;
    u32 off = 0, len = 0;
    for (size_t at = 0; at < dir.size();) {
        size_t eol = dir.find('\n', at);
        if (eol == std::string::npos) eol = dir.size();
        const std::string line = dir.substr(at, eol - at);
        at = eol + 1;
        if (line.compare(0, 11, "audio/data ") != 0) continue;
        char* p = nullptr;
        off = u32(std::strtoul(line.c_str() + 11, &p, 10));
        len = u32(std::strtoul(p, nullptr, 10));
        break;
    }
    if (!len || u64(off) + len > datLen) {
        logf("sound", "boot load: audio/data not in Rogue2/data.dir");
        return false;
    }
    s_audio.resize(len);
    if (!discRead(datOff + off, s_audio.data(), len)) {
        s_audio.clear();
        return false;
    }
    return true;
}

// bytes between the host and guest memory (MEM1 directly, the VM region byte by byte)
void toGuest(u32 a, const u8* src, u32 n) {
    if (isMem1(a) && isMem1(a + n - 1)) std::memcpy(g_base + a, src, n);
    else
        for (u32 i = 0; i < n; i++) wr8(a + i, src[i]);
}
void fromGuest(u32 a, u8* dst, u32 n) {
    if (isMem1(a) && isMem1(a + n - 1)) std::memcpy(dst, g_base + a, n);
    else
        for (u32 i = 0; i < n; i++) dst[i] = u8(rd8(a + i));
}
// a guest copy of part of audio/data in the game's heap (kept for good: MusyX reads it)
u32 guestCopy(Ctx& c, u32 off, u32 size) {
    if (!size || u64(off) + size > s_audio.size()) return 0;
    const u32 p = ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = size, t.r[4] = 8; }, gfn::HeapAlloc);
    if (!p) return 0;
    toGuest(p, s_audio.data() + off, size);
    return p;
}

// A load list's songs: the songs of its projects whose group is in its groups (as SoundBanksLoad
// 0x7FD490F0 picks them). groups / projects: u16 lists, 0xFFFF ends them.
void listSongs(u32 groups, u32 projects, std::unordered_set<u32>& out) {
    const u32 header = rd32(gaddr::kSoundTables);
    const u32 table = header ? rd32(header + 4) : 0;
    const u32 n = table ? rd32(table) : 0;
    for (u32 j = 0; projects && j < 64; j++) {
        const u32 k = rd16(projects + j * 2);
        if (k == 0xFFFF) break;
        if (k >= n) continue;
        const u32 p = rd32(table + 4 + k * 4);
        const u32 count = rd32(p + 0x28), songs = rd32(p + 0x2C);
        for (u32 i = 0; i < count && songs; i++) {
            const u32 g = rd16(songs + i * 12 + 8);
            for (u32 x = 0; groups && x < 256; x++) {
                const u32 lg = rd16(groups + x * 2);
                if (lg == 0xFFFF) break;
                if (lg == g) {
                    out.insert(songKey(g, rd16(songs + i * 12 + 10)));
                    break;
                }
            }
        }
    }
}

// Is (group, song) among the songs of a u16 project list's projects?
bool inProjects(u32 projects, u32 group, u32 song) {
    const u32 header = rd32(gaddr::kSoundTables);
    const u32 table = header ? rd32(header + 4) : 0;
    const u32 n = table ? rd32(table) : 0;
    for (u32 j = 0; projects && j < 64; j++) {
        const u32 k = rd16(projects + j * 2);
        if (k == 0xFFFF) break;
        if (k >= n) continue;
        const u32 p = rd32(table + 4 + k * 4);
        const u32 count = rd32(p + 0x28), songs = rd32(p + 0x2C);
        for (u32 i = 0; i < count && songs; i++)
            if (rd16(songs + i * 12 + 8) == group && rd16(songs + i * 12 + 10) == song) return true;
    }
    return false;
}

// The songs LevelSoundLoad 0x7FD4965C would load for the level starting (read from its code,
// 2026-12-02): (1) for play type 0 and 4 only, each music cue in the level's parts' cue lists
// (LevelPartCount? 0x7FC084A8, LevelPartMusicCues? 0x7FC22EE8: s16 cue + 1, a negative one ends
// a list) that is a song of load list 2's projects; (2) for every play type, the level's own load
// list (kLevelSoundList) by the SoundBanksLoad rule. A level without a load list loads nothing.
void levelSongs(Ctx& c) {
    s_levelSongs.clear();
    const u32 level = u32(cmission::gameLevel());  // (a custom mission's 99: its host)
    const u32 entry = rd16(kLevelSoundList + level * 2);
    const u32 header = rd32(gaddr::kSoundTables);
    const u32 lists = header ? rd32(header + 8) : 0;
    if (entry == 0xFFFF || !lists) return;
    const u32 type = rd32(kLevelPlayType);
    if (type == 0 || type == 4) {
        const u32 missionProjects = rd32(rd32(lists + 0xC) + 4);
        const s32 parts = s32(::rt::control::guestCall(c, [](Ctx&) {}, gfn::LevelPartCount));
        for (s32 part = 0; part < parts && part < 64; part++) {
            const u32 cues = ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = level, t.r[4] = u32(part); }, gfn::LevelPartMusicCues);
            for (u32 i = 0; cues && i < 256; i++) {
                const s32 v = s16(rd16(cues + i * 2));
                if (v < 0) break;
                const u32 e = gaddr::kMusicCueTable + ((u32(v - 1) << 2) & 0x3FFFC);
                const u32 g = rd16(e), song = rd16(e + 2);
                if (inProjects(missionProjects, g, song)) s_levelSongs.insert(songKey(g, song));
            }
        }
    }
    const u32 list = rd32(lists + 4 + entry * 4);
    if (list) listSongs(rd32(list), rd32(list + 4), s_levelSongs);
}

// Every project, group and song, at boot (from hle_SoundSystemInit, right after the game's own
// boot load, which was given empty lists).
bool loadAll(Ctx& c) {
    const u32 header = rd32(gaddr::kSoundTables);
    const u32 projects = header ? rd32(header + 4) : 0;
    const u32 n = projects ? rd32(projects) : 0;
    if (!n || n > kSlotRoom) {
        logf("sound", "boot load: no sound project table at [%08X]", u32(gaddr::kSoundTables));
        return false;
    }
    if (!readAudio()) return false;
    u32 groups = 0, songs = 0, failed = 0;
    for (u32 k = 0; k < n; k++) {
        const u32 p = rd32(projects + 4 + k * 4);
        const u32 proj = guestCopy(c, rd32(p + 0x00), rd32(p + 0x04));
        const u32 pool = guestCopy(c, rd32(p + 0x08), rd32(p + 0x0C));
        const u32 sdir = guestCopy(c, rd32(p + 0x10), rd32(p + 0x14));
        const u32 opt = guestCopy(c, rd32(p + 0x20), rd32(p + 0x24));
        const u32 samples = kSamplesTag + rd32(p + 0x18);
        const u32 list = rd32(p + 0x30);
        if (!proj || !pool || !sdir) {
            logf("sound", "boot load: project %u: no heap for its buffers", k);
            return false;
        }
        // the game's slot for it, as its own load fills one
        const u32 slot = rd8(gaddr::kSoundSlotCount);
        if (slot >= kSlotRoom) return false;
        const u32 s = gaddr::kSoundMixer + slot * kSlotSize;
        wr32(s + 0x00, proj), wr32(s + 0x04, pool), wr32(s + 0x08, sdir), wr32(s + 0x0C, opt);
        wr16(s + 0x10, k), wr32(s + 0x18, list);
        wr8(gaddr::kSoundSlotCount, slot + 1);
        // its groups: samples to the sample memory (hle_AramStoreData)
        for (u32 i = 0; list && i < 256; i++) {
            const u32 g = rd16(list + i * 2);
            if (g == 0xFFFF) break;
            if (groups >= kGroupRoom) {
                logf("sound", "boot load: MusyX's group stack is full (%u): group %u of project %u left out", kGroupRoom, g, k);
                failed++;
                continue;
            }
            const u32 ok = ::rt::control::guestCall(
                c, [&](Ctx& t) { t.r[3] = proj, t.r[4] = g, t.r[5] = samples, t.r[6] = sdir, t.r[7] = pool; }, gfn::sndPushGroup);
            if (ok & 0xFF) groups++;
            else {
                logf("sound", "boot load: sndPushGroup refused group %u of project %u", g, k);
                failed++;
            }
        }
        // its songs, resident
        const u32 count = rd32(p + 0x28), table = rd32(p + 0x2C);
        for (u32 i = 0; i < count && table; i++) {
            const u32 e = table + i * 12;
            const u32 at = rd32(gaddr::kSongCount);
            if (at >= kSongRoom) {
                logf("sound", "boot load: song table full (%u): song %u of group %u left out", kSongRoom, rd16(e + 10), rd16(e + 8));
                failed++;
                continue;
            }
            const u32 data = guestCopy(c, rd32(e), rd32(e + 4));
            if (!data) {
                failed++;
                continue;
            }
            const u32 slotAt = gaddr::kSongTable + at * 12;
            wr16(slotAt + 0, rd16(e + 8)), wr16(slotAt + 2, rd16(e + 10)), wr32(slotAt + 4, data), wr32(slotAt + 8, 0);
            wr32(gaddr::kSongCount, at + 1);
            songs++;
        }
    }
    logf("sound", "boot load: %u projects, %u groups, %u songs resident; %u KiB of samples in the sample memory%s", n, groups, songs,
         sampleBytes() / 1024, failed ? " (some left out, see above)" : "");
    return true;
}

}  // namespace

bool resident() { return s_resident; }
void allowSong(u32 group, u32 song) { s_modSong = songKey(group, song); }
u32 sampleBytes() { return s_sampleTop ? s_sampleTop - aramGameSize() : 0; }

// A state made in another level (or in the Music Hall) loads that level's songs with it: before, the
// songs stayed the ones of the level running at the load, so its music stayed silent.
void saveState(state::Writer& w) {
    std::vector<u32> songs(s_levelSongs.begin(), s_levelSongs.end());
    w.vec(songs);
    w.pod(s_hall), w.pod(s_modSong);
}
void loadState(state::Reader& r) {
    std::vector<u32> songs;
    r.vec(songs);
    if (r.ok) {
        logf("sound", "save state: %zu songs of its level (were %zu)", songs.size(), s_levelSongs.size());
        s_levelSongs = std::unordered_set<u32>(songs.begin(), songs.end());
    }
    r.pod(s_hall), r.pod(s_modSong);
}

}  // namespace soundmem

// --- hooks (config/GSWE64/hooks.txt) ---------------------------------------------------------------

// SoundSystemInit? 0x7FD49254(mode r3): 0 starts MusyX, 1 loads the boot set (list 0), < 0 both.
// The boot set's lists are emptied for the game's own load, then everything is loaded.
void hle_SoundSystemInit(Ctx& c) {
    const s32 mode = s32(c.r[3]);
    if (mode != 1 && mode >= 0) {
        gfn::SoundSystemInit_orig(c);
        return;
    }
    const u32 header = rd32(gaddr::kSoundTables);
    const u32 lists = header ? rd32(header + 8) : 0;
    const u32 boot = lists ? rd32(lists + 4) : 0;
    const u32 empty = ::rt::control::guestCall(c, [](Ctx& t) { t.r[3] = 32, t.r[4] = 8; }, gfn::HeapAlloc);
    if (!boot || !empty) {
        logf("sound", "boot load: no boot list at [%08X]; the game loads its own", u32(gaddr::kSoundTables));
        gfn::SoundSystemInit_orig(c);
        return;
    }
    const u32 groups = rd32(boot), projects = rd32(boot + 4);
    soundmem::listSongs(groups, projects, soundmem::s_bootSongs);
    wr32(empty, 0xFFFFFFFFu);
    wr32(boot, empty), wr32(boot + 4, empty);
    gfn::SoundSystemInit_orig(c);
    wr32(boot, groups), wr32(boot + 4, projects);
    // Everything runs on the game thread's own context c (guestCall saves and restores it): a copy
    // of it ran the game's code beside the real one, and the first interrupt taken in there (the
    // DSP's frame) ran on the real one's stack and crashed the boot (2026-12-02).
    const u32 ret = c.r[3];
    soundmem::s_resident = soundmem::loadAll(c);
    if (!soundmem::s_resident) {  // the game's own boot load, as before
        logf("sound", "boot load failed: the game's own sound loading is used (levels load their sounds)");
        ::rt::control::guestCall(c, [](Ctx& x) { x.r[3] = 1; }, gfn::SoundSystemInit_orig);
    }
    ::rt::control::guestCall(c, [&](Ctx& x) { x.r[3] = empty; }, gfn::HeapFree);
    c.r[3] = ret;
}

// LevelSoundLoad 0x7FD4965C: everything is loaded; only its last step stays (the music request flag
// cleared). The loaded level (u16 kSoundLevel) stays 0xFFFF, so LevelSoundUnload 0x7FD4A4B4 only
// stops the music, as it does for a level without sounds.
void hle_LevelSoundLoad(Ctx& c) {
    if (!soundmem::resident()) {
        gfn::LevelSoundLoad_orig(c);
        return;
    }
    wr8(gaddr::kMusicRequested, 0);
    soundmem::levelSongs(c);
    logf("sound", "level %u (play type %u): %zu songs of its own; %u KiB of samples", rd32(gaddr::kCurrentLevel),
         rd32(soundmem::kLevelPlayType), soundmem::s_levelSongs.size(), soundmem::sampleBytes() / 1024);
}

// MusicHallLoad? 0x7FD4AB34 / MusicHallUnload? 0x7FD4ADD0 (ArtworkScreen::Update, the Music Hall):
// load list 28 (every music project) on the way in, pop and free everything on the way out.
// Every song is resident: neither has anything to do.
void hle_MusicHallLoad(Ctx& c) {
    soundmem::s_hall = true;
    if (!soundmem::resident()) gfn::MusicHallLoad_orig(c);
}
void hle_MusicHallUnload(Ctx& c) {
    soundmem::s_hall = false;
    if (!soundmem::resident()) gfn::MusicHallUnload_orig(c);
}

// SongStart? 0x7FD4B190(group r3, song r4, params r5) -> r3 (-1: not loaded, nothing plays). A
// song the game's own loading would not have loaded answers -1 as it did (see s_bootSongs).
void hle_SongStart(Ctx& c) {
    using namespace soundmem;
    const u32 key = songKey(c.r[3], c.r[4]);
    if (s_resident && !s_hall && key != s_modSong && !s_bootSongs.count(key) && !s_levelSongs.count(key)) {
        static u32 lastKey = 0xFFFFFFFFu;
        if (key != lastKey) logf("sound", "song %u/%u stays silent: the game's own loading would not have loaded it", key >> 16, key & 0xFFFF);
        lastKey = key;
        c.r[3] = 0xFFFFFFFFu;
        return;
    }
    gfn::SongStart_orig(c);
}

// aramStoreData 0x80026638(src r3, len r4) -> ARAM address r3: MusyX's sample upload. Every sample
// goes to the sample memory above the game's 16 MiB; the game's own 16 MiB keeps only its VM pages
// and the music / voice streams. src is a project's stand-in address (boot load) or guest memory.
void hle_AramStoreData(Ctx& c) {
    using namespace soundmem;
    const u32 src = c.r[3], len = u32((u64(c.r[4]) + 31) & ~31ull);
    const u32 at = s_sampleTop ? s_sampleTop : aramGameSize();
    if (len > kSampleMax || !aramCommit(at + len)) {
        static u32 fails = 0;
        if (fails++ < 20) logf("sound", "sample of %u bytes from %08X not stored: no host memory for the sample memory", len, src);
        c.r[3] = 0;
        return;
    }
    if (src >= kSamplesTag) {
        // a project's samples: from the host copy of audio/data. The length is rounded up to 32 bytes, so the
        // last sample of audio/data can reach past its end: that part stays zeros (fresh sample memory).
        const u64 off = src - kSamplesTag;
        const u64 n = off < s_audio.size() ? std::min<u64>(len, s_audio.size() - off) : 0;
        if (n) std::memcpy(aramBase() + at, s_audio.data() + off, size_t(n));
        if (n < len) {
            static u32 short_ = 0;
            if (short_++ < 20) logf("sound", "sample at %08X: %u of its %u bytes in audio/data (rest silent)", src, u32(n), len);
        }
    } else if (src >= kVmBase && u64(src) + len <= kGuestRamEnd) {
        fromGuest(src, aramBase() + at, len);  // a sample in guest memory (none of the game's now; mods later)
    } else {
        logf("sound", "sample of %u bytes from %08X: not guest memory (stored silent)", len, src);
    }
    s_sampleTop = at + len;
    c.r[3] = at;
}

// aramRemoveData 0x800266A0(addr r3, len r4): a sample freed. The sample memory keeps its samples
// (everything stays loaded); below 16 MiB (none of ours) the game's stack pointer goes down as before.
void hle_AramRemoveData(Ctx& c) {
    if (c.r[3] < aramGameSize()) gfn::AramRemoveData_orig(c);
}

}  // namespace rt
