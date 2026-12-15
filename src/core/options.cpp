// PS5_GTALCS - the title's own options panel (see options.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "core/options.h"

#include "core/log.h"

#include <vector>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sys/stat.h>
#include <mutex>
#include <sstream>

namespace lcs::options {

namespace {

struct State {
    std::string path;
    std::vector<Item> items;
    std::vector<std::string> at_start;  // each item's value when the title started
    std::vector<std::pair<std::string, std::string>> mirrors;  // (key, another settings file): mirror()
    std::vector<int> index;             // each item's chosen choice
    bool open = false, dirty = false, wait_release = false;
    std::chrono::steady_clock::time_point changed_at;  // the last change, for save_if_changed
    int selected = 0;
    Buttons last;
};
State g;
std::mutex g_lock;

int find_choice(const Item& it, const std::string& v) {
    for (size_t i = 0; i < it.choices.size(); ++i)
        if (it.choices[i].value == v) return int(i);
    return -1;
}

std::string trim(std::string v) {
    v.erase(0, v.find_first_not_of(" \t\r"));
    v.erase(v.find_last_not_of(" \t\r") + 1);
    return v;
}

// One key of another settings file set to value (its line rewritten, or added), the file written only
// when that changes it; its folder is made if it is missing.
void write_key(const std::string& path, const std::string& key, const std::string& value) {
    std::vector<std::string> lines;
    {
        std::ifstream in(path);
        for (std::string line; std::getline(in, line);) lines.push_back(line);
    }
    bool found = false, changed = false;
    for (auto& line : lines) {
        const auto hash = line.find('#');
        const std::string body = line.substr(0, hash);
        const auto eq = body.find('=');
        if (eq == std::string::npos || trim(body.substr(0, eq)) != key) continue;
        found = true;
        if (trim(body.substr(eq + 1)) == value) continue;
        line = key + "=" + value + (hash == std::string::npos ? "" : "  " + line.substr(hash));
        changed = true;
    }
    if (!found) {
        lines.push_back(key + "=" + value);
        changed = true;
    }
    if (!changed) return;
    const auto slash = path.rfind('/');
    if (slash != std::string::npos && slash > 0) ::mkdir(path.substr(0, slash).c_str(), 0777);
    const std::string tmp = path + ".new";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const auto& l : lines) out << l << '\n';
        if (!out) {
            LOGW("options: %s could not be written", tmp.c_str());
            return;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) LOGW("options: %s could not be replaced", path.c_str());
    else LOGI("options: %s=%s also saved to %s", key.c_str(), value.c_str(), path.c_str());
}

// settings.txt with the changed keys: their lines rewritten (comments after them kept), the others
// as they were, missing keys added at the end
void save() {
    std::vector<std::string> lines;
    {
        std::ifstream in(g.path);
        for (std::string line; std::getline(in, line);) lines.push_back(line);
    }
    std::vector<bool> written(g.items.size(), false);
    for (auto& line : lines) {
        const auto hash = line.find('#');
        const std::string body = line.substr(0, hash);
        const auto eq = body.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(body.substr(0, eq));
        for (size_t i = 0; i < g.items.size(); ++i) {
            if (g.items[i].key != key || g.index[i] < 0) continue;
            written[i] = true;
            const std::string& value = g.items[i].choices[size_t(g.index[i])].value;
            if (trim(body.substr(eq + 1)) == value) continue;  // already this value: the line stays as it was
            const std::string comment = hash == std::string::npos ? "" : "  " + line.substr(hash);
            line = key + "=" + value + comment;
        }
    }
    for (size_t i = 0; i < g.items.size(); ++i) {
        if (written[i] || g.index[i] < 0) continue;
        if (g.items[i].choices[size_t(g.index[i])].value == g.at_start[i]) continue;  // unchanged: left out
        lines.push_back(g.items[i].key + "=" + g.items[i].choices[size_t(g.index[i])].value);
    }
    const std::string tmp = g.path + ".new";
    {
        std::ofstream out(tmp, std::ios::trunc);
        for (const auto& l : lines) out << l << '\n';
        if (!out) {
            LOGW("options: %s could not be written", tmp.c_str());
            return;
        }
    }
    if (std::rename(tmp.c_str(), g.path.c_str()) != 0) {
        LOGW("options: %s could not be replaced", g.path.c_str());
        return;
    }
    LOGI("options: settings saved to %s", g.path.c_str());
    for (const auto& [key, path] : g.mirrors)
        for (size_t i = 0; i < g.items.size(); ++i)
            if (g.items[i].key == key && g.index[i] >= 0)
                write_key(path, key, g.items[i].choices[size_t(g.index[i])].value);
}

void change(int dir) {
    Item& it = g.items[size_t(g.selected)];
    if (it.choices.empty()) return;
    int& i = g.index[size_t(g.selected)];
    if (i < 0) i = 0;
    const int n = int(it.choices.size());
    const int next = i + dir;
    if (next < 0 || next >= n) return;
    i = next;
    it.value = it.choices[size_t(i)].value;
    g.dirty = true;
    g.changed_at = std::chrono::steady_clock::now();
    LOGI("options: %s=%s%s", it.key.c_str(), it.value.c_str(), it.live ? "" : " (at the next start)");
    if (it.live && it.apply) it.apply(it.value);
}

void close() {
    g.open = false;
    g.wait_release = true;
    if (g.dirty) save();
    g.dirty = false;
    LOGI("options: closed");
}

}  // namespace

