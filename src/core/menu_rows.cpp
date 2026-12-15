// PS5_GTALCS - the title's settings as pages of the game's own frontend (see menu_rows.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/menu_rows.h"

#include "core/log.h"
#include "core/options.h"

#include <cstdio>
#include <cstring>
#include <vector>

namespace lcs::menu_rows {

namespace {

constexpr const char* kPageKey = "LCSP00";
constexpr const char* kPageName = "Enhancements";
// The rows on the Enhancements page; the others go on Game Settings
const char* const kGraphics[] = {"smaa", "msaa", "render_scale", "draw_distance", "anisotropy",
                                 "texture_upscale", "texture_filter", "texture_memory", "fps", "renderer", "game"};

std::uint8_t* screen(std::uint8_t* table, std::uint32_t sc) { return table + sc * kScreen; }
std::uint8_t* entry(std::uint8_t* table, std::uint32_t sc, std::uint32_t i) {
    return table + sc * kScreen + kHeader + i * kEntry;
}

bool empty(const std::uint8_t* e) {
    for (std::uint32_t i = 0; i < kEntry; ++i)
        if (e[i]) return false;
    return true;
}

std::uint32_t count(std::uint8_t* table, std::uint32_t sc) {
    std::uint32_t n = 0;
    while (n < kEntries && !empty(entry(table, sc, n))) ++n;
    return n;
}

bool has_key(const std::uint8_t* e, const char* key) { return std::strncmp(reinterpret_cast<const char*>(e + 4), key, 8) == 0; }

void set(std::uint8_t* e, std::uint32_t action, const char* key, std::uint32_t target) {
    std::memset(e, 0, kEntry);
    std::memcpy(e, &action, 4);
    std::strncpy(reinterpret_cast<char*>(e + 4), key, 8);
    std::memcpy(e + 16, &target, 4);
}

// The row of Restore Defaults (or Back) on a page: where rows go in
std::uint32_t insert_at(std::uint8_t* table, std::uint32_t sc) {
    const std::uint32_t n = count(table, sc);
    for (std::uint32_t i = 0; i < n; ++i)
        if (has_key(entry(table, sc, i), "FEMP_R") || has_key(entry(table, sc, i), "FEDS_TB")) return i;
    return n;
}

// rows (options rows; -1: the Enhancements entry) into page sc before Restore Defaults
bool insert(std::uint8_t* table, std::uint32_t sc, const std::vector<int>& rows) {
    const std::uint32_t n = count(table, sc), at = insert_at(table, sc), k = std::uint32_t(rows.size());
    if (n + k >= kEntries) return false;
    std::memmove(entry(table, sc, at + k), entry(table, sc, at), (n - at) * kEntry);
    for (std::uint32_t r = 0; r < k; ++r) {
        if (rows[r] < 0) {
            set(entry(table, sc, at + r), 2, kPageKey, kPage);  // 2: go to the target screen
            continue;
        }
        char key[8] = {};
        std::snprintf(key, sizeof key, "LCSS%02d", rows[r]);
        set(entry(table, sc, at + r), kSettingsAction + std::uint32_t(rows[r]), key, sc);  // a value row stays on its page
    }
    return true;
}

}  // namespace

bool table_is_known(const std::uint8_t* t) {
    auto key = [&](std::uint32_t sc, const char* k) {
        return std::strncmp(reinterpret_cast<const char*>(t + sc * kScreen), k, 8) == 0;
    };
    return key(kDisplay, "FEB_DIS") && key(kPage, "FEC_DBG") && key(kGameSettings[0], "GAMSET") &&
           key(kGameSettings[1], "GAMSET") && key(41, "FET_OPT");
}

int remove_cloud_slots(std::uint8_t* table) {
    if (!table_is_known(table)) return 0;
    int removed = 0;
    for (std::uint32_t sc : {8u, 9u, 26u}) {  // Load Game, Delete Game, Save Game
        std::uint32_t n = count(table, sc);
        for (std::uint32_t i = 0; i < n;) {
            if (!has_key(entry(table, sc, i), "FEM_CSE")) {
                ++i;
                continue;
            }
            std::memmove(entry(table, sc, i), entry(table, sc, i + 1), (n - i - 1) * kEntry);
            std::memset(entry(table, sc, n - 1), 0, kEntry);
            --n;
            ++removed;
        }
    }
    return removed;
}

int add_pages(std::uint8_t* table) {
    if (!table_is_known(table)) {
        LOGW("menu: the menu table is not the one this title knows; the settings stay in the panel only");
        return 0;
    }
    std::vector<int> graphics, other;
    for (int r = 0; r < options::count() && r < 100; ++r) {
        bool g = false;
        for (const char* k : kGraphics) g = g || options::key(r) == k;
        (g ? graphics : other).push_back(r);
    }
    // Enhancements: Display's header, with Display as its parent and the row that leads to it
    // as the parent's row; its own rows, then Back (Display's last entry)
    const std::uint32_t enh_row = insert_at(table, kDisplay);
    const std::uint32_t display_rows = count(table, kDisplay);
    if (display_rows - 1 + 1 > 10) {  // (Back is not drawn)
        LOGW("menu: Display has no room for Enhancements; the settings stay in the panel only");
        return 0;
    }
    // More than a page holds (both games found: the Game row): the last ones go to Game Settings
    while (graphics.size() > 10) {
        other.insert(other.begin(), graphics.back());
        graphics.pop_back();
    }
    std::uint8_t* page = screen(table, kPage);
    const std::uint8_t* back = entry(table, kDisplay, display_rows - 1);
    if (!has_key(back, "FEDS_TB")) {
        LOGW("menu: Display has no Back entry where expected; the settings stay in the panel only");
        return 0;
    }
    std::uint8_t back_entry[kEntry];
    std::memcpy(back_entry, back, kEntry);
    std::memcpy(page, screen(table, kDisplay), kHeader);
    std::memset(page, 0, 8);
    std::strncpy(reinterpret_cast<char*>(page), kPageKey, 8);
    const std::int32_t parent = std::int32_t(kDisplay), parent_row = std::int32_t(enh_row);
    std::memcpy(page + 12, &parent, 4);
    std::memcpy(page + 16, &parent, 4);
    std::memcpy(page + 20, &parent_row, 4);
    std::memcpy(page + 24, &parent_row, 4);
    std::memset(page + kHeader, 0, kScreen - kHeader);
    for (std::uint32_t r = 0; r < graphics.size(); ++r) {
        char key[8] = {};
        std::snprintf(key, sizeof key, "LCSS%02d", graphics[r]);
        set(entry(table, kPage, r), kSettingsAction + std::uint32_t(graphics[r]), key, kPage);
    }
    std::memcpy(entry(table, kPage, std::uint32_t(graphics.size())), back_entry, kEntry);
    insert(table, kDisplay, {-1});
    int added = int(graphics.size());
    for (std::uint32_t sc : kGameSettings) {
        // As many as the screen holds (Back is not drawn); any after them stay in the panel only
        const std::uint32_t used = count(table, sc) - 1;
        std::vector<int> rows = other;
        if (used >= 10) rows.clear();
        else if (used + rows.size() > 10) rows.resize(10 - used);
        if (rows.size() < other.size())
            LOGW("menu: Game Settings (screen %u) holds %zu of the %zu rows; the others stay in the panel only", sc,
                 rows.size(), other.size());
        if (rows.empty() || !insert(table, sc, rows)) {
            LOGW("menu: Game Settings (screen %u) has no room; its rows stay in the panel only", sc);
            continue;
        }
        added += int(rows.size());
    }
    LOGI("menu: the settings in the game's menu: Options > Display > %s (%zu rows), Options > Game Settings (%zu rows)",
         kPageName, graphics.size(), other.size());
    return added;
}

bool text_of_key(const char* key, std::string& text) {
    if (!key || std::strncmp(key, "LCS", 3) != 0) return false;
    if (std::strncmp(key, kPageKey, 8) == 0) {
        text = kPageName;
        return true;
    }
    if (key[3] != 'S' || key[4] < '0' || key[4] > '9' || key[5] < '0' || key[5] > '9' || key[6]) return false;
    const int row = (key[4] - '0') * 10 + (key[5] - '0');
    if (row >= options::count()) return false;
    text = options::label(row);
    return true;
}

int row_of_action(std::uint32_t action) {
    if (action < kSettingsAction) return -1;
    const int row = int(action - kSettingsAction);
    return row < options::count() ? row : -1;
}

int chosen_row(const std::uint8_t* table, std::uint32_t sc, std::uint32_t option) {
    if (sc >= kScreens || option >= kEntries) return -1;
    std::uint32_t action;
    std::memcpy(&action, table + sc * kScreen + kHeader + option * kEntry, 4);
    return row_of_action(action);
}

void to_utf16(std::uint16_t* out, std::uint32_t max, const std::string& text) {
    std::uint32_t n = 0;
    for (; n < text.size() && n + 1 < max; ++n) out[n] = static_cast<unsigned char>(text[n]);
    out[n] = 0;
}

}  // namespace lcs::menu_rows
