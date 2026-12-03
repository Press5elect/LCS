// PS5_GTALCS - loads 32-bit ARM ELF shared libraries (the game's .so files) into guest memory.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "core/cpu.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace lcs {

class ElfModule {
public:
    std::string name;
    gaddr base = 0, size = 0;
    std::vector<std::string> needed;

    // Maps the library's segments at the next free spot of the image area.
    bool load(const std::string& name, const std::vector<u8>& file);
    // Applies the relocations. Imports resolve to: data registered with elf::provide_data, then
    // the exports of already-loaded modules, then HLE thunks (a stub that logs if none exists).
    bool relocate();
    // Runs DT_INIT and DT_INIT_ARRAY on the calling thread's CPU.
    void run_constructors();

    gaddr find(const std::string& symbol) const;  // 0 if not exported
    const std::unordered_map<std::string, gaddr>& exports() const { return exports_; }

    // Replaces an exported function's first instructions with a jump to `fn`'s thunk.
    bool hook(const std::string& symbol, HleFn fn);
    // Hook at a known address (bit 0: Thumb).
    static bool hook_at(gaddr func, const char* label, HleFn fn);

private:
    gaddr symtab_ = 0, strtab_ = 0, rel_ = 0, jmprel_ = 0, init_ = 0, init_array_ = 0;
    u32 relsz_ = 0, pltrelsz_ = 0, init_arraysz_ = 0, nsyms_ = 0;
    std::unordered_map<std::string, gaddr> exports_;
};

namespace elf {
void provide_data(const std::string& symbol, gaddr addr);  // an imported data object
ElfModule* find_module(const std::string& name);
std::vector<ElfModule*>& modules();
gaddr resolve(const std::string& symbol);  // across modules and HLE, as relocate() does
}  // namespace elf

}  // namespace lcs
