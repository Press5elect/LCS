// PS5_GTALCS - the iOS build's GameController framework (see gamecontroller.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/gamecontroller.h"

#include "ios/foundation.h"
#include "ios/hle64.h"
#include "ios/objc.h"

#include <mutex>

namespace lcs::ios::gamecontroller {

using namespace objc;

namespace {

std::mutex g_lock;
Pad g_pad;
bool g_force_a = false, g_forced = false;  // g_forced: the controller stays connected once used
id g_controller = 0, g_gamepad = 0, g_pause_handler = 0;

// What an element object stands for
enum Element : int {
    kA, kB, kX, kY, kL1, kR1, kL2, kR2,
    kDpad, kLStick, kRStick,             // directional pads
    kUp, kDown, kLeft, kRight,           // the d-pad's buttons
    kLUp, kLDown, kLLeft, kLRight,       // the sticks' buttons
    kRUp, kRDown, kRLeft, kRRight,
    kDpadX, kDpadY, kLX, kLY, kRX, kRY,  // axes
};
struct El : HostState {
    int which = 0;
};
id g_el[kRY + 1] = {};

float value_of(int e) {
    std::lock_guard lk(g_lock);
    const Pad& p = g_pad;
    auto b = [](bool v) { return v ? 1.0f : 0.0f; };
    auto pos = [](float v) { return v > 0 ? v : 0.0f; };
    auto neg = [](float v) { return v < 0 ? -v : 0.0f; };
    switch (e) {
    case kA: return b(p.a || g_force_a);
    case kB: return b(p.b);
    case kX: return b(p.x);
    case kY: return b(p.y);
    case kL1: return b(p.l1);
    case kR1: return b(p.r1);
    case kL2: return p.l2;
    case kR2: return p.r2;
    case kUp: return b(p.up);
    case kDown: return b(p.down);
    case kLeft: return b(p.left);
    case kRight: return b(p.right);
    case kDpadX: return b(p.right) - b(p.left);
    case kDpadY: return b(p.up) - b(p.down);
    case kLX: return p.lx;
    case kLY: return p.ly;
    case kRX: return p.rx;
    case kRY: return p.ry;
    case kLUp: return pos(p.ly);
    case kLDown: return neg(p.ly);
    case kLLeft: return neg(p.lx);
    case kLRight: return pos(p.lx);
    case kRUp: return pos(p.ry);
    case kRDown: return neg(p.ry);
    case kRLeft: return neg(p.rx);
    case kRRight: return pos(p.rx);
    default: return 0;
    }
}

int which(id el) { return ensure_state<El>(el).which; }

id element(const char* cls, int w) {
    id o = alloc(get_class(cls));
    ensure_state<El>(o).which = w;
    return o;
}

}  // namespace

void init() {
    host_class("GCController");
    host_class("GCGamepad");
    host_class("GCExtendedGamepad", "GCGamepad");
    host_class("GCControllerElement");
    host_class("GCControllerButtonInput", "GCControllerElement");
    host_class("GCControllerAxisInput", "GCControllerElement");
    host_class("GCControllerDirectionPad", "GCControllerElement");

    for (int e : {kA, kB, kX, kY, kL1, kR1, kL2, kR2, kUp, kDown, kLeft, kRight, kLUp, kLDown, kLLeft, kLRight,
                  kRUp, kRDown, kRLeft, kRRight})
        g_el[e] = element("GCControllerButtonInput", e);
    for (int e : {kDpadX, kDpadY, kLX, kLY, kRX, kRY}) g_el[e] = element("GCControllerAxisInput", e);
    for (int e : {kDpad, kLStick, kRStick}) g_el[e] = element("GCControllerDirectionPad", e);
    g_controller = alloc(get_class("GCController"));
    g_gamepad = alloc(get_class("GCExtendedGamepad"));

    Class* gc = get_class("GCController");
    class_method(gc, "controllers", [](Cpu64& c) {
        bool on;
        {
            std::lock_guard lk(g_lock);
            on = g_pad.connected || g_forced;
        }
        // two arrays made once (the game asks every frame; objects are never freed)
        static const id s_one = foundation::make_array({g_controller}), s_none = foundation::make_array({});
        c.ret(on ? s_one : s_none);
    });
    class_method(gc, "startWirelessControllerDiscoveryWithCompletionHandler:", [](Cpu64&) {});
    class_method(gc, "stopWirelessControllerDiscovery", [](Cpu64&) {});
    method(gc, "extendedGamepad", [](Cpu64& c) { c.ret(g_gamepad); });
    method(gc, "gamepad", [](Cpu64& c) { c.ret(g_gamepad); });
    method(gc, "microGamepad", [](Cpu64& c) { c.ret(0); });
    method(gc, "isAttachedToDevice", [](Cpu64& c) { c.ret(0); });
    method(gc, "playerIndex", [](Cpu64& c) { c.ret(0); });
    method(gc, "setPlayerIndex:", [](Cpu64&) {});
    method(gc, "vendorName", [](Cpu64& c) { c.ret(foundation::make_string("DualSense Wireless Controller")); });
    method(gc, "setControllerPausedHandler:", [](Cpu64& c) {
        g_pause_handler = block_copy(c, c.g(2));
    });
    method(gc, "controllerPausedHandler", [](Cpu64& c) { c.ret(g_pause_handler); });

    Class* gp = get_class("GCExtendedGamepad");
#define ELEMENT(sel, e) method(gp, sel, [](Cpu64& c) { c.ret(g_el[e]); })
    ELEMENT("buttonA", kA);
    ELEMENT("buttonB", kB);
    ELEMENT("buttonX", kX);
    ELEMENT("buttonY", kY);
    ELEMENT("leftShoulder", kL1);
    ELEMENT("rightShoulder", kR1);
    ELEMENT("leftTrigger", kL2);
    ELEMENT("rightTrigger", kR2);
    ELEMENT("dpad", kDpad);
    ELEMENT("leftThumbstick", kLStick);
    ELEMENT("rightThumbstick", kRStick);
#undef ELEMENT
    method(gp, "controller", [](Cpu64& c) { c.ret(g_controller); });
    method(gp, "setValueChangedHandler:", [](Cpu64&) {});

    // a direction pad's parts: its buttons and axes
    Class* dp = get_class("GCControllerDirectionPad");
    method(dp, "up", [](Cpu64& c) { int w = which(c.g(0)); c.ret(g_el[w == kDpad ? kUp : w == kLStick ? kLUp : kRUp]); });
    method(dp, "down", [](Cpu64& c) { int w = which(c.g(0)); c.ret(g_el[w == kDpad ? kDown : w == kLStick ? kLDown : kRDown]); });
    method(dp, "left", [](Cpu64& c) { int w = which(c.g(0)); c.ret(g_el[w == kDpad ? kLeft : w == kLStick ? kLLeft : kRLeft]); });
    method(dp, "right", [](Cpu64& c) { int w = which(c.g(0)); c.ret(g_el[w == kDpad ? kRight : w == kLStick ? kLRight : kRRight]); });
    method(dp, "xAxis", [](Cpu64& c) { int w = which(c.g(0)); c.ret(g_el[w == kDpad ? kDpadX : w == kLStick ? kLX : kRX]); });
    method(dp, "yAxis", [](Cpu64& c) { int w = which(c.g(0)); c.ret(g_el[w == kDpad ? kDpadY : w == kLStick ? kLY : kRY]); });
    method(dp, "setValueChangedHandler:", [](Cpu64&) {});

    Class* el = get_class("GCControllerElement");
    method(el, "value", [](Cpu64& c) { c.retf(value_of(which(c.g(0)))); });
    method(el, "isPressed", [](Cpu64& c) { c.ret(value_of(which(c.g(0))) > 0.5f); });
    method(el, "pressed", [](Cpu64& c) { c.ret(value_of(which(c.g(0))) > 0.5f); });
    method(el, "isAnalog", [](Cpu64& c) { int w = which(c.g(0)); c.ret(w == kL2 || w == kR2 || w >= kLUp); });
    method(el, "setValueChangedHandler:", [](Cpu64&) {});
    method(el, "setPressedChangedHandler:", [](Cpu64&) {});
}

void force_a(bool down) {
    std::lock_guard lk(g_lock);
    g_force_a = down;
    g_forced = g_forced || down;
}

void set_pad(const Pad& p) {
    bool menu_down;
    {
        std::lock_guard lk(g_lock);
        menu_down = p.menu && !g_pad.menu;
        g_pad = p;
    }
    if (menu_down && g_pause_handler) {
        id h = g_pause_handler;
        foundation::post_main([h] { call_block(h, {g_controller}); });
    }
}

}  // namespace lcs::ios::gamecontroller
