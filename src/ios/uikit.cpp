// PS5_GTALCS - the iOS build's UIKit, GLKit, EAGLContext and audio session.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/uikit.h"

#include "core/gfx.h"
#include "core/log.h"
#include "ios/foundation.h"
#include "ios/hle64.h"

#include <algorithm>
#include <chrono>

namespace lcs::ios::uikit {

using namespace objc;
using foundation::make_array;
using foundation::make_string;

namespace {

int g_w = 1920, g_h = 1080;
double g_scale = 2.0;
id g_app = 0, g_window = 0, g_glk_vc = 0;
int g_fps = 60;

struct Rect {
    double x = 0, y = 0, w = 0, h = 0;
};
struct View : HostState {
    Rect frame;
    id superview = 0, layer = 0, delegate = 0, context = 0, root = 0;
    std::vector<id> subviews;
    double scale = 0;
    bool hidden = false;
};
struct Controller : HostState {
    id view = 0;
    bool loaded = false, paused = false;
    std::vector<id> stack;  // a navigation controller's
    id nav = 0;
    std::chrono::steady_clock::time_point last_update{}, last_draw{};
    double since_update = 0, since_draw = 0;
    u64 frames = 0;
};
struct Layer : HostState {
    double scale = 0;
};

void ret_rect(Cpu64& c, const Rect& r) {
    c.set_d(0, r.x);
    c.set_d(1, r.y);
    c.set_d(2, r.w);
    c.set_d(3, r.h);
}
Rect arg_rect(Cpu64& c) { return {c.d(0), c.d(1), c.d(2), c.d(3)}; }
Rect screen_rect() { return {0, 0, g_w / g_scale, g_h / g_scale}; }

View& view(id v) { return ensure_state<View>(v); }
Controller& ctl(id v) { return ensure_state<Controller>(v); }

id make_view(const char* cls, const Rect& r) {
    id v = alloc(get_class(cls));
    view(v).frame = r;
    return v;
}

// -[UIViewController view]: loads it on first use (loadView, then viewDidLoad), as UIKit does
id controller_view(id vc) {
    Controller& s = ctl(vc);
    if (!s.loaded) {
        s.loaded = true;
        send(vc, "loadView");
        if (!s.view) s.view = make_view("UIView", screen_rect());
        send(vc, "viewDidLoad");
    }
    return s.view;
}

void appear(id vc) {
    controller_view(vc);
    send(vc, "viewWillAppear:", {0});
    send(vc, "viewWillLayoutSubviews");
    send(vc, "viewDidLayoutSubviews");
    send(vc, "viewDidAppear:", {0});
}

// GL entry points the GLKView needs
using BindFb = void (*)(unsigned, unsigned);
using Viewport = void (*)(int, int, int, int);
BindFb g_bind_fb = nullptr;
Viewport g_viewport = nullptr;

void bind_drawable() {
    if (!g_bind_fb) {
        g_bind_fb = reinterpret_cast<BindFb>(gfx::get_proc("glBindFramebuffer"));
        g_viewport = reinterpret_cast<Viewport>(gfx::get_proc("glViewport"));
    }
    g_bind_fb(0x8D40, 0);  // GL_FRAMEBUFFER, the default framebuffer
    g_viewport(0, 0, g_w, g_h);
}

}  // namespace

id application() { return g_app; }
id key_window() { return g_window; }
id glk_view_controller() { return g_glk_vc; }
int preferred_fps() { return g_fps; }

void glk_frame() {
    id vc = g_glk_vc;
    if (!vc) return;
    Controller& s = ctl(vc);
    if (s.paused) return;
    auto now = std::chrono::steady_clock::now();
    s.since_update = s.last_update.time_since_epoch().count() ? std::chrono::duration<double>(now - s.last_update).count() : 1.0 / g_fps;
    s.last_update = now;
    if (responds(vc, sel("update"))) send(vc, "update");
    id v = controller_view(vc);
    id del = view(v).delegate ? view(v).delegate : vc;
    bind_drawable();
    auto t = std::chrono::steady_clock::now();
    s.since_draw = s.last_draw.time_since_epoch().count() ? std::chrono::duration<double>(t - s.last_draw).count() : 1.0 / g_fps;
    s.last_draw = t;
    Rect r = view(v).frame;
    send(del, "glkView:drawInRect:", {v}, {r.x, r.y, r.w, r.h});
    ++s.frames;
}

void init(int width_px, int height_px, double scale) {
    g_w = width_px;
    g_h = height_px;
    g_scale = scale;

    host_class("UIResponder");
    host_class("UIApplication", "UIResponder");
    host_class("UIView", "UIResponder");
    host_class("UIWindow", "UIView");
    host_class("GLKView", "UIView");
    for (const char* n : {"UILabel", "UIImageView", "UIScrollView", "UIButton", "UITextField", "UIActivityIndicatorView"})
        host_class(n, "UIView");
    host_class("UIControl", "UIView");
    host_class("UITableView", "UIScrollView");
    host_class("UIViewController", "UIResponder");
    host_class("UINavigationController", "UIViewController");
    host_class("GLKViewController", "UIViewController");
    for (const char* n : {"UIScreen", "UIDevice", "CALayer", "EAGLContext", "UIColor", "UIFont", "UIImage",
                          "UITraitCollection", "AVAudioSession", "GCController", "CMMotionManager", "UIBezierPath",
                          "CATransaction", "CATransition", "CAMediaTimingFunction", "AVPlayer", "AVPlayerLayer",
                          "UITableViewCell", "MPMusicPlayerController", "MPMediaQuery", "MPMediaLibrary",
                          "MPMediaPropertyPredicate"})
        host_class(n);

    // AVPlayer: the intro movie. Video is not decoded in this build yet, so a player reports
    // AVPlayerStatusFailed to its status observer, and the game takes its own "the movie could not
    // play" path (it stops the movie and carries on, as on a device that cannot play it).
    Class* avp = get_class("AVPlayer");
    class_method(avp, "playerWithURL:", [](Cpu64& c) {
        LOGI("uikit: the game plays a movie: %s (not decoded in this build: skipped)",
             foundation::describe(c.g(2)).c_str());
        c.ret(alloc(get_class("AVPlayer")));
    });
    method(avp, "initWithURL:", [](Cpu64& c) { c.ret(c.x(0)); });
    method(avp, "status", [](Cpu64& c) { c.ret(2); });  // AVPlayerStatusFailed
    method(avp, "error", [](Cpu64& c) { c.ret(0); });
    method(avp, "currentItem", [](Cpu64& c) { c.ret(0); });
    for (const char* m : {"play", "pause", "setVolume:", "setMuted:", "removeObserver:forKeyPath:",
                          "removeObserver:forKeyPath:context:", "setActionAtItemEnd:", "seekToTime:"})
        method(avp, m, [](Cpu64&) {});
    method(avp, "addObserver:forKeyPath:options:context:", [](Cpu64& c) {
        id self = c.g(0), observer = c.g(2), path = c.g(3);
        u64 ctx = c.x(5);
        foundation::post_main([self, observer, path, ctx] {
            send(observer, "observeValueForKeyPath:ofObject:change:context:", {path, self, 0, ctx});
        });
    });
    class_method(get_class("AVPlayerLayer"), "playerLayerWithPlayer:", [](Cpu64& c) {
        c.ret(alloc(get_class("AVPlayerLayer")));
    });
    for (const char* m : {"setVideoGravity:", "setBounds:", "setFrame:", "removeFromSuperlayer", "setHidden:"})
        method(get_class("AVPlayerLayer"), m, [](Cpu64&) {});

    // UIApplication
    Class* app = get_class("UIApplication");
    class_method(app, "sharedApplication", [](Cpu64& c) { c.ret(g_app); });
    method(app, "delegate", [](Cpu64& c) { c.ret(view(c.g(0)).delegate); });
    method(app, "setDelegate:", [](Cpu64& c) { view(c.g(0)).delegate = c.g(2); });
    method(app, "keyWindow", [](Cpu64& c) { c.ret(g_window); });
    method(app, "windows", [](Cpu64& c) { c.ret(make_array({g_window})); });
    method(app, "applicationState", [](Cpu64& c) { c.ret(0); });  // active
    method(app, "statusBarOrientation", [](Cpu64& c) { c.ret(3); });  // landscape right
    method(app, "setIdleTimerDisabled:", [](Cpu64&) {});
    method(app, "isIdleTimerDisabled", [](Cpu64& c) { c.ret(1); });
    method(app, "setStatusBarHidden:", [](Cpu64&) {});
    method(app, "setStatusBarHidden:withAnimation:", [](Cpu64&) {});
    method(app, "canOpenURL:", [](Cpu64& c) { c.ret(0); });
    method(app, "openURL:", [](Cpu64& c) { c.ret(0); });
    method(app, "openURL:options:completionHandler:", [](Cpu64&) {});
    method(app, "registerForRemoteNotifications", [](Cpu64&) {});
    method(app, "beginIgnoringInteractionEvents", [](Cpu64&) {});
    method(app, "endIgnoringInteractionEvents", [](Cpu64&) {});
    method(app, "supportedInterfaceOrientationsForWindow:", [](Cpu64& c) { c.ret(24); });  // landscape

    // UIScreen
    Class* scr = get_class("UIScreen");
    class_method(scr, "mainScreen", [](Cpu64& c) {
        static id s = alloc(get_class("UIScreen"));
        c.ret(s);
    });
    class_method(scr, "screens", [](Cpu64& c) { c.ret(make_array({id(send(class_object(get_class("UIScreen")), "mainScreen"))})); });
    method(scr, "bounds", [](Cpu64& c) { ret_rect(c, screen_rect()); });
    method(scr, "applicationFrame", [](Cpu64& c) { ret_rect(c, screen_rect()); });
    method(scr, "nativeBounds", [](Cpu64& c) { ret_rect(c, {0, 0, double(g_h), double(g_w)}); });  // portrait pixels
    method(scr, "scale", [](Cpu64& c) { c.retd(g_scale); });
    method(scr, "nativeScale", [](Cpu64& c) { c.retd(g_scale); });
    method(scr, "maximumFramesPerSecond", [](Cpu64& c) { c.ret(120); });
    method(scr, "brightness", [](Cpu64& c) { c.retd(1.0); });
    method(scr, "traitCollection", [](Cpu64& c) { c.ret(alloc(get_class("UITraitCollection"))); });
    method(scr, "coordinateSpace", [](Cpu64& c) { c.ret(c.g(0)); });
    method(get_class("UITraitCollection"), "userInterfaceIdiom", [](Cpu64& c) { c.ret(0); });
    method(get_class("UITraitCollection"), "displayScale", [](Cpu64& c) { c.retd(g_scale); });
    method(get_class("UITraitCollection"), "userInterfaceStyle", [](Cpu64& c) { c.ret(2); });

    // UIDevice
    Class* dev = get_class("UIDevice");
    class_method(dev, "currentDevice", [](Cpu64& c) {
        static id d = alloc(get_class("UIDevice"));
        c.ret(d);
    });
    method(dev, "model", [](Cpu64& c) { c.ret(make_string("iPhone")); });
    method(dev, "localizedModel", [](Cpu64& c) { c.ret(make_string("iPhone")); });
    method(dev, "name", [](Cpu64& c) { c.ret(make_string("PS5")); });
    method(dev, "systemName", [](Cpu64& c) { c.ret(make_string("iOS")); });
    method(dev, "systemVersion", [](Cpu64& c) { c.ret(make_string("17.5")); });
    method(dev, "userInterfaceIdiom", [](Cpu64& c) { c.ret(0); });
    method(dev, "orientation", [](Cpu64& c) { c.ret(3); });
    method(dev, "batteryLevel", [](Cpu64& c) { c.retf(1.0f); });
    method(dev, "batteryState", [](Cpu64& c) { c.ret(3); });  // full
    method(dev, "isMultitaskingSupported", [](Cpu64& c) { c.ret(1); });
    method(dev, "beginGeneratingDeviceOrientationNotifications", [](Cpu64&) {});
    method(dev, "endGeneratingDeviceOrientationNotifications", [](Cpu64&) {});
    method(dev, "setBatteryMonitoringEnabled:", [](Cpu64&) {});

    // UIView and its kin
    Class* v = get_class("UIView");
    method(v, "init", [](Cpu64& c) { view(c.g(0)).frame = screen_rect(); });
    method(v, "initWithFrame:", [](Cpu64& c) { view(c.g(0)).frame = arg_rect(c); });
    method(v, "frame", [](Cpu64& c) { ret_rect(c, view(c.g(0)).frame); });
    method(v, "bounds", [](Cpu64& c) {
        Rect r = view(c.g(0)).frame;
        ret_rect(c, {0, 0, r.w, r.h});
    });
    method(v, "setFrame:", [](Cpu64& c) { view(c.g(0)).frame = arg_rect(c); });
    method(v, "setBounds:", [](Cpu64& c) {
        Rect r = arg_rect(c);
        view(c.g(0)).frame.w = r.w;
        view(c.g(0)).frame.h = r.h;
    });
    method(v, "center", [](Cpu64& c) {
        Rect r = view(c.g(0)).frame;
        c.set_d(0, r.x + r.w / 2);
        c.set_d(1, r.y + r.h / 2);
    });
    method(v, "addSubview:", [](Cpu64& c) {
        view(c.g(0)).subviews.push_back(c.g(2));
        view(c.g(2)).superview = c.g(0);
    });
    method(v, "insertSubview:atIndex:", [](Cpu64& c) {
        view(c.g(0)).subviews.push_back(c.g(2));
        view(c.g(2)).superview = c.g(0);
    });
    method(v, "removeFromSuperview", [](Cpu64& c) {
        id self = c.g(0);
        if (id sup = view(self).superview) {
            auto& s = view(sup).subviews;
            s.erase(std::remove(s.begin(), s.end(), self), s.end());
        }
        view(self).superview = 0;
    });
    method(v, "subviews", [](Cpu64& c) { c.ret(make_array(view(c.g(0)).subviews)); });
    method(v, "superview", [](Cpu64& c) { c.ret(view(c.g(0)).superview); });
    method(v, "window", [](Cpu64& c) { c.ret(g_window); });
    method(v, "layer", [](Cpu64& c) {
        View& s = view(c.g(0));
        if (!s.layer) s.layer = alloc(get_class("CALayer"));
        c.ret(s.layer);
    });
    method(v, "contentScaleFactor", [](Cpu64& c) { c.retd(view(c.g(0)).scale ? view(c.g(0)).scale : g_scale); });
    method(v, "setContentScaleFactor:", [](Cpu64& c) { view(c.g(0)).scale = c.d(0); });
    method(v, "isHidden", [](Cpu64& c) { c.ret(view(c.g(0)).hidden); });
    method(v, "setHidden:", [](Cpu64& c) { view(c.g(0)).hidden = c.x(2) & 1; });
    method(v, "traitCollection", [](Cpu64& c) { c.ret(alloc(get_class("UITraitCollection"))); });
    for (const char* m : {"setMultipleTouchEnabled:", "setExclusiveTouch:", "setUserInteractionEnabled:", "setAlpha:",
                          "setBackgroundColor:", "setOpaque:", "setNeedsDisplay", "setNeedsLayout", "layoutIfNeeded",
                          "layoutSubviews", "bringSubviewToFront:", "sendSubviewToBack:", "setAutoresizingMask:",
                          "setAutoresizesSubviews:", "setClipsToBounds:", "setContentMode:", "setTag:",
                          "setTranslatesAutoresizingMaskIntoConstraints:", "addGestureRecognizer:"})
        method(v, m, [](Cpu64&) {});

    Class* w = get_class("UIWindow");
    method(w, "rootViewController", [](Cpu64& c) { c.ret(view(c.g(0)).root); });
    method(w, "setRootViewController:", [](Cpu64& c) { view(c.g(0)).root = c.g(2); });
    method(w, "makeKeyAndVisible", [](Cpu64&) {});
    method(w, "makeKeyWindow", [](Cpu64&) {});
    method(w, "isKeyWindow", [](Cpu64& c) { c.ret(c.g(0) == g_window); });
    method(w, "canBecomeKeyWindow", [](Cpu64& c) { c.ret(1); });
    method(w, "screen", [](Cpu64& c) { c.ret(send(class_object(get_class("UIScreen")), "mainScreen")); });

    Class* layer = get_class("CALayer");
    method(layer, "contentsScale", [](Cpu64& c) {
        double s = ensure_state<Layer>(c.g(0)).scale;
        c.retd(s ? s : g_scale);
    });
    method(layer, "setContentsScale:", [](Cpu64& c) { ensure_state<Layer>(c.g(0)).scale = c.d(0); });
    for (const char* m : {"setOpaque:", "setDrawableProperties:", "addSublayer:", "removeFromSuperlayer",
                          "setFrame:", "addAnimation:forKey:", "removeAllAnimations", "setHidden:"})
        method(layer, m, [](Cpu64&) {});
    class_method(layer, "layer", [](Cpu64& c) { c.ret(alloc(get_class("CALayer"))); });

    // UIViewController
    Class* vc = get_class("UIViewController");
    method(vc, "init", [](Cpu64& c) { ctl(c.g(0)); });
    method(vc, "initWithNibName:bundle:", [](Cpu64& c) { ctl(c.g(0)); });
    method(vc, "initWithCoder:", [](Cpu64& c) { ctl(c.g(0)); });
    method(vc, "view", [](Cpu64& c) { c.ret(controller_view(c.g(0))); });
    method(vc, "viewIfLoaded", [](Cpu64& c) { c.ret(ctl(c.g(0)).view); });
    method(vc, "setView:", [](Cpu64& c) {
        ctl(c.g(0)).view = c.g(2);
        ctl(c.g(0)).loaded = true;
    });
    method(vc, "isViewLoaded", [](Cpu64& c) { c.ret(ctl(c.g(0)).loaded); });
    method(vc, "loadView", [](Cpu64& c) { ctl(c.g(0)).view = make_view("UIView", screen_rect()); });
    for (const char* m : {"viewDidLoad", "viewWillAppear:", "viewDidAppear:", "viewWillDisappear:", "viewDidDisappear:",
                          "viewWillLayoutSubviews", "viewDidLayoutSubviews", "didReceiveMemoryWarning",
                          "setNeedsStatusBarAppearanceUpdate", "setNeedsUpdateOfHomeIndicatorAutoHidden",
                          "setNeedsUpdateOfScreenEdgesDeferringSystemGestures", "addChildViewController:",
                          "didMoveToParentViewController:", "removeFromParentViewController", "setModalPresentationStyle:",
                          "setDefinesPresentationContext:", "setModalTransitionStyle:"})
        method(vc, m, [](Cpu64&) {});
    method(vc, "navigationController", [](Cpu64& c) { c.ret(ctl(c.g(0)).nav); });
    method(vc, "interfaceOrientation", [](Cpu64& c) { c.ret(3); });
    method(vc, "prefersStatusBarHidden", [](Cpu64& c) { c.ret(1); });
    method(vc, "traitCollection", [](Cpu64& c) { c.ret(alloc(get_class("UITraitCollection"))); });
    method(vc, "presentViewController:animated:completion:", [](Cpu64& c) {
        id blk = c.g(4);
        appear(c.g(2));
        if (blk) call_block(blk);
    });
    method(vc, "dismissViewControllerAnimated:completion:", [](Cpu64& c) {
        if (id blk = c.g(3)) call_block(blk);
    });
    method(vc, "presentedViewController", [](Cpu64& c) { c.ret(0); });
    method(vc, "childViewControllers", [](Cpu64& c) { c.ret(make_array({})); });

    Class* nav = get_class("UINavigationController");
    method(nav, "pushViewController:animated:", [](Cpu64& c) {
        id self = c.g(0), pushed = c.g(2);
        ctl(self).stack.push_back(pushed);
        ctl(pushed).nav = self;
        if (is_kind_of(pushed, "GLKViewController")) g_glk_vc = pushed;
        LOGI("uikit: %s pushed", class_name(class_of(pushed)).c_str());
        appear(pushed);
    });
    method(nav, "popViewControllerAnimated:", [](Cpu64& c) {
        auto& st = ctl(c.g(0)).stack;
        id top = st.empty() ? 0 : st.back();
        if (!st.empty()) st.pop_back();
        c.ret(top);
    });
    method(nav, "viewControllers", [](Cpu64& c) { c.ret(make_array(ctl(c.g(0)).stack)); });
    method(nav, "topViewController", [](Cpu64& c) {
        auto& st = ctl(c.g(0)).stack;
        c.ret(st.empty() ? 0 : st.back());
    });
    method(nav, "visibleViewController", [](Cpu64& c) {
        auto& st = ctl(c.g(0)).stack;
        c.ret(st.empty() ? 0 : st.back());
    });
    method(nav, "setNavigationBarHidden:", [](Cpu64&) {});
    method(nav, "setNavigationBarHidden:animated:", [](Cpu64&) {});
    method(nav, "setToolbarHidden:", [](Cpu64&) {});

    // GLKit
    Class* gv = get_class("GLKView");
    method(gv, "context", [](Cpu64& c) { c.ret(view(c.g(0)).context); });
    method(gv, "setContext:", [](Cpu64& c) { view(c.g(0)).context = c.g(2); });
    method(gv, "delegate", [](Cpu64& c) { c.ret(view(c.g(0)).delegate); });
    method(gv, "setDelegate:", [](Cpu64& c) { view(c.g(0)).delegate = c.g(2); });
    method(gv, "bindDrawable", [](Cpu64&) { bind_drawable(); });
    method(gv, "drawableWidth", [](Cpu64& c) { c.ret(g_w); });
    method(gv, "drawableHeight", [](Cpu64& c) { c.ret(g_h); });
    method(gv, "display", [](Cpu64&) {});
    method(gv, "snapshot", [](Cpu64& c) { c.ret(0); });
    method(gv, "deleteDrawable", [](Cpu64&) {});
    for (const char* m : {"setDrawableDepthFormat:", "setDrawableColorFormat:", "setDrawableStencilFormat:",
                          "setDrawableMultisample:", "setEnableSetNeedsDisplay:"})
        method(gv, m, [](Cpu64&) {});
    method(gv, "drawableDepthFormat", [](Cpu64& c) { c.ret(2); });  // 24-bit

    Class* gvc = get_class("GLKViewController");
    method(gvc, "loadView", [](Cpu64& c) {
        id v = make_view("GLKView", screen_rect());
        view(v).delegate = c.g(0);
        ctl(c.g(0)).view = v;
    });
    method(gvc, "preferredFramesPerSecond", [](Cpu64& c) { c.ret(g_fps); });
    method(gvc, "setPreferredFramesPerSecond:", [](Cpu64& c) {
        g_fps = int(c.x(2)) > 0 ? int(c.x(2)) : 60;
        LOGI("uikit: the game asks for %d frames a second", g_fps);
    });
    method(gvc, "framesPerSecond", [](Cpu64& c) { c.ret(g_fps); });
    method(gvc, "isPaused", [](Cpu64& c) { c.ret(ctl(c.g(0)).paused); });
    method(gvc, "paused", [](Cpu64& c) { c.ret(ctl(c.g(0)).paused); });
    method(gvc, "setPaused:", [](Cpu64& c) { ctl(c.g(0)).paused = c.x(2) & 1; });
    method(gvc, "timeSinceLastUpdate", [](Cpu64& c) { c.retd(ctl(c.g(0)).since_update); });
    method(gvc, "timeSinceLastDraw", [](Cpu64& c) { c.retd(ctl(c.g(0)).since_draw); });
    method(gvc, "framesDisplayed", [](Cpu64& c) { c.ret(ctl(c.g(0)).frames); });
    method(gvc, "setPauseOnWillResignActive:", [](Cpu64&) {});
    method(gvc, "setResumeOnDidBecomeActive:", [](Cpu64&) {});
    method(gvc, "setDelegate:", [](Cpu64&) {});

    // EAGLContext: one GL context, the platform's
    Class* ctx = get_class("EAGLContext");
    method(ctx, "initWithAPI:", [](Cpu64& c) {
        LOGI("uikit: EAGLContext for OpenGL ES %llu", (unsigned long long)c.x(2));
        ensure_state<View>(c.g(0)).frame.x = double(c.x(2));
    });
    method(ctx, "initWithAPI:sharegroup:", [](Cpu64& c) { ensure_state<View>(c.g(0)).frame.x = double(c.x(2)); });
    method(ctx, "API", [](Cpu64& c) { c.ret(u64(ensure_state<View>(c.g(0)).frame.x)); });
    method(ctx, "sharegroup", [](Cpu64& c) { c.ret(alloc(get_class("NSObject"))); });
    method(ctx, "renderbufferStorage:fromDrawable:", [](Cpu64& c) { c.ret(1); });
    method(ctx, "presentRenderbuffer:", [](Cpu64& c) { c.ret(1); });
    method(ctx, "setMultiThreaded:", [](Cpu64&) {});
    class_method(ctx, "setCurrentContext:", [](Cpu64& c) {
        static id cur = 0;
        cur = c.g(2);
        c.ret(1);
    });
    class_method(ctx, "currentContext", [](Cpu64& c) {
        if (g_glk_vc) return c.ret(view(controller_view(g_glk_vc)).context);
        c.ret(0);
    });

    // AVAudioSession: nothing else is playing, the volume is up
    Class* as = get_class("AVAudioSession");
    class_method(as, "sharedInstance", [](Cpu64& c) {
        static id s = alloc(get_class("AVAudioSession"));
        c.ret(s);
    });
    for (const char* m : {"setCategory:error:", "setCategory:withOptions:error:", "setActive:error:",
                          "setActive:withOptions:error:", "setMode:error:", "setPreferredSampleRate:error:",
                          "setPreferredIOBufferDuration:error:", "overrideOutputAudioPort:error:"})
        method(as, m, [](Cpu64& c) { c.ret(1); });
    method(as, "isOtherAudioPlaying", [](Cpu64& c) { c.ret(0); });
    method(as, "otherAudioPlaying", [](Cpu64& c) { c.ret(0); });
    method(as, "secondaryAudioShouldBeSilencedHint", [](Cpu64& c) { c.ret(0); });
    method(as, "outputVolume", [](Cpu64& c) { c.retf(1.0f); });
    method(as, "sampleRate", [](Cpu64& c) { c.retd(48000.0); });
    method(as, "category", [](Cpu64& c) { c.ret(make_string("AVAudioSessionCategorySoloAmbient")); });
    method(as, "currentRoute", [](Cpu64& c) { c.ret(0); });

    // UIColor and UIFont: objects that answer, for the native widgets the game rarely shows
    Class* col = get_class("UIColor");
    for (const char* m : {"colorWithRed:green:blue:alpha:", "colorWithWhite:alpha:", "clearColor", "blackColor",
                          "whiteColor", "grayColor", "redColor", "colorWithPatternImage:"})
        class_method(col, m, [](Cpu64& c) { c.ret(alloc(get_class("UIColor"))); });
    Class* font = get_class("UIFont");
    for (const char* m : {"systemFontOfSize:", "boldSystemFontOfSize:", "fontWithName:size:"})
        class_method(font, m, [](Cpu64& c) { c.ret(alloc(get_class("UIFont"))); });

    // the application object, the window and the storyboard's root: a navigation controller of
    // the game's class (Main.storyboard's entry point)
    g_app = alloc(get_class("UIApplication"));
    g_window = make_view("UIWindow", screen_rect());
    LOGI("uikit: screen %dx%d pixels, scale %.1f (%gx%g points)", g_w, g_h, g_scale, g_w / g_scale, g_h / g_scale);
}

}  // namespace lcs::ios::uikit

