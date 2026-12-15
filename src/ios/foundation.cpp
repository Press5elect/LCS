// PS5_GTALCS - the iOS build's Foundation and CoreFoundation: the parts the game's Objective-C
// layer uses, as host classes.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/thread_hook.h"
#include "ios/foundation.h"

#include "core/log.h"
#include "ios/hle64.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <unordered_map>
#include <thread>

namespace lcs::ios::foundation {

using namespace objc;
namespace fs = std::filesystem;

const char* const kBundlePath = "/var/containers/Bundle/Application/LCS/lcs.app";
const char* const kHomePath = "/var/mobile/Containers/Data/Application/LCS";

namespace {

std::string g_host_bundle, g_host_home;
std::mutex g_main_lock;
std::deque<std::function<void()>> g_main_queue;

constexpr u32 kStrFlags8 = 0x7C8;   // CFConstantString: 8-bit characters
constexpr u32 kStrFlags16 = 0x7D0;  // UTF-16 characters

struct Number : HostState {
    bool is_float = false;
    s64 i = 0;
    double d = 0;
    double as_d() const { return is_float ? d : double(i); }
    s64 as_i() const { return is_float ? s64(d) : i; }
};
struct Array : HostState {
    std::vector<id> items;
    gaddr enum_buf = 0;   // the guest copy fast enumeration hands out
    u32 enum_cap = 0;
};
struct Dict : HostState {
    std::vector<std::pair<id, id>> items;
};
struct Data : HostState {
    gaddr bytes = 0;
    u64 len = 0;
};
struct Observer {
    id target;
    SEL sel;
    std::string name;
};
std::mutex g_obs_lock;
std::vector<Observer> g_observers;

gaddr g_mutation_word = 0;

std::string utf16_to_utf8(const u16* p, size_t n) {
    std::string out;
    for (size_t i = 0; i < n; ++i) {
        u32 ch = p[i];
        if (ch >= 0xD800 && ch < 0xDC00 && i + 1 < n) ch = 0x10000 + ((ch - 0xD800) << 10) + (p[++i] - 0xDC00);
        if (ch < 0x80) out += char(ch);
        else if (ch < 0x800) { out += char(0xC0 | ch >> 6); out += char(0x80 | (ch & 0x3F)); }
        else if (ch < 0x10000) { out += char(0xE0 | ch >> 12); out += char(0x80 | ((ch >> 6) & 0x3F)); out += char(0x80 | (ch & 0x3F)); }
        else { out += char(0xF0 | ch >> 18); out += char(0x80 | ((ch >> 12) & 0x3F)); out += char(0x80 | ((ch >> 6) & 0x3F)); out += char(0x80 | (ch & 0x3F)); }
    }
    return out;
}

Class* string_class() {
    static Class* k = get_class("__NSCFString");
    return k;
}

bool keys_equal(id a, id b) {
    if (a == b) return true;
    if (!a || !b) return false;
    if (is_string(a) && is_string(b)) return string_of(a) == string_of(b);
    auto* na = state_as<Number>(a);
    auto* nb = state_as<Number>(b);
    if (na && nb) return na->as_d() == nb->as_d();
    return false;
}

// a method's string argument
std::string S(Cpu64& c, int i) { return string_of(c.g(i)); }

// Guest path <-> the host's
std::string guest_path_of_host(const std::string& h) {
    if (!g_host_bundle.empty() && h.rfind(g_host_bundle, 0) == 0) return kBundlePath + h.substr(g_host_bundle.size());
    if (!g_host_home.empty() && h.rfind(g_host_home, 0) == 0) return kHomePath + h.substr(g_host_home.size());
    return h;
}

std::string path_join(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (a.back() == '/') return a + (b.front() == '/' ? b.substr(1) : b);
    return a + (b.front() == '/' ? b : "/" + b);
}

void fill_enum(Cpu64& c, const std::vector<id>& items, Array* holder) {
    // countByEnumeratingWithState:(x2) objects:(x3) count:(x4)
    gaddr st = c.g(2);
    u32 n = u32(items.size());
    gaddr stackbuf = c.g(3);
    u64 room = c.x(4);
    if (stackbuf && room) {
        // the caller's buffer, a part per call: state[0] is how far the enumeration has got
        u64 from = mem::read<u64>(st);
        if (from >= n) return c.ret(0);
        u32 k = u32(std::min<u64>(room, n - from));
        for (u32 i = 0; i < k; ++i) mem::write<u64>(stackbuf + i * 8, items[size_t(from) + i]);
        mem::write<u64>(st, from + k);
        mem::write<u64>(st + 8, stackbuf);
        mem::write<u64>(st + 16, g_mutation_word);
        return c.ret(k);
    }
    if (mem::read<u64>(st) != 0) return c.ret(0);
    gaddr buf;
    if (holder) {
        if (holder->enum_cap < n) {
            if (holder->enum_buf) mem::heap_free(holder->enum_buf);
            holder->enum_buf = mem::heap_alloc(std::max<u32>(n, 4) * 8);
            holder->enum_cap = std::max<u32>(n, 4);
        }
        buf = holder->enum_buf;
    } else {
        buf = mem::heap_alloc(std::max<u32>(n, 1) * 8);
    }
    for (u32 i = 0; i < n; ++i) mem::write<u64>(buf + i * 8, items[i]);
    mem::write<u64>(st, 1);
    mem::write<u64>(st + 8, buf);
    mem::write<u64>(st + 16, g_mutation_word);
    c.ret(n);
}

std::vector<id> collect_nil_terminated(Cpu64& c, int first_reg) {
    // arrayWithObjects:(first in a register), then the rest variadic on the stack, nil-terminated
    std::vector<id> out;
    id first = c.g(first_reg);
    if (!first) return out;
    out.push_back(first);
    hle::VaCursor va(c.sp());
    for (int i = 0; i < 4096; ++i) {
        id o = va.ptr();
        if (!o) break;
        out.push_back(o);
    }
    return out;
}

}  // namespace

void set_host_dirs(const std::string& bundle, const std::string& home) {
    g_host_bundle = bundle;
    g_host_home = home;
}
const std::string& host_bundle_dir() { return g_host_bundle; }
const std::string& host_home_dir() { return g_host_home; }

void post_main(std::function<void()> fn) {
    std::lock_guard lk(g_main_lock);
    g_main_queue.push_back(std::move(fn));
}

// NSTimer: scheduled on the main run loop, fired from it (the GLKit frame loop drives it).
namespace {
struct Timer : HostState {
    double interval = 0;
    id target = 0, user_info = 0, block = 0;
    SEL sel = 0;
    bool repeats = false, valid = true;
    std::chrono::steady_clock::time_point due;
};
std::mutex g_timer_lock;
std::vector<id> g_timers;
using Clock = std::chrono::steady_clock;

id make_timer(double interval, id target, SEL s, id info, bool repeats, id block) {
    id t = alloc(get_class("NSTimer"));
    Timer& st = ensure_state<Timer>(t);
    st.interval = std::max(interval, 0.0001);
    st.target = target;
    st.sel = s;
    st.user_info = info;
    st.repeats = repeats;
    st.block = block;
    st.due = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(st.interval));
    return t;
}
void schedule(id t) {  // once: addTimer:forMode: after scheduledTimer... must not make it fire twice
    std::lock_guard lk(g_timer_lock);
    if (std::find(g_timers.begin(), g_timers.end(), t) == g_timers.end()) g_timers.push_back(t);
}
void fire(id t) {
    Timer& st = ensure_state<Timer>(t);
    if (st.block) call_block(st.block, {t});
    else if (st.target) send(st.target, sel_name(st.sel), {t});
}
void run_timers() {
    std::vector<id> due;
    auto now = Clock::now();
    {
        std::lock_guard lk(g_timer_lock);
        for (id t : g_timers) {
            Timer& st = ensure_state<Timer>(t);
            if (st.valid && now >= st.due) due.push_back(t);
        }
    }
    for (id t : due) {
        Timer& st = ensure_state<Timer>(t);
        if (!st.valid) continue;
        if (st.repeats) {
            st.due += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(st.interval));
            if (st.due < now) st.due = now;  // late: no burst of catch-up firings
        } else {
            st.valid = false;
        }
        fire(t);
    }
    std::lock_guard lk(g_timer_lock);
    g_timers.erase(std::remove_if(g_timers.begin(), g_timers.end(),
                                  [](id t) { return !ensure_state<Timer>(t).valid; }),
                   g_timers.end());
}
}  // namespace

