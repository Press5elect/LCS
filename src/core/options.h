// PS5_GTALCS - the title's own options panel: the settings of settings.txt, changed in the game.
//
// Options and the touch pad pressed together open it (the game gets the Options press, so it
// pauses beneath the panel). While it is open the game gets no input. Up and down choose a row,
// left and right (or Cross) change its value, Circle (or the two buttons again) close it. A change
// is written to settings.txt when the panel closes. Settings marked live take effect at once; the
// others at the next start, which the panel says.
//
// The panel itself is drawn by gfx/options_draw.cpp at present, over the finished frame.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace lcs::options {

struct Choice {
    std::string value;  // as settings.txt has it
    std::string text;   // as the panel shows it
    std::string menu;   // shorter, for the game's menu when `text` would not fit beside the label (empty: text)
};

struct Item {
    std::string key;    // the settings.txt key
    std::string label;  // the row's name
    std::string help;   // one line shown under the panel for the chosen row
    std::vector<Choice> choices;
    std::string value;  // the current value (one of the choices' values)
    bool live = false;  // applied at once through apply; otherwise at the next start
    std::function<void(const std::string&)> apply;
};

// The settings file and the rows, once at start. An item whose value is none of its choices'
// shows its first choice; the file keeps its own value until that row is changed.
void init(const std::string& settings_path, std::vector<Item> items);
// key also written to another settings file whenever settings.txt is saved (the Game row: both
// versions' files hold the same choice, so the title's pick at start agrees with what was set)
void mirror(const std::string& key, const std::string& path);

// The pad, as the panel needs it
struct Buttons {
    bool options = false, touchpad = false, up = false, down = false, left = false, right = false,
         cross = false, circle = false;
};

enum class Pass {
    All,          // closed: the game gets the pad as it is
    OptionsOnly,  // opening this frame: the game gets only the Options press (it pauses)
    None,         // open, or closed with buttons still held: the game gets an idle pad
};
Pass update(const Buttons& b);  // once a frame, before the pad goes to the game
bool is_open();

// What the panel shows
struct Row {
    std::string label, value;
    bool can_left = false, can_right = false;
    bool pending = false;  // changed, takes effect at the next start
};
struct View {
    std::vector<Row> rows;
    int selected = 0;
    std::string help;
    bool restart = false;  // some change waits for the next start
};
View view();

// The same rows in the game's own menu (core/menu_rows.h; game/app.cpp, ios/app_ios.cpp). Left
// and right step through a row's choices and wrap, as the game's own options do; the change is
// applied as the panel applies it, and written to settings.txt by save_if_changed.
int count();
std::string key(int row);    // the settings.txt key
std::string label(int row);
std::string value(int row);  // the choice's text, with "(restart)" when it waits for the next start, fitted beside the label
void step(int row, int dir);
void save_if_changed();      // settings.txt, two seconds after the last change (the panel saves on closing)

}  // namespace lcs::options
