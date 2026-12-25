// engine_scripts: hardcoded engine values in editable files next to the exe (To DO 12-15-26, item 7).
//
// A value declared with RT_TUNE lives in engine_scripts\<group>.json beside red_two.exe. The first
// run writes each file with the defaults and a "_<key>" line saying what the value does; edit and save
// the file while the game runs and the change is picked up within a second (no rebuild). A key left
// out of the file (or deleted) goes back to its default; a value outside its range is clamped and
// logged; keys starting with "_" are comments.
//
//   RT_TUNE(kAimFullErr, "mouse_flight", "aim_full_err", 12.f, 1.f, 90.f, kDeg,
//           "degrees: the nose this far from the aim turns at full rate");
//
// declares `float kAimFullErr` = file value x scale (here degrees -> radians). Read it like any float.
// The value only changes between frames (rt::tune::poll, from the game's frame in hle_game.cpp).
// Declare tunables at namespace scope (file-level statics): registering one costs a lookup at start-up.
#pragma once

namespace rt::tune {

// Registers *var (see RT_TUNE) and returns its default x scale for the initializer.
float reg(float* var, const char* group, const char* key, float def, float lo, float hi, float scale,
          const char* about);

// Once a frame: the first call loads (and writes missing defaults to) every group's file, after that
// a changed file is read again (one file-time check a second).
void poll();

// engine_scripts\ next to the exe (UTF-8), for logs and the docs.
const char* folder();

// The launcher's rows (gfx/menu.cpp: light sizes, bloom spread): a value as the file has it (not x scale)
// and its default (both NaN for an unknown key); set() counts at once (clamped) and writes the group's
// file about 0.3 s after the last change (flush(): the menu calls it every frame, poll() too).
float get(const char* group, const char* key);
float def(const char* group, const char* key);
void set(const char* group, const char* key, float value);
void flush();

}  // namespace rt::tune

#define RT_TUNE(var, group, key, def, lo, hi, scale, about) \
    float var = ::rt::tune::reg(&var, group, key, def, lo, hi, scale, about)
