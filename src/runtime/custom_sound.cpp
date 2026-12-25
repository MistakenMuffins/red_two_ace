// Custom sound files: see custom_sound.h (and OBJECT-JSON.md section 16 "Custom sounds").
#include "custom_sound.h"
#include "game_addrs.h"
#include "runtime.h"

#include <SDL3/SDL_audio.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>

namespace rt::csound {
namespace {
namespace fs = std::filesystem;

constexpr int kRate = 32000;        // samples are kept at the DSP's usual rate (stepped to the block's rate in mix)
constexpr size_t kMaxVoices = 32;   // playing at once (more: the oldest stops)
constexpr size_t kMaxBytes = 64u << 20;  // one file's samples, converted (about 8 minutes)
constexpr gaddr::GameAddr kPlayerPtr = gaddr::kPlayer;

struct Sample {
    std::vector<s16> pcm;  // stereo, kRate
};
struct Voice {
    std::shared_ptr<const Sample> s;
    double at = 0;      // frame position (fractional)
    float gl = 1, gr = 1;
};

std::mutex s_mu;  // (play from the game thread, mix from push: the same thread today, guarded anyway)
std::map<std::string, fs::path> s_files;
std::map<std::string, std::shared_ptr<const Sample>> s_loaded;  // by name; null: failed (logged once)
std::vector<Voice> s_voices;


std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

std::shared_ptr<const Sample> load(const std::string& name) {
    if (const auto it = s_loaded.find(name); it != s_loaded.end()) return it->second;
    std::shared_ptr<const Sample> out;
    const auto f = s_files.find(name);
    if (f != s_files.end()) {
        const std::string path = utf8Of(f->second);
        SDL_AudioSpec spec{};
        Uint8* raw = nullptr;
        Uint32 len = 0;
        if (!SDL_LoadWAV(path.c_str(), &spec, &raw, &len)) {
            logf("sound", "%s: cannot read it as a WAV file: %s", path.c_str(), SDL_GetError());
        } else {
            const SDL_AudioSpec want{SDL_AUDIO_S16, 2, kRate};
            Uint8* conv = nullptr;
            int convLen = 0;
            if (!SDL_ConvertAudioSamples(&spec, raw, int(len), &want, &conv, &convLen)) {
                logf("sound", "%s: cannot convert it: %s", path.c_str(), SDL_GetError());
            } else if (size_t(convLen) > kMaxBytes) {
                logf("sound", "%s: too long (%d bytes as 16-bit stereo; at most %zu)", path.c_str(), convLen, kMaxBytes);
            } else {
                auto s = std::make_shared<Sample>();
                s->pcm.assign(reinterpret_cast<const s16*>(conv), reinterpret_cast<const s16*>(conv) + convLen / 2);
                logf("sound", "%s: loaded, %.2f s", path.c_str(), double(s->pcm.size() / 2) / kRate);
                out = std::move(s);
            }
            SDL_free(conv);
            SDL_free(raw);
        }
    }
    s_loaded[name] = out;
    return out;
}

// the listener: the game camera's position (+0xA8) and its left row (+0x84), else the player's craft
bool listener(double pos[3], double left[3]) {
    for (const u32 obj : {rd32(gaddr::kCameraPtr), rd32(kPlayerPtr)}) {
        if (!guestPtr(obj)) continue;
        bool ok = true;
        for (u32 k = 0; k < 3; k++) {
            pos[k] = pkf(obj + 0xA8 + 4 * k), left[k] = pkf(obj + 0x84 + 4 * k);
            ok = ok && std::isfinite(pos[k]) && std::isfinite(left[k]) && std::fabs(pos[k]) < 1e7;
        }
        if (ok) return true;
    }
    return false;
}
}  // namespace

void setFiles(const std::map<std::string, fs::path>& files) {
    std::lock_guard lk(s_mu);
    // a name whose file changed loads again
    for (auto it = s_loaded.begin(); it != s_loaded.end();) {
        const auto f = files.find(it->first);
        const auto was = s_files.find(it->first);
        if (f == files.end() || was == s_files.end() || f->second != was->second) it = s_loaded.erase(it);
        else ++it;
    }
    s_files = files;
}

void addFile(const std::string& name, const fs::path& path) {
    std::lock_guard lk(s_mu);
    if (const auto f = s_files.find(name); f != s_files.end() && f->second != path) s_loaded.erase(name);
    s_files[name] = path;
}

bool exists(const std::string& name) {
    std::lock_guard lk(s_mu);
    return s_files.count(name) != 0;
}

bool play(const std::string& name, double volume, const double* pos, double range) {
    std::lock_guard lk(s_mu);
    const std::shared_ptr<const Sample> s = load(name);
    if (!s || s->pcm.empty()) return false;
    double gain = std::clamp(std::isfinite(volume) ? volume : 1.0, 0.0, 4.0), pan = 0;  // pan -1 left .. 1 right
    double lp[3], left[3];
    if (pos && listener(lp, left)) {
        double d[3], dist = 0;
        for (int k = 0; k < 3; k++) d[k] = pos[k] - lp[k], dist += d[k] * d[k];
        dist = std::sqrt(dist);
        if (!(range > 0)) range = 3000;
        gain *= std::pow(std::clamp(1.0 - dist / range, 0.0, 1.0), 2.0);  // (falls off fast, as the game's 3D sounds)
        const double ll = std::sqrt(left[0] * left[0] + left[1] * left[1] + left[2] * left[2]);
        if (dist > 1e-3 && ll > 1e-6) pan = -std::clamp((d[0] * left[0] + d[1] * left[1] + d[2] * left[2]) / (dist * ll), -1.0, 1.0) * 0.8;
    }
    if (gain <= 0.001) return true;  // (out of hearing: played, silently)
    if (s_voices.size() >= kMaxVoices) s_voices.erase(s_voices.begin());
    Voice v;
    v.s = s;
    v.gl = float(gain * std::min(1.0, 1.0 - pan));
    v.gr = float(gain * std::min(1.0, 1.0 + pan));
    s_voices.push_back(std::move(v));
    return true;
}

// The game's own sound effects volume (Options > Sound Settings, 0-127, the options block +0x651 after music +0x650;
// game.volume("fx")), read at every mix so a change in the menu applies at once (2026-12-09: the RS missile sound
// stayed loud after he lowered the game's sounds). As a gain: (v / 127)^2, a guess at MusyX's volume curve (not
// decoded); 127 = as the file is. The launcher's master volume is applied after (audio.cpp).
float fxVolumeGain() {
    constexpr gaddr::GameAddr kFxVolume{gaddr::kProgress.usa, 0x651};
    const u32 v = (peekGuest32(kFxVolume & ~3u) >> (24 - 8 * (kFxVolume & 3))) & 0xFF;
    if (v > 127) return 1.f;  // (not set up yet)
    const float f = float(v) / 127.f;
    return f * f;
}

bool mix(std::vector<s16>& out, u32 frames, u32 rate) {
    std::lock_guard lk(s_mu);
    if (s_voices.empty() || !rate) return false;
    const float fx = fxVolumeGain();
    static std::vector<float> acc;
    acc.assign(size_t(frames) * 2, 0.f);
    const double step = double(kRate) / double(rate);
    for (Voice& v : s_voices) {
        const size_t n = v.s->pcm.size() / 2;
        for (u32 i = 0; i < frames; i++) {
            const size_t f = size_t(v.at);
            if (f >= n) break;
            acc[2 * i] += v.s->pcm[2 * f] * v.gl * fx;
            acc[2 * i + 1] += v.s->pcm[2 * f + 1] * v.gr * fx;
            v.at += step;
        }
    }
    std::erase_if(s_voices, [](const Voice& v) { return size_t(v.at) >= v.s->pcm.size() / 2; });
    out.resize(acc.size());
    for (size_t i = 0; i < acc.size(); i++) out[i] = s16(std::clamp(acc[i], -32768.f, 32767.f));
    return true;
}

namespace {
struct Duck {
    std::chrono::steady_clock::time_point start{};
    double from = 1, down = 0, hold = 0, up = 0, level = 1;
    bool on = false;
};
Duck s_duck;  // (guarded by s_mu)
float duckNow(const Duck& d) {
    if (!d.on) return 1.f;
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - d.start).count();
    if (t < d.down) return float(d.from + (d.level - d.from) * (t / d.down));
    if (t < d.down + d.hold) return float(d.level);
    if (t < d.down + d.hold + d.up) return float(d.level + (1.0 - d.level) * ((t - d.down - d.hold) / d.up));
    return 1.f;
}
}  // namespace

void duck(double down, double hold, double up, double level) {
    std::lock_guard<std::mutex> lk(s_mu);
    const float now = duckNow(s_duck);
    s_duck.from = now;
    s_duck.down = std::max(0.0, down), s_duck.hold = std::max(0.0, hold), s_duck.up = std::max(0.0, up);
    s_duck.level = std::clamp(level, 0.0, 1.0);
    s_duck.start = std::chrono::steady_clock::now();
    s_duck.on = true;
}

float duckGain() {
    std::lock_guard<std::mutex> lk(s_mu);
    const float g = duckNow(s_duck);
    if (g >= 1.f && s_duck.on &&
        std::chrono::steady_clock::now() - s_duck.start > std::chrono::duration<double>(s_duck.down + s_duck.hold + s_duck.up))
        s_duck.on = false;
    return std::clamp(g, 0.f, 1.f);
}
}  // namespace rt::csound
