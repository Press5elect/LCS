// PS5_GTALCS - a JNI environment for the game: Java objects are host-side handles, and the Java
// methods the game calls are host functions registered with jni::define.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/cpu.h"

#include <functional>
#include <string>
#include <vector>

namespace lcs::jni {

using jhandle = u32;  // jobject, jclass, jstring, jarray as the game sees them

struct CallArgs {
    jhandle self = 0;            // the object (0 for static calls)
    std::vector<u64> values;     // one per Java parameter; floats as their 32-bit pattern
    std::string sig;
    u32 i(size_t n) const { return u32(values.at(n)); }
    float f(size_t n) const;
    u64 j(size_t n) const { return values.at(n); }
};
using Method = std::function<u64(Cpu&, const CallArgs&)>;

void init();
gaddr env();  // JNIEnv*
gaddr vm();   // JavaVM*

// Java methods the game calls: "com/rockstargames/hal/ActivityWrapper", "getDeviceLocale".
void define(const std::string& cls, const std::string& name, Method fn);
// Static or instance fields the game reads.
void define_field(const std::string& cls, const std::string& name, u64 value);

jhandle new_string(const std::string& s);
std::string string_of(jhandle h);
jhandle new_object(const std::string& cls);
jhandle new_byte_array(const std::vector<u8>& bytes);
jhandle find_class(const std::string& cls);

// Native methods the game registered with RegisterNatives (rarely used: most are exported).
gaddr native(const std::string& cls, const std::string& name);

}  // namespace lcs::jni
