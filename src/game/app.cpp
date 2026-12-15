// PS5_GTALCS - the activity: boot order and the Java methods the game calls.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "game/app.h"

#include "core/controls.h"
#include "core/cpu.h"
#include "core/elf.h"
#include "core/game_fixes.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/menu_rows.h"
#include "core/options.h"
#include "core/timing_fixes.h"
#include "hle/apk.h"
#include "hle/fs.h"
#include "hle/gles.h"
#include "hle/jni.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>

namespace lcs::hle {
void install_ctype_data();
void install_stdio_data();
void install_misc_data();
void name_main_thread();
void set_fast_poll(bool on);
}  // namespace lcs::hle

namespace lcs::app {

namespace {

constexpr const char* kGameLib = "lib/armeabi-v7a/libGTALcs.so";
constexpr const char* kJniLib = "com/rockstargames/gtalcs/GTAJNIlib";
constexpr const char* kWrapper = "com/rockstargames/hal/ActivityWrapper";
constexpr const char* kCommon = "com/rockstargames/gtalcs/CommonAPI";

std::unique_ptr<ElfModule> g_game;
gaddr g_draw = 0, g_pause = 0, g_resume = 0;
gaddr g_btn_down = 0, g_btn_up = 0, g_axis = 0;
Pad g_pad_sent;
// "Tap To Continue": the title screen (the game's legal screen) shows the prompt with
// renderedTapToContinue set and waits with legalScreenState 0 (then 1 while it leaves, 2 when
// done). While it waits, the title presses A for the player: six frames down, then a second up
// (the screen takes about half a second to react, and a press before it takes input is ignored),
// again until the state moves on. Nothing is pressed once it has: the main menu sees no press.
gaddr g_tap_flag = 0, g_tap_state = 0;
int g_tap_frames = 0;  // the auto press's cycle: down while > 60
bool g_tap_logged = false;
std::function<void()> g_quit;
// Detail (see use_console_detail): the game's display preferences, and the once-only reset of
// display settings an earlier build saved at the Low detail it then chose.
gaddr g_detail = 0, g_draw_dist = 0, g_reflections = 0, g_shadows = 0, g_perf_index = 0, g_legal_state = 0;
float g_force_draw_distance = 0;
// CRenderer::ms_lodDistScale, the detail distance's factor on the camera's LOD multiplier
// (CCamera::Process: LODDistMultiplier *= dvLodDistanceScale * ms_lodDistScale); the game's own
// value is kept while the setting detail_distance holds it and put back when it is Game again
gaddr g_lod_scale = 0;
std::string g_files_dir;
bool g_detail_checked = false;

gaddr entry(const char* name) {
    gaddr a = g_game->find(name);
    if (!a) LOGW("app: the game has no %s", name);
    return a;
}

u64 call_jni(const char* name, std::initializer_list<u32> extra) {
    gaddr f = entry(name);
    if (!f) return 0;
    std::vector<u32> args = {jni::env(), jni::find_class(kJniLib)};
    args.insert(args.end(), extra);
    LOGI("app: %s", name);
    return Cpu::current().call(f, args);
}

// The Java methods the game calls back. Each is what the Android activity answered, for a
// console that is always online-less, has a pad and no touch screen.
void define_java(const Config& cfg) {
    g_quit = cfg.quit;
    auto none = [](Cpu&, const jni::CallArgs&) -> u64 { return 0; };
    jni::define(kWrapper, "getDeviceLocale", [](Cpu&, const jni::CallArgs&) -> u64 { return jni::new_string("en_US"); });
    jni::define(kCommon, "GetDeviceLanguage", [](Cpu&, const jni::CallArgs&) -> u64 { return jni::new_string("en"); });
    // The Android loading screen is a Java view over the game; the title has none to show.
    jni::define(kCommon, "ShowLoadingScreen", none);
    jni::define(kCommon, "ShowLoadingBar", none);
    jni::define(kCommon, "HideLoadingScreen", none);
    // The screen stays on and there is no Android UI to show or hide.
    jni::define(kCommon, "setKeepScreenOn", none);
    jni::define(kCommon, "setInUI", none);
    // Videos (the intro) are Android MediaPlayer views. Not played yet: the game is told none is
    // playing, which it treats as the video having ended.
    jni::define(kCommon, "PlaylistInit", none);
    jni::define(kCommon, "PlayVideo", [](Cpu&, const jni::CallArgs& a) -> u64 {
        LOGI("app: video %s (not played)", jni::string_of(a.i(0)).c_str());
        return 0;
    });
    jni::define(kCommon, "isVideoPlaying", none);
    // Social Club's per-frame update and sign-out: nothing to do offline.
    jni::define(kCommon, "CallSocialClubUpdate", none);
    // Social Club: the Java side ran ActivityWrapper.main, whose native (hal::Main::main) builds the
    // sign-in screens and sets gbSocialClubStarted; the game's start-up (gGameState 2) waits for that
    // flag. The console has no Rockstar online service, so the game is told Social Club has started
    // and stays signed out, which is the path the game takes when the player declines to sign in.
    // Everything else the Java side did online or outside the game: no browser, no store, no
    // playlists. QuitApp (the menu's Quit) closes the program, as the activity finished itself.
    jni::define(kCommon, "GoToUrl", [](Cpu&, const jni::CallArgs& a) -> u64 {
        LOGI("app: link %s (offline: not opened)", jni::string_of(a.i(0)).c_str());
        return 0;
    });
    jni::define(kCommon, "GooglePlaylistAvailable", none);
    jni::define(kCommon, "GetVersionName", [](Cpu&, const jni::CallArgs&) -> u64 { return jni::new_string("2.4"); });
    jni::define(kCommon, "QuitApp", [](Cpu&, const jni::CallArgs&) -> u64 {
        LOGI("app: the game asked to quit");
        if (g_quit) g_quit();
        return 0;
    });
    jni::define(kCommon, "StartSocialClub", [](Cpu&, const jni::CallArgs&) -> u64 {
        if (gaddr f = g_game->find("gbSocialClubStarted")) {
            *mem::ptr<u8>(f) = 1;
            LOGI("app: Social Club started (offline)");
        } else {
            LOGE("app: the game has no gbSocialClubStarted");
        }
        return 0;
    });
}

// The menus without their online entries. aScreens is the game's menu table: screens of 0x8cc
// bytes, each a 0x34-byte header and 110 entries of 20 bytes {action, GXT key[8], slot, target
// screen}; a screen's entries end at the first empty one. Taken out (the entries after them move
// up): RS_MOFR, the "Rockstar Games" tile of the main and pause menus (its page holds only the
// store, Rockstar Warehouse and Social Club links), and SOC_OUT, the Social Club sign-out in the
// game settings.
void remove_online_menu_entries() {
    gaddr table = g_game->find("aScreens");
    if (!table) {
        LOGW("app: offline: the game has no aScreens; its menus keep their online entries");
        return;
    }
    constexpr u32 kScreen = 0x8cc, kHeader = 0x34, kEntry = 20, kEntries = (kScreen - kHeader) / kEntry;
    constexpr u32 kScreens = 72;  // the table's screens (what follows it is other data)
    // The online entries (Social Club), and the touchscreen's: there is no touchscreen, accelerometer or
    // phone vibration on the console. View Controls (the touch buttons' legend), Adjust Controls
    // (dragging them), Touch Layout, Touch Steering, Accelerometer, Left Handed Analog and Vibration Feedback.
    // Invert Look and Analog Sensitivity (the camera's look speed) stay: they apply to the sticks.
    static const char* const kRemove[] = {"RS_MOFR", "SOC_OUT", "FET_CT1", "FET_CTD", "FET_CTL", "FET_CT4", "FET_CT5", "FET_CT6", "FET_HAP"};
    int removed = 0;
    for (u32 sc = 0; sc < kScreens; ++sc) {
        u8* first = mem::ptr<u8>(table + sc * kScreen + kHeader);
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
    if (!removed) LOGW("app: offline: no online menu entry found in aScreens");
}


// Cheats: both releases keep the game's own cheats page (screen 58, MM_CHET: Invincibility and a row
// for each cheat, action 127 with the cheat's number; choosing one runs it through DoMobileCheat
// and returns to the game, in-game only) and every cheat enabled (IsCheatEnabled returns 1), but
// no menu leads to that page. A "Cheats" entry (action 2: go to screen 58) is added to the pause
// menus (the screens with Resume, FEI_RES), after Resume. cheats=0 in settings.txt leaves it out.
void add_cheats_menu_entry() {
    gaddr table = g_game->find("aScreens");
    if (!table) return;
    constexpr u32 kScreen = 0x8cc, kHeader = 0x34, kEntry = 20, kEntries = (kScreen - kHeader) / kEntry;
    constexpr u32 kScreens = 72;
    const u8* base = mem::ptr<u8>(table);
    constexpr u32 kCheatsScreen = 58;
    if (std::memcmp(base + kCheatsScreen * kScreen, "MM_CHET", 8) != 0) {
        LOGW("app: cheats: screen 58 is not the cheats page in this version; no Cheats entry");
        return;
    }
    for (u32 sc = 0; sc < kScreens; ++sc) {
        u8* first = mem::ptr<u8>(table + sc * kScreen + kHeader);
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

// ---- The title's settings in the game's own menu ------------------------------------------------
// The rows of the options panel as pages of the game's frontend (core/menu_rows.h): drawn, chosen
// and changed by the game's own code, in its font and layout, with its sounds. The frontend's code
// is pointed at the title in three places:
// - CMenuManager::Draw's CText::Get(TheText, key) calls for the page's title (Draw+0x684), its
//   first row (+0x7ec, +0x2788) and each row's name (+0x2cc8) go to the title, which answers the
//   title's keys and passes the others to CText::Get.
// - CMenuManager::Draw, a row's value: the switch on the row's action (actions 2 to 146) leaves
//   every other action at its default case, which clears the value (Draw+0x26a4: mov r2, #0, then
//   str r2, [r11, #-0xec], the value's text). The mov becomes a call to the title, which sets r2
//   to the row's value for the title's actions and to 0 for the others.
// - CMenuManager::ProcessButtonPresses, left, right and Cross: its two calls of
//   ProcessMultiMenuOptions(dir) (+0x44c, +0xc04) go to the title, which steps the title's rows
//   (with the game's change sound, 196) and passes the others to ProcessMultiMenuOptions.
// Every instruction is checked first; any other version keeps its menu as it is. The code is
// changed at boot (before the game runs), the pages made once the settings are read.
gaddr g_menu_table = 0, g_text_get = 0, g_multi = 0, g_play_sound = 0, g_dm_audio = 0;
bool g_menu_patched = false;
std::map<std::string, gaddr> g_menu_text;  // UTF-16 text in the HLE data area, a buffer per key
std::vector<gaddr> g_row_value;            // and per row, for its value

gaddr put_text(gaddr& buf, const std::string& text) {
    if (!buf) buf = mem::data_alloc(64 * 2, 4);
    menu_rows::to_utf16(mem::ptr<u16>(buf), 64, text);
    return buf;
}

bool bl_to(gaddr at, gaddr target) {  // an ARM bl at `at` calling `target`
    const u32 w = mem::read<u32>(at);
    if ((w >> 24) != 0xEB) return false;
    const s32 off = s32(w << 8) >> 6;  // imm24 * 4, sign-extended
    return at + 8 + u32(off) == target;
}
void write_bl(gaddr at, gaddr target) {
    mem::write<u32>(at, 0xEB000000u | ((u32(s32(target - (at + 8)) >> 2)) & 0xFFFFFFu));
}

void patch_settings_menu() {
    g_menu_table = g_game->find("aScreens");
    const gaddr draw = g_game->find("_ZN12CMenuManager4DrawEv"),
                buttons = g_game->find("_ZN12CMenuManager20ProcessButtonPressesEv");
    g_text_get = g_game->find("_ZN5CText3GetEPKc");
    g_multi = g_game->find("_ZN12CMenuManager23ProcessMultiMenuOptionsEa");
    g_play_sound = g_game->find("_ZN8cDMAudio17PlayFrontEndSoundEtj");
    g_dm_audio = g_game->find("DMAudio");
    if (!g_menu_table || !draw || !buttons || !g_text_get || !g_multi || !g_play_sound || !g_dm_audio || (draw & 1) ||
        (buttons & 1)) {
        LOGW("app: settings in the game's menu: the frontend's functions were not all found; the menu stays as it is");
        return;
    }
    const gaddr value_at = draw + 0x26a4, multi_at[2] = {buttons + 0x44c, buttons + 0xc04};
    const gaddr name_at[4] = {draw + 0x684, draw + 0x7ec, draw + 0x2788, draw + 0x2cc8};
    bool ok = mem::read<u32>(value_at) == 0xE3A02000u && mem::read<u32>(value_at + 4) == 0xE50B20ECu &&
              bl_to(multi_at[0], g_multi) && bl_to(multi_at[1], g_multi) && menu_rows::table_is_known(mem::ptr<u8>(g_menu_table));
    for (gaddr at : name_at) ok = ok && bl_to(at, g_text_get);
    if (!ok) {
        LOGW("app: settings in the game's menu: the frontend is not what this version has; the menu stays as it is");
        return;
    }
    const gaddr value = hle::thunk_for_fn("lcs_menu_row_value", [](Cpu& c) {
        const int row = menu_rows::row_of_action(c.r(3) + 2);
        if (row < 0) {
            c.r(2) = 0;
            return;
        }
        while (int(g_row_value.size()) <= row) g_row_value.push_back(0);
        c.r(2) = put_text(g_row_value[size_t(row)], options::value(row));
    });
    const gaddr name = hle::thunk_for_fn("lcs_menu_text", [](Cpu& c) {
        const char* key = mem::str(c.arg(1));
        std::string text;
        if (menu_rows::text_of_key(key, text))
            c.ret(put_text(g_menu_text[key], text));
        else
            c.ret(u32(c.call(g_text_get, {c.arg(0), c.arg(1)})));
    });
    const gaddr multi = hle::thunk_for_fn("lcs_menu_row_change", [](Cpu& c) {
        const gaddr menu = c.arg(0);
        const int row = menu_rows::chosen_row(mem::ptr<u8>(g_menu_table), mem::read<u32>(menu + 0xa8), mem::read<u32>(menu + 0xc));
        if (row < 0) {
            c.call(g_multi, {menu, c.arg(1)});
            return;
        }
        options::step(row, s8(c.arg(1) & 0xFF));
        c.call(g_play_sound, {g_dm_audio, 196, 0});
    });
    write_bl(value_at, value);
    for (gaddr at : name_at) write_bl(at, name);
    write_bl(multi_at[0], multi);
    write_bl(multi_at[1], multi);
    g_menu_patched = true;
    LOGI("app: settings in the game's menu: the frontend takes the title's rows");
}

// ---- The game fully offline ----------------------------------------------------------------------
// The game fully offline. Its online layer (SocialServices: Rockstar Social Club sign-in, cloud
// saves, analytics and telemetry, the Social Club screen) reaches a Social Club object that is
// only built when the Java side starts the online service, which the console does not have: the
// pause menu's Social Club entry wrote through that missing object (a crash at guest 0xc4 on the
// console, SocialClub::invokedFromIngame). Each entry point is replaced by what the signed-out,
// unreachable-network answer is: not signed in, no network, nothing to send or fetch. The loading
// screen functions in the same class are the game's own UI and stay. GetRockstarId stays too: it
// reads what the device cached (nothing here), and save names are built from it.
// ---- DualSense glyphs ------------------------------------------------------------------------------
// The Android game knows one controller look, an Android pad's (A/B/X/Y, Back, Start): its
// hud_tut_controller_* textures. Every sprite of those is made by CreateSprite(name), from
// Touchscreen::Initialize and from GetSpriteForString (the button icons inside text). The hook
// makes the same sprite, from the title's own glyph of that button instead (tools/make-glyphs.py:
// Cross, Circle, Square, Triangle, OPTIONS, the touch pad, L1...): a name the game's texture
// database lacks, so the game loads it as a PNG from the APK's assets, where the title adds it.
#include "game/glyphs.inc"

constexpr const char kIconPrefix[] = "hud_tut_controller_";
constexpr const char kGlyphPrefix[] = "lcs_dualsense_";
gaddr g_new = 0, g_sprite_ctor = 0, g_sprite_set = 0;

void create_sprite(Cpu& c) {
    const char* name = mem::str(c.arg(0));
    std::string use = name ? name : "";
    if (use.rfind(kIconPrefix, 0) == 0) {
        std::string button = use.substr(sizeof kIconPrefix - 1);
        for (const auto& g : kGlyphs)
            if (button == g.name) use = kGlyphPrefix + button;
    }
    // CreateSprite's own body: new CSprite2d, its constructor, SetTextureNoDictionary(name)
    gaddr sprite = gaddr(c.call(g_new, {4}));
    c.call(g_sprite_ctor, {sprite});
    if (mem::read<u32>(sprite) == 0) {
        gaddr text = mem::heap_alloc(u32(use.size() + 1));
        std::memcpy(mem::g2h(text), use.c_str(), use.size() + 1);
        c.call(g_sprite_set, {sprite, text});
        mem::heap_free(text);
    }
    c.ret(sprite);
}

void use_dualsense_glyphs() {
    g_new = g_game->find("_Znwj");
    g_sprite_ctor = g_game->find("_ZN9CSprite2dC2Ev");
    g_sprite_set = g_game->find("_ZN9CSprite2d22SetTextureNoDictionaryEPKc");
    if (!g_new || !g_sprite_ctor || !g_sprite_set || !g_game->hook("_Z12CreateSpritePKcb", create_sprite)) {
        LOGW("app: the game's controller icons stay (CreateSprite not found)");
        return;
    }
    for (const auto& g : kGlyphs)
        apk::add_own(std::string("assets/Textures_Shared/touch_fe/") + kGlyphPrefix + g.name + ".png", g.png, g.size);
    LOGI("app: DualSense glyphs for %d controller icons", int(sizeof kGlyphs / sizeof *kGlyphs));
}

void go_offline() {
    auto zero = [](Cpu& c) { c.ret(0); };
    static const char* const kOnline[] = {
        "_ZN14SocialServices10IsSignedInEv",
        "_ZN14SocialServices18IsNetworkReachableEv",
        "_ZN14SocialServices17InvokedFromIngameEbPKc",
        "_ZN14SocialServices19SocialClubGuiActiveEv",
        "_ZN14SocialServices18SocialClubSignedInEv",
        "_ZN14SocialServices7SignOutEv",
        "_ZN14SocialServices16SetCloudDelegateEPNS_27SocialServicesCloudDelegateE",
        "_ZN14SocialServices20GetCloudSaveManifestEv",
        "_ZN14SocialServices17ReadCloudSaveFileEi",
        "_ZN14SocialServices18WriteCloudSaveFileEPcii",
        "_ZN14SocialServices17AddAnalyticsEventENS_17eLCSAnalEventTypeE",
        "_ZN14SocialServices17AddAnalyticsEventENS_17eLCSAnalEventTypeEPKc",
        "_ZN14SocialServices17AddAnalyticsEventENS_17eLCSAnalEventTypeEi",
        "_ZN14SocialServices22AddSCTelemetryGameInfoEif",
        "_ZN14SocialServices24AddSCTelemetryPlayerInfoEPKcS1_",
        "_ZN14SocialServices25AddSCTelemetrySessionInfoEff",
    };
    int n = 0;
    for (const char* name : kOnline) n += g_game->hook(name, zero) ? 1 : 0;
    LOGI("app: offline: %d of %d online entry points replaced", n, int(sizeof kOnline / sizeof *kOnline));
    remove_online_menu_entries();
}

// ---- Vibration -----------------------------------------------------------------------------------
// The game still makes the PS2's shakes (crashes, a car's damage, explosions, gunfire, trains,
// weather) through CPad::StartShake, StartShake_Distance, StartShake_Train and StopShaking, but
// those are empty in the phone version (a vibration library of the phone's played its effects).
// They are given the III engine's bodies (core/controls), which reach the DualSense; the camera's
// position is TheCamera's matrix's (+0x30, as CTrain::ProcessControl reads it).
gaddr g_camera = 0;

bool camera_at(float& x, float& y, float& z) {
    x = y = z = 0;
    if (!g_camera) return false;
    x = mem::read<float>(g_camera + 0x30);
    y = mem::read<float>(g_camera + 0x34);
    z = mem::read<float>(g_camera + 0x38);
    return true;
}

float float_arg(Cpu& c, int i) {
    const u32 bits = c.arg(i);
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}

void use_dualsense_vibration() {
    g_camera = g_game->find("TheCamera");
    int n = 0;
    n += g_game->hook("_ZN4CPad10StartShakeEsh", [](Cpu& c) { controls::shake(s16(c.arg(1) & 0xFFFF), int(c.arg(2) & 0xFF)); });
    n += g_game->hook("_ZN4CPad19StartShake_DistanceEshfff", [](Cpu& c) {
        float x, y, z;
        if (camera_at(x, y, z))
            controls::shake_at(s16(c.arg(1) & 0xFFFF), int(c.arg(2) & 0xFF), x - float_arg(c, 3), y - float_arg(c, 4),
                               z - float_arg(c, 5));
    });
    n += g_game->hook("_ZN4CPad16StartShake_TrainEff", [](Cpu& c) {
        float x, y, z;
        if (camera_at(x, y, z)) controls::shake_train(x - float_arg(c, 1), y - float_arg(c, 2));
    });
    n += g_game->hook("_ZN4CPad11StopShakingEs", [](Cpu&) { controls::stop_shaking(); });
    if (n == 4 && g_camera)
        LOGI("app: vibration: the game's shakes reach the DualSense");
    else
        LOGW("app: vibration: %d of 4 shake functions found, camera %s", n, g_camera ? "found" : "not found");
}

// ---- Rolling resistance at any frame rate (core/game_fixes.h) --------------------------------------
// CVehicle::ProcessWheel's four brakes for a wheel rolling with no gas each load fWheelFriction
// (times 1, 0.1, 0.6 or 0.2) into s20 or s21, call tHandlingData::GetMass, and divide. Each of those
// calls is pointed at a thunk that scales the friction by the time step first; the fifth GetMass call
// (the 500 kg test) stays.
gaddr g_get_mass = 0, g_time_step = 0;

void scaled_friction(Cpu& c, int sreg) {
    if (g_time_step) {
        const float k = game_fixes::rolling_resistance_scale(mem::read<float>(g_time_step));
        if (k != 1.0f) {
            float f;
            std::memcpy(&f, &c.ext(sreg), 4);
            f *= k;
            std::memcpy(&c.ext(sreg), &f, 4);
        }
    }
    c.ret(u32(c.call(g_get_mass, {c.r(0)})));
}

void fix_rolling_resistance() {
    const gaddr wheel = g_game->find("_ZN8CVehicle12ProcessWheelER7CVectorS1_S1_S1_ifffcPfP11tWheelStatet");
    g_get_mass = g_game->find("_ZNK13tHandlingData7GetMassEv");
    g_time_step = g_game->find("_ZN6CTimer12ms_fTimeStepE");
    if (!wheel || !g_get_mass || !g_time_step || (wheel & 1)) {
        LOGW("app: rolling resistance fix: ProcessWheel, GetMass or the time step not found; the game's own stays");
        return;
    }
    struct Site { u32 at; const char* name; HleFn fn; };
    static const Site kSites[] = {
        {0x4b8, "lcs_wheel_brake_1", [](Cpu& c) { scaled_friction(c, 20); }},  // fWheelFriction / mass
        {0x748, "lcs_wheel_brake_2", [](Cpu& c) { scaled_friction(c, 20); }},  // 0.1x (under 500 kg)
        {0x790, "lcs_wheel_brake_3", [](Cpu& c) { scaled_friction(c, 21); }},  // 0.6x / (mass + 200)
        {0x7bc, "lcs_wheel_brake_4", [](Cpu& c) { scaled_friction(c, 20); }},  // 0.2x (model 169)
    };
    // ProcessBikeWheel: the same brakes (fWheelFriction / mass, 0.1x, 0.6x / (mass + 200)) in s21, s21, s22
    const gaddr bike = g_game->find("_ZN8CVehicle16ProcessBikeWheelER7CVectorS1_S1_S1_iffffcPfP11tWheelState17eBikeWheelSpecialt");
    static const Site kBikeSites[] = {
        {0x310, "lcs_bike_brake_1", [](Cpu& c) { scaled_friction(c, 21); }},
        {0x6c8, "lcs_bike_brake_2", [](Cpu& c) { scaled_friction(c, 21); }},
        {0x6f8, "lcs_bike_brake_3", [](Cpu& c) { scaled_friction(c, 22); }},
    };
    for (const Site& s : kSites)
        if (!bl_to(wheel + s.at, g_get_mass)) {
            LOGW("app: rolling resistance fix: ProcessWheel is not what this version has; the game's own stays");
            return;
        }
    bool bikes = bike && !(bike & 1);
    for (const Site& s : kBikeSites) bikes = bikes && bl_to(bike + s.at, g_get_mass);
    for (const Site& s : kSites) write_bl(wheel + s.at, hle::thunk_for_fn(s.name, s.fn));
    if (bikes)
        for (const Site& s : kBikeSites) write_bl(bike + s.at, hle::thunk_for_fn(s.name, s.fn));
    LOGI("app: rolling resistance fix in place for cars%s (the setting rolling_fix turns it on)",
         bikes ? " and bikes" : ", not bikes (ProcessBikeWheel not as expected)");
}


// ---- Particles and the radio on the time step (core/timing_fixes.h) ------------------------------
// CParticle::Update is called once, from CGame::Process; that call goes to a thunk
// that scales the particles' rates first. The continuous emitters' AddParticle calls (the sites
// below: every call in the functions gta-stories-recompiled throttles in the PS2 game, the same
// functions here by name and by number of calls, less those whose caller keeps the particle or
// branches away at once) go to a thunk that lets them through at the PS2's rate. The radio's
// UpdateTrackTimers is replaced by the same loop with the time step's PS2 frames.
struct EmitterSite { const char* fn; u32 at; bool rgba; };
const EmitterSite kEmitterSites[] = {
    {"_ZN12CFireManager24ExtinguishPointWithWaterE7CVectorf", 0x1a4, false},
    {"_ZN12CFireManager24ExtinguishPointWithWaterE7CVectorf", 0x1ec, false},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x368, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x3f4, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x480, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x504, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x558, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x700, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x730, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x7d8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x808, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x8a8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x8d8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x978, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x9a8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xaa8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xb38, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xbc8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xdfc, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xe38, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xed0, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xf0c, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xf9c, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0xfd8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1054, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1090, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x11cc, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1268, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1300, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1384, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x141c, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x14cc, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x15b8, false},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1650, false},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x16f8, false},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x17c4, false},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x18cc, false},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1964, false},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1aa8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1b30, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1bb8, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1c38, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1d44, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1df0, false},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1e64, true},
    {"_ZN15CParticleObject11UpdateCloseEv", 0x1f40, true},
    {"_ZN4CPed9PreRenderEv", 0x330, false},
    {"_ZN4CPed9PreRenderEv", 0x828, false},
    {"_ZN12CWaterCannon8PushPedsEv", 0x2f4, false},
    {"_ZN12CWaterCannon8PushPedsEv", 0x374, false},
    {"_ZN8CWeather18AddStreamAfterRainEv", 0x16c, true},
    {"_ZN8CWeather26AddSplashesDuringHurricaneEv", 0x1b8, true},
    {"_ZN8CWeather7AddRainEv", 0x1f0, true},
    {"_ZN8CWeather7AddRainEv", 0x2a4, true},
    {"_ZN8CWeather7AddRainEv", 0x334, true},
    {"_ZN8CWeather10AddBeastieEv", 0x144, false},
    {"_ZN11CAutomobile15ProcessBuoyancyEv", 0x78c, true},
    {"_ZN11CAutomobile15ProcessBuoyancyEv", 0x804, true},
    {"_ZN11CAutomobile15ProcessBuoyancyEv", 0xcfc, true},
    {"_ZN11CAutomobile26AddDamagedVehicleParticlesEv", 0x2dc, false},
    {"_ZN11CAutomobile26AddDamagedVehicleParticlesEv", 0x528, false},
    {"_ZN11CAutomobile26AddDamagedVehicleParticlesEv", 0x5c0, false},
    {"_ZN11CAutomobile26AddDamagedVehicleParticlesEv", 0x6bc, false},
    {"_ZN11CAutomobile26AddDamagedVehicleParticlesEv", 0x8b0, false},
    {"_ZN11CAutomobile26AddDamagedVehicleParticlesEv", 0x938, false},
    {"_ZN11CAutomobile26AddDamagedVehicleParticlesEv", 0x98c, false},
    {"_ZN11CAutomobile26AddDamagedVehicleParticlesEv", 0x9dc, false},
    {"_ZN11CAutomobile20AddWheelDirtAndWaterER9CColPointj", 0x1a4, true},
    {"_ZN11CAutomobile20AddWheelDirtAndWaterER9CColPointj", 0x270, true},
    {"_ZN11CAutomobile20AddWheelDirtAndWaterER9CColPointj", 0x338, true},
    {"_ZN11CAutomobile20AddWheelDirtAndWaterER9CColPointj", 0x464, true},
    {"_ZN11CAutomobile20AddWheelDirtAndWaterER9CColPointj", 0x58c, true},
    {"_ZN11CAutomobile14ProcessControlEv", 0xaac, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0xb38, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0xbc8, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0xc54, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0xcfc, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0xddc, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0xe84, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0xf28, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0x15dc, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0x1684, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0x16c0, false},
    {"_ZN11CAutomobile14ProcessControlEv", 0x3e10, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x2bc, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x3ac, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x788, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x2754, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x288c, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x3418, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x3484, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x34c4, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x4ab0, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x5104, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x5a3c, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x5ab4, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x5de8, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x5f08, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x5f98, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x6274, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x632c, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x676c, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x67d4, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x6ecc, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x6f8c, true},
    {"_ZN11CAutomobile9PreRenderEv", 0x76cc, false},
    {"_ZN11CAutomobile9PreRenderEv", 0x77c0, false},
    {"_ZN5CBike20AddWheelDirtAndWaterER9CColPointj", 0x324, true},
    {"_ZN5CBike20AddWheelDirtAndWaterER9CColPointj", 0x40c, true},
    {"_ZN5CBike20AddWheelDirtAndWaterER9CColPointj", 0x510, true},
    {"_ZN5CBike26AddDamagedVehicleParticlesEv", 0x220, false},
    {"_ZN5CBike26AddDamagedVehicleParticlesEv", 0x2d8, false},
    {"_ZN5CBike26AddDamagedVehicleParticlesEv", 0x3fc, false},
    {"_ZN5CBike26AddDamagedVehicleParticlesEv", 0x4b8, false},
    {"_ZN5CBike26AddDamagedVehicleParticlesEv", 0x560, false},
    {"_ZN5CBike14ProcessControlEv", 0x1f2c, false},
    {"_ZN5CBike14ProcessControlEv", 0x1f68, false},
    {"_ZN5CBike14ProcessControlEv", 0x1ff0, false},
    {"_ZN5CBike9PreRenderEv", 0x158, false},
    {"_ZN5CBike9PreRenderEv", 0x1d08, false},
    {"_ZN5CBike9PreRenderEv", 0x1d60, false},
    {"_ZN5CBike9PreRenderEv", 0x1dbc, false},
    {"_ZN5CBike9PreRenderEv", 0x1e00, false},
    {"_ZN5CBike9PreRenderEv", 0x22c8, false},
    {"_ZN5CBike9PreRenderEv", 0x2300, false},
    {"_ZN5CBike9PreRenderEv", 0x2de0, false},
    {"_ZN5CBike9PreRenderEv", 0x2e40, false},
    {"_ZN5CBoat14ProcessControlEv", 0xa34, false},
    {"_ZN5CBoat14ProcessControlEv", 0x14b4, false},
    {"_ZN5CBoat14ProcessControlEv", 0x1564, false},
    {"_ZN5CBoat14ProcessControlEv", 0x1dc0, true},
    {"_ZN5CBoat14ProcessControlEv", 0x20a0, true},
    {"_ZN5CBoat14ProcessControlEv", 0x2104, true},
    {"_ZN5CBoat14ProcessControlEv", 0x2170, false},
    {"_ZN5CBoat14ProcessControlEv", 0x22a0, true},
    {"_ZN5CBoat14ProcessControlEv", 0x2330, true},
    {"_ZN8CVehicle18BladeColSectorListER8CPtrListR9CColModelR7CMatrixsf", 0x434, false},
    {"_ZN8CVehicle18BladeColSectorListER8CPtrListR9CColModelR7CMatrixsf", 0x488, false},
    {"_ZN8CVehicle18BladeColSectorListER8CPtrListR9CColModelR7CMatrixsf", 0x8bc, false},
    {"_ZN8CVehicle18BladeColSectorListER8CPtrListR9CColModelR7CMatrixsf", 0x8f8, false},
    {"_ZN8CVehicle18BladeColSectorListER8CPtrListR9CColModelR7CMatrixsf", 0x960, false},
    {"_ZN8CVehicle16HeliDustGenerateEP7CEntityffi", 0x37c, true},
    {"_ZN8CVehicle16HeliDustGenerateEP7CEntityffi", 0x3c0, true},
    {"_ZN8CVehicle16HeliDustGenerateEP7CEntityffi", 0x4b4, true},
};
std::map<gaddr, gaddr> g_emitter_target;  // return address -> the AddParticle overload it called
gaddr g_particle_update = 0, g_radio_disc = 0, g_emitter_add_rgba = 0;
timing_fixes::ParticleLayout g_particle_layout;

