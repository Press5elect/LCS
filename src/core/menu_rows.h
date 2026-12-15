// PS5_GTALCS - the title's settings as pages of the game's own frontend, the same in both titles.
//
// The game's menus are a table (aScreens): 72 screens of 0x8cc bytes, each a 0x34-byte header
// {GXT key[8], type, parent screen x2, row in the parent x2, artwork, ?, rows that fit, ...} and
// 110 entries of 20 bytes {action, GXT key[8], slot, target screen}; a screen's entries end at the
// first empty one. Its list pages hold at most ten rows (they do not scroll), so the rows go on two
// pages:
// - Enhancements, a page of its own: the graphics settings (SMAA, MSAA, 3D resolution, draw
//   distance, texture filtering, texture upscaling and its filter, frame rate). It is screen 40, a
//   debug page no menu leads to, which the game draws as it draws Display: its rows are replaced,
//   its header made Display's with Display as its parent. Display gets a row leading to it,
//   before Restore Defaults.
// - Game Settings (screens 68 and 70, the pause menu's and the main menu's): the other rows
//   (Cheats, these pages themselves, GL on its own thread, the performance log), before Restore
//   Defaults, after a row leading to More Settings: the 60 fps fixes and any rows Game Settings
//   has no room for. More Settings is screens 37 and 38 (one for each Game Settings, so that Back
//   returns to the menu it came from), PC key-binding pages no menu leads to, as Button Mapping is.
// - Controls (screen 4, once the touchscreen's rows are out): Vibration and Swap sticks, and a row
//   leading to Button Mapping, a page of its own: screen 39, one of the PC version's key-binding
//   pages that no menu leads to (their texts are empty in the phone versions), made Controls'
//   with Controls as its parent, as Enhancements is made Display's.
// Each row is an entry of a new action (kSettingsAction + the row of core/options, past the game's
// last action, 147) and a GXT key of the title's (LCSS00, LCSS01... for rows, LCSP00 and LCSP01 for
// the pages); the frontend's code is pointed at the title for those (game/app.cpp, ios/app_ios.cpp).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <cstdint>
#include <string>

namespace lcs::menu_rows {

constexpr std::uint32_t kSettingsAction = 200;
constexpr std::uint32_t kScreens = 72, kScreen = 0x8cc, kHeader = 0x34, kEntry = 20;
constexpr std::uint32_t kEntries = (kScreen - kHeader) / kEntry;
constexpr std::uint32_t kDisplay = 6, kPage = 40, kGameSettings[2] = {68, 70};
constexpr std::uint32_t kControls = 4, kMapPage = 39;
constexpr std::uint32_t kMorePage[2] = {37, 38};  // More Settings, from Game Settings 68 and 70

// Whether the table (host address of aScreens) is the one these pages are made for
bool table_is_known(const std::uint8_t* table);

// Takes the cloud-save slots ("Cloud Not Available", key FEM_CSE: slots 8 and 9) out of Load Game,
// Delete Game and Save Game: there is no cloud on the console. Returns the rows taken out.
int remove_cloud_slots(std::uint8_t* table);

// Adds the pages; once, after options::init. Returns the rows added.
int add_pages(std::uint8_t* table);

// The text of a GXT key of the title's, or false for the game's own keys
bool text_of_key(const char* key, std::string& text);

// The options row of an action, or -1
int row_of_action(std::uint32_t action);

// The options row of the frontend's chosen entry (its screen and row), or -1
int chosen_row(const std::uint8_t* table, std::uint32_t screen, std::uint32_t option);

// text as the game's UTF-16 (at most max - 1 characters, then 0)
void to_utf16(std::uint16_t* out, std::uint32_t max, const std::string& text);

}  // namespace lcs::menu_rows
