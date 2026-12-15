// PS5_GTALCS - the ELF loader.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/elf.h"

#include "core/log.h"

#include <algorithm>
#include <cstring>

namespace lcs {

namespace {

// ELF32 structures (little-endian ARM), declared here so the loader needs no system elf.h.
struct Ehdr {
    u8 ident[16];
    u16 type, machine;
    u32 version, entry, phoff, shoff, flags;
    u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Phdr {
    u32 type, offset, vaddr, paddr, filesz, memsz, flags, align;
};
struct Sym {
    u32 name, value, size;
    u8 info, other;
    u16 shndx;
};
struct Rel {
    u32 offset, info;
};

constexpr u32 PT_LOAD = 1, PT_DYNAMIC = 2;
constexpr u16 EM_ARM = 40;
constexpr s32 DT_NULL = 0, DT_NEEDED = 1, DT_PLTRELSZ = 2, DT_HASH = 4, DT_STRTAB = 5, DT_SYMTAB = 6,
              DT_REL = 17, DT_RELSZ = 18, DT_INIT = 12, DT_JMPREL = 23, DT_INIT_ARRAY = 25,
              DT_INIT_ARRAYSZ = 27;
constexpr u32 R_ARM_NONE = 0, R_ARM_ABS32 = 2, R_ARM_GLOB_DAT = 21, R_ARM_JUMP_SLOT = 22,
              R_ARM_RELATIVE = 23;
constexpr u8 STB_WEAK = 2, STT_OBJECT = 1;

std::unordered_map<std::string, gaddr> g_data;
std::vector<ElfModule*> g_modules;
gaddr g_next_base = layout::kImageBase;

// Whether anything defines the symbol (provided data, an HLE function or a loaded module)
bool defined(const std::string& symbol) {
    if (g_data.count(symbol) || hle::has(symbol)) return true;
    for (auto* m : g_modules)
        if (m->find(symbol)) return true;
    return false;
}

}  // namespace

namespace elf {
void provide_data(const std::string& symbol, gaddr addr) { g_data[symbol] = addr; }
std::vector<ElfModule*>& modules() { return g_modules; }
ElfModule* find_module(const std::string& name) {
    for (auto* m : g_modules)
        if (m->name == name) return m;
    return nullptr;
}
gaddr resolve(const std::string& symbol) {
    if (auto it = g_data.find(symbol); it != g_data.end()) return it->second;
    if (hle::has(symbol)) return hle::thunk_for(symbol);  // HLE overrides other modules
    for (auto* m : g_modules)
        if (gaddr a = m->find(symbol)) return a;
    return hle::thunk_for(symbol);
}
}  // namespace elf

bool ElfModule::load(const std::string& mod_name, const std::vector<u8>& file) {
    name = mod_name;
    if (file.size() < sizeof(Ehdr)) return false;
    Ehdr eh;
    std::memcpy(&eh, file.data(), sizeof eh);
    if (std::memcmp(eh.ident, "\x7f" "ELF", 4) != 0 || eh.ident[4] != 1 || eh.machine != EM_ARM) {
        LOGE("elf: %s is not a 32-bit ARM ELF", name.c_str());
        return false;
    }
    if (u64(eh.phoff) + u64(eh.phnum) * sizeof(Phdr) > file.size()) return false;
    std::vector<Phdr> ph(eh.phnum);
    std::memcpy(ph.data(), file.data() + eh.phoff, eh.phnum * sizeof(Phdr));

    u32 lo = 0xFFFFFFFF, hi = 0;
    for (auto& p : ph) {
        if (p.type != PT_LOAD) continue;
        lo = std::min(lo, p.vaddr & ~0xFFFu);
        hi = std::max(hi, (p.vaddr + p.memsz + 0xFFF) & ~0xFFFu);
    }
    if (lo >= hi) return false;
    size = hi - lo;
    base = g_next_base - lo;
    if (u64(g_next_base) + size > layout::kImageBase + layout::kImageSize) {
        LOGE("elf: %s does not fit in the image area", name.c_str());
        return false;
    }
    g_next_base = (g_next_base + size + 0xFFFF) & ~0xFFFFu;

    gaddr dynamic = 0;
    for (auto& p : ph) {
        if (p.type == PT_LOAD) {
            if (u64(p.offset) + p.filesz > file.size()) return false;
            std::memcpy(mem::g2h(base + p.vaddr), file.data() + p.offset, p.filesz);
            std::memset(mem::g2h(base + p.vaddr + p.filesz), 0, p.memsz - p.filesz);
        } else if (p.type == PT_DYNAMIC) {
            dynamic = base + p.vaddr;
        }
    }
    if (!dynamic) {
        LOGE("elf: %s has no dynamic section", name.c_str());
        return false;
    }

    std::vector<u32> needed_off;
    for (gaddr d = dynamic;; d += 8) {
        s32 tag = mem::read<s32>(d);
        u32 val = mem::read<u32>(d + 4);
        if (tag == DT_NULL) break;
        switch (tag) {
        case DT_NEEDED: needed_off.push_back(val); break;
        case DT_HASH: nsyms_ = mem::read<u32>(base + val + 4); break;  // nchain
        case DT_STRTAB: strtab_ = base + val; break;
        case DT_SYMTAB: symtab_ = base + val; break;
        case DT_REL: rel_ = base + val; break;
        case DT_RELSZ: relsz_ = val; break;
        case DT_JMPREL: jmprel_ = base + val; break;
        case DT_PLTRELSZ: pltrelsz_ = val; break;
        case DT_INIT: init_ = base + val; break;
        case DT_INIT_ARRAY: init_array_ = base + val; break;
        case DT_INIT_ARRAYSZ: init_arraysz_ = val; break;
        default: break;
        }
    }
    for (u32 off : needed_off) needed.emplace_back(mem::str(strtab_ + off));

    for (u32 i = 1; i < nsyms_; ++i) {
        Sym s = mem::read<Sym>(symtab_ + i * sizeof(Sym));
        if (s.shndx == 0 || !s.name) continue;
        exports_.emplace(mem::str(strtab_ + s.name), base + s.value);
    }

    g_modules.push_back(this);
    LOGI("elf: %s at 0x%08x-0x%08x, %zu exports, needs %zu libraries", name.c_str(), base + lo,
         base + hi, exports_.size(), needed.size());
    return true;
}

gaddr ElfModule::find(const std::string& symbol) const {
    auto it = exports_.find(symbol);
    return it == exports_.end() ? 0 : it->second;
}

bool ElfModule::relocate() {
    size_t counts[4] = {};
    auto apply = [&](gaddr table, u32 bytes) -> bool {
        for (u32 off = 0; off < bytes; off += sizeof(Rel)) {
            Rel r = mem::read<Rel>(table + off);
            u32 type = r.info & 0xFF, symi = r.info >> 8;
            gaddr where = base + r.offset;
            gaddr S = 0;
            if (symi) {
                Sym s = mem::read<Sym>(symtab_ + symi * sizeof(Sym));
                std::string sname = mem::str(strtab_ + s.name);
                if (s.shndx != 0) {
                    S = base + s.value;  // defined here (preemption by HLE is done with hook())
                } else if ((s.info >> 4) == STB_WEAK && (s.info & 0xF) == STT_OBJECT && !defined(sname)) {
                    // A weak data object nothing defines is 0, as Android's linker leaves it: the
                    // code tests its address. A thunk in its place would be read as data, or
                    // written over. (Weak functions keep their logging stub, which returns 0.)
                    S = 0;
                    LOGI("elf: %s: weak %s is not defined (0)", name.c_str(), sname.c_str());
                } else {
                    S = elf::resolve(sname);
                }
            }
            switch (type) {
            case R_ARM_NONE: break;
            case R_ARM_RELATIVE: mem::write<u32>(where, mem::read<u32>(where) + base); ++counts[0]; break;
            case R_ARM_ABS32: mem::write<u32>(where, mem::read<u32>(where) + S); ++counts[1]; break;
            case R_ARM_GLOB_DAT:
            case R_ARM_JUMP_SLOT: mem::write<u32>(where, S); ++counts[type == R_ARM_GLOB_DAT ? 2 : 3]; break;
            default:
                LOGE("elf: %s: relocation type %u at 0x%x is not supported", name.c_str(), type, r.offset);
                return false;
            }
        }
        return true;
    };
    if (!apply(rel_, relsz_) || !apply(jmprel_, pltrelsz_)) return false;
    LOGI("elf: %s relocated (%zu relative, %zu abs32, %zu glob_dat, %zu jump_slot)", name.c_str(),
         counts[0], counts[1], counts[2], counts[3]);
    return true;
}

void ElfModule::run_constructors() {
    Cpu& cpu = Cpu::current();
    if (init_) cpu.call(init_, {});
    u32 n = init_arraysz_ / 4;
    for (u32 i = 0; i < n; ++i) {
        gaddr f = mem::read<u32>(init_array_ + i * 4);
        if (f && f != 0xFFFFFFFF) cpu.call(f, {});
    }
    LOGI("elf: %s: %u constructors run", name.c_str(), n + (init_ ? 1 : 0));
}

bool ElfModule::hook_at(gaddr func, const char* label, HleFn fn) {
    gaddr target = hle::thunk_for_fn(label, fn);  // an ARM thunk: bit 0 clear
    if (func & 1) {  // Thumb: [nop] ldr.w pc, [pc, #0]; .word target
        gaddr a = func & ~1u;
        if (a & 2) {
            mem::write<u16>(a, 0xBF00);
            a += 2;
        }
        mem::write<u16>(a, 0xF8DF);
        mem::write<u16>(a + 2, 0xF000);
        mem::write<u32>(a + 4, target);
    } else {  // ARM: ldr pc, [pc, #-4]; .word target
        mem::write<u32>(func, 0xE51FF004);
        mem::write<u32>(func + 4, target);
    }
    return true;
}

bool ElfModule::hook(const std::string& symbol, HleFn fn) {
    gaddr f = find(symbol);
    if (!f) {
        LOGW("elf: cannot hook %s: not exported by %s", symbol.c_str(), name.c_str());
        return false;
    }
    return hook_at(f, symbol.c_str(), fn);
}

}  // namespace lcs