void run_main_queue() {
    std::deque<std::function<void()>> q;
    {
        std::lock_guard lk(g_main_lock);
        q.swap(g_main_queue);
    }
    for (auto& f : q) f();
    run_timers();
}

// ---- strings --------------------------------------------------------------------------------------------
id make_string(const std::string& s) {
    id o = alloc(string_class());
    gaddr chars = mem::heap_alloc(u32(s.size() + 1));
    std::memcpy(mem::g2h(chars), s.data(), s.size());
    mem::write<u8>(chars + u32(s.size()), 0);
    mem::write<u32>(o + 8, kStrFlags8);
    mem::write<u64>(o + 16, chars);
    mem::write<u64>(o + 24, s.size());
    return o;
}

bool is_string(id o) { return o && is_kind_of(o, "NSString"); }

std::string string_of(id s) {
    if (!s) return "";
    if (!is_string(s)) return describe(s);
    u32 flags = mem::read<u32>(s + 8);
    gaddr chars = gaddr(mem::read<u64>(s + 16));
    u64 n = mem::read<u64>(s + 24);
    if (!chars) return "";
    if (flags == kStrFlags16) return utf16_to_utf8(mem::ptr<u16>(chars), size_t(n));
    return std::string(mem::str(chars), size_t(n));
}

std::string describe(id o) {
    if (!o) return "(null)";
    if (is_string(o)) return string_of(o);
    if (auto* n = state_as<Number>(o)) {
        char b[64];
        if (n->is_float) std::snprintf(b, sizeof b, "%g", n->d);
        else std::snprintf(b, sizeof b, "%lld", (long long)n->i);
        return b;
    }
    if (auto* a = state_as<Array>(o)) {
        std::string s = "(";
        for (size_t i = 0; i < a->items.size(); ++i) s += (i ? ", " : "") + describe(a->items[i]);
        return s + ")";
    }
    if (auto* d = state_as<Dict>(o)) {
        std::string s = "{";
        for (auto& [k, v] : d->items) s += describe(k) + " = " + describe(v) + "; ";
        return s + "}";
    }
    Class* k = class_of(o);
    char b[96];
    std::snprintf(b, sizeof b, "<%s: 0x%x>", k ? class_name(k).c_str() : "?", o);
    return b;
}

id make_number_int(s64 v) {
    id o = alloc(get_class("__NSCFNumber"));
    auto& n = ensure_state<Number>(o);
    n.i = v;
    return o;
}
id make_number_double(double v) {
    id o = alloc(get_class("__NSCFNumber"));
    auto& n = ensure_state<Number>(o);
    n.is_float = true;
    n.d = v;
    return o;
}
id make_number_bool(bool v) { return make_number_int(v ? 1 : 0); }

id make_array(const std::vector<id>& items) {
    id o = alloc(get_class("__NSArrayM"));
    ensure_state<Array>(o).items = items;
    return o;
}
std::vector<id> array_items(id a) {
    auto* s = state_as<Array>(a);
    return s ? s->items : std::vector<id>{};
}
id make_dict() {
    id o = alloc(get_class("__NSDictionaryM"));
    ensure_state<Dict>(o);
    return o;
}
void dict_set(id d, id key, id value) {
    auto& s = ensure_state<Dict>(d);
    for (auto& kv : s.items)
        if (keys_equal(kv.first, key)) {
            kv.second = value;
            return;
        }
    s.items.push_back({key, value});
}
id dict_get(id d, id key) {
    auto* s = state_as<Dict>(d);
    if (!s) return 0;
    for (auto& kv : s->items)
        if (keys_equal(kv.first, key)) return kv.second;
    return 0;
}
id make_data(const void* p, size_t n) {
    id o = alloc(get_class("NSConcreteData"));
    auto& d = ensure_state<Data>(o);
    d.bytes = mem::heap_alloc(u32(std::max<size_t>(n, 1)));
    if (n) std::memcpy(mem::g2h(d.bytes), p, n);
    d.len = n;
    return o;
}

