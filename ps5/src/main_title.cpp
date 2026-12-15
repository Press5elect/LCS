// PS5_GTALCS - the console title (PPSA99253): one eboot for both versions of the game. It looks
// for the player's files and starts the one it finds:
//   the iOS game (main_ios_ps5.cpp): an IPA, lcs.app or Payload/lcs.app
//   the Android game (main_ps5.cpp): an APK and its two OBB files
// in the title's own game/ folder first (/data/homebrew/PPSA99253/game/, the title reads it as
// /app0/game/), then in each game's own folders as before (/data/lcs-ios/, /data/lcs/ and the same
// on USB drives). Saves, settings and the boot log stay in /data/lcs-ios/ and /data/lcs/.
//
// With both games there, the iOS one starts, unless the Game setting (Options > Display >
// Enhancements, game=android in settings.txt) says otherwise: the setting in whichever settings
// file was written last counts. With neither, the iOS path shows where the files go.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "platform.h"

#include <ps5platform/fp.h>

#include <dirent.h>
#include <sys/stat.h>

#include <fstream>
#include <string>
#include <vector>

int lcs_android_main(const std::string& game_dir, const std::string& note);
int lcs_ios_main(const std::string& game_dir, const std::string& note);

// Both games found: the options get the Game row (core/options_items.h)
bool lcs_both_games = false;

// The PC test of this file (tests: a folder standing in for the console's root); empty on the console
#ifndef LCS_TITLE_ROOT
#define LCS_TITLE_ROOT ""
#endif

namespace {

std::string at(const char* path) { return std::string(LCS_TITLE_ROOT) + path; }

bool is_dir(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
bool is_file(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool has_suffix(const std::string& dir, const char* a, const char* b) {
    bool found = false;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            const std::string n = e->d_name;
            for (const char* s : {a, b}) {
                const std::string x = s;
                if (n.size() > x.size() && n.compare(n.size() - x.size(), x.size(), x) == 0) found = true;
            }
            if (found) break;
        }
        closedir(d);
    }
    return found;
}

bool has_ios(const std::string& dir) {
    return is_file(dir + "/lcs.app/lcs") || is_file(dir + "/Payload/lcs.app/lcs") || has_suffix(dir, ".ipa", ".IPA");
}
bool has_android(const std::string& dir) { return has_suffix(dir, ".apk", ".APK"); }

// The value of key in a settings file ("" if not there), and when the file was written
std::string setting(const std::string& path, const char* key, long long& mtime) {
    struct stat st;
    mtime = stat(path.c_str(), &st) == 0 ? (long long)st.st_mtime : -1;
    std::ifstream in(path);
    std::string line, value;
    while (std::getline(in, line)) {
        line = line.substr(0, line.find('#'));
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        auto trim = [](std::string v) {
            v.erase(0, v.find_first_not_of(" \t\r"));
            v.erase(v.find_last_not_of(" \t\r") + 1);
            return v;
        };
        if (trim(line.substr(0, eq)) == key) value = trim(line.substr(eq + 1));
    }
    return value;
}

}  // namespace

int main() {
    platform_init("LCS");
    ps5_fp_ieee();

    // The title's game/ folder: by its real path first (an IPA unpacks beside itself), then as /app0
    std::string game_dir;
    for (const char* d : {"/data/homebrew/PPSA99253/game", "/app0/game"})
        if (is_dir(at(d)) && (has_ios(at(d)) || has_android(at(d)))) {
            game_dir = at(d);
            break;
        }

    bool ios = false, android = false;
    if (!game_dir.empty()) {
        ios = has_ios(game_dir);
        android = has_android(game_dir);
    }
    for (const char* r : {"/data/lcs-ios", "/mnt/usb0/lcs-ios", "/mnt/usb1/lcs-ios", "/mnt/ext0/lcs-ios"})
        ios = ios || (is_dir(at(r)) && has_ios(at(r)));
    for (const char* r : {"/data/lcs", "/mnt/usb0/lcs", "/mnt/usb1/lcs", "/mnt/ext0/lcs"})
        android = android || (is_dir(at(r)) && has_android(at(r)));

    std::string note;
    bool run_android = android && !ios;
    if (ios && android) {
        lcs_both_games = true;
        long long ti = -1, ta = -1;
        const std::string gi = setting(at("/data/lcs-ios/settings.txt"), "game", ti);
        const std::string ga = setting(at("/data/lcs/settings.txt"), "game", ta);
        const std::string pick = ga.empty() ? gi : gi.empty() ? ga : (ta > ti ? ga : gi);
        run_android = pick == "android";
        note = std::string("both games found; the ") + (run_android ? "Android" : "iOS") + " one starts (Game setting: " +
               (pick.empty() ? "not set, iOS" : pick) + ")";
    } else {
        note = ios ? "the iOS game found" : android ? "the Android game found" : "no game found";
    }
    if (!game_dir.empty()) note += ", game folder " + game_dir;
    say("%s", note.c_str());
    return run_android ? lcs_android_main(game_dir, note) : lcs_ios_main(game_dir, note);
}
