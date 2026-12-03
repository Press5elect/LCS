// PS5_GTALCS - the iOS build's loader: arm64 Mach-O images (the game's executable and the
// frameworks of its own it brings) placed in guest memory, rebased and bound.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/memory.h"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace lcs::ios::macho {

struct Section {
    std::string seg, sect;
    gaddr addr = 0;  // guest address (slid)
    u64 size = 0;
};

struct Image {
    std::string name;
    s64 slide = 0;          // guest address = vmaddr + slide
    gaddr low = 0, high = 0;  // the guest range the image occupies
    std::vector<Section> sections;
    std::vector<std::string> dylibs;  // load-command order: bind ordinal 1 is dylibs[0]
    u64 entry = 0;                    // LC_MAIN (0 for a library)
    std::unordered_map<std::string, gaddr> exports;

    const Section* section(const char* seg, const char* sect) const;
    gaddr to_guest(u64 vmaddr) const { return gaddr(u64(s64(vmaddr) + slide)); }
};

// What a bind asks for: the symbol, the library it is expected in ("" = this image, "*" = a flat
// lookup), and the section the pointer lives in (__la_symbol_ptr: certainly a function).
struct BindRequest {
    std::string symbol;
    std::string library;
    std::string section;
    bool weak_import = false;
};
using Resolver = std::function<u64(const BindRequest&)>;

// Places the image at guest address `at` (rounded to 16 KiB; the image's lowest segment lands
// there), applies its rebases and binds. Returns false with the reason in the log.
bool load(const std::vector<u8>& file, gaddr at, const std::string& name, const Resolver& resolve, Image& out);

// The guest range a file needs (for placing the next image after it).
u64 span(const std::vector<u8>& file);

// The image's __mod_init_func entries, in order (already slid).
std::vector<u64> init_functions(const Image& img);

}  // namespace lcs::ios::macho