void fix_frame_timing() {
    if (!g_time_step) g_time_step = g_game->find("_ZN6CTimer12ms_fTimeStepE");
    if (!g_time_step) {
        LOGW("app: frame timing fixes: the time step not found; particles and radio stay per frame");
        return;
    }
    // The radio: the same loop as the game's (40 stations, a count every 12 bytes from +0x20, while
    // bgRunningDisc is set), adding the PS2 frames the time step holds
    g_radio_disc = g_game->find("bgRunningDisc");
    const gaddr timers = g_game->find("_ZN13cMusicManager17UpdateTrackTimersEv");
    if (timers && g_radio_disc && mem::read<u32>(timers + 0x1c) == 0xe3a03028u /* mov r3, #40 */ &&
        g_game->hook("_ZN13cMusicManager17UpdateTrackTimersEv", [](Cpu& c) {
            if (!mem::read<u8>(g_radio_disc)) return;
            const u32 add = timing_fixes::radio_frames(mem::read<float>(g_time_step));
            for (u32 i = 0; i < 40; ++i) {
                const gaddr count = c.r(0) + 0x20 + i * 12;
                mem::write<u32>(count, mem::read<u32>(count) + add);
            }
        }))
        LOGI("app: radio timing fix in place (the setting radio_fix turns it on)");
    else
        LOGW("app: radio timing fix: UpdateTrackTimers is not what this version has; the game's own stays");

    // The particles
    g_particle_update = g_game->find("_ZN9CParticle6UpdateEv");
    g_particle_layout.systems_var = g_game->find("mod_ParticleSystemManager");
    const gaddr process = g_game->find("_ZN5CGame7ProcessEf");
    const gaddr update_call = process + 0x138;  // bl CParticle::Update
    const gaddr add_rgba = g_game->find("_ZN9CParticle11AddParticleE13tParticleTypeRK7CVectorS3_P7CEntityfRK7RslRGBAiiii");
    const gaddr add = g_game->find("_ZN9CParticle11AddParticleE13tParticleTypeRK7CVectorS3_P7CEntityfiiii");
    // Update's walk: 82 systems of 0x94 bytes (cmp 0x2f68), the list at +0x90, next at +0x48
    if (!g_particle_update || !g_particle_layout.systems_var || !add || !add_rgba ||
        !process || !bl_to(update_call, g_particle_update) ||
        mem::read<u32>(g_particle_update + 0x880) != 0xe3023f68u) {
        LOGW("app: particle timing fix: CParticle::Update is not what this version has; particles stay per frame");
        return;
    }
    write_bl(update_call, hle::thunk_for_fn("lcs_particle_update", [](Cpu& c) {
        timing_fixes::before_particle_update(g_particle_layout, mem::read<float>(g_time_step));
        c.call(g_particle_update, {});
    }));
    const gaddr emit = hle::thunk_for_fn("lcs_particle_emitter", [](Cpu& c) {
        const u32 ret = c.r(14);
        const auto it = g_emitter_target.find(ret);
        if (it == g_emitter_target.end()) {  // not one of ours: cannot happen, but add the particle
            LOGE("app: particle emitter thunk from an unknown call 0x%x", ret);
            return;
        }
        if (!timing_fixes::emitter_passes(ret, c.arg(3), mem::read<float>(g_time_step))) {
            c.ret(0);  // as AddParticle with the pool full; these callers don't use it
            return;
        }
        std::vector<u32> args;
        const int n = it->second == g_emitter_add_rgba ? 10 : 9;
        for (int i = 0; i < n; ++i) args.push_back(c.arg(i));
        c.ret(u32(c.call(it->second, args)));
    });
    g_emitter_add_rgba = add_rgba;
    int placed = 0, skipped = 0;
    for (const EmitterSite& s : kEmitterSites) {
        const gaddr fn = g_game->find(s.fn);
        const gaddr target = s.rgba ? add_rgba : add;
        if (!fn || !bl_to(fn + s.at, target)) {
            ++skipped;
            continue;
        }
        g_emitter_target[fn + s.at + 4] = target;
        write_bl(fn + s.at, emit);
        ++placed;
    }
    LOGI("app: particle timing fix in place: Update and %d emitter calls (%d not as expected; the setting particle_fix turns it on)",
         placed, skipped);
}
// ---- Detail --------------------------------------------------------------------------------------
// The Android game picks its detail from the phone it runs on. The activity passes the CPU's top
// clock to setDeviceInfo, and SetDevicePerfIndex turns it into a device class (over 2.5 GHz
// AndroidVeryHigh, over 2.0 AndroidHigh, over 1.49 AndroidMid, else AndroidLow). The class sets
// the display defaults (RestoreDisplayDefaults): graphics detail, reflections, dynamic shadows.
// The detail level then sets the draw distance (0.5 / 0.75 / 1.0), the LOD distance scale (2 /
// 2.5 / 3), how many peds and vehicles are drawn, and the 3D scene's resolution.
//
// Without setDeviceInfo the game saw a 0 MHz phone: AndroidLow, Low detail, half the draw distance,
// and the scene at a quarter of the screen's resolution. The console's 3.5 GHz is passed instead.
//
// The scene's resolution: GetOffscreenResScale(width, height) caps the scene at 1920 pixels wide
// (for 3840x2160 a scale of 0.5), then multiplies by 0.5 / 0.75 / 1.0 for the detail level. It is
// replaced by the title's render scale: the display's full resolution, or more (supersampling).
void use_console_detail(const Config& cfg) {
    static float s_scale = 1.0f;
    s_scale = cfg.render_scale > 0.1f ? cfg.render_scale : 1.0f;
    if (g_game->hook("_Z20GetOffscreenResScaleff", [](Cpu& c) { c.retf(s_scale); }))
        LOGI("app: the 3D scene at %.2fx the display's resolution (the game's own cap: 1920 pixels wide)", s_scale);
    else
        LOGW("app: GetOffscreenResScale not found: the scene keeps the game's resolution");
    g_detail = g_game->find("_ZN12CMenuManager21m_PrefsGraphicsDetailE");
    g_draw_dist = g_game->find("_ZN12CMenuManager19m_PrefsDrawDistanceE");
    g_reflections = g_game->find("_ZN12CMenuManager18m_PrefsReflectionsE");
    g_shadows = g_game->find("_ZN12CMenuManager21m_PrefsDynamicShadowsE");
    g_perf_index = g_game->find("g_AndroidPerfIndex");
    g_legal_state = g_game->find("legalScreenState");
    g_force_draw_distance = cfg.draw_distance;
    g_lod_scale = g_game->find("_ZN9CRenderer15ms_lodDistScaleE");
    if (!g_lod_scale) LOGW("app: CRenderer::ms_lodDistScale not found: the detail distance stays the game's");
    g_files_dir = cfg.files_dir;
    if (!g_detail || !g_draw_dist || !g_perf_index || !g_legal_state)
        LOGW("app: detail settings not all found (detail %d, draw distance %d, device class %d, title screen %d)",
             g_detail != 0, g_draw_dist != 0, g_perf_index != 0, g_legal_state != 0);
}