void init(const std::string& settings_path, std::vector<Item> items) {
    std::lock_guard lk(g_lock);
    g.path = settings_path;
    g.items = std::move(items);
    g.at_start.clear();
    g.index.clear();
    for (auto& it : g.items) {
        g.at_start.push_back(it.value);
        g.index.push_back(find_choice(it, it.value));
    }
}

void mirror(const std::string& key, const std::string& path) {
    std::lock_guard lk(g_lock);
    g.mirrors.emplace_back(key, path);
}

Pass update(const Buttons& b) {
    std::lock_guard lk(g_lock);
    const Buttons was = g.last;
    g.last = b;
    auto pressed = [](bool now, bool before) { return now && !before; };
    const bool combo = b.options && b.touchpad && !(was.options && was.touchpad);
    if (!g.open) {
        if (combo && !g.items.empty()) {
            g.open = true;
            LOGI("options: open");
            return Pass::OptionsOnly;
        }
        if (g.wait_release) {
            const bool any = b.options || b.touchpad || b.up || b.down || b.left || b.right || b.cross || b.circle;
            if (any) return Pass::None;
            g.wait_release = false;
        }
        return Pass::All;
    }
    if (combo || pressed(b.circle, was.circle)) {
        close();
        return Pass::None;
    }
    const int n = int(g.items.size());
    if (pressed(b.up, was.up)) g.selected = (g.selected + n - 1) % n;
    if (pressed(b.down, was.down)) g.selected = (g.selected + 1) % n;
    if (pressed(b.left, was.left)) change(-1);
    if (pressed(b.right, was.right)) change(+1);
    if (pressed(b.cross, was.cross)) {  // Cross steps forward and wraps to the first choice
        const int n = int(g.items[size_t(g.selected)].choices.size());
        const int i = g.index[size_t(g.selected)];
        if (i < 0) change(0);                 // a value none of the choices has: the first choice
        else if (i + 1 >= n) { if (n > 1) change(1 - n); }  // the last choice: back to the first
        else change(+1);
    }
    return Pass::None;
}

bool is_open() {
    std::lock_guard lk(g_lock);
    return g.open;
}

View view() {
    std::lock_guard lk(g_lock);
    View v;
    v.selected = g.selected;
    for (size_t i = 0; i < g.items.size(); ++i) {
        const Item& it = g.items[i];
        Row r;
        r.label = it.label;
        const int c = g.index[i];
        r.value = c >= 0 ? it.choices[size_t(c)].text : it.value;
        r.can_left = c > 0;
        r.can_right = c + 1 < int(it.choices.size());
        r.pending = !it.live && it.value != g.at_start[i];
        v.restart = v.restart || r.pending;
        if (int(i) == g.selected) v.help = it.help;
        v.rows.push_back(std::move(r));
    }
    return v;
}

