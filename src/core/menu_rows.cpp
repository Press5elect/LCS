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
constexpr const char* kMapKey = "LCSP01";
constexpr const char* kMapName = "Button Mapping";
constexpr const char* kMoreKey = "LCSP02";
constexpr const char* kMoreName = "More Settings";
// The rows on More Settings (then any Game Settings has no room for)
const char* const kMoreRows[] = {"rolling_fix", "particle_fix", "radio_fix"};
// rows[] value for the row leading to More Settings on screen p (insert)
constexpr int kMoreLink = -100;
// The rows on Controls; the button rows (map_...) go on Button Mapping
const char* const kControlRows[] = {"vibration", "swap_sticks"};
bool is_map_row(const std::string& key) { return key.rfind("map_", 0) == 0; }
// The rows on the Enhancements page; the others go on Game Settings
const char* const kGraphics[] = {"smaa", "msaa", "render_scale", "draw_distance", "detail_distance", "anisotropy",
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

// rows (options rows; -1: the Enhancements entry, -2: Button Mapping's) into page sc before Restore Defaults
bool insert(std::uint8_t* table, std::uint32_t sc, const std::vector<int>& rows) {
    const std::uint32_t n = count(table, sc), at = insert_at(table, sc), k = std::uint32_t(rows.size());
    if (n + k >= kEntries) return false;
    std::memmove(entry(table, sc, at + k), entry(table, sc, at), (n - at) * kEntry);
    for (std::uint32_t r = 0; r < k; ++r) {
        if (rows[r] <= kMoreLink) {
            set(entry(table, sc, at + r), 2, kMoreKey, std::uint32_t(kMoreLink - rows[r]));
            continue;
        }
        if (rows[r] < 0) {
            if (rows[r] == -2)
                set(entry(table, sc, at + r), 2, kMapKey, kMapPage);  // 2: go to the target screen
            else
                set(entry(table, sc, at + r), 2, kPageKey, kPage);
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
           key(kGameSettings[1], "GAMSET") && key(41, "FET_OPT") && key(kControls, "FEB_CON") && key(kMapPage, "FEB_CON") &&
           key(kMorePage[0], "FEB_CON") && key(kMorePage[1], "FEB_CON");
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

namespace {

// Controls: its rows and the row leading to Button Mapping, which holds the button rows (ten: a page)
int add_controls(std::uint8_t* table, const std::vector<int>& controls, std::vector<int> mapping) {
    std::vector<int> rows = controls;
    if (!mapping.empty()) rows.push_back(-2);
    const std::uint32_t n = count(table, kControls), at = insert_at(table, kControls);
    if (rows.empty()) return 0;
    if (n == 0 || n - 1 + rows.size() > 10) {  // (Back is not drawn)
        LOGW("menu: Controls has no room (%u rows: the touchscreen's still there?); the controller settings stay in the panel only", n);
        return 0;
    }
    const std::uint8_t* back = entry(table, kControls, n - 1);
    if (!has_key(back, "FEDS_TB")) {
        LOGW("menu: Controls has no Back entry where expected; the controller settings stay in the panel only");
        return 0;
    }
    int added = 0;
    if (!mapping.empty()) {
        if (mapping.size() > 10) mapping.resize(10);
        std::uint8_t back_entry[kEntry];
        std::memcpy(back_entry, back, kEntry);
        std::uint8_t* page = screen(table, kMapPage);
        std::memcpy(page, screen(table, kControls), kHeader);
        std::memset(page, 0, 8);
        std::strncpy(reinterpret_cast<char*>(page), kMapKey, 8);
        const std::int32_t parent = std::int32_t(kControls), parent_row = std::int32_t(at + rows.size() - 1);
        std::memcpy(page + 12, &parent, 4);
        std::memcpy(page + 16, &parent, 4);
        std::memcpy(page + 20, &parent_row, 4);
        std::memcpy(page + 24, &parent_row, 4);
        std::memset(page + kHeader, 0, kScreen - kHeader);
        for (std::uint32_t r = 0; r < mapping.size(); ++r) {
            char key[8] = {};
            std::snprintf(key, sizeof key, "LCSS%02d", mapping[r]);
            set(entry(table, kMapPage, r), kSettingsAction + std::uint32_t(mapping[r]), key, kMapPage);
        }
        std::memcpy(entry(table, kMapPage, std::uint32_t(mapping.size())), back_entry, kEntry);
        added += int(mapping.size());
    }
    if (!insert(table, kControls, rows)) return added;
    added += int(controls.size());
    LOGI("menu: Options > Controls: %zu rows and %s (%zu rows)", controls.size(), kMapName, mapping.size());
    return added;
}

}  // namespace

int add_pages(std::uint8_t* table) {
    if (!table_is_known(table)) {
        LOGW("menu: the menu table is not the one this title knows; the settings stay in the panel only");
        return 0;
    }
    std::vector<int> graphics, other, controls, mapping, more;
    for (int r = 0; r < options::count() && r < 100; ++r) {
        bool g = false, c = false, m = false;
        for (const char* k : kGraphics) g = g || options::key(r) == k;
        for (const char* k : kControlRows) c = c || options::key(r) == k;
        for (const char* k : kMoreRows) m = m || options::key(r) == k;
        if (is_map_row(options::key(r))) mapping.push_back(r);
        else (g ? graphics : c ? controls : m ? more : other).push_back(r);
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
    for (std::uint32_t i = 0; i < 2; ++i) {
        // Game Settings: a row leading to More Settings, then as many of its rows as the screen
        // holds (ten; Back is not drawn). More Settings: the 60 fps fixes, then the rows Game
        // Settings has no room for, then Back. One More Settings page for each Game Settings
        // screen, so that Back returns to the menu it came from.
        const std::uint32_t sc = kGameSettings[i], mp = kMorePage[i];
        const std::uint32_t n = count(table, sc), at = insert_at(table, sc);
        if (n == 0 || n - 1 + 1 > 10 || !has_key(entry(table, sc, n - 1), "FEDS_TB")) {
            LOGW("menu: Game Settings (screen %u) has no room; its rows stay in the panel only", sc);
            continue;
        }
        const std::uint32_t room = 10 - n;  // (n - 1 drawn rows and the More Settings row)
        std::vector<int> rows = {kMoreLink - int(mp)}, page_rows = more;
        for (std::size_t r = 0; r < other.size(); ++r) (r < room ? rows : page_rows).push_back(other[r]);
        if (page_rows.size() > 10) {
            LOGW("menu: More Settings (screen %u) holds 10 of its %zu rows; the others stay in the panel only", mp,
                 page_rows.size());
            page_rows.resize(10);
        }
        std::uint8_t back_entry[kEntry];
        std::memcpy(back_entry, entry(table, sc, n - 1), kEntry);
        std::uint8_t* page = screen(table, mp);
        std::memcpy(page, screen(table, sc), kHeader);
        std::memset(page, 0, 8);
        std::strncpy(reinterpret_cast<char*>(page), kMoreKey, 8);
        const std::int32_t parent = std::int32_t(sc), parent_row = std::int32_t(at);
        std::memcpy(page + 12, &parent, 4);
        std::memcpy(page + 16, &parent, 4);
        std::memcpy(page + 20, &parent_row, 4);
        std::memcpy(page + 24, &parent_row, 4);
        std::memset(page + kHeader, 0, kScreen - kHeader);
        for (std::uint32_t r = 0; r < page_rows.size(); ++r) {
            char key[8] = {};
            std::snprintf(key, sizeof key, "LCSS%02d", page_rows[r]);
            set(entry(table, mp, r), kSettingsAction + std::uint32_t(page_rows[r]), key, mp);
        }
        std::memcpy(entry(table, mp, std::uint32_t(page_rows.size())), back_entry, kEntry);
        if (!insert(table, sc, rows)) {
            LOGW("menu: Game Settings (screen %u) has no room; its rows stay in the panel only", sc);
            continue;
        }
        added += int(rows.size() - 1 + page_rows.size());
        if (i == 0)
            LOGI("menu: Options > Game Settings: %zu rows and %s (%zu rows)", rows.size() - 1, kMoreName,
                 page_rows.size());
    }
    added += add_controls(table, controls, mapping);
    LOGI("menu: the settings in the game's menu: Options > Display > %s (%zu rows), Options > Game Settings (%zu rows, %zu of them on %s)",
         kPageName, graphics.size(), other.size() + more.size(), more.size(), kMoreName);
    return added;
}

bool text_of_key(const char* key, std::string& text) {
    if (!key || std::strncmp(key, "LCS", 3) != 0) return false;
    if (std::strncmp(key, kPageKey, 8) == 0) {
        text = kPageName;
        return true;
    }
    if (std::strncmp(key, kMapKey, 8) == 0) {
        text = kMapName;
        return true;
    }
    if (std::strncmp(key, kMoreKey, 8) == 0) {
        text = kMoreName;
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