void log_detail(const char* when) {
    if (!g_detail || !g_draw_dist) return;
    static const char* const kClass[] = {"AndroidLow", "AndroidMid", "AndroidHigh", "AndroidVeryHigh"};
    static const char* const kLevel[] = {"Low", "Medium", "High"};
    const u32 pi = g_perf_index ? mem::read<u32>(g_perf_index) : 99, lv = mem::read<u32>(g_detail);
    float dd;
    u32 bits = mem::read<u32>(g_draw_dist);
    std::memcpy(&dd, &bits, 4);
    LOGI("app: detail %s: device class %s, graphics detail %s, draw distance %.2f, reflections %d, dynamic shadows %d",
         when, pi < 4 ? kClass[pi] : "?", lv < 3 ? kLevel[lv] : "?", dd, g_reflections ? mem::read<u8>(g_reflections) : -1,
         g_shadows ? mem::read<u8>(g_shadows) : -1);
}

// Once the game has loaded its settings (the title screen is done): a settings file an earlier
// build saved holds the Low detail that build chose by mistake. Once, the display settings go back
// to the defaults for this device class (what Restore Defaults on the display page does), and are
// saved; a marker file in the game's files folder records it. The player's own choices after that
// are kept.
void check_detail_once() {
    if (g_detail_checked || !g_legal_state || mem::read<u32>(g_legal_state) != 2) return;
    g_detail_checked = true;
    log_detail("loaded");
    const std::string marker = g_files_dir + "/lcs-display-defaults-1";
    std::error_code ec;
    if (!std::filesystem::exists(marker, ec)) {
        gaddr restore = g_game->find("_Z22RestoreDisplayDefaultsv"), save = g_game->find("_ZN12CMenuManager12SaveSettingsEv"),
              menu = g_game->find("FrontEndMenuManager");
        if (restore && save && menu) {
            Cpu::current().call(restore, {});
            Cpu::current().call(save, {menu});
            if (std::FILE* f = std::fopen(marker.c_str(), "w")) {
                std::fputs("The display settings were reset once to this device's defaults.\n", f);
                std::fclose(f);
            }
            log_detail("reset once to the defaults");
        }
    }
}

}  // namespace