// ---- the classes ----------------------------------------------------------------------------------------
void init() {
    g_mutation_word = mem::data_alloc(8, 8);

    // the tree
    host_class("NSObject", nullptr, 8);
    // 32 bytes: an instance made by [NSString alloc] gets the string fields (flags, chars, length)
    // written at +8..+31 by its init
    host_class("NSString", "NSObject", 32);
    host_class("NSMutableString", "NSString", 32);
    host_class("__NSCFString", "NSMutableString", 32);
    host_class("__NSCFConstantString", "__NSCFString", 32);
    host_class("NSNumber");
    host_class("__NSCFNumber", "NSNumber");
    host_class("NSArray");
    host_class("NSMutableArray", "NSArray");
    host_class("__NSArrayM", "NSMutableArray");
    host_class("NSDictionary");
    host_class("NSMutableDictionary", "NSDictionary");
    host_class("__NSDictionaryM", "NSMutableDictionary");
    host_class("NSData");
    host_class("NSMutableData", "NSData");
    host_class("NSConcreteData", "NSMutableData");
    for (const char* n : {"NSBundle", "NSProcessInfo", "NSUserDefaults", "NSFileManager", "NSNotificationCenter",
                          "NSThread", "NSRunLoop", "NSTimer", "NSOperationQueue", "NSLocale", "NSValue",
                          "NSCharacterSet", "NSURL", "NSAssertionHandler", "NSNotification", "NSIndexPath"})
        host_class(n);

    // NSObject
    Class* o = get_class("NSObject");
    class_method(o, "alloc", [](Cpu64& c) { c.ret(alloc(class_at(c.g(0)))); });
    class_method(o, "allocWithZone:", [](Cpu64& c) { c.ret(alloc(class_at(c.g(0)))); });
    class_method(o, "new", [](Cpu64& c) { c.ret(send(alloc(class_at(c.g(0))), "init")); });
    class_method(o, "class", [](Cpu64&) {});
    class_method(o, "self", [](Cpu64&) {});
    class_method(o, "description", [](Cpu64& c) { c.ret(make_string(class_name(class_at(c.g(0))))); });
    class_method(o, "isSubclassOfClass:", [](Cpu64& c) { c.ret(is_subclass(class_at(c.g(0)), class_at(c.g(2)))); });
    class_method(o, "instancesRespondToSelector:", [](Cpu64& c) {
        id tmp = alloc(class_at(c.g(0)));
        c.ret(responds(tmp, SEL(c.x(2))));
    });
    class_method(o, "superclass", [](Cpu64& c) { c.ret(class_object(superclass(class_at(c.g(0))))); });
    class_method(o, "initialize", [](Cpu64&) {});
    class_method(o, "load", [](Cpu64&) {});
    method(o, "init", [](Cpu64&) {});
    method(o, "self", [](Cpu64&) {});
    method(o, "retain", [](Cpu64&) {});
    method(o, "release", [](Cpu64&) {});
    method(o, "autorelease", [](Cpu64&) {});
    method(o, "copy", [](Cpu64&) {});
    method(o, "mutableCopy", [](Cpu64&) {});
    method(o, "dealloc", [](Cpu64&) {});
    method(o, "class", [](Cpu64& c) { c.ret(mem::read<u64>(c.g(0))); });
    method(o, "superclass", [](Cpu64& c) { c.ret(class_object(superclass(class_of(c.g(0))))); });
    method(o, "hash", [](Cpu64&) {});
    method(o, "isEqual:", [](Cpu64& c) { c.ret(keys_equal(c.g(0), c.g(2))); });
    method(o, "isKindOfClass:", [](Cpu64& c) { c.ret(is_subclass(class_of(c.g(0)), class_at(c.g(2)))); });
    method(o, "isMemberOfClass:", [](Cpu64& c) { c.ret(class_of(c.g(0)) == class_at(c.g(2))); });
    method(o, "respondsToSelector:", [](Cpu64& c) { c.ret(responds(c.g(0), SEL(c.x(2)))); });
    method(o, "conformsToProtocol:", [](Cpu64& c) { c.ret(1); });
    method(o, "description", [](Cpu64& c) { c.ret(make_string(describe(c.g(0)))); });
    method(o, "performSelector:", [](Cpu64& c) {
        c.set_x(1, c.x(2));
        Cpu64& cc = c;
        cc.jump(hle::thunk_for("_objc_msgSend"));
    });
    method(o, "performSelector:withObject:", [](Cpu64& c) {
        c.set_x(1, c.x(2));
        c.set_x(2, c.x(3));
        c.jump(hle::thunk_for("_objc_msgSend"));
    });
    method(o, "performSelector:withObject:afterDelay:", [](Cpu64& c) {
        id self = c.g(0), arg = c.g(3);
        SEL s = SEL(c.x(2));
        post_main([self, s, arg] { send(self, sel_name(s), {arg}); });
    });
    method(o, "performSelectorOnMainThread:withObject:waitUntilDone:", [](Cpu64& c) {
        id self = c.g(0), arg = c.g(3);
        SEL s = SEL(c.x(2));
        if (c.x(4)) {  // the caller waits: the main thread is the one calling, as a rule
            send(self, sel_name(s), {arg});
            return;
        }
        post_main([self, s, arg] { send(self, sel_name(s), {arg}); });
    });
    method(o, "performSelectorInBackground:withObject:", [](Cpu64& c) {
        id self = c.g(0), arg = c.g(3);
        SEL s = SEL(c.x(2));
        std::thread([self, s, arg] {
            threads::started();
            Cpu64::current().name = "objc-bg";
            send(self, sel_name(s), {arg});
            cpu64::release_thread();
        }).detach();
    });
    method(o, "valueForKey:", [](Cpu64& c) { c.ret(0); });

    // NSString
    Class* s = get_class("NSString");
    class_method(s, "string", [](Cpu64& c) { c.ret(make_string("")); });
    class_method(s, "stringWithUTF8String:", [](Cpu64& c) { c.ret(c.g(2) ? make_string(c.str(2)) : 0); });
    class_method(s, "stringWithCString:encoding:", [](Cpu64& c) { c.ret(c.g(2) ? make_string(c.str(2)) : 0); });
    class_method(s, "stringWithCString:", [](Cpu64& c) { c.ret(c.g(2) ? make_string(c.str(2)) : 0); });
    class_method(s, "stringWithString:", [](Cpu64& c) { c.ret(make_string(S(c, 2))); });
    class_method(s, "stringWithFormat:", [](Cpu64& c) {
        hle::VaCursor va(c.sp());
        c.ret(make_string(hle::format(S(c, 2).c_str(), va)));
    });
    class_method(s, "stringWithContentsOfFile:encoding:error:", [](Cpu64& c) {
        std::ifstream f(hle::host_path(S(c, 2).c_str()), std::ios::binary);
        if (!f) return c.ret(0);
        std::string d((std::istreambuf_iterator<char>(f)), {});
        c.ret(make_string(d));
    });
    class_method(s, "stringWithCharacters:length:", [](Cpu64& c) {
        c.ret(make_string(utf16_to_utf8(mem::ptr<u16>(c.g(2)), size_t(c.x(3)))));
    });
    auto init_str = [](Cpu64& c, const std::string& v) {
        id self = c.g(0);
        if (!is_string(self)) self = alloc(string_class());
        gaddr chars = mem::heap_alloc(u32(v.size() + 1));
        std::memcpy(mem::g2h(chars), v.data(), v.size());
        mem::write<u8>(chars + u32(v.size()), 0);
        mem::write<u64>(self + 8, kStrFlags8);
        mem::write<u64>(self + 16, chars);
        mem::write<u64>(self + 24, v.size());
        c.ret(self);
    };
    static decltype(init_str) s_init = init_str;
    method(s, "init", [](Cpu64& c) { s_init(c, ""); });
    method(s, "initWithUTF8String:", [](Cpu64& c) { s_init(c, c.g(2) ? c.str(2) : ""); });
    method(s, "initWithCString:encoding:", [](Cpu64& c) { s_init(c, c.g(2) ? c.str(2) : ""); });
    method(s, "initWithString:", [](Cpu64& c) { s_init(c, S(c, 2)); });
    method(s, "initWithFormat:", [](Cpu64& c) {
        hle::VaCursor va(c.sp());
        s_init(c, hle::format(S(c, 2).c_str(), va));
    });
    method(s, "initWithFormat:arguments:", [](Cpu64& c) {
        hle::VaCursor va(c.x(3));
        s_init(c, hle::format(S(c, 2).c_str(), va));
    });
    method(s, "initWithBytes:length:encoding:", [](Cpu64& c) {
        s_init(c, std::string(mem::str(c.g(2)), size_t(c.x(3))));
    });
    method(s, "initWithData:encoding:", [](Cpu64& c) {
        auto* d = state_as<Data>(c.g(2));
        s_init(c, d ? std::string(mem::str(d->bytes), size_t(d->len)) : "");
    });
    method(s, "initWithCharacters:length:", [](Cpu64& c) {
        s_init(c, utf16_to_utf8(mem::ptr<u16>(c.g(2)), size_t(c.x(3))));
    });
    method(s, "length", [](Cpu64& c) {
        id o = c.g(0);
        c.ret(mem::read<u32>(o + 8) == kStrFlags16 ? mem::read<u64>(o + 24) : string_of(o).size());
    });
    method(s, "UTF8String", [](Cpu64& c) {
        id o = c.g(0);
        if (mem::read<u32>(o + 8) != kStrFlags16) return c.ret(mem::read<u64>(o + 16));
        // From the heap, kept per string and made again only when its text changed: the data area
        // (selectors, classes) never fills up with copies
        static std::mutex lk;
        static std::unordered_map<id, std::pair<std::string, gaddr>> made;
        const std::string v = string_of(o);
        std::lock_guard g(lk);
        auto& [text, p] = made[o];
        if (!p || text != v) {
            p = mem::heap_alloc(u32(v.size() + 1));
            if (p) std::memcpy(mem::ptr<char>(p), v.c_str(), v.size() + 1);
            text = v;
        }
        c.ret(p);
    });
    method(s, "cStringUsingEncoding:", [](Cpu64& c) { c.ret(send(c.g(0), "UTF8String")); });
    method(s, "fileSystemRepresentation", [](Cpu64& c) { c.ret(send(c.g(0), "UTF8String")); });
    method(s, "cString", [](Cpu64& c) { c.ret(send(c.g(0), "UTF8String")); });
    method(s, "getCString:maxLength:encoding:", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        u64 max = c.x(3);
        if (v.size() + 1 > max) return c.ret(0);
        std::memcpy(mem::g2h(c.g(2)), v.c_str(), v.size() + 1);
        c.ret(1);
    });
    method(s, "characterAtIndex:", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        u64 i = c.x(2);
        c.ret(i < v.size() ? u8(v[i]) : 0);
    });
    method(s, "description", [](Cpu64&) {});
    method(s, "copy", [](Cpu64& c) { c.ret(make_string(string_of(c.g(0)))); });
    method(s, "mutableCopy", [](Cpu64& c) { c.ret(make_string(string_of(c.g(0)))); });
    method(s, "hash", [](Cpu64& c) { c.ret(std::hash<std::string>{}(string_of(c.g(0)))); });
    method(s, "isEqualToString:", [](Cpu64& c) { c.ret(c.g(2) && string_of(c.g(0)) == S(c, 2)); });
    method(s, "isEqual:", [](Cpu64& c) { c.ret(is_string(c.g(2)) && string_of(c.g(0)) == S(c, 2)); });
    method(s, "compare:", [](Cpu64& c) {
        int r = string_of(c.g(0)).compare(S(c, 2));
        c.ret(u64(s64(r < 0 ? -1 : r > 0 ? 1 : 0)));
    });
    method(s, "caseInsensitiveCompare:", [](Cpu64& c) {
        int r = strcasecmp(string_of(c.g(0)).c_str(), S(c, 2).c_str());
        c.ret(u64(s64(r < 0 ? -1 : r > 0 ? 1 : 0)));
    });
    method(s, "hasPrefix:", [](Cpu64& c) { c.ret(string_of(c.g(0)).rfind(S(c, 2), 0) == 0); });
    method(s, "hasSuffix:", [](Cpu64& c) {
        std::string a = string_of(c.g(0)), b = S(c, 2);
        c.ret(a.size() >= b.size() && a.compare(a.size() - b.size(), b.size(), b) == 0);
    });
    method(s, "rangeOfString:", [](Cpu64& c) {
        size_t p = string_of(c.g(0)).find(S(c, 2));
        if (p == std::string::npos) {
            c.ret(0x7FFFFFFFFFFFFFFFull);  // NSNotFound
            c.set_x(1, 0);
        } else {
            c.ret(p);
            c.set_x(1, S(c, 2).size());
        }
    });
    method(s, "containsString:", [](Cpu64& c) { c.ret(string_of(c.g(0)).find(S(c, 2)) != std::string::npos); });
    method(s, "stringByAppendingString:", [](Cpu64& c) { c.ret(make_string(string_of(c.g(0)) + S(c, 2))); });
    method(s, "stringByAppendingFormat:", [](Cpu64& c) {
        hle::VaCursor va(c.sp());
        c.ret(make_string(string_of(c.g(0)) + hle::format(S(c, 2).c_str(), va)));
    });
    method(s, "appendString:", [](Cpu64& c) { s_init(c, string_of(c.g(0)) + S(c, 2)); });
    method(s, "appendFormat:", [](Cpu64& c) {
        hle::VaCursor va(c.sp());
        s_init(c, string_of(c.g(0)) + hle::format(S(c, 2).c_str(), va));
    });
    method(s, "stringByAppendingPathComponent:", [](Cpu64& c) { c.ret(make_string(path_join(string_of(c.g(0)), S(c, 2)))); });
    method(s, "stringByAppendingPathExtension:", [](Cpu64& c) { c.ret(make_string(string_of(c.g(0)) + "." + S(c, 2))); });
    method(s, "lastPathComponent", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        while (v.size() > 1 && v.back() == '/') v.pop_back();
        size_t p = v.rfind('/');
        c.ret(make_string(p == std::string::npos ? v : v.substr(p + 1)));
    });
    method(s, "stringByDeletingLastPathComponent", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        size_t p = v.rfind('/');
        c.ret(make_string(p == std::string::npos ? "" : p == 0 ? "/" : v.substr(0, p)));
    });
    method(s, "pathExtension", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        size_t p = v.rfind('.'), q = v.rfind('/');
        c.ret(make_string(p == std::string::npos || (q != std::string::npos && p < q) ? "" : v.substr(p + 1)));
    });
    method(s, "stringByDeletingPathExtension", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        size_t p = v.rfind('.'), q = v.rfind('/');
        c.ret(make_string(p == std::string::npos || (q != std::string::npos && p < q) ? v : v.substr(0, p)));
    });
    method(s, "stringByStandardizingPath", [](Cpu64&) {});
    method(s, "stringByExpandingTildeInPath", [](Cpu64&) {});
    method(s, "lowercaseString", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        for (auto& ch : v) ch = char(std::tolower(u8(ch)));
        c.ret(make_string(v));
    });
    method(s, "uppercaseString", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        for (auto& ch : v) ch = char(std::toupper(u8(ch)));
        c.ret(make_string(v));
    });
    method(s, "substringFromIndex:", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        c.ret(make_string(c.x(2) < v.size() ? v.substr(c.x(2)) : ""));
    });
    method(s, "substringToIndex:", [](Cpu64& c) { c.ret(make_string(string_of(c.g(0)).substr(0, c.x(2)))); });
    method(s, "substringWithRange:", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        c.ret(make_string(c.x(2) < v.size() ? v.substr(c.x(2), c.x(3)) : ""));
    });
    method(s, "componentsSeparatedByString:", [](Cpu64& c) {
        std::string v = string_of(c.g(0)), sep = S(c, 2);
        std::vector<id> parts;
        size_t at = 0;
        while (!sep.empty()) {
            size_t p = v.find(sep, at);
            if (p == std::string::npos) break;
            parts.push_back(make_string(v.substr(at, p - at)));
            at = p + sep.size();
        }
        parts.push_back(make_string(v.substr(at)));
        c.ret(make_array(parts));
    });
    method(s, "stringByTrimmingCharactersInSet:", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        size_t a = v.find_first_not_of(" \t\r\n"), b = v.find_last_not_of(" \t\r\n");
        c.ret(make_string(a == std::string::npos ? "" : v.substr(a, b - a + 1)));
    });
    method(s, "stringByReplacingOccurrencesOfString:withString:", [](Cpu64& c) {
        std::string v = string_of(c.g(0)), from = S(c, 2), to = S(c, 3);
        if (!from.empty())
            for (size_t p = 0; (p = v.find(from, p)) != std::string::npos; p += to.size()) v.replace(p, from.size(), to);
        c.ret(make_string(v));
    });
    method(s, "intValue", [](Cpu64& c) { c.ret(u64(s64(std::atoi(string_of(c.g(0)).c_str())))); });
    method(s, "integerValue", [](Cpu64& c) { c.ret(u64(std::atoll(string_of(c.g(0)).c_str()))); });
    method(s, "longLongValue", [](Cpu64& c) { c.ret(u64(std::atoll(string_of(c.g(0)).c_str()))); });
    method(s, "boolValue", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        c.ret(!v.empty() && std::strchr("YyTt123456789", v[0]));
    });
    method(s, "floatValue", [](Cpu64& c) { c.retf(float(std::atof(string_of(c.g(0)).c_str()))); });
    method(s, "doubleValue", [](Cpu64& c) { c.retd(std::atof(string_of(c.g(0)).c_str())); });
    method(s, "dataUsingEncoding:", [](Cpu64& c) {
        std::string v = string_of(c.g(0));
        c.ret(make_data(v.data(), v.size()));
    });
    method(s, "writeToFile:atomically:encoding:error:", [](Cpu64& c) {
        std::ofstream f(hle::host_path(S(c, 2).c_str()), std::ios::binary);
        std::string v = string_of(c.g(0));
        f.write(v.data(), std::streamsize(v.size()));
        c.ret(bool(f));
    });

    // NSNumber
    Class* n = get_class("NSNumber");
    auto num_i = [](Cpu64& c) { c.ret(make_number_int(s64(c.x(2)))); };
    for (const char* m : {"numberWithInt:", "numberWithInteger:", "numberWithLong:", "numberWithLongLong:"})
        class_method(n, m, num_i);
    class_method(n, "numberWithUnsignedInt:", [](Cpu64& c) { c.ret(make_number_int(s64(u32(c.x(2))))); });
    class_method(n, "numberWithUnsignedInteger:", [](Cpu64& c) { c.ret(make_number_int(s64(c.x(2)))); });
    class_method(n, "numberWithBool:", [](Cpu64& c) { c.ret(make_number_bool(c.x(2) & 0xFF)); });
    class_method(n, "numberWithFloat:", [](Cpu64& c) { c.ret(make_number_double(c.s(0))); });
    class_method(n, "numberWithDouble:", [](Cpu64& c) { c.ret(make_number_double(c.d(0))); });
    auto nv = [](Cpu64& c) -> Number& { return ensure_state<Number>(c.g(0)); };
    static decltype(nv) s_nv = nv;
    method(n, "initWithInt:", [](Cpu64& c) { s_nv(c).i = s32(c.x(2)); });
    method(n, "initWithInteger:", [](Cpu64& c) { s_nv(c).i = s64(c.x(2)); });
    method(n, "initWithBool:", [](Cpu64& c) { s_nv(c).i = c.x(2) & 0xFF; });
    method(n, "initWithFloat:", [](Cpu64& c) { auto& v = s_nv(c); v.is_float = true; v.d = c.s(0); });
    method(n, "initWithDouble:", [](Cpu64& c) { auto& v = s_nv(c); v.is_float = true; v.d = c.d(0); });
    for (const char* m : {"intValue", "integerValue", "longValue", "longLongValue", "unsignedIntValue",
                          "unsignedIntegerValue", "shortValue", "charValue"})
        method(n, m, [](Cpu64& c) { c.ret(u64(s_nv(c).as_i())); });
    method(n, "boolValue", [](Cpu64& c) { c.ret(s_nv(c).as_d() != 0); });
    method(n, "floatValue", [](Cpu64& c) { c.retf(float(s_nv(c).as_d())); });
    method(n, "doubleValue", [](Cpu64& c) { c.retd(s_nv(c).as_d()); });
    method(n, "stringValue", [](Cpu64& c) { c.ret(make_string(describe(c.g(0)))); });
    method(n, "isEqualToNumber:", [](Cpu64& c) { c.ret(keys_equal(c.g(0), c.g(2))); });
    method(n, "compare:", [](Cpu64& c) {
        double a = s_nv(c).as_d(), b = ensure_state<Number>(c.g(2)).as_d();
        c.ret(u64(s64(a < b ? -1 : a > b ? 1 : 0)));
    });

    // NSArray
    Class* a = get_class("NSArray");
    auto arr = [](id o) -> Array& { return ensure_state<Array>(o); };
    static decltype(arr) s_arr = arr;
    class_method(a, "array", [](Cpu64& c) { c.ret(make_array({})); });
    class_method(a, "arrayWithCapacity:", [](Cpu64& c) { c.ret(make_array({})); });
    class_method(a, "arrayWithObject:", [](Cpu64& c) { c.ret(make_array({c.g(2)})); });
    class_method(a, "arrayWithArray:", [](Cpu64& c) { c.ret(make_array(array_items(c.g(2)))); });
    class_method(a, "arrayWithObjects:count:", [](Cpu64& c) {
        std::vector<id> v;
        for (u64 i = 0; i < c.x(3); ++i) v.push_back(mem::read<u32>(c.g(2) + u32(i * 8)));
        c.ret(make_array(v));
    });
    class_method(a, "arrayWithObjects:", [](Cpu64& c) { c.ret(make_array(collect_nil_terminated(c, 2))); });
    method(a, "init", [](Cpu64& c) { s_arr(c.g(0)); });
    method(a, "initWithCapacity:", [](Cpu64& c) { s_arr(c.g(0)); });
    method(a, "initWithArray:", [](Cpu64& c) { s_arr(c.g(0)).items = array_items(c.g(2)); });
    method(a, "initWithObjects:", [](Cpu64& c) { s_arr(c.g(0)).items = collect_nil_terminated(c, 2); });
    method(a, "count", [](Cpu64& c) { c.ret(s_arr(c.g(0)).items.size()); });
    auto at = [](Cpu64& c) {
        auto& v = s_arr(c.g(0)).items;
        u64 i = c.x(2);
        if (i >= v.size()) {
            LOGE("objc: array index %llu beyond %zu", (unsigned long long)i, v.size());
            return c.ret(0);
        }
        c.ret(v[i]);
    };
    method(a, "objectAtIndex:", at);
    method(a, "objectAtIndexedSubscript:", at);
    method(a, "firstObject", [](Cpu64& c) { auto& v = s_arr(c.g(0)).items; c.ret(v.empty() ? 0 : v.front()); });
    method(a, "lastObject", [](Cpu64& c) { auto& v = s_arr(c.g(0)).items; c.ret(v.empty() ? 0 : v.back()); });
    method(a, "containsObject:", [](Cpu64& c) {
        for (id x : s_arr(c.g(0)).items)
            if (keys_equal(x, c.g(2))) return c.ret(1);
        c.ret(0);
    });
    method(a, "indexOfObject:", [](Cpu64& c) {
        auto& v = s_arr(c.g(0)).items;
        for (size_t i = 0; i < v.size(); ++i)
            if (keys_equal(v[i], c.g(2))) return c.ret(i);
        c.ret(0x7FFFFFFFFFFFFFFFull);
    });
    method(a, "addObject:", [](Cpu64& c) { s_arr(c.g(0)).items.push_back(c.g(2)); });
    method(a, "addObjectsFromArray:", [](Cpu64& c) {
        auto add = array_items(c.g(2));
        auto& v = s_arr(c.g(0)).items;
        v.insert(v.end(), add.begin(), add.end());
    });
    method(a, "insertObject:atIndex:", [](Cpu64& c) {
        auto& v = s_arr(c.g(0)).items;
        v.insert(v.begin() + std::min<u64>(c.x(3), v.size()), c.g(2));
    });
    method(a, "removeObject:", [](Cpu64& c) {
        auto& v = s_arr(c.g(0)).items;
        id x = c.g(2);
        v.erase(std::remove_if(v.begin(), v.end(), [x](id e) { return keys_equal(e, x); }), v.end());
    });
    method(a, "removeObjectAtIndex:", [](Cpu64& c) {
        auto& v = s_arr(c.g(0)).items;
        if (c.x(2) < v.size()) v.erase(v.begin() + c.x(2));
    });
    method(a, "removeLastObject", [](Cpu64& c) { auto& v = s_arr(c.g(0)).items; if (!v.empty()) v.pop_back(); });
    method(a, "removeAllObjects", [](Cpu64& c) { s_arr(c.g(0)).items.clear(); });
    method(a, "replaceObjectAtIndex:withObject:", [](Cpu64& c) {
        auto& v = s_arr(c.g(0)).items;
        if (c.x(2) < v.size()) v[c.x(2)] = c.g(3);
    });
    method(a, "setObject:atIndexedSubscript:", [](Cpu64& c) {
        auto& v = s_arr(c.g(0)).items;
        if (c.x(3) < v.size()) v[c.x(3)] = c.g(2);
        else v.push_back(c.g(2));
    });
    method(a, "copy", [](Cpu64& c) { c.ret(make_array(array_items(c.g(0)))); });
    method(a, "mutableCopy", [](Cpu64& c) { c.ret(make_array(array_items(c.g(0)))); });
    method(a, "countByEnumeratingWithState:objects:count:", [](Cpu64& c) {
        auto& v = s_arr(c.g(0));
        fill_enum(c, v.items, &v);
    });
    method(a, "componentsJoinedByString:", [](Cpu64& c) {
        std::string out, sep = S(c, 2);
        auto v = array_items(c.g(0));
        for (size_t i = 0; i < v.size(); ++i) out += (i ? sep : "") + string_of(v[i]);
        c.ret(make_string(out));
    });

    // NSDictionary
    Class* d = get_class("NSDictionary");
    class_method(d, "dictionary", [](Cpu64& c) { c.ret(make_dict()); });
    class_method(d, "dictionaryWithCapacity:", [](Cpu64& c) { c.ret(make_dict()); });
    class_method(d, "dictionaryWithObject:forKey:", [](Cpu64& c) {
        id o = make_dict();
        dict_set(o, c.g(3), c.g(2));
        c.ret(o);
    });
    class_method(d, "dictionaryWithObjects:forKeys:count:", [](Cpu64& c) {
        id o = make_dict();
        for (u64 i = 0; i < c.x(4); ++i)
            dict_set(o, mem::read<u32>(c.g(3) + u32(i * 8)), mem::read<u32>(c.g(2) + u32(i * 8)));
        c.ret(o);
    });
    class_method(d, "dictionaryWithObjectsAndKeys:", [](Cpu64& c) {
        auto v = collect_nil_terminated(c, 2);
        id o = make_dict();
        for (size_t i = 0; i + 1 < v.size(); i += 2) dict_set(o, v[i + 1], v[i]);
        c.ret(o);
    });
    class_method(d, "dictionaryWithDictionary:", [](Cpu64& c) {
        id o = make_dict();
        if (auto* src = state_as<Dict>(c.g(2))) ensure_state<Dict>(o).items = src->items;
        c.ret(o);
    });
    method(d, "init", [](Cpu64& c) { ensure_state<Dict>(c.g(0)); });
    method(d, "initWithCapacity:", [](Cpu64& c) { ensure_state<Dict>(c.g(0)); });
    method(d, "count", [](Cpu64& c) { c.ret(ensure_state<Dict>(c.g(0)).items.size()); });
    method(d, "objectForKey:", [](Cpu64& c) { c.ret(dict_get(c.g(0), c.g(2))); });
    method(d, "objectForKeyedSubscript:", [](Cpu64& c) { c.ret(dict_get(c.g(0), c.g(2))); });
    method(d, "valueForKey:", [](Cpu64& c) { c.ret(dict_get(c.g(0), c.g(2))); });
    method(d, "setObject:forKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(3), c.g(2)); });
    method(d, "setObject:forKeyedSubscript:", [](Cpu64& c) { dict_set(c.g(0), c.g(3), c.g(2)); });
    method(d, "setValue:forKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(3), c.g(2)); });
    method(d, "removeObjectForKey:", [](Cpu64& c) {
        auto& v = ensure_state<Dict>(c.g(0)).items;
        id k = c.g(2);
        v.erase(std::remove_if(v.begin(), v.end(), [k](auto& kv) { return keys_equal(kv.first, k); }), v.end());
    });
    method(d, "removeAllObjects", [](Cpu64& c) { ensure_state<Dict>(c.g(0)).items.clear(); });
    method(d, "allKeys", [](Cpu64& c) {
        std::vector<id> v;
        for (auto& kv : ensure_state<Dict>(c.g(0)).items) v.push_back(kv.first);
        c.ret(make_array(v));
    });
    method(d, "allValues", [](Cpu64& c) {
        std::vector<id> v;
        for (auto& kv : ensure_state<Dict>(c.g(0)).items) v.push_back(kv.second);
        c.ret(make_array(v));
    });
    method(d, "countByEnumeratingWithState:objects:count:", [](Cpu64& c) {
        std::vector<id> v;
        for (auto& kv : ensure_state<Dict>(c.g(0)).items) v.push_back(kv.first);
        fill_enum(c, v, nullptr);
    });
    method(d, "copy", [](Cpu64& c) {
        id o = make_dict();
        ensure_state<Dict>(o).items = ensure_state<Dict>(c.g(0)).items;
        c.ret(o);
    });
    method(d, "mutableCopy", [](Cpu64& c) {
        id o = make_dict();
        ensure_state<Dict>(o).items = ensure_state<Dict>(c.g(0)).items;
        c.ret(o);
    });

    // NSData
    Class* nd = get_class("NSData");
    class_method(nd, "data", [](Cpu64& c) { c.ret(make_data(nullptr, 0)); });
    class_method(nd, "dataWithBytes:length:", [](Cpu64& c) { c.ret(make_data(mem::g2h(c.g(2)), size_t(c.x(3)))); });
    class_method(nd, "dataWithBytesNoCopy:length:", [](Cpu64& c) { c.ret(make_data(mem::g2h(c.g(2)), size_t(c.x(3)))); });
    class_method(nd, "dataWithBytesNoCopy:length:freeWhenDone:", [](Cpu64& c) { c.ret(make_data(mem::g2h(c.g(2)), size_t(c.x(3)))); });
    class_method(nd, "dataWithContentsOfFile:", [](Cpu64& c) {
        std::ifstream f(hle::host_path(S(c, 2).c_str()), std::ios::binary);
        if (!f) return c.ret(0);
        std::string v((std::istreambuf_iterator<char>(f)), {});
        c.ret(make_data(v.data(), v.size()));
    });
    method(nd, "bytes", [](Cpu64& c) { auto* v = state_as<Data>(c.g(0)); c.ret(v ? v->bytes : 0); });
    method(nd, "mutableBytes", [](Cpu64& c) { auto* v = state_as<Data>(c.g(0)); c.ret(v ? v->bytes : 0); });
    method(nd, "length", [](Cpu64& c) { auto* v = state_as<Data>(c.g(0)); c.ret(v ? v->len : 0); });
    method(nd, "writeToFile:atomically:", [](Cpu64& c) {
        auto* v = state_as<Data>(c.g(0));
        std::ofstream f(hle::host_path(S(c, 2).c_str()), std::ios::binary);
        if (v) f.write(mem::str(v->bytes), std::streamsize(v->len));
        c.ret(bool(f));
    });

    // NSBundle
    Class* b = get_class("NSBundle");
    class_method(b, "mainBundle", [](Cpu64& c) {
        static id main = alloc(get_class("NSBundle"));
        c.ret(main);
    });
    method(b, "bundlePath", [](Cpu64& c) { c.ret(make_string(kBundlePath)); });
    method(b, "resourcePath", [](Cpu64& c) { c.ret(make_string(kBundlePath)); });
    method(b, "executablePath", [](Cpu64& c) { c.ret(make_string(std::string(kBundlePath) + "/lcs")); });
    method(b, "bundleIdentifier", [](Cpu64& c) { c.ret(make_string("com.rockstargames.gtalcs")); });
    auto res_path = [](const std::string& name, const std::string& type, const std::string& dir) -> id {
        std::string file = type.empty() ? name : name + "." + type;
        std::string rel = dir.empty() ? file : path_join(dir, file);
        if (!fs::exists(path_join(g_host_bundle, rel))) return 0;
        return make_string(path_join(kBundlePath, rel));
    };
    static decltype(res_path) s_res = res_path;
    method(b, "pathForResource:ofType:", [](Cpu64& c) { c.ret(s_res(S(c, 2), S(c, 3), "")); });
    method(b, "pathForResource:ofType:inDirectory:", [](Cpu64& c) { c.ret(s_res(S(c, 2), S(c, 3), S(c, 4))); });
    method(b, "infoDictionary", [](Cpu64& c) {
        static id info = 0;
        if (!info) {
            info = make_dict();
            dict_set(info, make_string("CFBundleShortVersionString"), make_string("2.4.152"));
            dict_set(info, make_string("CFBundleVersion"), make_string("2.4.152"));
            dict_set(info, make_string("CFBundleIdentifier"), make_string("com.rockstargames.gtalcs"));
            dict_set(info, make_string("CFBundleName"), make_string("lcs"));
        }
        c.ret(info);
    });
    method(b, "objectForInfoDictionaryKey:", [](Cpu64& c) {
        c.ret(dict_get(send(c.g(0), "infoDictionary"), c.g(2)));
    });
    method(b, "preferredLocalizations", [](Cpu64& c) { c.ret(make_array({make_string("en")})); });
    method(b, "localizedStringForKey:value:table:", [](Cpu64& c) { c.ret(c.g(3) ? c.g(3) : c.g(2)); });

    // NSProcessInfo
    Class* pi = get_class("NSProcessInfo");
    class_method(pi, "processInfo", [](Cpu64& c) {
        static id p = alloc(get_class("NSProcessInfo"));
        c.ret(p);
    });
    // what a recent iPhone reports: the game picks its detail settings from these
    method(pi, "physicalMemory", [](Cpu64& c) { c.ret(8ull << 30); });
    method(pi, "processorCount", [](Cpu64& c) { c.ret(6); });
    method(pi, "activeProcessorCount", [](Cpu64& c) { c.ret(6); });
    method(pi, "systemUptime", [](Cpu64& c) {
        using namespace std::chrono;
        c.retd(duration<double>(steady_clock::now().time_since_epoch()).count());
    });
    method(pi, "operatingSystemVersion", [](Cpu64& c) {
        gaddr r = to_g(c.x(8));
        mem::write<u64>(r, 17);
        mem::write<u64>(r + 8, 5);
        mem::write<u64>(r + 16, 0);
    });
    method(pi, "isOperatingSystemAtLeastVersion:", [](Cpu64& c) { c.ret(1); });
    method(pi, "isLowPowerModeEnabled", [](Cpu64& c) { c.ret(0); });
    method(pi, "thermalState", [](Cpu64& c) { c.ret(0); });
    method(pi, "environment", [](Cpu64& c) { c.ret(make_dict()); });
    method(pi, "arguments", [](Cpu64& c) { c.ret(make_array({make_string("lcs")})); });
    method(pi, "processName", [](Cpu64& c) { c.ret(make_string("lcs")); });
    method(pi, "globallyUniqueString", [](Cpu64& c) { c.ret(make_string("4C43532D-5053-3500-0000-000000000001")); });

    // NSUserDefaults: kept for the session (the game keeps its settings in its own save)
    Class* ud = get_class("NSUserDefaults");
    class_method(ud, "standardUserDefaults", [](Cpu64& c) {
        static id u = 0;
        if (!u) {
            u = alloc(get_class("NSUserDefaults"));
            ensure_state<Dict>(u);
        }
        c.ret(u);
    });
    method(ud, "objectForKey:", [](Cpu64& c) { c.ret(dict_get(c.g(0), c.g(2))); });
    method(ud, "stringForKey:", [](Cpu64& c) { c.ret(dict_get(c.g(0), c.g(2))); });
    method(ud, "dictionaryForKey:", [](Cpu64& c) { c.ret(dict_get(c.g(0), c.g(2))); });
    method(ud, "arrayForKey:", [](Cpu64& c) { c.ret(dict_get(c.g(0), c.g(2))); });
    method(ud, "dataForKey:", [](Cpu64& c) { c.ret(dict_get(c.g(0), c.g(2))); });
    method(ud, "integerForKey:", [](Cpu64& c) {
        id v = dict_get(c.g(0), c.g(2));
        c.ret(v ? send(v, "integerValue") : 0);
    });
    method(ud, "boolForKey:", [](Cpu64& c) {
        id v = dict_get(c.g(0), c.g(2));
        c.ret(v ? send(v, "boolValue") & 0xFF : 0);
    });
    method(ud, "floatForKey:", [](Cpu64& c) {
        auto* n = state_as<Number>(dict_get(c.g(0), c.g(2)));
        c.retf(n ? float(n->as_d()) : 0.f);
    });
    method(ud, "doubleForKey:", [](Cpu64& c) {
        auto* n = state_as<Number>(dict_get(c.g(0), c.g(2)));
        c.retd(n ? n->as_d() : 0.0);
    });
    method(ud, "setObject:forKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(3), c.g(2)); });
    method(ud, "setValue:forKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(3), c.g(2)); });
    method(ud, "setInteger:forKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(3), make_number_int(s64(c.x(2)))); });
    method(ud, "setBool:forKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(3), make_number_bool(c.x(2) & 0xFF)); });
    method(ud, "setFloat:forKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(2), make_number_double(c.s(0))); });
    method(ud, "setDouble:forKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(2), make_number_double(c.d(0))); });
    method(ud, "removeObjectForKey:", [](Cpu64& c) { dict_set(c.g(0), c.g(2), 0); });
    method(ud, "registerDefaults:", [](Cpu64& c) {
        if (auto* src = state_as<Dict>(c.g(2)))
            for (auto& [k, v] : src->items)
                if (!dict_get(c.g(0), k)) dict_set(c.g(0), k, v);
    });
    method(ud, "synchronize", [](Cpu64& c) { c.ret(1); });

    // NSFileManager
    Class* fm = get_class("NSFileManager");
    class_method(fm, "defaultManager", [](Cpu64& c) {
        static id m = alloc(get_class("NSFileManager"));
        c.ret(m);
    });
    method(fm, "fileExistsAtPath:", [](Cpu64& c) {
        std::error_code ec;
        c.ret(fs::exists(hle::host_path(S(c, 2).c_str()), ec));
    });
    method(fm, "fileExistsAtPath:isDirectory:", [](Cpu64& c) {
        std::error_code ec;
        std::string p = hle::host_path(S(c, 2).c_str());
        bool e = fs::exists(p, ec);
        if (c.g(3)) mem::write<u8>(c.g(3), e && fs::is_directory(p, ec));
        c.ret(e);
    });
    method(fm, "isReadableFileAtPath:", [](Cpu64& c) {
        std::error_code ec;
        c.ret(fs::exists(hle::host_path(S(c, 2).c_str()), ec));
    });
    method(fm, "createDirectoryAtPath:withIntermediateDirectories:attributes:error:", [](Cpu64& c) {
        std::error_code ec;
        fs::create_directories(hle::host_path(S(c, 2).c_str()), ec);
        c.ret(1);
    });
    method(fm, "removeItemAtPath:error:", [](Cpu64& c) {
        std::error_code ec;
        c.ret(fs::remove_all(hle::host_path(S(c, 2).c_str()), ec) > 0);
    });
    method(fm, "moveItemAtPath:toPath:error:", [](Cpu64& c) {
        std::error_code ec;
        fs::rename(hle::host_path(S(c, 2).c_str()), hle::host_path(S(c, 3).c_str()), ec);
        c.ret(!ec);
    });
    method(fm, "copyItemAtPath:toPath:error:", [](Cpu64& c) {
        std::error_code ec;
        fs::copy(hle::host_path(S(c, 2).c_str()), hle::host_path(S(c, 3).c_str()), fs::copy_options::recursive, ec);
        c.ret(!ec);
    });
    method(fm, "contentsOfDirectoryAtPath:error:", [](Cpu64& c) {
        std::error_code ec;
        std::vector<id> v;
        for (auto& e : fs::directory_iterator(hle::host_path(S(c, 2).c_str()), ec))
            v.push_back(make_string(e.path().filename().string()));
        c.ret(make_array(v));
    });
    method(fm, "attributesOfItemAtPath:error:", [](Cpu64& c) {
        std::error_code ec;
        std::string p = hle::host_path(S(c, 2).c_str());
        if (!fs::exists(p, ec)) return c.ret(0);
        id dct = make_dict();
        dict_set(dct, make_string("NSFileSize"), make_number_int(fs::is_regular_file(p, ec) ? s64(fs::file_size(p, ec)) : 0));
        c.ret(dct);
    });
    method(fm, "URLsForDirectory:inDomains:", [](Cpu64& c) { c.ret(make_array({})); });
    method(fm, "addSkipBackupAttributeToItemAtPath:", [](Cpu64& c) { c.ret(1); });

    // NSNotificationCenter
    Class* nc = get_class("NSNotificationCenter");
    class_method(nc, "defaultCenter", [](Cpu64& c) {
        static id m = alloc(get_class("NSNotificationCenter"));
        c.ret(m);
    });
    method(nc, "addObserver:selector:name:object:", [](Cpu64& c) {
        std::lock_guard lk(g_obs_lock);
        g_observers.push_back({c.g(2), SEL(c.x(3)), string_of(c.g(4))});
    });
    method(nc, "removeObserver:", [](Cpu64& c) {
        std::lock_guard lk(g_obs_lock);
        id t = c.g(2);
        g_observers.erase(std::remove_if(g_observers.begin(), g_observers.end(), [t](auto& o) { return o.target == t; }),
                          g_observers.end());
    });
    method(nc, "removeObserver:name:object:", [](Cpu64& c) {
        std::lock_guard lk(g_obs_lock);
        id t = c.g(2);
        std::string n = string_of(c.g(3));
        g_observers.erase(std::remove_if(g_observers.begin(), g_observers.end(),
                                         [&](auto& o) { return o.target == t && (n.empty() || o.name == n); }),
                          g_observers.end());
    });
    method(nc, "postNotificationName:object:", [](Cpu64& c) {
        std::string n = string_of(c.g(2));
        std::vector<Observer> hit;
        {
            std::lock_guard lk(g_obs_lock);
            for (auto& o : g_observers)
                if (o.name == n) hit.push_back(o);
        }
        for (auto& o : hit) {
            id note = alloc(get_class("NSNotification"));
            dict_set(note, make_string("name"), make_string(n));
            send(o.target, sel_name(o.sel), {note});
        }
    });
    method(get_class("NSNotification"), "name", [](Cpu64& c) { c.ret(dict_get(c.g(0), make_string("name"))); });
    method(get_class("NSNotification"), "userInfo", [](Cpu64& c) { c.ret(0); });

    // NSURL: a file URL keeps its path
    Class* url = get_class("NSURL");
    class_method(url, "fileURLWithPath:", [](Cpu64& c) {
        id u = alloc(get_class("NSURL"));
        ensure_state<Dict>(u);
        dict_set(u, make_string("path"), c.g(2));
        c.ret(u);
    });
    class_method(url, "URLWithString:", [](Cpu64& c) {
        id u = alloc(get_class("NSURL"));
        ensure_state<Dict>(u);
        dict_set(u, make_string("path"), c.g(2));
        c.ret(u);
    });
    method(url, "path", [](Cpu64& c) { c.ret(dict_get(c.g(0), make_string("path"))); });
    method(url, "absoluteString", [](Cpu64& c) { c.ret(dict_get(c.g(0), make_string("path"))); });
    method(url, "description", [](Cpu64& c) { c.ret(dict_get(c.g(0), make_string("path"))); });

    // NSTimer
    Class* tm = get_class("NSTimer");
    class_method(tm, "scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:", [](Cpu64& c) {
        id t = make_timer(c.d(0), c.g(2), SEL(c.x(3)), c.g(4), c.x(5) & 1, 0);
        schedule(t);
        c.ret(t);
    });
    class_method(tm, "timerWithTimeInterval:target:selector:userInfo:repeats:", [](Cpu64& c) {
        c.ret(make_timer(c.d(0), c.g(2), SEL(c.x(3)), c.g(4), c.x(5) & 1, 0));
    });
    class_method(tm, "scheduledTimerWithTimeInterval:repeats:block:", [](Cpu64& c) {
        id t = make_timer(c.d(0), 0, 0, 0, c.x(2) & 1, block_copy(c, c.g(3)));
        schedule(t);
        c.ret(t);
    });
    method(tm, "invalidate", [](Cpu64& c) { ensure_state<Timer>(c.g(0)).valid = false; });
    method(tm, "isValid", [](Cpu64& c) { c.ret(ensure_state<Timer>(c.g(0)).valid); });
    method(tm, "userInfo", [](Cpu64& c) { c.ret(ensure_state<Timer>(c.g(0)).user_info); });
    method(tm, "timeInterval", [](Cpu64& c) { c.retd(ensure_state<Timer>(c.g(0)).interval); });
    method(tm, "fire", [](Cpu64& c) { fire(c.g(0)); });
    method(get_class("NSRunLoop"), "addTimer:forMode:", [](Cpu64& c) { schedule(c.g(2)); });

    // NSThread
    Class* th = get_class("NSThread");
    // the main thread by its id (a name set with pthread_setname_np does not change it)
    class_method(th, "isMainThread", [](Cpu64& c) { c.ret(Cpu64::current().thread_id == 1); });
    method(th, "isMainThread", [](Cpu64& c) { c.ret(Cpu64::current().thread_id == 1); });
    class_method(th, "currentThread", [](Cpu64& c) { c.ret(alloc(get_class("NSThread"))); });
    class_method(th, "mainThread", [](Cpu64& c) { c.ret(alloc(get_class("NSThread"))); });
    class_method(th, "sleepForTimeInterval:", [](Cpu64& c) {
        std::this_thread::sleep_for(std::chrono::duration<double>(std::max(0.0, c.d(0))));
    });
    class_method(th, "detachNewThreadSelector:toTarget:withObject:", [](Cpu64& c) {
        SEL s = SEL(c.x(2));
        id target = c.g(3), arg = c.g(4);
        std::thread([s, target, arg] {
            threads::started();
            Cpu64::current().name = "nsthread";
            send(target, sel_name(s), {arg});
            cpu64::release_thread();
        }).detach();
    });
    method(th, "setName:", [](Cpu64&) {});
    method(th, "setThreadPriority:", [](Cpu64& c) { c.ret(1); });
    method(th, "setQualityOfService:", [](Cpu64&) {});

    // NSRunLoop, NSTimer, NSOperationQueue
    Class* rl = get_class("NSRunLoop");
    class_method(rl, "currentRunLoop", [](Cpu64& c) { c.ret(alloc(get_class("NSRunLoop"))); });
    class_method(rl, "mainRunLoop", [](Cpu64& c) { c.ret(alloc(get_class("NSRunLoop"))); });
    method(rl, "runMode:beforeDate:", [](Cpu64& c) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        c.ret(1);
    });
    Class* oq = get_class("NSOperationQueue");
    class_method(oq, "mainQueue", [](Cpu64& c) { c.ret(alloc(get_class("NSOperationQueue"))); });
    method(oq, "addOperationWithBlock:", [](Cpu64& c) {
        id blk = block_copy(c, c.g(2));
        post_main([blk] { call_block(blk); });
    });

    // NSLocale
    Class* lo = get_class("NSLocale");
    class_method(lo, "currentLocale", [](Cpu64& c) { c.ret(alloc(get_class("NSLocale"))); });
    class_method(lo, "autoupdatingCurrentLocale", [](Cpu64& c) { c.ret(alloc(get_class("NSLocale"))); });
    class_method(lo, "preferredLanguages", [](Cpu64& c) { c.ret(make_array({make_string("en")})); });
    method(lo, "objectForKey:", [](Cpu64& c) {
        std::string k = string_of(c.g(2));
        if (k == "kCFLocaleCountryCodeKey" || k == "NSLocaleCountryCode") return c.ret(make_string("US"));
        if (k == "kCFLocaleLanguageCodeKey" || k == "NSLocaleLanguageCode") return c.ret(make_string("en"));
        c.ret(0);
    });
    method(lo, "localeIdentifier", [](Cpu64& c) { c.ret(make_string("en_US")); });
    method(lo, "countryCode", [](Cpu64& c) { c.ret(make_string("US")); });
    method(lo, "languageCode", [](Cpu64& c) { c.ret(make_string("en")); });

    Class* cs = get_class("NSCharacterSet");
    for (const char* m : {"whitespaceCharacterSet", "whitespaceAndNewlineCharacterSet", "newlineCharacterSet"})
        class_method(cs, m, [](Cpu64& c) { c.ret(alloc(get_class("NSCharacterSet"))); });

    Class* ah = get_class("NSAssertionHandler");
    class_method(ah, "currentHandler", [](Cpu64& c) { c.ret(alloc(get_class("NSAssertionHandler"))); });
    method(ah, "handleFailureInMethod:object:file:lineNumber:description:", [](Cpu64& c) {
        LOGE("objc: an assertion failed in %s (%s:%llu)", sel_name(SEL(c.x(2))), S(c, 4).c_str(), (unsigned long long)c.x(5));
    });
    method(ah, "handleFailureInFunction:file:lineNumber:description:", [](Cpu64& c) {
        LOGE("objc: an assertion failed in %s (%s:%llu)", S(c, 2).c_str(), S(c, 3).c_str(), (unsigned long long)c.x(4));
    });

    LOGI("foundation: ready");
}

}  // namespace lcs::ios::foundation

// ---- C functions and constants -------------------------------------------------------------------------------
namespace lcs::ios::hle {
using namespace foundation;
using objc::id;

namespace {
gaddr slot(id value) {
    gaddr s = mem::data_alloc(8, 8);
    mem::write<u64>(s, value);
    return s;
}
}  // namespace

HLE(_NSLog) {
    VaCursor va(c.sp());
    LOGI("NSLog: %s", format(string_of(c.g(0)).c_str(), va).c_str());
}
HLE(_NSLogv) {
    VaCursor va(c.x(1));
    LOGI("NSLog: %s", format(string_of(c.g(0)).c_str(), va).c_str());
}
HLE(_NSStringFromClass) {
    objc::Class* k = objc::class_at(c.g(0));
    c.ret(k ? make_string(objc::class_name(k)) : 0);
}
HLE(_NSSearchPathForDirectoriesInDomains) {
    std::string sub;
    switch (c.x(0)) {
    case 9: sub = "/Documents"; break;
    case 5: sub = "/Library"; break;
    case 13: sub = "/Library/Caches"; break;
    case 14: sub = "/Library/Application Support"; break;
    default: sub = "/tmp"; break;
    }
    c.ret(make_array({make_string(std::string(kHomePath) + sub)}));
}
HLE(_NSHomeDirectory) { c.ret(make_string(kHomePath)); }
HLE(_NSTemporaryDirectory) { c.ret(make_string(std::string(kHomePath) + "/tmp/")); }

HLE(_CFRelease) {}
HLE(_CFRetain) {}
HLE(_CFRunLoopGetCurrent) { c.ret(objc::alloc_named("NSRunLoop")); }
HLE(_CFRunLoopGetMain) { c.ret(objc::alloc_named("NSRunLoop")); }
HLE(_CFUUIDCreate) { c.ret(objc::alloc_named("NSObject")); }
HLE(_CFUUIDGetUUIDBytes) {  // a fixed identifier: 16 bytes back in x0, x1
    c.ret(0x0035535053434C00ull);
    c.set_x(1, 0x0100000000000000ull);
}
HLE(_CFBundleGetMainBundle) { c.ret(objc::send(objc::class_object(objc::get_class("NSBundle")), "mainBundle")); }

HLE_DATA("___CFConstantStringClassReference", cfstr) { return objc::class_object(objc::get_class("__NSCFConstantString")); }
// clang's empty @{} and @[]: a load of these variables (each holds the shared empty object)
HLE_DATA("___NSDictionary0__", dict0) { return slot(make_dict()); }
HLE_DATA("___NSArray0__", array0) { return slot(make_array({})); }
HLE_DATA("_kCFAllocatorDefault", alloc_default) { return slot(0); }
HLE_DATA("_kCFBooleanTrue", cftrue) { return slot(make_number_bool(true)); }
HLE_DATA("_kCFBooleanFalse", cffalse) { return slot(make_number_bool(false)); }
HLE_DATA("_kCFBundleIdentifierKey", bundle_id_key) { return slot(make_string("CFBundleIdentifier")); }
HLE_DATA("_kCFBundleVersionKey", bundle_ver_key) { return slot(make_string("CFBundleVersion")); }
HLE_DATA("_NSLocaleCountryCode", locale_cc) { return slot(make_string("kCFLocaleCountryCodeKey")); }
HLE_DATA("_NSLocaleLanguageCode", locale_lc) { return slot(make_string("kCFLocaleLanguageCodeKey")); }
HLE_DATA("_NSRunLoopCommonModes", rl_common) { return slot(make_string("kCFRunLoopCommonModes")); }
HLE_DATA("_kCFRunLoopDefaultMode", rl_default) { return slot(make_string("kCFRunLoopDefaultMode")); }
HLE_DATA("_NSDefaultRunLoopMode", ns_rl_default) { return slot(make_string("kCFRunLoopDefaultMode")); }

}  // namespace lcs::ios::hle
