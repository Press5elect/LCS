// PS5_GTALCS - the iOS build's start.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/app_ios.h"

#include "core/log.h"
#include "core/memory.h"
#include "core/controls.h"
#include "core/game_fixes.h"
#include "core/timing_fixes.h"
#include "core/menu_rows.h"
#include "core/options.h"
#include "ios/cpu64.h"
#include "ios/foundation.h"
#include "ios/gamecontroller.h"
#include "ios/gles64.h"
#include "ios/hle64.h"
#include "ios/libcxx.h"
#include "ios/macho.h"
#include "ios/recomp/runtime.h"
#include "ios/native_fns.h"
#include "ios/objc.h"
#include "ios/uikit.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>

namespace lcs::ios::app {

namespace {

namespace fs = std::filesystem;

std::vector<macho::Image> g_images;
std::set<std::string> g_unresolved_data;

bool read_file(const std::string& p, std::vector<u8>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

gaddr zero_block(const std::string& name, u32 size = 256) {
    static std::map<std::string, gaddr> made;
    auto it = made.find(name);
    if (it != made.end()) return it->second;
    return made[name] = mem::data_alloc(size, 16);
}

bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

// Where each symbol the game imports comes from.
u64 resolve(const macho::BindRequest& q) {
    const std::string& n = q.symbol;
    if (hle::has_fn(n)) return hle::thunk_for(n);
    if (gaddr d = hle::data_for(n)) return d;
    if (starts(n, "_OBJC_CLASS_$_")) return objc::class_object(objc::host_class(n.c_str() + 14));
    if (starts(n, "_OBJC_METACLASS_$_")) return objc::metaclass_object(objc::host_class(n.c_str() + 18));
    // another loaded image (the game's own frameworks), or a flat lookup
    for (auto& img : g_images) {
        auto it = img.exports.find(n);
        if (it != img.exports.end()) return it->second;
    }
    // the system's numeric and struct constants under the same prefixes: their values (CGFloat is
    // a double), so neither a string pointer is read as a number nor a struct read past 8 bytes
    struct Num {
        const char* name;
        u32 count;
        double v[4];
    };
    static const Num kNumbers[] = {
        {"_UIEdgeInsetsZero", 4, {0, 0, 0, 0}},
        {"_UIOffsetZero", 2, {0, 0}},
        {"_NSZeroPoint", 2, {0, 0}},
        {"_NSZeroSize", 2, {0, 0}},
        {"_NSZeroRect", 4, {0, 0, 0, 0}},
        {"_UILayoutFittingCompressedSize", 2, {0, 0}},
        {"_UIWindowLevelNormal", 1, {0}},
        {"_UIWindowLevelStatusBar", 1, {1000}},
        {"_UIWindowLevelAlert", 1, {2000}},
        {"_UIViewNoIntrinsicMetric", 1, {-1}},
        {"_UIScrollViewDecelerationRateNormal", 1, {0.998}},
        {"_UIScrollViewDecelerationRateFast", 1, {0.99}},
        {"_UIFontWeightUltraLight", 1, {-0.8}},
        {"_UIFontWeightThin", 1, {-0.6}},
        {"_UIFontWeightLight", 1, {-0.4}},
        {"_UIFontWeightRegular", 1, {0}},
        {"_UIFontWeightMedium", 1, {0.23}},
        {"_UIFontWeightSemibold", 1, {0.3}},
        {"_UIFontWeightBold", 1, {0.4}},
        {"_UIFontWeightHeavy", 1, {0.56}},
        {"_UIFontWeightBlack", 1, {0.62}},
        // CFDictionary/CFArray callback structures: zeroed (the HLE's CF calls do not read them)
        {"_kCFTypeDictionaryKeyCallBacks", 6, {}},
        {"_kCFTypeDictionaryValueCallBacks", 5, {}},
        {"_kCFCopyStringDictionaryKeyCallBacks", 6, {}},
        {"_kCFTypeArrayCallBacks", 5, {}},
    };
    for (const Num& k : kNumbers)
        if (n == k.name) {
            gaddr s = zero_block(n, 64);
            for (u32 i = 0; i < k.count && i < 4; ++i) {
                u64 b;
                std::memcpy(&b, &k.v[i], 8);
                mem::write<u64>(s + i * 8, b);
            }
            return s;
        }
    // the system's NSString constants (notification names, dictionary keys): a variable holding a
    // string of the constant's own name
    for (const char* p : {"_NS", "_UI", "_AV", "_MP", "_kCA", "_kSec", "_kCF", "_kCM"})
        if (starts(n, p) && q.section != "__la_symbol_ptr") {
            gaddr s = zero_block(n, 8);
            if (!mem::read<u64>(s)) mem::write<u64>(s, foundation::make_string(n.substr(1)));
            return s;
        }
    // type information, Swift metadata, other data: a zeroed block
    if (starts(n, "__ZT") || starts(n, "_$s") || starts(n, "__swift") || starts(n, "_swift") ||
        (q.section != "__la_symbol_ptr" && q.section != "__got")) {
        if (starts(n, "_swift_") && q.section == "__got") return hle::thunk_for(n);
        g_unresolved_data.insert(n);
        return zero_block(n);
    }
    return hle::thunk_for(n);  // a function nobody implements yet: logs its first call
}

bool load(const std::string& path, gaddr at, const std::string& name) {
    std::vector<u8> file;
    if (!read_file(path, file)) {
        LOGE("app: could not read %s", path.c_str());
        return false;
    }
    macho::Image img;
    if (!macho::load(file, at, name, resolve, img)) return false;
    g_images.push_back(std::move(img));
    return true;
}

}  // namespace

int preferred_fps() { return uikit::preferred_fps(); }

unsigned game_slide() {
    for (auto& img : g_images)
        if (img.name == "lcs") return unsigned(img.slide);
    return 0;
}

// ---- DualSense glyphs ------------------------------------------------------------------------------
// The game's controller icons are an MFi pad's (A/B/X/Y, Menu...): textures named
// hud_tut_controller_<button>, all made from the same name strings in the executable. A texture
// its packed data lacks, the game looks for as Textures_Shared/<folder>/<name>.png in the bundle.
// So each name is changed, in the loaded executable, to lcs_dualsense_<button> (shorter: the
// string stays in place), and the title serves that PNG from memory: Press5elect's DualSense
// glyphs (tools/make-glyphs.py), the same as the Android title's. Nothing is written to storage.
#include "game/glyphs.inc"

gaddr g_tap_flag = 0, g_tap_state = 0;
int g_tap_frames = 0;
bool g_tap_logged = false;

void use_dualsense_glyphs(const macho::Image& game) {
    static const char kIcon[] = "hud_tut_controller_";
    static const char kGlyph[] = "lcs_dualsense_";
    u8* lo = static_cast<u8*>(mem::g2h(game.low));
    const size_t len = size_t(game.high - game.low);
    int renamed = 0;
    for (const auto& g : kGlyphs) {
        std::string from = std::string(1, '\0') + kIcon + g.name + std::string(1, '\0');
        std::string to = std::string(kGlyph) + g.name;
        for (size_t at = 0; at + from.size() <= len; ++at) {
            if (lo[at] != 0 || lo[at + 1] != 'h' || std::memcmp(lo + at, from.data(), from.size()) != 0) continue;
            std::memset(lo + at + 1, 0, from.size() - 2);
            std::memcpy(lo + at + 1, to.data(), to.size());
            ++renamed;
        }
        for (const char* folder : {"touch_fe", "hud", "menu", "fonts"})
            hle::add_own_file(std::string("Textures_Shared/") + folder + "/" + to + ".png", g.png, g.size);
    }
    if (renamed)
        LOGI("app: DualSense glyphs for %d controller icons", renamed);
    else
        LOGW("app: the game's controller icon names were not found: its own icons stay");
}

// The menus without their online entries, as in the Android title (src/game/app.cpp): aScreens,
// the game's menu table (file 0x10039800c in the iOS executable; the symbol is stripped), holds
// 72 screens of 0x8cc bytes, each a 0x34-byte header and 110 entries of 20 bytes {action, GXT
// key[8], slot, target screen}; a screen's entries end at the first empty one. Taken out (the
// entries after them move up): RS_MOFR, the "Rockstar Games" tile of the main and pause menus
// (its page holds only the store, Rockstar Warehouse and Social Club links), and SOC_OUT, the
// Social Club sign-out in the game settings. The table is checked before anything is changed.
// Quit Game, Yes (the frontend's action 85): the Android release calls cDMAudio::Service, then
// OS_QuitApp, which closes the program. In the iOS release OS_QuitApp is empty and inlined away,
// leaving only the call to cDMAudio::Service (file 0x1000ce500, after the case's adrp/add of
// &DMAudio). That call becomes the title's quit; the instructions are checked first.
std::function<void()> g_quit;
void quit_from_menu(const macho::Image& game) {
    constexpr u64 kCase = 0x1000ce4f8ull;
    static const u32 kExpect[] = {0x90002d60u, 0x9111c000u, 0x94016e44u, 0x17fffdefu};  // adrp, add, bl, b
    u32* code = static_cast<u32*>(mem::g2h(gaddr(game.to_guest(kCase))));
    for (int i = 0; i < 4; ++i)
        if (code[i] != kExpect[i]) {
            LOGW("app: Quit Game: the quit case is not where this version has it (%08x at +%d); Yes does nothing",
                 code[i], i * 4);
            return;
        }
    gaddr thunk = hle::thunk_for_fn("lcs_quit_game", [](Cpu64&) {
        LOGI("app: the game asked to quit");
        log::flush();
        if (g_quit) g_quit();
    });
    const u32 index = (thunk - layout::kThunkBase) / 8;
    code[2] = 0xD4000001u | (index << 5);  // svc #index in place of the bl
    LOGI("app: Quit Game closes the title");
}

// The 3D scene's resolution. The game draws its scene into its own buffer at a share of the
// screen's resolution, from GetOffscreenResScale(width, height): at most 1920 pixels wide (for
// the console's 3840x2160, 0.5), times the share for its detail level (DebugTweak's
// Perf.GraphicOptions.OffscreenResScale.Low/Medium/High), and at least 720 lines. A second
// function says whether that share differs from 1 (outside 0.99 to 1.01). Both are replaced by
// the title's render scale: 1 is the screen's full resolution, 2 supersamples. The code is
// checked first: any other version keeps the game's own resolution.
float g_render_scale = 1.0f;

// Vibration: the game still makes the PS2's shakes through CPad::StartShake, StartShake_Distance
// and StartShake_Train (as the Android version's symbols name them; the same three functions, one
// after the other, and the same callers: 12, 5 and 1), which are a bare ret each here. Each is
// pointed at a thunk with the III engine's body (core/controls). The camera's position is
// TheCamera's matrix's (+0x30), read as CTrain::ProcessControl reads it (file 0x1002ee4e0).
// StopShaking has no body to find here: a shake ends when its time is up.
gaddr g_camera = 0;
u64 g_shake_fn = 0, g_get_pad_fn = 0;  // the PC hosts' check

bool camera_at(float& x, float& y, float& z) {
    x = y = z = 0;
    if (!g_camera) return false;
    x = mem::read<float>(g_camera + 0x30);
    y = mem::read<float>(g_camera + 0x34);
    z = mem::read<float>(g_camera + 0x38);
    return true;
}

void use_dualsense_vibration(const macho::Image& game) {
    auto at = [&](u64 file) { return static_cast<u32*>(mem::g2h(gaddr(game.to_guest(file)))); };
    constexpr u32 kRet = 0xD65F03C0u;
    constexpr u64 kShake = 0x1001b53f4ull, kShakeAt = 0x1001b53f8ull, kShakeTrain = 0x1001b53fcull;
    // GetPad just before them (adrp; add; mov w9, #0xe0; smaddl; ret), and the camera's read
    const u32* get_pad = at(0x1001b53c0ull);
    const u32* train = at(0x1002ee4e0ull);
    const bool ok = get_pad[2] == 0x52801c09u && get_pad[3] == 0x9b292000u && get_pad[4] == kRet && *at(kShake) == kRet &&
                    *at(kShakeAt) == kRet && *at(kShakeTrain) == kRet && train[0] == 0xb0001d88u && train[1] == 0x910f4108u &&
                    train[2] == 0x2d460901u;
    if (!ok) {
        LOGW("app: vibration: the shake functions are not what this version has; no vibration");
        return;
    }
    g_camera = gaddr(game.to_guest(0x10069f3d0ull));
    g_shake_fn = game.to_guest(kShake);
    g_get_pad_fn = game.to_guest(0x1001b53c0ull);
    // b thunk (svc; ret): the functions are one instruction each, so the thunk returns for them
    auto branch = [&](u64 file, gaddr thunk) {
        const gaddr from = gaddr(game.to_guest(file));
        const s64 off = s64(thunk) - s64(from);
        if (off < -(s64(1) << 27) || off >= (s64(1) << 27)) return false;
        *at(file) = 0x14000000u | (u32(off >> 2) & 0x03FFFFFFu);
        return true;
    };
    bool done = branch(kShake, hle::thunk_for_fn("lcs_start_shake", [](Cpu64& c) {
        controls::shake(s16(c.x(1) & 0xFFFF), int(c.x(2) & 0xFF));
    }));
    done = done && branch(kShakeAt, hle::thunk_for_fn("lcs_start_shake_distance", [](Cpu64& c) {
        float x, y, z;
        if (camera_at(x, y, z)) controls::shake_at(s16(c.x(1) & 0xFFFF), int(c.x(2) & 0xFF), x - c.s(0), y - c.s(1), z - c.s(2));
    }));
    done = done && branch(kShakeTrain, hle::thunk_for_fn("lcs_start_shake_train", [](Cpu64& c) {
        float x, y, z;
        if (camera_at(x, y, z)) controls::shake_train(x - c.s(0), y - c.s(1));
    }));
    if (done)
        LOGI("app: vibration: the game's shakes reach the DualSense");
    else
        LOGW("app: vibration: a shake function is out of a branch's reach of the thunks; vibration may be partial");
}

// Rolling resistance at any frame rate (core/game_fixes.h): CVehicle::ProcessWheel's and
// ProcessBikeWheel's brakes for a rolling wheel all end in one fdiv (friction / mass) before the
// compare with the grip: cars fdiv s8, s8, s0 (file 0x1002f04f4), bikes fdiv s9, s9, s0
// (0x1002f0b2c). Each becomes an svc to a thunk that divides and scales by the time step
// (CTimer::ms_fTimeStep, file 0x1006af8cc, which ProcessWheel multiplies the grip by at
// 0x1002eff58); execution goes on with the compare.
gaddr g_time_step = 0;

void fix_rolling_resistance(const macho::Image& game) {
    auto at = [&](u64 file) { return static_cast<u32*>(mem::g2h(gaddr(game.to_guest(file)))); };
    constexpr u64 kCars = 0x1002f04f4ull, kBikes = 0x1002f0b2cull;
    const u32* grip = at(0x1002eff58ull);
    const bool ok = *at(kCars) == 0x1e201908u && *at(kBikes) == 0x1e201929u && grip[0] == 0x90001e09u &&
                    grip[1] == 0x91233129u && grip[2] == 0xbd400124u;
    if (!ok) {
        LOGW("app: rolling resistance fix: ProcessWheel is not what this version has; the game's own stays");
        return;
    }
    g_time_step = gaddr(game.to_guest(0x1006af8ccull));
    auto svc = [](gaddr thunk) { return 0xD4000001u | (u32((thunk - layout::kThunkBase) / 8) << 5); };
    *at(kCars) = svc(hle::thunk_for_fn("lcs_wheel_brake", [](Cpu64& c) {
        c.set_s(8, c.s(8) / c.s(0) * game_fixes::rolling_resistance_scale(mem::read<float>(g_time_step)));
    }));
    *at(kBikes) = svc(hle::thunk_for_fn("lcs_bike_brake", [](Cpu64& c) {
        c.set_s(9, c.s(9) / c.s(0) * game_fixes::rolling_resistance_scale(mem::read<float>(g_time_step)));
    }));
    LOGI("app: rolling resistance fix in place for cars and bikes (the setting rolling_fix turns it on)");
}

// ---- Draw distance and detail distance (core/game_fixes.h) -------------------------------------
// File addresses:
// - The far clip: twice a frame the game sets the scene camera's far clip to the weather's
//   (CTimeCycle at *0x1003c7f90, +0x2b8c), with ldr s0 at 0x1000d3938 and 0x1000d40f4 and then
//   RslCameraSetFarClipPlane (0x10026df68). The iOS build has no draw distance of its own; each ldr
//   becomes a call to the title that loads the same value times the setting draw_distance.
// - The LOD distance: CCamera::Process (TheCamera at 0x10069f3d0) multiplies LODDistMultiplier
//   (+0xf0, after copying it to the spawning distance at +0xf4) by the scale at 0x1003c7f08 (the
//   ms_lodDistScale of this build, from the game's preference at 0x1006172b0) and the detail level's
//   at 0x10069f3c4 (3 on High), loading the first with ldr s1 at 0x10019bf0c. That ldr becomes a
//   call to the title that loads it times the setting detail_distance. Measured on the PC (High):
//   the scale 1, the detail level's 3, LODDistMultiplier 3 to 4, the far clip 2000 in clear weather.
// Every instruction is checked first; any other version keeps the game's own distances.
void use_draw_distance(const macho::Image& game) {
    auto at = [&](u64 file) { return static_cast<u32*>(mem::g2h(gaddr(game.to_guest(file)))); };
    constexpr u64 kFar[2] = {0x1000d3938ull, 0x1000d40f4ull}, kLod = 0x10019bf0cull;
    constexpr u32 kLdrFar = 0xbd6b8d00u;  // ldr s0, [x8, #0x2b8c]
    constexpr u32 kLdrLod = 0xbd400101u;  // ldr s1, [x8]
    const u32* lod = at(kLod - 8);
    const bool ok = *at(kFar[0]) == kLdrFar && at(kFar[0])[1] == 0x9406698bu && *at(kFar[1]) == kLdrFar &&
                    at(kFar[1])[1] == 0x9406679cu && lod[0] == 0x90001168u && lod[1] == 0x913c2108u &&
                    lod[2] == kLdrLod && lod[4] == 0xbd43c502u;
    if (!ok) {
        LOGW("app: draw distance: the far clip and LOD code are not what this version has; the game's own distances stay");
        return;
    }
    auto svc = [](gaddr thunk) { return 0xD4000001u | (u32((thunk - layout::kThunkBase) / 8) << 5); };
    const u32 far = svc(hle::thunk_for_fn("lcs_far_clip", [](Cpu64& c) {
        c.set_s(0, mem::read<float>(gaddr(c.x(8) + 0x2b8c)) *
                       game_fixes::distance_factor(game_fixes::g_draw_distance, "draw distance (far clip)"));
    }));
    *at(kFar[0]) = far;
    *at(kFar[1]) = far;
    *at(kLod) = svc(hle::thunk_for_fn("lcs_lod_scale", [](Cpu64& c) {
        c.set_s(1, mem::read<float>(gaddr(c.x(8))) *
                       game_fixes::distance_factor(game_fixes::g_detail_distance, "detail distance"));
    }));
    LOGI("app: draw distance and detail distance in place (the settings draw_distance and detail_distance)");
}

// ---- Particles and the radio on the time step (core/timing_fixes.h) ------------------------------
// The same code as the Android build's, for arm64 (file addresses):
// - cMusicManager::UpdateTrackTimers (0x1000bf754): while bgRunningDisc (0x1003c78d1) is set, +1 to
//   the 40 stations' counts (+0x20, every 12 bytes; unrolled). Branched to a thunk that adds the
//   time step's PS2 frames instead.
// - CParticle::Update (0x10027cca4), called once a frame from 0x1001acf0c: that call goes to a thunk
//   that scales the particles' rates first. The systems: a pointer at 0x10074b848 to 82 of 0xa0
//   bytes, the list at +0x98, the period at +0x42; a particle's fields at the Android build's
//   offsets, its next (8 bytes) at +0x48.
// The continuous emitters' calls are not throttled in this build: its executable is stripped and
// the calls are not mapped yet.
gaddr g_radio_disc = 0, g_particle_update = 0;
timing_fixes::ParticleLayout g_particle_layout;

void fix_frame_timing(const macho::Image& game) {
    auto at = [&](u64 file) { return static_cast<u32*>(mem::g2h(gaddr(game.to_guest(file)))); };
    if (!g_time_step) g_time_step = gaddr(game.to_guest(0x1006af8ccull));
    constexpr u64 kTimers = 0x1000bf754ull, kUpdateCall = 0x1001acf0cull, kUpdate = 0x10027cca4ull;
    const u32* timers = at(kTimers);
    if (timers[0] == 0x90001848u && timers[1] == 0x91234508u && timers[2] == 0x39400108u && timers[3] == 0x34000f28u) {
        g_radio_disc = gaddr(game.to_guest(0x1003c78d1ull));
        const gaddr thunk = hle::thunk_for_fn("lcs_radio_timers", [](Cpu64& c) {
            if (!mem::read<u8>(g_radio_disc)) return;
            const u32 add = timing_fixes::radio_frames(mem::read<float>(g_time_step));
            for (u32 i = 0; i < 40; ++i) {
                const gaddr count = gaddr(c.x(0)) + 0x20 + i * 12;
                mem::write<u32>(count, mem::read<u32>(count) + add);
            }
        });
        const s64 off = s64(thunk) - s64(gaddr(game.to_guest(kTimers)));
        if (off >= -(s64(1) << 27) && off < (s64(1) << 27)) {
            *at(kTimers) = 0x14000000u | (u32(off >> 2) & 0x03FFFFFFu);  // b thunk (svc; ret)
            LOGI("app: radio timing fix in place (the setting radio_fix turns it on)");
        } else {
            LOGW("app: radio timing fix: the thunks are out of a branch's reach; the game's own stays");
        }
    } else {
        LOGW("app: radio timing fix: UpdateTrackTimers is not what this version has; the game's own stays");
    }

    const u32* upd = at(kUpdate);
    const u32* walk = at(0x10027ce60ull);
    if (*at(kUpdateCall) != 0x94033f66u /* bl Update */ || upd[0] != 0xd10683ffu || walk[0] != 0xf0002668u ||
        walk[1] != 0x91212108u || walk[2] != 0xf9400108u) {
        LOGW("app: particle timing fix: CParticle::Update is not what this version has; particles stay per frame");
        return;
    }
    g_particle_update = gaddr(game.to_guest(kUpdate));
    g_particle_layout.systems_var = gaddr(game.to_guest(0x10074b848ull));
    g_particle_layout.ptr64 = true;
    g_particle_layout.stride = 0xa0;
    g_particle_layout.list = 0x98;
    g_particle_layout.next = 0x48;
    const gaddr thunk = hle::thunk_for_fn("lcs_particle_update", [](Cpu64& c) {
        timing_fixes::before_particle_update(g_particle_layout, mem::read<float>(g_time_step));
        c.call(g_particle_update, {});
    });
    const s64 off = s64(thunk) - s64(gaddr(game.to_guest(kUpdateCall)));
    if (off < -(s64(1) << 27) || off >= (s64(1) << 27)) {
        LOGW("app: particle timing fix: the thunks are out of a branch's reach; particles stay per frame");
        return;
    }
    *at(kUpdateCall) = 0x94000000u | (u32(off >> 2) & 0x03FFFFFFu);  // bl thunk
    LOGI("app: particle timing fix in place for the particles' rates (the setting particle_fix turns it on)");
}

void use_render_scale(const macho::Image& game, float scale) {
    struct Fn { u64 at; u32 expect[4]; };
    static const Fn kScale = {0x1000e98bcull, {0x1e390008u, 0x1e2e1000u, 0x1e2e1002u, 0x711e051fu}};
    static const Fn kScaled = {0x1000e998cull, {0xb0001b08u, 0x91105108u, 0xbd400100u, 0x5e21d800u}};
    u32* a = static_cast<u32*>(mem::g2h(gaddr(game.to_guest(kScale.at))));
    u32* b = static_cast<u32*>(mem::g2h(gaddr(game.to_guest(kScaled.at))));
    for (int i = 0; i < 4; ++i)
        if (a[i] != kScale.expect[i] || b[i] != kScaled.expect[i]) {
            LOGW("app: the scene's resolution functions are not where this version has them; the game's own resolution stays");
            return;
        }
    g_render_scale = scale > 0.1f ? scale : 1.0f;
    auto svc = [](gaddr thunk) { return 0xD4000001u | (u32((thunk - layout::kThunkBase) / 8) << 5); };
    constexpr u32 kRet = 0xD65F03C0u;
    a[0] = svc(hle::thunk_for_fn("lcs_offscreen_res_scale", [](Cpu64& c) { c.retf(g_render_scale); }));
    a[1] = kRet;
    b[0] = svc(hle::thunk_for_fn("lcs_offscreen_res_scaled", [](Cpu64& c) {
        c.ret(g_render_scale < 0.99f || g_render_scale > 1.01f ? 1 : 0);
    }));
    b[1] = kRet;
    LOGI("app: the 3D scene at %.2fx the screen's resolution (the game's own cap: 1920 pixels wide)", g_render_scale);
}

// ---- The title's settings in the game's own menu ------------------------------------------------
// The same pages as the Android build's (core/menu_rows.h), drawn, chosen and changed by the
// game's own frontend. The executable is stripped; the frontend's code (file addresses) is the
// Android release's, compiled for arm64, and is pointed at the title in three places, each
// instruction replaced by a call to the title in place (svc), the rest left as it is:
// - CMenuManager::Draw (0x1000c4900), CText::Get(TheText, key) (0x1002c8998) for the page's title
//   (five calls, one per kind of page: 0x1000c6538...0x1000c66bc) and the rows' names (0x1000c6950,
//   0x1000c7158, 0x1000c966c, 0x1000ca780): the title answers its own keys and passes the others
//   to CText::Get.
// - Draw, a row's value: the switch on the row's action (0x1000c7178: sub w9, w9, #2, then cmp w9,
//   #0x91; b.hi to the end of the switch with the value's text, x28, at 0). For the title's
//   actions the title sets x28 to the row's value and w9 past the switch's cases (the game's
//   default); for the others it does the sub.
// - CMenuManager::ProcessButtonPresses, its two calls of ProcessMultiMenuOptions(dir)
//   (0x1000cf258, called from 0x1000cdcd0 and 0x1000ce184): the title steps its rows, with the
//   game's change sound (cDMAudio::PlayFrontEndSound at 0x100129fb8 on DMAudio at 0x10067a470,
//   sound 196, as ProcessMultiMenuOptions ends), and passes the others on. The menu's screen is
//   at +0x110, its chosen row at +0xc.
// Every instruction is checked first; any other version keeps its menu as it is.
gaddr g_menu_table = 0, g_text_get = 0, g_multi = 0, g_play_sound = 0, g_dm_audio = 0;
bool g_menu_patched = false;
std::map<std::string, gaddr> g_menu_text;  // UTF-16 text in the HLE data area, a buffer per key
std::vector<gaddr> g_row_value;            // and per row, for its value

gaddr put_text(gaddr& buf, const std::string& text) {
    if (!buf) buf = mem::data_alloc(64 * 2, 8);
    menu_rows::to_utf16(static_cast<u16*>(mem::g2h(buf)), 64, text);
    return buf;
}

void patch_settings_menu(const macho::Image& game) {
    auto at = [&](u64 file) { return static_cast<u32*>(mem::g2h(gaddr(game.to_guest(file)))); };
    auto is_bl = [](u64 from, u64 to, u32 w) {  // a bl at file address `from` calling `to`
        if ((w >> 26) != 0x25) return false;
        const s64 off = s64(s32(w << 6) >> 6) * 4;
        return u64(s64(from) + off) == to;
    };
    constexpr u64 kTextGet = 0x1002c8998ull, kMulti = 0x1000cf258ull;
    static const u64 kNames[] = {0x1000c6538ull, 0x1000c6584ull, 0x1000c65d0ull, 0x1000c661cull, 0x1000c66bcull,
                                 0x1000c6950ull, 0x1000c7158ull, 0x1000c966cull, 0x1000ca780ull};
    static const u64 kMultiCalls[] = {0x1000cdcd0ull, 0x1000ce184ull};
    constexpr u64 kValue = 0x1000c7178ull;
    constexpr u32 kSubW9 = 0x51000929u, kCmpW9 = 0x7102453fu;  // sub w9, w9, #2; cmp w9, #0x91
    const gaddr table = gaddr(game.to_guest(0x10039800cull));
    bool ok = menu_rows::table_is_known(static_cast<const u8*>(mem::g2h(table))) && at(kValue)[0] == kSubW9 &&
              at(kValue)[1] == kCmpW9;
    for (u64 a : kNames) ok = ok && is_bl(a, kTextGet, *at(a));
    for (u64 a : kMultiCalls) ok = ok && is_bl(a, kMulti, *at(a));
    // ProcessMultiMenuOptions ends with the change sound: adrp/add x0 (DMAudio), mov w1, #0xc4, mov
    // w2, #0, ldp, ldp, b PlayFrontEndSound
    const u32* tail = at(0x1000cf4f0ull);
    ok = ok && tail[0] == 0x52801881u && tail[1] == 0x52800002u && is_bl(0x1000cf500ull, 0x100129fb8ull, tail[4] | 0x80000000u);  // a b: a bl without bit 31
    if (!ok) {
        LOGW("app: settings in the game's menu: the frontend is not what this version has; the menu stays as it is");
        return;
    }
    g_menu_table = table;
    g_text_get = gaddr(game.to_guest(kTextGet));
    g_multi = gaddr(game.to_guest(kMulti));
    g_play_sound = gaddr(game.to_guest(0x100129fb8ull));
    g_dm_audio = gaddr(game.to_guest(0x10067a470ull));
    auto svc = [](gaddr thunk) { return 0xD4000001u | (u32((thunk - layout::kThunkBase) / 8) << 5); };
    const u32 value = svc(hle::thunk_for_fn("lcs_menu_row_value", [](Cpu64& c) {
        const u32 action = u32(c.x(9));
        const int row = menu_rows::row_of_action(action);
        if (row < 0) {
            c.set_x(9, u32(action - 2));
            return;
        }
        while (int(g_row_value.size()) <= row) g_row_value.push_back(0);
        c.set_x(28, put_text(g_row_value[size_t(row)], options::value(row)));
        c.set_x(9, 0x1000);  // past the switch's cases: its default, which keeps x28
    }));
    const u32 name = svc(hle::thunk_for_fn("lcs_menu_text", [](Cpu64& c) {
        const char* key = mem::str(gaddr(c.x(1)));
        std::string text;
        if (key && menu_rows::text_of_key(key, text))
            c.ret(put_text(g_menu_text[key], text));
        else
            c.ret(c.call(g_text_get, {c.x(0), c.x(1)}));
    }));
    const u32 multi = svc(hle::thunk_for_fn("lcs_menu_row_change", [](Cpu64& c) {
        const gaddr menu = gaddr(c.x(0));
        const int row = menu_rows::chosen_row(static_cast<const u8*>(mem::g2h(g_menu_table)), mem::read<u32>(menu + 0x110),
                                              mem::read<u32>(menu + 0xc));
        if (row < 0) {
            c.call(g_multi, {c.x(0), c.x(1)});
            return;
        }
        options::step(row, s8(c.x(1) & 0xFF));
        c.call(g_play_sound, {g_dm_audio, 196, 0});
    }));
    at(kValue)[0] = value;
    for (u64 a : kNames) *at(a) = name;
    for (u64 a : kMultiCalls) *at(a) = multi;
    g_menu_patched = true;
    LOGI("app: settings in the game's menu: the frontend takes the title's rows");
}

// The game's graphics detail level (0 Low, 1 Medium, 2 High; it reads it beside the scene's
// resolution), logged when it changes
gaddr g_detail = 0;
u32 g_detail_seen = ~0u;

void remove_online_menu_entries(const macho::Image& game) {
    constexpr u32 kScreen = 0x8cc, kHeader = 0x34, kEntry = 20, kEntries = (kScreen - kHeader) / kEntry;
    constexpr u32 kScreens = 72;
    const gaddr table = gaddr(game.to_guest(0x10039800cull));
    const u8* base = static_cast<const u8*>(mem::g2h(table));
    if (std::memcmp(base + 1 * kScreen, "FEP_STA", 8) != 0 || std::memcmp(base + 71 * kScreen, "FET_OPT", 8) != 0) {
        LOGW("app: offline: the menu table is not where this version has it; its menus keep their online entries");
        return;
    }
    // The online entries (Social Club), and the touchscreen's: there is no touchscreen, accelerometer or
    // phone vibration on the console. View Controls (the touch buttons' legend), Adjust Controls
    // (dragging them), Touch Layout, Touch Steering, Accelerometer, Left Handed Analog.
    // Invert Look and Analog Sensitivity (the camera's look speed) stay: they apply to the sticks.
    static const char* const kRemove[] = {"RS_MOFR", "SOC_OUT", "FET_CT1", "FET_CTD", "FET_CTL", "FET_CT4", "FET_CT5", "FET_CT6"};
    int removed = 0;
    for (u32 sc = 0; sc < kScreens; ++sc) {
        u8* first = static_cast<u8*>(mem::g2h(table + sc * kScreen + kHeader));
        u32 count = 0;
        while (count < kEntries) {
            const u8* e = first + count * kEntry;
            bool empty = true;
            for (u32 i = 0; i < kEntry; ++i) empty = empty && e[i] == 0;
            if (empty) break;
            ++count;
        }
        for (u32 i = 0; i < count;) {
            u8* e = first + i * kEntry;
            char key[9] = {};
            std::memcpy(key, e + 4, 8);
            bool online = false;
            for (const char* r : kRemove) online = online || !std::strcmp(key, r);
            if (!online) {
                ++i;
                continue;
            }
            std::memmove(e, e + kEntry, (count - i - 1) * kEntry);
            std::memset(first + (count - 1) * kEntry, 0, kEntry);
            --count;
            ++removed;
            LOGI("app: menu screen %u: %s taken out", sc, key);
        }
    }
    if (!removed) LOGW("app: offline: no online menu entry found in the menu table");

    // Quit: the iOS release has no Quit entry (an iPhone app is not closed from inside), but its
    // table keeps the "Quit?" screen (42, FEM_QT: No / Yes). The Android release has the entry last
    // in the main menu and both pause menus, leading to that screen; the same entry is added here.
    static const u32 kQuitMenus[] = {51, 52, 69};
    for (u32 sc : kQuitMenus) {
        u8* first = static_cast<u8*>(mem::g2h(table + sc * kScreen + kHeader));
        u32 count = 0;
        bool has = false;
        while (count < kEntries) {
            const u8* e = first + count * kEntry;
            bool empty = true;
            for (u32 i = 0; i < kEntry; ++i) empty = empty && e[i] == 0;
            if (empty) break;
            has = has || std::memcmp(e + 4, "FEM_QT", 7) == 0;
            ++count;
        }
        if (has || count + 1 >= kEntries) continue;
        u8* e = first + count * kEntry;
        const u32 action = 2, slot = 0, target = 42;  // 2: go to the target screen
        std::memcpy(e, &action, 4);
        std::memcpy(e + 4, "FEM_QT\0\0", 8);
        std::memcpy(e + 12, &slot, 4);
        std::memcpy(e + 16, &target, 4);
        LOGI("app: menu screen %u: Quit added", sc);
    }
}


// Cheats: both releases keep the game's own cheats page (screen 58, MM_CHET: Invincibility and a row
// for each cheat, action 127 with the cheat's number; choosing one runs it through DoMobileCheat
// and returns to the game, in-game only) and every cheat enabled (IsCheatEnabled returns 1), but
// no menu leads to that page. A "Cheats" entry (action 2: go to screen 58) is added to the pause
// menus (the screens with Resume, FEI_RES), after Resume. cheats=0 in settings.txt leaves it out.
void add_cheats_menu_entry(const macho::Image& game) {
    constexpr u32 kScreen = 0x8cc, kHeader = 0x34, kEntry = 20, kEntries = (kScreen - kHeader) / kEntry;
    constexpr u32 kScreens = 72;
    const gaddr table = gaddr(game.to_guest(0x10039800cull));
    const u8* base = static_cast<const u8*>(mem::g2h(table));
    if (std::memcmp(base + 1 * kScreen, "FEP_STA", 8) != 0) return;  // not this version's table
    constexpr u32 kCheatsScreen = 58;
    if (std::memcmp(base + kCheatsScreen * kScreen, "MM_CHET", 8) != 0) {
        LOGW("app: cheats: screen 58 is not the cheats page in this version; no Cheats entry");
        return;
    }
    for (u32 sc = 0; sc < kScreens; ++sc) {
        u8* first = static_cast<u8*>(mem::g2h(table + sc * kScreen + kHeader));
        u32 count = 0, resume = kEntries;
        bool has = false;
        while (count < kEntries) {
            const u8* e = first + count * kEntry;
            bool empty = true;
            for (u32 i = 0; i < kEntry; ++i) empty = empty && e[i] == 0;
            if (empty) break;
            if (std::memcmp(e + 4, "FEI_RES", 8) == 0 && resume == kEntries) resume = count;
            has = has || std::memcmp(e + 4, "MM_CHET", 8) == 0;
            ++count;
        }
        if (resume == kEntries || has || count + 1 >= kEntries) continue;
        u8* e = first + (resume + 1) * kEntry;
        std::memmove(e + kEntry, e, (count - resume - 1) * kEntry);
        const u32 action = 2, slot = 0, target = kCheatsScreen;  // 2: go to the target screen
        std::memcpy(e, &action, 4);
        std::memcpy(e + 4, "MM_CHET\0", 8);
        std::memcpy(e + 12, &slot, 4);
        std::memcpy(e + 16, &target, 4);
        LOGI("app: menu screen %u: Cheats added after Resume", sc);
    }
}

bool boot(const Config& cfg) {
    if (!mem::init()) return false;
    cpu64::set_unsafe_fp(cfg.unsafe_fp);
    cpu64::init();
    Cpu64& c = Cpu64::current();
    c.name = "main";
    c.thread_id = 1;

    fs::create_directories(cfg.home_dir + "/Documents");
    fs::create_directories(cfg.home_dir + "/Library/Caches");
    fs::create_directories(cfg.home_dir + "/tmp");
    foundation::set_host_dirs(cfg.bundle_dir, cfg.home_dir);
    foundation::init();
    if (!gl::load()) return false;
    uikit::init(cfg.width, cfg.height, cfg.scale);
    gamecontroller::init();

    // the game's own framework first (the executable binds to it), then the executable
    gaddr at = layout::kImageBase;
    std::string mpg = cfg.bundle_dir + "/Frameworks/Vendor_mpg123.framework/Vendor_mpg123";
    if (fs::exists(mpg)) {
        if (!load(mpg, at, "Vendor_mpg123")) return false;
        at = g_images.back().high + 0x10000;
    } else {
        LOGW("app: %s is missing: the game's MP3 music will not play", mpg.c_str());
    }
    if (!load(cfg.bundle_dir + "/lcs", at, "lcs")) return false;
    macho::Image& game = g_images.back();
    if (!g_unresolved_data.empty()) {
        std::string list;
        for (auto& n : g_unresolved_data) list += n + " ";
        LOGI("app: %zu data imports given empty blocks: %s", g_unresolved_data.size(), list.c_str());
    }
    if (cfg.recomp && !recomp::init(game)) LOGW("app: the recompiled code is not used; Dynarmic runs everything");
    if (cfg.native_fns) native::install(game, cfg.native_verify);  // after recomp: it leaves recompiled entries alone
    objc::load_image(game);

    auto ex = [&](const char* n) -> u64 {
        auto it = game.exports.find(n);
        return it != game.exports.end() ? it->second : 0;
    };
    hle::libcxx_set_allocator(ex("__Znwm"), ex("__ZdlPv"));

    // The app delegate's hooks that the Swift subclass (the Rockstar online layer, not run here)
    // answers and the game waits on. The music-library permission: the console has no music
    // library, so the answer is "not authorised" (the game's own callback, as the Swift code calls
    // it: file address 0x1000ed12c, argument authorised).
    if (objc::Class* base = objc::get_class("AppDelegateBase")) {
        static u64 s_permission_cb = game.to_guest(0x1000ed12cull);
        objc::method(base, "implPlaylistAskPermission", [](Cpu64& c) {
            LOGI("app: the music library permission: not authorised (no music library)");
            c.call(s_permission_cb, {0});
        });
        // Loading the game: the Swift code signs in to Rockstar's service, then calls the game's
        // own continuation (file address 0x1000ece88). Offline, the continuation is called at once.
        static u64 s_game_load_cb = game.to_guest(0x1000ece88ull);
        objc::method(base, "implGameLoad", [](Cpu64& c) {
            LOGI("app: game load (offline: no sign-in)");
            c.call(s_game_load_cb, {});
        });
        // The gate before a new game (Rockstar's service decides whether play may start; the Swift
        // code then sends the delegate FinishGate and, when it passed, StartGame, or the
        // BeforeLoad pair). Offline, the gate always passes.
        objc::method(base, "implShowGate", [](Cpu64& c) {
            LOGI("app: the play gate (offline: passed)");
            objc::id self = objc::id(c.x(0));
            objc::send(self, "FinishGate");
            objc::send(self, "StartGame");
        });
        objc::method(base, "implShowGateBeforeLoad", [](Cpu64& c) {
            LOGI("app: the play gate before loading (offline: passed)");
            objc::id self = objc::id(c.x(0));
            objc::send(self, "FinishGate");
            objc::send(self, "StartGameBeforeLoad");
        });
    }
    use_dualsense_glyphs(game);
    remove_online_menu_entries(game);
    if (cfg.cheats) add_cheats_menu_entry(game);
    g_quit = cfg.quit;
    quit_from_menu(game);
    use_render_scale(game, cfg.render_scale);
    // No cloud on the console: the save screens' "Cloud Not Available" slots go, whatever the settings say
    if (const int n = menu_rows::remove_cloud_slots(static_cast<u8*>(mem::g2h(gaddr(game.to_guest(0x10039800cull))))))
        LOGI("app: %d cloud-save rows taken out of Load, Delete and Save Game", n);
    if (cfg.settings_in_menu) patch_settings_menu(game);
    use_dualsense_vibration(game);
    fix_rolling_resistance(game);
    fix_frame_timing(game);
    use_draw_distance(game);
    g_detail = gaddr(game.to_guest(0x100397390ull));
    if (cfg.skip_tap_to_continue) {
        g_tap_flag = gaddr(game.to_guest(0x10061715aull));
        g_tap_state = gaddr(game.to_guest(0x10061715cull));
    }
    LOGI("app: the game's operator new at 0x%llx, delete at 0x%llx", (unsigned long long)ex("__Znwm"),
         (unsigned long long)ex("__ZdlPv"));

    // initialisers: argc, argv, envp, apple
    gaddr argv = mem::data_alloc(32, 8), envp = mem::data_alloc(16, 8), apple = mem::data_alloc(16, 8);
    mem::write<u64>(argv, mem::data_strdup(std::string(foundation::kBundlePath) + "/lcs"));
    for (auto& img : g_images) {
        auto inits = macho::init_functions(img);
        LOGI("app: %s: %zu initialisers", img.name.c_str(), inits.size());
        for (u64 f : inits) c.call(f, {1, argv, envp, apple});
    }

    // UIApplicationMain's work: the delegate, its window with the storyboard's root controller,
    // then -application:didFinishLaunchingWithOptions: (which pushes the game's view controller)
    objc::Class* del_cls = objc::get_class("AppDelegateBase");
    objc::Class* nav_cls = objc::get_class("iosNavigationController");
    if (!del_cls || !nav_cls) {
        LOGE("app: the game's AppDelegateBase or iosNavigationController class is missing");
        return false;
    }
    objc::id app = uikit::application();
    objc::id delegate = objc::send(objc::alloc(del_cls), "init");
    objc::send(app, "setDelegate:", {delegate});
    objc::id nav = objc::send(objc::alloc(nav_cls), "init");
    objc::id window = uikit::key_window();
    objc::send(window, "setRootViewController:", {nav});
    objc::send(delegate, "setWindow:", {window});
    LOGI("app: launching");
    objc::send(delegate, "application:didFinishLaunchingWithOptions:", {app, 0});
    // the window becomes visible: its root controller (the navigation controller) loads and
    // appears after the launch, which ends the transitions the launch's pushes began
    objc::send(nav, "view");
    objc::send(nav, "viewWillAppear:", {0});
    objc::send(nav, "viewDidAppear:", {0});
    objc::send(delegate, "applicationDidBecomeActive:", {app});
    if (!uikit::glk_view_controller()) {
        LOGE("app: the game did not push its view controller");
        return false;
    }
    hle::report_missing();
    LOGI("app: running");
    return true;
}

// "Tap To Continue": the title screen (the game's legal screen) draws the prompt and sets a flag
// (file address 0x10061715a: renderedTapToContinue in the Android build, set the same way after
// the same PrintString at 320, 336.88), then waits with its state (0x10061715c, legalScreenState)
// at 0; 1 while it leaves, 2 when done. While it waits, the title presses A for the player: six
// frames down, a second up, again until the state moves on (as the Android title does).
void frame() {
    if (g_tap_flag) {
        bool down = false;
        if (mem::read<u8>(g_tap_flag) && mem::read<u32>(g_tap_state) == 0) {
            if (!g_tap_logged) LOGI("app: Tap To Continue: continuing for the player");
            g_tap_logged = true;
            if (g_tap_frames <= 0) g_tap_frames = 66;
            down = g_tap_frames-- > 60;
        } else {
            g_tap_frames = 0;
        }
        gamecontroller::force_a(down);
    }
    foundation::run_main_queue();
    uikit::glk_frame();
    if (g_menu_patched) options::save_if_changed();
    if (g_detail && mem::read<u32>(g_detail) != g_detail_seen) {
        g_detail_seen = mem::read<u32>(g_detail);
        static const char* const kLevel[] = {"Low", "Medium", "High"};
        LOGI("app: graphics detail %s", g_detail_seen < 3 ? kLevel[g_detail_seen] : "?");
    }
}

// The pages, once the settings are read (options::init)
bool test_shake() {
    if (!g_camera || !g_shake_fn) return false;
    const unsigned before = controls::shakes();
    Cpu64& c = Cpu64::current();
    const u64 pad = c.call(g_get_pad_fn, {0});
    c.call(g_shake_fn, {pad, 300, 150});
    float x, y, z;
    camera_at(x, y, z);
    // floats in s0-s2: the low halves of d0-d2
    auto as_s = [](float f) {
        u32 b;
        std::memcpy(&b, &f, 4);
        const u64 w = b;
        double d;
        std::memcpy(&d, &w, 8);
        return d;
    };
    c.call(g_shake_fn + 4, {pad, 240, 128}, {as_s(x), as_s(y), as_s(z)});
    return controls::shakes() == before + 2;
}

void add_settings_rows() {
    static bool done = false;
    if (!g_menu_patched || done) return;
    done = true;
    const int rows = menu_rows::add_pages(static_cast<u8*>(mem::g2h(g_menu_table)));
    LOGI("app: settings in the game's menu: %d rows on its pages", rows);
}

}  // namespace lcs::ios::app
