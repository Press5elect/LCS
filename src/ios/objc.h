// PS5_GTALCS - the iOS build's Objective-C runtime. The game's own classes (GameViewController,
// the ios* wrappers, AppDelegateBase) are read from its binary and run as guest code; the system's
// classes it uses (NSObject, NSString, UIApplication, GLKViewController, EAGLContext...) are host
// classes whose methods are C++ functions. Objects live in guest memory, isa at offset 0.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "ios/cpu64.h"
#include "ios/macho.h"

#include <string>
#include <vector>

namespace lcs::ios::objc {

using id = gaddr;
using SEL = gaddr;

struct Class;

// Selectors: unique guest C strings.
SEL sel(const char* name);
const char* sel_name(SEL s);

// Classes. A host class is made on first mention (so an unknown system class still answers every
// message with nil, as messages to nil do); `define` adds methods to it.
Class* get_class(const char* name);         // host or guest class, or nullptr
Class* host_class(const char* name, const char* super = "NSObject", u32 instance_size = 16);
gaddr class_object(Class* c);                // the class's guest address
gaddr metaclass_object(Class* c);
Class* class_at(gaddr cls_obj);              // nullptr if cls_obj is not a class object
Class* class_of(id obj);                     // the class of an instance (or a class's metaclass)
const std::string& class_name(Class* c);
Class* superclass(Class* c);
bool is_subclass(Class* c, Class* of);
bool is_kind_of(id obj, const char* class_name);
u32 instance_size(Class* c);

void method(Class* c, const char* sel, HleFn fn);        // an instance method
void class_method(Class* c, const char* sel, HleFn fn);  // a class method

// The game's classes, from its binary's __objc_classlist; its selector references uniqued.
void load_image(const macho::Image& img);

// Objects.
id alloc(Class* c);                 // zeroed instance with isa set (never freed: see objc.cpp)
id alloc_named(const char* cls);
// Sends a message from host code. Integer arguments; the result is x0 (d0 in *fret if given).
u64 send(id self, const char* sel, std::initializer_list<u64> args = {}, std::initializer_list<double> fargs = {},
         double* fret = nullptr);
bool responds(id obj, SEL s);

// Per-object host state, for host classes (an NSMutableArray's elements, a view's frame...).
struct HostState {
    virtual ~HostState() = default;
};
HostState* state(id obj);
void set_state(id obj, HostState* s);  // takes ownership
template <class T> T* state_as(id obj) { return dynamic_cast<T*>(state(obj)); }
template <class T> T& ensure_state(id obj) {
    if (T* t = state_as<T>(obj)) return *t;
    T* t = new T();
    set_state(obj, t);
    return *t;
}

// Blocks: a heap copy of a stack block (Block_copy); other blocks as they are.
gaddr block_copy(Cpu64& c, gaddr block);
// Blocks: invoke a block (^void(args)) from host code.
u64 call_block(id block, std::initializer_list<u64> args = {});

}  // namespace lcs::ios::objc
