// PS5_GTALCS - the activity: boot order and the Java methods the game calls.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "game/app.h"

#include "core/cpu.h"
#include "core/elf.h"
#include "core/log.h"
#include "core/memory.h"
#include "hle/apk.h"
#include "hle/fs.h"
#include "hle/gles.h"
#include "hle/jni.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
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
    static const char* const kRemove[] = {"RS_MOFR", "SOC_OUT"};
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
            LOGI("app: offline: menu screen %u: %s taken out", sc, key);
        }
    }
    if (!removed) LOGW("app: offline: no online menu entry found in aScreens");
}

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
    use_dualsense_glyphs();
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
    Cpu::current().call(g_draw, {jni::env(), jni::find_class(kJniLib), bits});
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