int count() {
    std::lock_guard lk(g_lock);
    return int(g.items.size());
}

std::string key(int row) {
    std::lock_guard lk(g_lock);
    return row >= 0 && row < int(g.items.size()) ? g.items[size_t(row)].key : std::string();
}

// The game's menu writes its rows' names in title case ("Dynamic Shadows") and their values in
// capitals ("ON", "HIGH"); the title's rows are written the same way there.
std::string label(int row) {
    std::lock_guard lk(g_lock);
    if (row < 0 || row >= int(g.items.size())) return {};
    std::string l = g.items[size_t(row)].label;
    static const char* const kSmall[] = {"a", "an", "and", "in", "of", "on", "the", "to"};
    bool start = true;
    for (size_t i = 0; i < l.size(); ++i) {
        if (l[i] == ' ' || l[i] == '-') {
            start = true;
            continue;
        }
        if (!start) continue;
        start = false;
        size_t end = l.find_first_of(" -", i);
        const std::string word = l.substr(i, end == std::string::npos ? std::string::npos : end - i);
        bool small = i > 0 && l[i - 1] == ' ';
        if (small) {
            small = false;
            for (const char* w : kSmall) small = small || word == w;
        }
        if (!small && l[i] >= 'a' && l[i] <= 'z') l[i] = char(l[i] - 'a' + 'A');
    }
    return l;
}

// The game's menu draws a row's label from the left and its value from the right on one line, in
// fonts about 26 and 33 pixels a character wide on its 1920-pixel layout, between x 666 and 1850: a
// value longer than the room its label leaves ran into the label (the console, "FSR1 EASU + RCAS
// (RESTART)" over "Upscaling Filter"). So the longest of these that fits: the choice's text, its
// shorter menu text, each with "(restart)" while the change waits for the next start, then the
// shorter text alone (the panel still says which changes wait).
std::string value(int row) {
    std::lock_guard lk(g_lock);
    if (row < 0 || row >= int(g.items.size())) return {};
    const Item& it = g.items[size_t(row)];
    const int c = g.index[size_t(row)];
    const std::string full = c >= 0 ? it.choices[size_t(c)].text : it.value;
    const std::string brief = c >= 0 && !it.choices[size_t(c)].menu.empty() ? it.choices[size_t(c)].menu : full;
    const bool restart = !it.live && it.value != g.at_start[size_t(row)];
    const int room = (1850 - 666 - 48 - 26 * int(it.label.size())) / 33;
    std::vector<std::string> tries;
    if (restart) tries = {full + " (restart)", brief + " (restart)", brief};
    else tries = {full, brief};
    std::string v = tries.back();
    for (const auto& t : tries)
        if (int(t.size()) <= room) {
            v = t;
            break;
        }
    for (char& ch : v)
        if (ch >= 'a' && ch <= 'z') ch = char(ch - 'a' + 'A');
    return v;
}

void step(int row, int dir) {
    std::lock_guard lk(g_lock);
    if (row < 0 || row >= int(g.items.size()) || dir == 0) return;
    Item& it = g.items[size_t(row)];
    const int n = int(it.choices.size());
    if (n == 0) return;
    int& i = g.index[size_t(row)];
    const int from = i < 0 ? 0 : i;
    i = ((from + (dir > 0 ? 1 : -1)) % n + n) % n;
    it.value = it.choices[size_t(i)].value;
    g.dirty = true;
    g.changed_at = std::chrono::steady_clock::now();
    LOGI("options: %s=%s%s (the game's menu)", it.key.c_str(), it.value.c_str(), it.live ? "" : " (at the next start)");
    if (it.live && it.apply) it.apply(it.value);
}

void save_if_changed() {
    std::lock_guard lk(g_lock);
    if (!g.dirty || g.open) return;  // the open panel saves when it closes
    // Two seconds after the last change: a run of presses is one write
    if (std::chrono::steady_clock::now() - g.changed_at < std::chrono::seconds(2)) return;
    save();
    g.dirty = false;
}

}  // namespace lcs::options