namespace lcs::ios::hle {
using foundation::make_string;
namespace {
gaddr slot_str(const char* s) {
    gaddr a = mem::data_alloc(8, 8);
    mem::write<u64>(a, make_string(s));
    return a;
}
}  // namespace
HLE(_UIApplicationMain) {
    LOGE("uikit: UIApplicationMain reached: the title starts the game itself");
    c.ret(0);
}
HLE_DATA("_CGAffineTransformIdentity", cg_identity) {
    gaddr a = mem::data_alloc(48, 8);
    double m[6] = {1, 0, 0, 1, 0, 0};
    std::memcpy(mem::g2h(a), m, 48);
    return a;
}
HLE_DATA("_kCMTimeZero", cm_zero) { return mem::data_alloc(32, 8); }
HLE(_CACurrentMediaTime) {
    using namespace std::chrono;
    c.retd(duration<double>(steady_clock::now().time_since_epoch()).count());
}
HLE(_UIGraphicsGetCurrentContext) { c.ret(0); }
HLE(_UIGraphicsBeginImageContextWithOptions) {}
HLE(_UIGraphicsEndImageContext) {}
HLE(_UIGraphicsGetImageFromCurrentImageContext) { c.ret(0); }
HLE(_UIImageWriteToSavedPhotosAlbum) {}
HLE_DATA("_UIApplicationDidEnterBackgroundNotification", n_bg) { return slot_str("UIApplicationDidEnterBackgroundNotification"); }
HLE_DATA("_UIApplicationWillEnterForegroundNotification", n_fg) { return slot_str("UIApplicationWillEnterForegroundNotification"); }
}  // namespace lcs::ios::hle