bool boot(const Config& cfg) {
    if (!mem::init()) return false;
    cpu::set_unsafe_fp(cfg.unsafe_fp);
    hle::set_fast_poll(cfg.fast_poll);
    cpu::init();
    hle::name_main_thread();
    hle::install_ctype_data();
    hle::install_stdio_data();
    hle::install_misc_data();
    jni::init();
    define_java(cfg);

    fs::mount(fs::kObbDir, cfg.obb_dir);
    fs::mount(fs::kGameFiles, cfg.files_dir);
    fs::mount(fs::kPrivateFiles, cfg.saves_dir);

    if (!apk::open(cfg.apk)) return false;
    std::vector<u8> so;
    if (!apk::read(kGameLib, so)) {
        LOGE("app: %s is not in the APK", kGameLib);
        return false;
    }
    g_game = std::make_unique<ElfModule>();
    if (!g_game->load("libGTALcs.so", so) || !g_game->relocate()) return false;
    hle::report_missing();
    go_offline();
    if (cfg.cheats) add_cheats_menu_entry();
    // No cloud on the console: the save screens' "Cloud Not Available" slots go, whatever the settings say
    if (const gaddr t = g_game->find("aScreens"))
        if (const int n = menu_rows::remove_cloud_slots(mem::ptr<u8>(t)))
            LOGI("app: %d cloud-save rows taken out of Load, Delete and Save Game", n);
    if (cfg.settings_in_menu) patch_settings_menu();
    use_dualsense_glyphs();
    use_dualsense_vibration();
    fix_rolling_resistance();
    fix_frame_timing();
    use_console_detail(cfg);
    if (cfg.skip_tap_to_continue) {
        g_tap_flag = g_game->find("renderedTapToContinue");
        g_tap_state = g_game->find("legalScreenState");
        if (!g_tap_flag || !g_tap_state) LOGW("app: renderedTapToContinue not found: Tap To Continue stays");
    }

    if (!gl::load()) return false;
    hle::egl_set_current_main();

    g_game->run_constructors();

    gaddr onload = entry("JNI_OnLoad");
    if (onload) LOGI("app: JNI_OnLoad -> 0x%x", u32(Cpu::current().call(onload, {jni::vm(), 0})));

    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_setAssetManager", {jni::new_object("android/content/res/AssetManager")});
    // setGameFilesDir adds one WAD (an OBB file) to g_WADFilePath; the activity passes the main
    // OBB and then the patch OBB, by their full paths.
    for (const char* kind : {"main.", "patch."}) {
        std::string found;
        std::error_code ec;
        for (auto& e : std::filesystem::directory_iterator(cfg.obb_dir, ec)) {
            std::string n = e.path().filename().string();
            if (n.rfind(kind, 0) == 0 && n.size() > 4 && n.compare(n.size() - 4, 4, ".obb") == 0) found = n;
        }
        if (found.empty()) {
            if (std::string(kind) == "main.") {
                LOGE("app: no main.*.obb in %s", cfg.obb_dir.c_str());
                return false;
            }
            continue;
        }
        LOGI("app: data file %s", found.c_str());
        call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_setGameFilesDir", {jni::new_string(std::string(fs::kObbDir) + found)});
    }
    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_setPrivateFilesDir", {jni::new_string(fs::kPrivateFiles)});
    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_setOSVersion", {19});
    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_setHasVibrator", {0});
    // The activity's device report: the CPU's top clock (kHz), then three
    // device names (none of the device families the game knows)
    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_setDeviceInfo",
             {cfg.cpu_max_khz, jni::new_string("PlayStation 5"), jni::new_string("Sony"), jni::new_string("PS5")});
    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnInit", {});
    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_setDisplaySize", {u32(cfg.width), u32(cfg.height)});
    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnResume", {});

    // One pad, as the Java side reported a connected controller (GTAGLview.getNumberControllers).
    call_jni("Java_com_rockstargames_gtalcs_GTAJNIlib_setNoJoysticks", {1});
    g_btn_down = entry("Java_com_rockstargames_gtalcs_GTAJNIlib_onJoyButtonDown");
    g_btn_up = entry("Java_com_rockstargames_gtalcs_GTAJNIlib_onJoyButtonUp");
    g_axis = entry("Java_com_rockstargames_gtalcs_GTAJNIlib_setJoyAxis");

    g_draw = entry("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnDrawFrame");
    g_pause = entry("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnPause");
    g_resume = entry("Java_com_rockstargames_gtalcs_GTAJNIlib_viewOnResume");
    return g_draw != 0;
}

