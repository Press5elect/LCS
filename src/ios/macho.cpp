// PS5_GTALCS - the iOS build's Mach-O loader.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "ios/macho.h"

#include "core/log.h"

#include <algorithm>
#include <cstring>

namespace lcs::ios::macho {

namespace {

constexpr u32 kMagic64 = 0xFEEDFACF;
constexpr u32 kFatMagic = 0xCAFEBABE;  // big-endian on disk
constexpr u32 kCpuArm64 = 0x0100000C;
constexpr u32 LC_SEGMENT_64 = 0x19, LC_DYLD_INFO = 0x22, LC_DYLD_INFO_ONLY = 0x80000022,
              LC_LOAD_DYLIB = 0xC, LC_LOAD_WEAK_DYLIB = 0x80000018, LC_REEXPORT_DYLIB = 0x8000001F,
              LC_LAZY_LOAD_DYLIB = 0x20, LC_LOAD_UPWARD_DYLIB = 0x80000023, LC_MAIN = 0x80000028,
              LC_DYLD_CHAINED_FIXUPS = 0x80000034;

u32 be32(const u8* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }

// The arm64 slice of a (possibly universal) file: offset and size.
bool thin(const std::vector<u8>& f, size_t& off, size_t& size) {
    if (f.size() < 32) return false;
    if (be32(f.data()) == kFatMagic) {
        u32 n = be32(f.data() + 4);
        for (u32 i = 0; i < n && 8 + i * 20 + 20 <= f.size(); ++i) {
            const u8* a = f.data() + 8 + i * 20;
            if (be32(a) == kCpuArm64) {
                off = be32(a + 8);
                size = be32(a + 12);
                return off + size <= f.size();
            }
        }
        return false;
    }
    off = 0;
    size = f.size();
    return true;
}

template <class T> T rd(const u8* p) { T v; std::memcpy(&v, p, sizeof v); return v; }

struct Reader {
    const u8* p;
    const u8* end;
    u64 uleb() {
        u64 v = 0;
        int sh = 0;
        while (p < end) {
            u8 b = *p++;
            v |= u64(b & 0x7F) << sh;
            sh += 7;
            if (!(b & 0x80)) break;
        }
        return v;
    }
    s64 sleb() {
        s64 v = 0;
        int sh = 0;
        u8 b = 0;
        while (p < end) {
            b = *p++;
            v |= s64(b & 0x7F) << sh;
            sh += 7;
            if (!(b & 0x80)) break;
        }
        if (sh < 64 && (b & 0x40)) v |= -(s64(1) << sh);
        return v;
    }
    std::string cstr() {
        const u8* s = p;
        while (p < end && *p) ++p;
        std::string out(reinterpret_cast<const char*>(s), size_t(p - s));
        if (p < end) ++p;
        return out;
    }
    bool more() const { return p < end; }
};

struct Seg {
    std::string name;
    u64 vmaddr, vmsize, fileoff, filesize;
};

struct Parsed {
    const u8* base = nullptr;  // the thin file
    size_t size = 0;
    std::vector<Seg> segs;
    std::vector<Section> sects;  // addr unslid here
    std::vector<std::string> dylibs;
    u32 rebase_off = 0, rebase_size = 0, bind_off = 0, bind_size = 0, weak_off = 0, weak_size = 0,
        lazy_off = 0, lazy_size = 0, export_off = 0, export_size = 0;
    u64 entryoff = 0;
    bool has_main = false, chained = false;
};

bool parse(const std::vector<u8>& file, Parsed& P, const std::string& name) {
    size_t off, size;
    if (!thin(file, off, size)) {
        LOGE("macho: %s: no arm64 code in the file", name.c_str());
        return false;
    }
    const u8* b = file.data() + off;
    P.base = b;
    P.size = size;
    if (rd<u32>(b) != kMagic64 || rd<u32>(b + 4) != kCpuArm64) {
        LOGE("macho: %s is not an arm64 Mach-O file", name.c_str());
        return false;
    }
    u32 ncmds = rd<u32>(b + 16);
    const u8* c = b + 32;
    for (u32 i = 0; i < ncmds; ++i) {
        u32 cmd = rd<u32>(c), csz = rd<u32>(c + 4);
        if (c + csz > b + size || csz < 8) {
            LOGE("macho: %s: a broken load command", name.c_str());
            return false;
        }
        switch (cmd) {
        case LC_SEGMENT_64: {
            Seg s{std::string(reinterpret_cast<const char*>(c + 8), strnlen(reinterpret_cast<const char*>(c + 8), 16)),
                  rd<u64>(c + 24), rd<u64>(c + 32), rd<u64>(c + 40), rd<u64>(c + 48)};
            P.segs.push_back(s);
            u32 nsect = rd<u32>(c + 64);
            for (u32 k = 0; k < nsect; ++k) {
                const u8* q = c + 72 + k * 80;
                Section sec;
                sec.sect.assign(reinterpret_cast<const char*>(q), strnlen(reinterpret_cast<const char*>(q), 16));
                sec.seg.assign(reinterpret_cast<const char*>(q + 16), strnlen(reinterpret_cast<const char*>(q + 16), 16));
                sec.size = rd<u64>(q + 40);  // addr: slid in load() (section_vmaddrs)
                P.sects.push_back(sec);
            }
            break;
        }
        case LC_DYLD_INFO:
        case LC_DYLD_INFO_ONLY:
            P.rebase_off = rd<u32>(c + 8); P.rebase_size = rd<u32>(c + 12);
            P.bind_off = rd<u32>(c + 16); P.bind_size = rd<u32>(c + 20);
            P.weak_off = rd<u32>(c + 24); P.weak_size = rd<u32>(c + 28);
            P.lazy_off = rd<u32>(c + 32); P.lazy_size = rd<u32>(c + 36);
            P.export_off = rd<u32>(c + 40); P.export_size = rd<u32>(c + 44);
            break;
        case LC_LOAD_DYLIB:
        case LC_LOAD_WEAK_DYLIB:
        case LC_REEXPORT_DYLIB:
        case LC_LAZY_LOAD_DYLIB:
        case LC_LOAD_UPWARD_DYLIB: {
            u32 so = rd<u32>(c + 8);
            P.dylibs.emplace_back(reinterpret_cast<const char*>(c + so), strnlen(reinterpret_cast<const char*>(c + so), csz - so));
            break;
        }
        case LC_MAIN:
            P.entryoff = rd<u64>(c + 8);
            P.has_main = true;
            break;
        case LC_DYLD_CHAINED_FIXUPS:
            P.chained = true;
            break;
        default:
            break;
        }
        c += csz;
    }
    if (P.chained) {
        LOGE("macho: %s uses chained fixups, which this loader does not read yet", name.c_str());
        return false;
    }
    return true;
}

// The section unslid addresses, read again (parse() keeps Section small).
std::vector<u64> section_vmaddrs(const Parsed& P) {
    std::vector<u64> out;
    u32 ncmds = rd<u32>(P.base + 16);
    const u8* c = P.base + 32;
    for (u32 i = 0; i < ncmds; ++i) {
        u32 cmd = rd<u32>(c), csz = rd<u32>(c + 4);
        if (cmd == LC_SEGMENT_64) {
            u32 nsect = rd<u32>(c + 64);
            for (u32 k = 0; k < nsect; ++k) out.push_back(rd<u64>(c + 72 + k * 80 + 32));
        }
        c += csz;
    }
    return out;
}

u64 low_vmaddr(const Parsed& P) {
    u64 lo = ~u64(0);
    for (auto& s : P.segs)
        if (s.name != "__PAGEZERO" && s.vmsize) lo = std::min(lo, s.vmaddr);
    return lo;
}
u64 high_vmaddr(const Parsed& P) {
    u64 hi = 0;
    for (auto& s : P.segs)
        if (s.name != "__PAGEZERO") hi = std::max(hi, s.vmaddr + s.vmsize);
    return hi;
}

void read_exports(const Parsed& P, const u8* node, const u8* start, const u8* end, std::string prefix, u64 header,
                  s64 slide, std::unordered_map<std::string, gaddr>& out, int depth) {
    if (depth > 128 || node < start || node >= end) return;
    Reader r{node, end};
    u64 term = r.uleb();
    const u8* children = r.p + term;
    if (term) {
        u64 flags = r.uleb();
        if (flags & 0x08) {  // re-export: not used by the images this loader takes
        } else {
            u64 addr = r.uleb();
            out[prefix] = gaddr(u64(s64(header + addr) + slide));
        }
    }
    if (children >= end) return;
    Reader cr{children, end};
    u8 n = *cr.p++;
    for (u8 i = 0; i < n && cr.more(); ++i) {
        std::string edge = cr.cstr();
        u64 child = cr.uleb();
        read_exports(P, start + child, start, end, prefix + edge, header, slide, out, depth + 1);
    }
}

}  // namespace

const Section* Image::section(const char* seg, const char* sect) const {
    for (auto& s : sections)
        if (s.seg == seg && s.sect == sect) return &s;
    return nullptr;
}

u64 span(const std::vector<u8>& file) {
    Parsed P;
    if (!parse(file, P, "?")) return 0;
    return high_vmaddr(P) - low_vmaddr(P);
}

bool load(const std::vector<u8>& file, gaddr at, const std::string& name, const Resolver& resolve, Image& img) {
    Parsed P;
    if (!parse(file, P, name)) return false;
    at = (at + 0x3FFF) & ~0x3FFFu;
    u64 lo = low_vmaddr(P), hi = high_vmaddr(P);
    s64 slide = s64(at) - s64(lo);
    if (u64(at) + (hi - lo) > layout::kImageBase + layout::kImageSize) {
        LOGE("macho: %s needs 0x%llx bytes, more than the image area has left", name.c_str(), (unsigned long long)(hi - lo));
        return false;
    }
    img.name = name;
    img.slide = slide;
    img.low = at;
    img.high = gaddr(at + (hi - lo));
    img.dylibs = P.dylibs;
    std::memset(mem::g2h(at), 0, hi - lo);

    // segments: file contents, the rest zero
    std::vector<gaddr> seg_at;
    for (auto& s : P.segs) {
        seg_at.push_back(s.name == "__PAGEZERO" ? 0 : gaddr(u64(s64(s.vmaddr) + slide)));
        if (s.name == "__PAGEZERO" || !s.filesize) continue;
        if (s.fileoff + s.filesize > P.size) {
            LOGE("macho: %s: segment %s runs past the end of the file", name.c_str(), s.name.c_str());
            return false;
        }
        std::memcpy(mem::g2h(seg_at.back()), P.base + s.fileoff, std::min(s.filesize, s.vmsize));
    }
    auto vm = section_vmaddrs(P);
    for (size_t i = 0; i < P.sects.size(); ++i) {
        Section s = P.sects[i];
        s.addr = gaddr(u64(s64(vm[i]) + slide));
        img.sections.push_back(s);
    }
    if (P.has_main) {
        u64 text = 0;
        for (auto& s : P.segs)
            if (s.name == "__TEXT") text = s.vmaddr;
        img.entry = u64(s64(text) + slide) + P.entryoff;
    }
    u64 header_vm = 0;
    for (auto& s : P.segs)
        if (s.name == "__TEXT") header_vm = s.vmaddr;

    auto section_of = [&](gaddr a) -> std::string {
        for (auto& s : img.sections)
            if (a >= s.addr && a < s.addr + s.size) return s.sect;
        return "";
    };
    auto seg_addr = [&](u64 index, u64 offset) -> gaddr {
        if (index >= seg_at.size()) return 0;
        return gaddr(seg_at[index] + offset);
    };

    // rebases
    {
        Reader r{P.base + P.rebase_off, P.base + P.rebase_off + P.rebase_size};
        gaddr addr = 0;
        u64 count = 0;
        auto rebase = [&]() {
            if (addr < img.low || addr + 8 > img.high) {
                LOGE("macho: %s: a rebase outside the image (0x%x)", name.c_str(), addr);
                return false;
            }
            mem::write<u64>(addr, u64(s64(mem::read<u64>(addr)) + slide));
            return true;
        };
        bool done = false;
        while (!done && r.more()) {
            u8 b = *r.p++;
            u8 op = b & 0xF0, imm = b & 0x0F;
            switch (op) {
            case 0x00: done = true; break;
            case 0x10: break;  // type: pointers only on arm64
            case 0x20: addr = seg_addr(imm, r.uleb()); break;
            case 0x30: addr += gaddr(r.uleb()); break;
            case 0x40: addr += imm * 8; break;
            case 0x50:
                for (u32 i = 0; i < imm; ++i) { if (!rebase()) return false; addr += 8; }
                break;
            case 0x60:
                count = r.uleb();
                for (u64 i = 0; i < count; ++i) { if (!rebase()) return false; addr += 8; }
                break;
            case 0x70:
                if (!rebase()) return false;
                addr += 8 + gaddr(r.uleb());
                break;
            case 0x80: {
                count = r.uleb();
                u64 skip = r.uleb();
                for (u64 i = 0; i < count; ++i) { if (!rebase()) return false; addr += gaddr(8 + skip); }
                break;
            }
            default:
                LOGE("macho: %s: unknown rebase opcode 0x%02x", name.c_str(), b);
                return false;
            }
        }
    }

    // exports (before binds: the image's own symbols resolve through them)
    if (P.export_size)
        read_exports(P, P.base + P.export_off, P.base + P.export_off, P.base + P.export_off + P.export_size, "",
                     header_vm, slide, img.exports, 0);

    // binds: regular and lazy (all bound now; the lazy stubs then never reach the binder)
    auto run_binds = [&](u32 off, u32 size, bool lazy) -> bool {
        Reader r{P.base + off, P.base + off + size};
        gaddr addr = 0;
        std::string sym, lib;
        bool weak = false;
        s64 addend = 0;
        auto bind = [&]() {
            if (addr < img.low || addr + 8 > img.high) {
                LOGE("macho: %s: a bind outside the image (0x%x, %s)", name.c_str(), addr, sym.c_str());
                return false;
            }
            BindRequest q{sym, lib, section_of(addr), weak};
            u64 v = 0;
            auto own = img.exports.find(sym);
            if (lib.empty() && own != img.exports.end()) v = own->second;
            else v = resolve(q);
            mem::write<u64>(addr, v ? u64(s64(v) + addend) : 0);
            return true;
        };
        auto ordinal = [&](s64 o) {
            if (o == 0) lib.clear();            // this image
            else if (o == -1) lib.clear();      // the main executable
            else if (o < 0) lib = "*";          // flat lookup
            else lib = size_t(o) <= P.dylibs.size() ? P.dylibs[size_t(o) - 1] : "?";
        };
        while (r.more()) {
            u8 b = *r.p++;
            u8 op = b & 0xF0, imm = b & 0x0F;
            switch (op) {
            case 0x00:
                if (!lazy) return true;
                break;  // lazy info: DONE ends one entry
            case 0x10: ordinal(imm); break;
            case 0x20: ordinal(s64(r.uleb())); break;
            case 0x30: ordinal(imm ? s64(std::int8_t(0xF0 | imm)) : 0); break;
            case 0x40:
                weak = imm & 1;
                sym = r.cstr();
                break;
            case 0x50: break;
            case 0x60: addend = r.sleb(); break;
            case 0x70: addr = seg_addr(imm, r.uleb()); break;
            case 0x80: addr += gaddr(r.uleb()); break;
            case 0x90: if (!bind()) return false; addr += 8; break;
            case 0xA0: if (!bind()) return false; addr += gaddr(8 + r.uleb()); break;
            case 0xB0: if (!bind()) return false; addr += gaddr(8 + imm * 8); break;
            case 0xC0: {
                u64 count = r.uleb(), skip = r.uleb();
                for (u64 i = 0; i < count; ++i) { if (!bind()) return false; addr += gaddr(8 + skip); }
                break;
            }
            default:
                LOGE("macho: %s: unknown bind opcode 0x%02x", name.c_str(), b);
                return false;
            }
        }
        return true;
    };
    if (P.bind_size && !run_binds(P.bind_off, P.bind_size, false)) return false;
    if (P.lazy_size && !run_binds(P.lazy_off, P.lazy_size, true)) return false;
    // Weak binds coalesce weak definitions across images: with the game's own definitions the
    // only ones loaded, its rebased pointers already point at them.

    LOGI("macho: %s at 0x%08x-0x%08x (%zu sections, %zu libraries, %zu exports)", name.c_str(), img.low, img.high,
         img.sections.size(), img.dylibs.size(), img.exports.size());
    return true;
}

std::vector<u64> init_functions(const Image& img) {
    std::vector<u64> out;
    for (auto& s : img.sections)
        if (s.sect == "__mod_init_func")
            for (u64 i = 0; i + 8 <= s.size; i += 8) out.push_back(mem::read<u64>(gaddr(s.addr + i)));
    return out;
}

}  // namespace lcs::ios::macho
