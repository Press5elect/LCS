// PS5_GTALCS - the iOS build's Objective-C runtime.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
//
// Memory: objects are never freed. retain/release/autorelease keep no counts; an object stays
// valid for the life of the title. The game's Objective-C side is a thin layer over its C++
// engine (the view controller, the audio and screen wrappers) and makes few objects a frame; the
// heap figure in the boot log shows whether that stays true.
#include "ios/objc.h"

#include "core/log.h"
#include "ios/hle64.h"

#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <unordered_map>

namespace lcs::ios::objc {

struct Method {
    u64 imp = 0;         // guest code
    HleFn host = nullptr;  // or a host function
};

struct Class {
    std::string name;
    bool meta = false;
    bool host = false;
    Class* super = nullptr;
    Class* meta_of = nullptr;   // for a class: its metaclass; for a metaclass: its class
    gaddr obj = 0;              // the guest class (or metaclass) object
    u32 size = 16;              // instance size
    std::unordered_map<SEL, Method> methods;  // its own
    std::unordered_map<SEL, Method> cache;    // lookups, its own and inherited
};

namespace {

std::shared_mutex g_lock;
std::unordered_map<std::string, SEL> g_sel_by_name;
std::unordered_map<SEL, std::string> g_name_by_sel;
std::unordered_map<std::string, Class*> g_class_by_name;
std::unordered_map<gaddr, Class*> g_class_by_obj;
std::mutex g_state_lock;
std::unordered_map<id, std::unique_ptr<HostState>> g_state;
gaddr g_empty_cache = 0;
gaddr g_msgsend = 0;
std::set<std::pair<Class*, SEL>> g_unrecognized;

constexpr u32 kClassObjSize = 40;  // isa, superclass, cache, vtable, data
constexpr u32 kRoSize = 72;

// caller holds the write lock
SEL sel_locked(const char* name, gaddr existing = 0) {
    auto it = g_sel_by_name.find(name);
    if (it != g_sel_by_name.end()) return it->second;
    SEL s = existing ? existing : mem::data_strdup(name);
    g_sel_by_name[name] = s;
    g_name_by_sel[s] = name;
    return s;
}

gaddr make_class_objects(Class* cls, Class* meta) {
    gaddr c = mem::data_alloc(kClassObjSize, 16), m = mem::data_alloc(kClassObjSize, 16);
    gaddr rc = mem::data_alloc(kRoSize, 8), rm = mem::data_alloc(kRoSize, 8);
    gaddr nm = mem::data_strdup(cls->name);
    mem::write<u32>(rc + 0, 0);
    mem::write<u32>(rc + 4, 8);
    mem::write<u32>(rc + 8, cls->size);
    mem::write<u64>(rc + 24, nm);
    mem::write<u32>(rm + 0, 1);  // RO_META
    mem::write<u32>(rm + 8, kClassObjSize);
    mem::write<u64>(rm + 24, nm);
    mem::write<u64>(c + 0, m);
    mem::write<u64>(c + 16, g_empty_cache);
    mem::write<u64>(c + 32, rc);
    mem::write<u64>(m + 16, g_empty_cache);
    mem::write<u64>(m + 32, rm);
    cls->obj = c;
    meta->obj = m;
    return c;
}

void link_supers_in_memory(Class* cls) {
    mem::write<u64>(cls->obj + 8, cls->super ? cls->super->obj : 0);
    Class* m = cls->meta_of;
    mem::write<u64>(m->obj + 8, m->super ? m->super->obj : 0);
    // a metaclass's isa is the root metaclass
    Class* root = cls;
    while (root->super) root = root->super;
    mem::write<u64>(m->obj + 0, root->meta_of->obj);
}

// caller holds the write lock
Class* host_class_locked(const char* name, const char* super, u32 size) {
    auto it = g_class_by_name.find(name);
    if (it != g_class_by_name.end()) {
        Class* c = it->second;
        // a class first made from a data import (NSObject's child) gets its real parent now
        if (super && c->host && (!c->super || (c->super->name == "NSObject" && std::string(super) != "NSObject")) &&
            std::string(name) != "NSObject") {
            Class* sp = host_class_locked(super, "NSObject", 16);
            c->super = sp;
            c->meta_of->super = sp->meta_of;
            link_supers_in_memory(c);
        }
        if (size > c->size) {
            c->size = size;
            mem::write<u32>(gaddr(mem::read<u64>(c->obj + 32) & ~u64(7)) + 8, size);
        }
        return c;
    }
    Class* sp = nullptr;
    if (super && std::string(name) != super) sp = host_class_locked(super, "NSObject", 16);
    auto* cls = new Class();
    auto* meta = new Class();
    cls->name = meta->name = name;
    cls->host = meta->host = true;
    meta->meta = true;
    cls->size = sp ? std::max(size, sp->size) : size;
    cls->super = sp;
    cls->meta_of = meta;
    meta->meta_of = cls;
    meta->super = sp ? sp->meta_of : cls;  // the root metaclass's parent is the root class
    make_class_objects(cls, meta);
    g_class_by_name[name] = cls;
    g_class_by_obj[cls->obj] = cls;
    g_class_by_obj[meta->obj] = meta;
    link_supers_in_memory(cls);
    return cls;
}

bool lookup(Class* cls, SEL s, Method& out) {
    {
        std::shared_lock lk(g_lock);
        auto it = cls->cache.find(s);
        if (it != cls->cache.end()) {
            out = it->second;
            return out.imp || out.host;
        }
    }
    std::unique_lock lk(g_lock);
    Method m{};
    for (Class* k = cls; k; k = k->super) {
        auto it = k->methods.find(s);
        if (it != k->methods.end()) {
            m = it->second;
            break;
        }
    }
    cls->cache[s] = m;
    out = m;
    return m.imp || m.host;
}

void unrecognized(Cpu64& c, Class* cls, SEL s) {
    bool first;
    {
        std::unique_lock lk(g_lock);
        first = g_unrecognized.insert({cls, s}).second;
    }
    if (first)
        LOGW("objc: %c[%s %s] is not implemented (returns nil); called from 0x%llx", cls->meta ? '+' : '-',
             cls->name.c_str(), sel_name(s), (unsigned long long)c.lr());
    c.ret(0);
    c.set_x(1, 0);
    for (int i = 0; i < 4; ++i) c.set_d(i, 0.0);
}

void dispatch(Cpu64& c, Class* cls, SEL s) {
    Method m;
    if (!lookup(cls, s, m)) {
        unrecognized(c, cls, s);
        return;
    }
    if (m.imp) {
        c.jump(m.imp);
        return;
    }
    m.host(c);
}

void nil_result(Cpu64& c) {
    c.ret(0);
    c.set_x(1, 0);
    for (int i = 0; i < 4; ++i) c.set_d(i, 0.0);
}

}  // namespace

// ---- selectors ---------------------------------------------------------------------------------------
SEL sel(const char* name) {
    {
        std::shared_lock lk(g_lock);
        auto it = g_sel_by_name.find(name);
        if (it != g_sel_by_name.end()) return it->second;
    }
    std::unique_lock lk(g_lock);
    return sel_locked(name);
}

const char* sel_name(SEL s) {
    std::shared_lock lk(g_lock);
    auto it = g_name_by_sel.find(s);
    return it != g_name_by_sel.end() ? it->second.c_str() : mem::str(s);
}

// ---- classes -------------------------------------------------------------------------------------------
Class* get_class(const char* name) {
    std::shared_lock lk(g_lock);
    auto it = g_class_by_name.find(name);
    return it != g_class_by_name.end() ? it->second : nullptr;
}

Class* host_class(const char* name, const char* super, u32 size) {
    std::unique_lock lk(g_lock);
    if (!g_empty_cache) g_empty_cache = mem::data_alloc(16, 16);
    return host_class_locked(name, super, size);
}

gaddr class_object(Class* c) { return c ? c->obj : 0; }
gaddr metaclass_object(Class* c) { return c ? c->meta_of->obj : 0; }

Class* class_at(gaddr o) {
    std::shared_lock lk(g_lock);
    auto it = g_class_by_obj.find(o);
    return it != g_class_by_obj.end() ? it->second : nullptr;
}

Class* class_of(id obj) {
    if (!obj) return nullptr;
    u64 isa = mem::read<u64>(obj);
    if (isa >> 32) return nullptr;
    return class_at(gaddr(isa));
}

const std::string& class_name(Class* c) { return c->name; }
Class* superclass(Class* c) { return c ? c->super : nullptr; }
u32 instance_size(Class* c) { return c->size; }

bool is_subclass(Class* c, Class* of) {
    for (; c; c = c->super)
        if (c == of) return true;
    return false;
}

bool is_kind_of(id obj, const char* name) {
    Class* of = get_class(name);
    return of && is_subclass(class_of(obj), of);
}

void method(Class* c, const char* s, HleFn fn) {
    SEL x = sel(s);
    std::unique_lock lk(g_lock);
    c->methods[x] = Method{0, fn};
    for (auto& [n, k] : g_class_by_obj) k->cache.clear();
}

void class_method(Class* c, const char* s, HleFn fn) { method(c->meta_of, s, fn); }

// ---- the game's classes ----------------------------------------------------------------------------------
namespace {

std::string guest_cstr(u64 a) { return a && !(a >> 32) ? std::string(mem::str(gaddr(a))) : std::string(); }

// method_list_t: entsize/flags, count, then entries (big: SEL, types, imp; small: relative offsets)
void read_methods(gaddr list, Class* into) {
    if (!list) return;
    u32 ef = mem::read<u32>(list), count = mem::read<u32>(list + 4);
    bool small = ef & 0x80000000u;
    u32 entsize = ef & 0xFFFC;
    for (u32 i = 0; i < count; ++i) {
        gaddr e = list + 8 + i * entsize;
        std::string name;
        u64 imp;
        if (small) {
            s32 no = mem::read<s32>(e), io = mem::read<s32>(e + 8);
            gaddr selref = gaddr(s64(e) + no);
            name = guest_cstr(mem::read<u64>(selref));
            imp = io ? u64(s64(e + 8) + io) : 0;
        } else {
            name = guest_cstr(mem::read<u64>(e));
            imp = mem::read<u64>(e + 16);
        }
        if (name.empty() || !imp) continue;
        SEL s = sel_locked(name.c_str());
        into->methods[s] = Method{imp, nullptr};
    }
}

Class* realize(gaddr obj, std::map<gaddr, Class*>& done);

Class* class_for_pointer(gaddr p, std::map<gaddr, Class*>& done) {
    if (!p) return nullptr;
    if (auto it = g_class_by_obj.find(p); it != g_class_by_obj.end()) return it->second;
    return realize(p, done);
}

// caller holds the write lock
Class* realize(gaddr obj, std::map<gaddr, Class*>& done) {
    if (auto it = done.find(obj); it != done.end()) return it->second;
    gaddr meta_obj = gaddr(mem::read<u64>(obj));
    gaddr super_obj = gaddr(mem::read<u64>(obj + 8));
    gaddr ro = gaddr(mem::read<u64>(obj + 32) & ~u64(7));
    gaddr mro = gaddr(mem::read<u64>(meta_obj + 32) & ~u64(7));
    auto* cls = new Class();
    auto* meta = new Class();
    done[obj] = cls;
    cls->name = meta->name = guest_cstr(mem::read<u64>(ro + 24));
    meta->meta = true;
    cls->obj = obj;
    meta->obj = meta_obj;
    cls->meta_of = meta;
    meta->meta_of = cls;
    cls->size = mem::read<u32>(ro + 8);
    cls->super = class_for_pointer(super_obj, done);
    meta->super = cls->super ? cls->super->meta_of : cls;
    read_methods(gaddr(mem::read<u64>(ro + 32)), cls);
    read_methods(gaddr(mem::read<u64>(mro + 32)), meta);
    // the runtime's fields the compiled code may look at
    mem::write<u64>(obj + 16, g_empty_cache);
    mem::write<u64>(meta_obj + 16, g_empty_cache);
    Class* root = cls;
    while (root->super) root = root->super;
    mem::write<u64>(meta_obj + 0, root->meta_of->obj);
    mem::write<u64>(meta_obj + 8, meta->super->obj);
    g_class_by_name[cls->name] = cls;
    g_class_by_obj[obj] = cls;
    g_class_by_obj[meta_obj] = meta;
    LOGT("objc: class %s (%zu methods, %zu class methods, %u bytes) : %s", cls->name.c_str(), cls->methods.size(),
         meta->methods.size(), cls->size, cls->super ? cls->super->name.c_str() : "-");
    return cls;
}

}  // namespace

void load_image(const macho::Image& img) {
    std::unique_lock lk(g_lock);
    if (!g_empty_cache) g_empty_cache = mem::data_alloc(16, 16);
    size_t nsel = 0, ncls = 0;
    if (auto* s = img.section("__DATA", "__objc_selrefs"))
        for (u64 o = 0; o + 8 <= s->size; o += 8) {
            gaddr ref = gaddr(s->addr + o);
            gaddr str = gaddr(mem::read<u64>(ref));
            SEL canon = sel_locked(mem::str(str), str);
            mem::write<u64>(ref, canon);
            ++nsel;
        }
    std::map<gaddr, Class*> done;
    for (const char* seg : {"__DATA_CONST", "__DATA"})
        if (auto* s = img.section(seg, "__objc_classlist"))
            for (u64 o = 0; o + 8 <= s->size; o += 8) {
                realize(gaddr(mem::read<u64>(gaddr(s->addr + o))), done);
                ++ncls;
            }
    // categories: category_t {name, cls, instance methods, class methods, protocols, properties}.
    // cls is one of the image's classes or, bound at load, a system (host) class; a category's
    // methods take precedence over the class's own, as in the runtime.
    size_t ncat = 0;
    for (const char* seg : {"__DATA_CONST", "__DATA"})
        if (auto* s = img.section(seg, "__objc_catlist"))
            for (u64 o = 0; o + 8 <= s->size; o += 8) {
                gaddr cat = gaddr(mem::read<u64>(gaddr(s->addr + o)));
                if (!cat) continue;
                // only a class already known (the image's classes are realized above, the
                // system's are host classes): an unbound pointer is not read as a class
                auto it = g_class_by_obj.find(gaddr(mem::read<u64>(cat + 8)));
                Class* k = it != g_class_by_obj.end() ? it->second : nullptr;
                if (k && k->meta) k = k->meta_of;
                if (!k) {
                    LOGW("objc: category %s on a class that is not there", guest_cstr(mem::read<u64>(cat)).c_str());
                    continue;
                }
                // on a host class a category adds methods but does not replace the title's own
                // implementations of them (what runs today keeps running)
                for (Class* into : {k, k->meta_of}) {
                    Class tmp;
                    read_methods(gaddr(mem::read<u64>(cat + (into == k ? 16 : 24))), &tmp);
                    for (auto& [sl, m] : tmp.methods) {
                        auto e = into->methods.find(sl);
                        if (e != into->methods.end() && e->second.host) {
                            LOGI("objc: category %s: %c[%s %s] kept as the host's", guest_cstr(mem::read<u64>(cat)).c_str(),
                                 into->meta ? '+' : '-', k->name.c_str(), mem::str(sl));  // (g_lock is held)
                            continue;
                        }
                        into->methods[sl] = m;
                    }
                }
                ++ncat;
            }
    for (auto& [n, k] : g_class_by_obj) k->cache.clear();
    LOGI("objc: %s: %zu classes, %zu categories, %zu selector references", img.name.c_str(), ncls, ncat, nsel);
}

// ---- objects ------------------------------------------------------------------------------------------------
id alloc(Class* c) {
    if (!c) return 0;
    if (c->meta) c = c->meta_of;
    id o = mem::heap_calloc(1, std::max<u32>(c->size, 16));
    mem::write<u64>(o, c->obj);
    return o;
}

id alloc_named(const char* name) { return alloc(host_class(name)); }

HostState* state(id obj) {
    std::lock_guard lk(g_state_lock);
    auto it = g_state.find(obj);
    return it != g_state.end() ? it->second.get() : nullptr;
}

void set_state(id obj, HostState* s) {
    std::lock_guard lk(g_state_lock);
    g_state[obj].reset(s);
}

u64 send(id self, const char* s, std::initializer_list<u64> args, std::initializer_list<double> fargs, double* fret) {
    if (!self) return 0;
    std::vector<u64> a{self, sel(s)};
    a.insert(a.end(), args.begin(), args.end());
    Cpu64& c = Cpu64::current();
    u64 r = c.call(g_msgsend ? g_msgsend : (g_msgsend = hle::thunk_for("_objc_msgSend")), a, std::vector<double>(fargs));
    if (fret) *fret = c.last_d0();
    return r;
}

bool responds(id obj, SEL s) {
    Class* c = class_of(obj);
    Method m;
    return c && lookup(c, s, m);
}

u64 call_block(id block, std::initializer_list<u64> args) {
    if (!block) return 0;
    std::vector<u64> a{block};
    a.insert(a.end(), args.begin(), args.end());
    return Cpu64::current().call(mem::read<u64>(block + 16), a);
}

// ---- libobjc imports ------------------------------------------------------------------------------------------
namespace {
using namespace hle;

void msgsend(Cpu64& c) {
    id self = to_g(c.x(0), "receiver");
    if (!self) return nil_result(c);
    Class* cls = class_of(self);
    if (!cls) {
        LOGE("objc: message %s to 0x%x, which is not an object (isa 0x%llx)", sel_name(gaddr(c.x(1))), self,
             (unsigned long long)mem::read<u64>(self));
        c.dump("bad receiver");
        return nil_result(c);
    }
    LOGT("objc: [%s %s]", cls->name.c_str(), sel_name(gaddr(c.x(1))));
    dispatch(c, cls, gaddr(c.x(1)));
}

}  // namespace

HLE(_objc_msgSend) { msgsend(c); }

// objc_msgSendSuper2({receiver, current class}, SEL, ...): the method above the current class.
HLE(_objc_msgSendSuper2) {
    gaddr sup = to_g(c.x(0));
    id self = gaddr(mem::read<u64>(sup));
    Class* cur = class_at(gaddr(mem::read<u64>(sup + 8)));
    c.set_x(0, self);
    if (!self) return nil_result(c);
    if (!cur || !cur->super) {
        LOGE("objc: [super %s] with no superclass", sel_name(gaddr(c.x(1))));
        return nil_result(c);
    }
    dispatch(c, cur->super, gaddr(c.x(1)));
}

HLE(_objc_alloc) {
    Class* cls = class_at(to_g(c.x(0)));
    if (!cls) return c.ret(0);
    // a class that overrides +alloc gets the message
    Method m;
    if (lookup(cls->meta ? cls : cls->meta_of, sel("alloc"), m) && m.imp) {
        c.set_x(1, sel("alloc"));
        c.jump(m.imp);
        return;
    }
    c.ret(alloc(cls));
}
HLE_ALIAS(_objc_allocWithZone, _objc_alloc);

HLE(_objc_opt_class) {
    id o = to_g(c.x(0));
    if (!o) return c.ret(0);
    Class* k = class_of(o);
    // a class object answers itself
    if (k && k->meta) return c.ret(o);
    c.ret(k ? k->obj : 0);
}
// The compiler's shortcuts for common messages: each is the message itself, sent through
// objc_msgSend as a tail call (so an override in the game's classes is honoured, and nil gives 0).
namespace {
void tail_send(Cpu64& c, id self, const char* s, u64 arg = 0, bool with_arg = false) {
    c.set_x(0, self);
    if (with_arg) c.set_x(2, arg);
    c.set_x(1, sel(s));
    c.jump(hle::thunk_for("_objc_msgSend"));
}
}  // namespace
HLE(_objc_alloc_init) {
    id cls = to_g(c.x(0));
    if (!cls) return c.ret(0);
    id o = id(send(cls, "alloc"));
    if (!o) return c.ret(0);
    tail_send(c, o, "init");
}
HLE(_objc_opt_new) {
    id cls = to_g(c.x(0));
    if (!cls) return c.ret(0);
    tail_send(c, cls, "new");
}
HLE(_objc_opt_isKindOfClass) {
    id o = to_g(c.x(0));
    if (!o) return c.ret(0);
    tail_send(c, o, "isKindOfClass:", c.x(1), true);
}
HLE(_objc_opt_respondsToSelector) {
    id o = to_g(c.x(0));
    if (!o) return c.ret(0);
    tail_send(c, o, "respondsToSelector:", c.x(1), true);
}
HLE(_objc_opt_self) {}  // returns its argument
HLE(_objc_retain) {}
HLE(_objc_release) {}
HLE(_objc_autorelease) {}
HLE(_objc_retainAutorelease) {}
HLE(_objc_autoreleaseReturnValue) {}
HLE(_objc_retainAutoreleaseReturnValue) {}
HLE(_objc_retainAutoreleasedReturnValue) {}
HLE(_objc_unsafeClaimAutoreleasedReturnValue) {}
HLE(_objc_retainBlock) { c.ret(block_copy(c, gaddr(c.x(0)))); }
HLE(_objc_autoreleasePoolPush) { c.ret(1); }
HLE(_objc_autoreleasePoolPop) {}
HLE(_objc_storeStrong) { mem::write<u64>(c.g(0), c.x(1)); }
HLE(_objc_storeWeak) {
    mem::write<u64>(c.g(0), c.x(1));
    c.ret(c.x(1));
}
HLE(_objc_initWeak) {
    mem::write<u64>(c.g(0), c.x(1));
    c.ret(c.x(1));
}
HLE(_objc_loadWeakRetained) { c.ret(mem::read<u64>(c.g(0))); }
HLE(_objc_loadWeak) { c.ret(mem::read<u64>(c.g(0))); }
HLE(_objc_destroyWeak) { mem::write<u64>(c.g(0), 0); }
HLE(_objc_copyWeak) { mem::write<u64>(c.g(0), mem::read<u64>(c.g(1))); }
HLE(_objc_getProperty) { c.ret(mem::read<u64>(gaddr(c.g(0) + c.x(2)))); }
HLE(_objc_setProperty_atomic) { mem::write<u64>(gaddr(c.g(0) + c.x(3)), c.x(2)); }
HLE_ALIAS(_objc_setProperty_nonatomic, _objc_setProperty_atomic);
HLE(_objc_setProperty_atomic_copy) { mem::write<u64>(gaddr(c.g(0) + c.x(3)), c.x(2)); }
HLE_ALIAS(_objc_setProperty_nonatomic_copy, _objc_setProperty_atomic_copy);
HLE(_objc_copyStruct) { std::memmove(mem::g2h(c.g(0)), mem::g2h(c.g(1)), size_t(c.x(2))); }
HLE(_objc_enumerationMutation) { LOGW("objc: a collection changed while the game enumerated it"); }
HLE(_objc_getClass) {
    Class* k = get_class(c.str(0));
    c.ret(k ? k->obj : 0);
}
HLE(_NSClassFromString) {
    // an NSString: {isa, flags, chars, length}
    gaddr s = c.g(0);
    Class* k = s ? get_class(mem::str(gaddr(mem::read<u64>(s + 16)))) : nullptr;
    c.ret(k ? k->obj : 0);
}
HLE(_sel_registerName) { c.ret(sel(c.str(0))); }
HLE(_sel_getName) { c.ret(c.x(0) ? c.x(0) : sel("<null selector>")); }  // a SEL is its unique name string
HLE(_class_getName) {
    Class* k = class_at(c.g(0));
    // the data pointer at +32 carries flags in its low bits (a realized guest class's)
    c.ret(k ? mem::read<u64>(gaddr(mem::read<u64>(k->obj + 32) & ~u64(7)) + 24) : 0);
}
HLE(_object_getClass) {
    id o = c.g(0);
    c.ret(o ? mem::read<u64>(o) : 0);
}

// Blocks: {isa, flags (u32), reserved, invoke, descriptor, captures...}; the descriptor is
// {reserved, size, copy helper, dispose helper} (the helpers when flags has 1 << 25). A stack block
// is copied to the heap (a later call may outlive the caller's frame); others are returned as
// they are.
gaddr block_copy(Cpu64& c, gaddr b) {
    if (!b) return 0;
    static gaddr stack_isa = 0, malloc_isa = 0;
    if (!stack_isa) {
        stack_isa = class_object(host_class("__NSStackBlock__"));
        malloc_isa = class_object(host_class("__NSMallocBlock__"));
    }
    if (gaddr(mem::read<u64>(b)) != stack_isa) return b;
    u32 flags = mem::read<u32>(b + 8);
    gaddr desc = to_g(mem::read<u64>(b + 24));
    u32 size = u32(mem::read<u64>(desc + 8));
    if (size < 32) size = 32;
    gaddr h = mem::heap_alloc(size);
    std::memcpy(mem::g2h(h), mem::g2h(b), size);
    mem::write<u64>(h, malloc_isa);
    mem::write<u32>(h + 8, (flags & ~0xFFFFu) | (1u << 24) | 2);  // needs free, refcount 1
    if (flags & (1u << 25)) {
        u64 copy_helper = mem::read<u64>(desc + 16);
        if (copy_helper) c.call(copy_helper, {h, b});
    }
    return h;
}
HLE(__Block_copy) { c.ret(block_copy(c, gaddr(c.x(0)))); }
HLE(__Block_release) {}
// A __block variable: {isa, forwarding, flags (u32), size (u32), keep, destroy, ...}, with keep and
// destroy when flags has 1 << 25. Moved to the heap the first time a block that uses it is copied;
// the stack copy's forwarding then points at the heap one, so both frames see the same variable.
static gaddr byref_copy(Cpu64& c, gaddr src) {
    if (!src) return 0;
    gaddr fwd = to_g(mem::read<u64>(src + 8), "__block forwarding");
    if (fwd && (mem::read<u32>(fwd + 16) & 0xFFFEu)) return fwd;  // already on the heap
    u32 flags = mem::read<u32>(src + 16), size = mem::read<u32>(src + 20);
    if (size < 24) size = 24;
    gaddr h = mem::heap_alloc(size);
    std::memcpy(mem::g2h(h), mem::g2h(src), size);
    mem::write<u64>(h, 0);
    mem::write<u64>(h + 8, h);
    mem::write<u32>(h + 16, flags | (1u << 24) | 4);  // needs free, refcount 2 (the stack's and the heap's)
    mem::write<u64>(src + 8, h);
    if (flags & (1u << 25)) {
        u64 keep = mem::read<u64>(src + 24);
        if (keep) c.call(keep, {h, src});  // copies the variable (an object, a block, a C++ value)
    }
    return h;
}
// _Block_object_assign(dst, object, flags), from a block's copy helper: 3 an object, 7 a block (copied),
// 8 (24 weak) a __block variable (moved to the heap); with 128 (a __block variable's own keep helper)
// the value is stored as it is.
HLE(__Block_object_assign) {
    gaddr dst = c.g(0);
    u64 v = c.x(1);
    const u32 f = u32(c.x(2)) & 0xFFu;
    if (!(f & 128) && v) {
        if (f == 7) v = block_copy(c, to_g(v, "block"));
        else if (f & 8) v = byref_copy(c, to_g(v, "__block variable"));
    }
    mem::write<u64>(dst, v);
}
HLE(__Block_object_dispose) {}

HLE_DATA("__objc_empty_cache", empty_cache) {
    std::unique_lock lk(g_lock);
    if (!g_empty_cache) g_empty_cache = mem::data_alloc(16, 16);
    return g_empty_cache;
}
HLE_DATA("__NSConcreteStackBlock", stack_block) { return class_object(host_class("__NSStackBlock__")); }
HLE_DATA("__NSConcreteGlobalBlock", global_block) { return class_object(host_class("__NSGlobalBlock__")); }
HLE_DATA("__NSConcreteMallocBlock", malloc_block) { return class_object(host_class("__NSMallocBlock__")); }

}  // namespace lcs::ios::objc