void frame(float ms) {
    u32 bits;
    std::memcpy(&bits, &ms, 4);
    if (g_force_draw_distance > 0 && g_draw_dist) {
        u32 dd;
        std::memcpy(&dd, &g_force_draw_distance, 4);
        mem::write<u32>(g_draw_dist, dd);
    }
    if (g_lod_scale) {
        static bool s_held = false;
        static u32 s_game = 0;
        const float f = game_fixes::g_detail_distance.load(std::memory_order_relaxed);
        if (f > 0) {
            if (!s_held) s_game = mem::read<u32>(g_lod_scale);
            s_held = true;
            float game;
            std::memcpy(&game, &s_game, 4);
            const float v = game * game_fixes::distance_factor(game_fixes::g_detail_distance, "detail distance");
            u32 b;
            std::memcpy(&b, &v, 4);
            mem::write<u32>(g_lod_scale, b);
        } else if (s_held) {
            mem::write<u32>(g_lod_scale, s_game);
            s_held = false;
        }
    }
    Cpu::current().call(g_draw, {jni::env(), jni::find_class(kJniLib), bits});
    check_detail_once();
    if (g_menu_patched) options::save_if_changed();
    // The detail the game is using, logged whenever it changes (its saved settings load after the
    // first frames; the menu can change it), with the title screen's state beside it
    if (g_detail && g_draw_dist) {
        static std::array<u32, 4> last{~0u, ~0u, ~0u, ~0u};
        const std::array<u32, 4> now{mem::read<u32>(g_detail), mem::read<u32>(g_draw_dist),
                                     g_perf_index ? mem::read<u32>(g_perf_index) : 0u,
                                     g_legal_state ? mem::read<u32>(g_legal_state) : 0u};
        if (now != last) {
            last = now;
            LOGI("app: title screen state %u", g_legal_state ? mem::read<u32>(g_legal_state) : 0u);
            log_detail("now");
        }
    }
}
void set_draw_distance(float d) { g_force_draw_distance = d; }

