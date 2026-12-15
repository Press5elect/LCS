// PS5_GTALCS - the JNI environment.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "hle/jni.h"

#include "hle/hle.h"

#include <deque>
#include <mutex>
#include <set>
#include <unordered_map>

namespace lcs::jni {

using hle::A;
using hle::ArgCursor;
using hle::S;

float CallArgs::f(size_t n) const { return hle::as_float(u32(values.at(n))); }

namespace {

// ---- objects ----------------------------------------------------------------------------------------
struct Obj {
    enum Kind { Free, Class, String, Array, Object } kind = Free;
    std::string cls;   // class name (for a Class: the class itself)
    std::string str;   // String: UTF-8
    gaddr data = 0;    // Array: guest buffer
    u32 len = 0;       // Array: elements
    u32 elem = 1;      // Array: element size
    std::vector<jhandle> objs;  // object arrays
    u32 refs = 1;      // references the game holds (local and global); freed at 0
};
constexpr u32 kHandleBase = 0x60000000;
std::recursive_mutex g_lock;
std::deque<Obj> g_objs(1);  // a deque: Obj pointers stay valid as it grows
std::vector<u32> g_free;
std::unordered_map<std::string, jhandle> g_classes;

jhandle add(Obj o) {
    std::lock_guard lk(g_lock);
    u32 idx;
    if (!g_free.empty()) {
        idx = g_free.back();
        g_free.pop_back();
        g_objs[idx] = std::move(o);
    } else {
        idx = u32(g_objs.size());
        g_objs.push_back(std::move(o));
    }
    return kHandleBase + idx * 4;
}

Obj* get(jhandle h) {
    if (h < kHandleBase) return nullptr;
    u32 idx = (h - kHandleBase) / 4;
    std::lock_guard lk(g_lock);
    if (idx >= g_objs.size() || g_objs[idx].kind == Obj::Free) return nullptr;
    return &g_objs[idx];
}

// Another reference to the same object (NewGlobalRef, NewLocalRef, an array element handed out):
// the handle is the same, so IsSameObject holds, and the object lives until every one is deleted.
jhandle add_ref(jhandle h) {
    std::lock_guard lk(g_lock);
    Obj* o = get(h);
    if (!o) return 0;
    if (o->kind != Obj::Class) ++o->refs;  // classes live forever
    return h;
}

void release(jhandle h) {
    std::lock_guard lk(g_lock);
    Obj* o = get(h);
    if (!o || o->kind == Obj::Class) return;  // classes live forever
    if (o->refs > 1) {
        --o->refs;
        return;
    }
    if (o->kind == Obj::Array && o->data) mem::heap_free(o->data);
    const std::vector<jhandle> elems = std::move(o->objs);
    *o = Obj{};
    g_free.push_back((h - kHandleBase) / 4);
    for (jhandle e : elems)  // an object array holds a reference to each of its elements
        if (e) release(e);
}

// ---- methods and fields -------------------------------------------------------------------------
struct MethodId {
    std::string cls, name, sig;
};
std::vector<MethodId> g_methods(1);
std::unordered_map<std::string, Method> g_impl;     // "cls.name" -> host function
std::unordered_map<std::string, u64> g_fields;      // "cls.name" -> value
std::unordered_map<std::string, gaddr> g_natives;   // "cls.name" -> guest function
std::set<std::string> g_warned;
constexpr u32 kMethodBase = 0x68000000, kFieldBase = 0x6C000000;
std::vector<std::string> g_field_ids(1);

std::string class_name(jhandle h) {
    Obj* o = get(h);
    return o ? o->cls : "?";
}

jhandle method_id(const std::string& cls, const std::string& name, const std::string& sig) {
    std::lock_guard lk(g_lock);
    for (u32 i = 1; i < g_methods.size(); ++i)
        if (g_methods[i].cls == cls && g_methods[i].name == name && g_methods[i].sig == sig) return kMethodBase + i * 4;
    g_methods.push_back({cls, name, sig});
    return kMethodBase + u32(g_methods.size() - 1) * 4;
}

// The parameter types of a method signature, one letter each ('L' for any object or array).
std::string param_types(const std::string& sig) {
    std::string out;
    size_t i = sig.find('(') + 1;
    while (i < sig.size() && sig[i] != ')') {
        char t = sig[i];
        if (t == '[') {
            while (sig[i] == '[') ++i;
            if (sig[i] == 'L') i = sig.find(';', i);
            out += 'L';
        } else if (t == 'L') {
            i = sig.find(';', i);
            out += 'L';
        } else {
            out += t;
        }
        ++i;
    }
    return out;
}

enum class Style { Var, VaList, Array };

u64 invoke(Cpu& c, jhandle self, u32 mid, Style style, int fixed) {
    MethodId m;
    {
        std::lock_guard lk(g_lock);
        u32 idx = (mid - kMethodBase) / 4;
        if (mid < kMethodBase || idx >= g_methods.size()) {
            LOGE("jni: bad method id 0x%08x", mid);
            return 0;
        }
        m = g_methods[idx];
    }
    CallArgs args;
    args.self = self;
    args.sig = m.sig;
    std::string types = param_types(m.sig);
    if (style == Style::Array) {
        gaddr jv = A(c, fixed);
        for (size_t k = 0; k < types.size(); ++k) {
            char t = types[k];
            args.values.push_back((t == 'J' || t == 'D') ? mem::read<u64>(jv + u32(k) * 8) : mem::read<u32>(jv + u32(k) * 8));
        }
    } else {
        ArgCursor cur = style == Style::Var ? ArgCursor(c, fixed) : ArgCursor(A(c, fixed));
        for (char t : types) {
            if (t == 'J') args.values.push_back(cur.u64v());
            else if (t == 'D') args.values.push_back(cur.u64v());
            else if (t == 'F') args.values.push_back(hle::bits(float(cur.f64())));  // promoted to double
            else args.values.push_back(cur.u32v());
        }
    }
    std::string key = m.cls + "." + m.name;
    Method fn;
    {
        std::lock_guard lk(g_lock);
        auto it = g_impl.find(key);
        if (it != g_impl.end()) fn = it->second;
        else if (g_warned.insert(key + m.sig).second)
            LOGW("jni: %s%s is not implemented (returns 0)", key.c_str(), m.sig.c_str());
    }
    LOGT("jni: %s%s", key.c_str(), m.sig.c_str());
    return fn ? fn(c, args) : 0;
}

// ---- the JNIEnv function table -------------------------------------------------------------------
gaddr g_env = 0, g_vm = 0;

#define J(name) static void jni_##name(Cpu& c)
// Every Call*Method returns its value in r0 (and r1 for 64-bit types), so one handler per call
// style serves every return type.
J(CallMethod) { c.ret64(invoke(c, A(c, 1), A(c, 2), Style::Var, 3)); }
J(CallMethodV) { c.ret64(invoke(c, A(c, 1), A(c, 2), Style::VaList, 3)); }
J(CallMethodA) { c.ret64(invoke(c, A(c, 1), A(c, 2), Style::Array, 3)); }
J(CallNonvirtualMethod) { c.ret64(invoke(c, A(c, 1), A(c, 3), Style::Var, 4)); }
J(CallNonvirtualMethodV) { c.ret64(invoke(c, A(c, 1), A(c, 3), Style::VaList, 4)); }
J(CallNonvirtualMethodA) { c.ret64(invoke(c, A(c, 1), A(c, 3), Style::Array, 4)); }
J(CallStaticMethod) { c.ret64(invoke(c, 0, A(c, 2), Style::Var, 3)); }
J(CallStaticMethodV) { c.ret64(invoke(c, 0, A(c, 2), Style::VaList, 3)); }
J(CallStaticMethodA) { c.ret64(invoke(c, 0, A(c, 2), Style::Array, 3)); }

J(GetVersion) { c.ret(0x00010006); }
J(FindClass) { c.ret(find_class(S(c, 1))); }
J(GetSuperclass) { c.ret(find_class("java/lang/Object")); }
J(IsAssignableFrom) { c.ret(1); }
J(Throw) { c.ret(0); }
J(ThrowNew) {
    LOGW("jni: the game threw %s: %s", class_name(A(c, 1)).c_str(), S(c, 2));
    c.ret(0);
}
J(ExceptionOccurred) { c.ret(0); }
J(Nothing) {}
J(FatalError) {
    LOGE("jni: FatalError: %s", S(c, 1));
    c.dump("JNI FatalError");
    log::close();
    std::_Exit(134);
}
J(Zero) { c.ret(0); }
J(PopLocalFrame) { c.ret(A(c, 1)); }
J(NewGlobalRef) { c.ret(add_ref(A(c, 1))); }
J(DeleteRef) { release(A(c, 1)); }
J(IsSameObject) { c.ret(A(c, 1) == A(c, 2) ? 1 : 0); }
J(NewLocalRef) { c.ret(add_ref(A(c, 1))); }
J(AllocObject) { c.ret(new_object(class_name(A(c, 1)))); }
J(NewObject) {
    jhandle o = new_object(class_name(A(c, 1)));
    invoke(c, o, A(c, 2), Style::Var, 3);
    c.ret(o);
}
J(NewObjectV) {
    jhandle o = new_object(class_name(A(c, 1)));
    invoke(c, o, A(c, 2), Style::VaList, 3);
    c.ret(o);
}
J(NewObjectA) {
    jhandle o = new_object(class_name(A(c, 1)));
    invoke(c, o, A(c, 2), Style::Array, 3);
    c.ret(o);
}
J(GetObjectClass) {
    Obj* o = get(A(c, 1));
    c.ret(find_class(o ? (o->kind == Obj::String ? "java/lang/String" : o->cls) : "java/lang/Object"));
}
J(IsInstanceOf) { c.ret(1); }
J(GetMethodID) { c.ret(method_id(class_name(A(c, 1)), S(c, 2), S(c, 3))); }

J(GetFieldID) {
    std::lock_guard lk(g_lock);
    g_field_ids.push_back(class_name(A(c, 1)) + "." + S(c, 2));
    c.ret(kFieldBase + u32(g_field_ids.size() - 1) * 4);
}
J(GetField) {
    std::lock_guard lk(g_lock);
    u32 idx = (A(c, 2) - kFieldBase) / 4;
    std::string key = idx < g_field_ids.size() ? g_field_ids[idx] : "?";
    auto it = g_fields.find(key);
    if (it == g_fields.end()) {
        if (g_warned.insert("field " + key).second) LOGW("jni: field %s is not defined (reads 0)", key.c_str());
        return c.ret64(0);
    }
    c.ret64(it->second);
}
J(SetField) {}  // the game writing into Java objects: nothing reads them back

J(NewStringUTF) { c.ret(A(c, 1) ? new_string(S(c, 1)) : 0); }
J(NewString) {
    std::string s;
    for (u32 i = 0; i < A(c, 2); ++i) {
        u16 ch = mem::read<u16>(A(c, 1) + i * 2);
        if (ch < 0x80) s += char(ch);
        else if (ch < 0x800) s += char(0xC0 | (ch >> 6)), s += char(0x80 | (ch & 0x3F));
        else s += char(0xE0 | (ch >> 12)), s += char(0x80 | ((ch >> 6) & 0x3F)), s += char(0x80 | (ch & 0x3F));
    }
    c.ret(new_string(s));
}
J(GetStringLength) {
    Obj* o = get(A(c, 1));
    c.ret(o ? u32(o->str.size()) : 0);  // ASCII is all the Java side hands over
}
J(GetStringChars) {
    Obj* o = get(A(c, 1));
    std::string s = o ? o->str : "";
    gaddr g = mem::heap_alloc(u32(s.size() + 1) * 2);
    for (size_t i = 0; i <= s.size(); ++i) mem::write<u16>(g + u32(i) * 2, u8(s.c_str()[i]));
    if (A(c, 2)) mem::write<u8>(A(c, 2), 1);
    c.ret(g);
}
J(ReleaseChars) { mem::heap_free(A(c, 2)); }
J(GetStringUTFLength) {
    Obj* o = get(A(c, 1));
    c.ret(o ? u32(o->str.size()) : 0);
}
J(GetStringUTFChars) {
    Obj* o = get(A(c, 1));
    std::string s = o ? o->str : "";
    gaddr g = mem::heap_alloc(u32(s.size() + 1));
    std::memcpy(mem::g2h(g), s.c_str(), s.size() + 1);
    if (A(c, 2)) mem::write<u8>(A(c, 2), 1);
    c.ret(g);
}
// A region past the string's end is refused (Java throws StringIndexOutOfBoundsException): nothing
// is written.
bool region_ok(const Obj* o, u32 start, u32 len) {
    if (o && u64(start) + len <= o->str.size()) return true;
    LOGW("jni: string region %u+%u outside a string of %zu", start, len, o ? o->str.size() : size_t(0));
    return false;
}
J(GetStringRegion) {
    Obj* o = get(A(c, 1));
    if (!region_ok(o, A(c, 2), A(c, 3))) return;
    for (u32 i = 0; i < A(c, 3); ++i) mem::write<u16>(A(c, 4) + i * 2, u8(o->str[A(c, 2) + i]));
}
J(GetStringUTFRegion) {
    Obj* o = get(A(c, 1));
    if (region_ok(o, A(c, 2), A(c, 3))) std::memcpy(mem::g2h(A(c, 4)), o->str.data() + A(c, 2), A(c, 3));
}
J(GetArrayLength) {
    Obj* o = get(A(c, 1));
    c.ret(o ? (o->objs.empty() ? o->len : u32(o->objs.size())) : 0);
}
J(NewObjectArray) {
    Obj o;
    o.kind = Obj::Array;
    o.cls = class_name(A(c, 2));
    std::lock_guard lk(g_lock);
    const jhandle init = A(c, 3) ? add_ref(A(c, 3)) : 0;  // the array's own reference to each element
    if (init)
        for (u32 i = 1; i < A(c, 1); ++i) add_ref(init);
    if (init && !A(c, 1)) release(init);
    o.objs.assign(A(c, 1), init);
    o.len = A(c, 1);
    c.ret(add(o));
}
J(GetObjectArrayElement) {  // a new local reference to the element, as JNI hands out
    jhandle e = 0;
    {
        std::lock_guard lk(g_lock);
        Obj* o = get(A(c, 1));
        if (o && A(c, 2) < o->objs.size()) e = o->objs[A(c, 2)];
    }
    c.ret(e ? add_ref(e) : 0);
}
J(SetObjectArrayElement) {  // the array keeps its own reference: the game's DeleteLocalRef does not free it
    std::lock_guard lk(g_lock);
    Obj* o = get(A(c, 1));
    if (!o || A(c, 2) >= o->objs.size()) return;
    const jhandle e = A(c, 3) ? add_ref(A(c, 3)) : 0;
    o = get(A(c, 1));  // (add_ref does not grow the table, but stay safe)
    const jhandle old = o->objs[A(c, 2)];
    o->objs[A(c, 2)] = e;
    if (old) release(old);
}
template <u32 Size> void new_array(Cpu& c) {
    Obj o;
    o.kind = Obj::Array;
    o.len = A(c, 1);
    o.elem = Size;
    o.data = mem::heap_calloc(o.len ? o.len : 1, Size);
    c.ret(add(o));
}
J(GetArrayElements) {  // the guest buffer itself: no copy, so Release has nothing to write back
    Obj* o = get(A(c, 1));
    if (A(c, 2)) mem::write<u8>(A(c, 2), 0);
    c.ret(o ? o->data : 0);
}
J(GetArrayRegion) {
    Obj* o = get(A(c, 1));
    if (o) std::memcpy(mem::g2h(A(c, 4)), mem::g2h(o->data + A(c, 2) * o->elem), A(c, 3) * o->elem);
}
J(SetArrayRegion) {
    Obj* o = get(A(c, 1));
    if (o) std::memcpy(mem::g2h(o->data + A(c, 2) * o->elem), mem::g2h(A(c, 4)), A(c, 3) * o->elem);
}
J(RegisterNatives) {
    std::string cls = class_name(A(c, 1));
    gaddr m = A(c, 2);
    for (u32 i = 0; i < A(c, 3); ++i) {
        std::string name = mem::str(mem::read<u32>(m + i * 12));
        gaddr fn = mem::read<u32>(m + i * 12 + 8);
        std::lock_guard lk(g_lock);
        g_natives[cls + "." + name] = fn;
        LOGI("jni: native %s.%s%s at 0x%08x", cls.c_str(), name.c_str(), mem::str(mem::read<u32>(m + i * 12 + 4)), fn);
    }
    c.ret(0);
}
J(GetJavaVM) {
    mem::write<u32>(A(c, 1), g_vm);
    c.ret(0);
}
J(GetPrimitiveArrayCritical) {
    Obj* o = get(A(c, 1));
    if (A(c, 2)) mem::write<u8>(A(c, 2), 0);
    c.ret(o ? o->data : 0);
}
J(GetObjectRefType) { c.ret(1); }  // JNILocalRefType

// JavaVM
J(VmGetEnv) {
    mem::write<u32>(A(c, 1), g_env);
    c.ret(0);
}
J(VmAttach) {
    if (A(c, 1)) mem::write<u32>(A(c, 1), g_env);
    c.ret(0);
}

struct Slot {
    u32 index;
    const char* name;
    HleFn fn;
};

}  // namespace

void init() {
    // The table: 235 entries in jni.h order. Entries left out stay unimplemented thunks that
    // report their name when the game calls them.
    static const char* const kNames[] = {
        "reserved0", "reserved1", "reserved2", "reserved3", "GetVersion", "DefineClass", "FindClass",
        "FromReflectedMethod", "FromReflectedField", "ToReflectedMethod", "GetSuperclass", "IsAssignableFrom",
        "ToReflectedField", "Throw", "ThrowNew", "ExceptionOccurred", "ExceptionDescribe", "ExceptionClear",
        "FatalError", "PushLocalFrame", "PopLocalFrame", "NewGlobalRef", "DeleteGlobalRef", "DeleteLocalRef",
        "IsSameObject", "NewLocalRef", "EnsureLocalCapacity", "AllocObject", "NewObject", "NewObjectV",
        "NewObjectA", "GetObjectClass", "IsInstanceOf", "GetMethodID"};
    constexpr u32 kTableSize = 235;
    std::vector<Slot> slots = {
        {4, "GetVersion", jni_GetVersion}, {6, "FindClass", jni_FindClass}, {10, "GetSuperclass", jni_GetSuperclass},
        {11, "IsAssignableFrom", jni_IsAssignableFrom}, {13, "Throw", jni_Throw}, {14, "ThrowNew", jni_ThrowNew},
        {15, "ExceptionOccurred", jni_ExceptionOccurred}, {16, "ExceptionDescribe", jni_Nothing},
        {17, "ExceptionClear", jni_Nothing}, {18, "FatalError", jni_FatalError}, {19, "PushLocalFrame", jni_Zero},
        {20, "PopLocalFrame", jni_PopLocalFrame}, {21, "NewGlobalRef", jni_NewGlobalRef},
        {22, "DeleteGlobalRef", jni_DeleteRef}, {23, "DeleteLocalRef", jni_DeleteRef},
        {24, "IsSameObject", jni_IsSameObject}, {25, "NewLocalRef", jni_NewLocalRef},
        {26, "EnsureLocalCapacity", jni_Zero}, {27, "AllocObject", jni_AllocObject}, {28, "NewObject", jni_NewObject},
        {29, "NewObjectV", jni_NewObjectV}, {30, "NewObjectA", jni_NewObjectA},
        {31, "GetObjectClass", jni_GetObjectClass}, {32, "IsInstanceOf", jni_IsInstanceOf},
        {33, "GetMethodID", jni_GetMethodID}, {94, "GetFieldID", jni_GetFieldID},
        {113, "GetStaticMethodID", jni_GetMethodID}, {144, "GetStaticFieldID", jni_GetFieldID},
        {163, "NewString", jni_NewString}, {164, "GetStringLength", jni_GetStringLength},
        {165, "GetStringChars", jni_GetStringChars}, {166, "ReleaseStringChars", jni_ReleaseChars},
        {167, "NewStringUTF", jni_NewStringUTF}, {168, "GetStringUTFLength", jni_GetStringUTFLength},
        {169, "GetStringUTFChars", jni_GetStringUTFChars}, {170, "ReleaseStringUTFChars", jni_ReleaseChars},
        {171, "GetArrayLength", jni_GetArrayLength}, {172, "NewObjectArray", jni_NewObjectArray},
        {173, "GetObjectArrayElement", jni_GetObjectArrayElement},
        {174, "SetObjectArrayElement", jni_SetObjectArrayElement},
        {175, "NewBooleanArray", new_array<1>}, {176, "NewByteArray", new_array<1>}, {177, "NewCharArray", new_array<2>},
        {178, "NewShortArray", new_array<2>}, {179, "NewIntArray", new_array<4>}, {180, "NewLongArray", new_array<8>},
        {181, "NewFloatArray", new_array<4>}, {182, "NewDoubleArray", new_array<8>},
        {215, "RegisterNatives", jni_RegisterNatives}, {216, "UnregisterNatives", jni_Zero},
        {217, "MonitorEnter", jni_Zero}, {218, "MonitorExit", jni_Zero}, {219, "GetJavaVM", jni_GetJavaVM},
        {220, "GetStringRegion", jni_GetStringRegion}, {221, "GetStringUTFRegion", jni_GetStringUTFRegion},
        {222, "GetPrimitiveArrayCritical", jni_GetPrimitiveArrayCritical},
        {223, "ReleasePrimitiveArrayCritical", jni_Nothing}, {226, "NewWeakGlobalRef", jni_NewGlobalRef},
        {227, "DeleteWeakGlobalRef", jni_DeleteRef}, {228, "ExceptionCheck", jni_Zero},
        {232, "GetObjectRefType", jni_GetObjectRefType},
    };
    // Call<Type>Method{,V,A} for the nine return types, instance, nonvirtual and static.
    for (u32 t = 0; t < 10; ++t) {
        slots.push_back({34 + t * 3, "CallMethod", jni_CallMethod});
        slots.push_back({35 + t * 3, "CallMethodV", jni_CallMethodV});
        slots.push_back({36 + t * 3, "CallMethodA", jni_CallMethodA});
        slots.push_back({64 + t * 3, "CallNonvirtualMethod", jni_CallNonvirtualMethod});
        slots.push_back({65 + t * 3, "CallNonvirtualMethodV", jni_CallNonvirtualMethodV});
        slots.push_back({66 + t * 3, "CallNonvirtualMethodA", jni_CallNonvirtualMethodA});
        slots.push_back({114 + t * 3, "CallStaticMethod", jni_CallStaticMethod});
        slots.push_back({115 + t * 3, "CallStaticMethodV", jni_CallStaticMethodV});
        slots.push_back({116 + t * 3, "CallStaticMethodA", jni_CallStaticMethodA});
    }
    for (u32 t = 0; t < 9; ++t) {  // Get/Set<Type>Field, instance and static
        slots.push_back({95 + t, "GetField", jni_GetField});
        slots.push_back({104 + t, "SetField", jni_SetField});
        slots.push_back({145 + t, "GetStaticField", jni_GetField});
        slots.push_back({154 + t, "SetStaticField", jni_SetField});
    }
    for (u32 t = 0; t < 8; ++t) {  // primitive array access
        slots.push_back({183 + t, "GetArrayElements", jni_GetArrayElements});
        slots.push_back({191 + t, "ReleaseArrayElements", jni_Nothing});
        slots.push_back({199 + t, "GetArrayRegion", jni_GetArrayRegion});
        slots.push_back({207 + t, "SetArrayRegion", jni_SetArrayRegion});
    }

    gaddr table = mem::data_alloc(kTableSize * 4);
    std::vector<bool> filled(kTableSize);
    for (auto& s : slots) {
        mem::write<u32>(table + s.index * 4, hle::thunk_for_fn((std::string("JNI ") + s.name).c_str(), s.fn));
        filled[s.index] = true;
    }
    for (u32 i = 4; i < kTableSize; ++i) {
        if (filled[i]) continue;
        std::string n = i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "entry " + std::to_string(i);
        mem::write<u32>(table + i * 4, hle::thunk_for_fn(("JNI " + n).c_str(), nullptr));
    }
    g_env = mem::data_alloc(4);
    mem::write<u32>(g_env, table);

    gaddr vmt = mem::data_alloc(8 * 4);
    mem::write<u32>(vmt + 3 * 4, hle::thunk_for_fn("JavaVM DestroyJavaVM", jni_Zero));
    mem::write<u32>(vmt + 4 * 4, hle::thunk_for_fn("JavaVM AttachCurrentThread", jni_VmAttach));
    mem::write<u32>(vmt + 5 * 4, hle::thunk_for_fn("JavaVM DetachCurrentThread", jni_Zero));
    mem::write<u32>(vmt + 6 * 4, hle::thunk_for_fn("JavaVM GetEnv", jni_VmGetEnv));
    mem::write<u32>(vmt + 7 * 4, hle::thunk_for_fn("JavaVM AttachCurrentThreadAsDaemon", jni_VmAttach));
    g_vm = mem::data_alloc(4);
    mem::write<u32>(g_vm, vmt);
}

gaddr env() { return g_env; }
gaddr vm() { return g_vm; }

void define(const std::string& cls, const std::string& name, Method fn) {
    std::lock_guard lk(g_lock);
    g_impl[cls + "." + name] = std::move(fn);
}

void define_field(const std::string& cls, const std::string& name, u64 value) {
    std::lock_guard lk(g_lock);
    g_fields[cls + "." + name] = value;
}

jhandle new_string(const std::string& s) {
    Obj o;
    o.kind = Obj::String;
    o.cls = "java/lang/String";
    o.str = s;
    return add(o);
}

std::string string_of(jhandle h) {
    std::lock_guard lk(g_lock);
    Obj* o = get(h);
    return o ? o->str : std::string();
}

jhandle new_object(const std::string& cls) {
    Obj o;
    o.kind = Obj::Object;
    o.cls = cls;
    return add(o);
}

jhandle new_byte_array(const std::vector<u8>& bytes) {
    Obj o;
    o.kind = Obj::Array;
    o.len = u32(bytes.size());
    o.data = mem::heap_alloc(o.len ? o.len : 1);
    if (o.len) std::memcpy(mem::g2h(o.data), bytes.data(), o.len);
    return add(o);
}

jhandle find_class(const std::string& cls) {
    std::lock_guard lk(g_lock);
    if (auto it = g_classes.find(cls); it != g_classes.end()) return it->second;
    Obj o;
    o.kind = Obj::Class;
    o.cls = cls;
    jhandle h = add(o);
    g_classes[cls] = h;
    return h;
}

gaddr native(const std::string& cls, const std::string& name) {
    std::lock_guard lk(g_lock);
    auto it = g_natives.find(cls + "." + name);
    return it == g_natives.end() ? 0 : it->second;
}

}  // namespace lcs::jni