bool test_shake() {
    const gaddr shake = g_game->find("_ZN4CPad10StartShakeEsh"), at = g_game->find("_ZN4CPad19StartShake_DistanceEshfff"),
                pad = g_game->find("_ZN4CPad6GetPadEi");
    if (!shake || !at || !pad) return false;
    const unsigned before = controls::shakes();
    const u32 p = u32(Cpu::current().call(pad, {0}));
    Cpu::current().call(shake, {p, 300, 150});
    float x, y, z;
    camera_at(x, y, z);
    u32 bx, by, bz;
    std::memcpy(&bx, &x, 4);
    std::memcpy(&by, &y, 4);
    std::memcpy(&bz, &z, 4);
    Cpu::current().call(at, {p, 240, 128, bx, by, bz});
    return controls::shakes() == before + 2;
}

void add_settings_rows() {
    static bool done = false;
    if (!g_menu_patched || done) return;
    done = true;
    menu_rows::add_pages(mem::ptr<u8>(g_menu_table));
}

void set_pad(const Pad& in) {
    Pad pad = in;
    if (g_tap_flag && g_tap_state) {
        if (mem::read<u8>(g_tap_flag) && mem::read<u32>(g_tap_state) == 0) {
            if (!g_tap_logged) LOGI("app: Tap To Continue: continuing for the player");
            g_tap_logged = true;
            if (g_tap_frames <= 0) g_tap_frames = 66;
            if (g_tap_frames-- > 60) pad.buttons |= 1u << kA;
        } else {
            g_tap_frames = 0;
        }
    }
    // The Java side queued these on the GL thread before the next onDrawFrame; so does this.
    Cpu& c = Cpu::current();
    u32 env = jni::env(), cls = jni::find_class(kJniLib);
    unsigned changed = pad.buttons ^ g_pad_sent.buttons;
    for (unsigned b = 0; b < 16; ++b) {
        if (!(changed >> b & 1)) continue;
        gaddr f = (pad.buttons >> b & 1) ? g_btn_down : g_btn_up;
        if (f) c.call(f, {env, cls, 0, b});
    }
    for (unsigned a = 0; a < 6; ++a) {
        if (pad.axes[a] == g_pad_sent.axes[a] || !g_axis) continue;
        u32 bits;
        std::memcpy(&bits, &pad.axes[a], 4);
        c.call(g_axis, {env, cls, 0, a, bits});
    }
    g_pad_sent = pad;
}

void pause() { if (g_pause) Cpu::current().call(g_pause, {jni::env(), jni::find_class(kJniLib)}); }
void resume() { if (g_resume) Cpu::current().call(g_resume, {jni::env(), jni::find_class(kJniLib)}); }

}  // namespace lcs::app
