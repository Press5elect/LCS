// PS5_GTALCS - the iOS build's Foundation: the host classes other HLE files build objects with.
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#pragma once

#include "ios/objc.h"

#include <functional>
#include <string>
#include <vector>

namespace lcs::ios::foundation {

using objc::id;

void init();  // the class tree and the methods; before the game is loaded

// NSString: {isa, flags, chars (guest), length}, the layout of the compiler's constant strings.
id make_string(const std::string& utf8);
std::string string_of(id s);       // "" for nil; any object's description otherwise
bool is_string(id o);
std::string describe(id o);        // what %@ prints
id make_number_int(s64 v);
id make_number_double(double v);
id make_number_bool(bool v);
id make_array(const std::vector<id>& items);
std::vector<id> array_items(id a);
id make_dict();
void dict_set(id d, id key, id value);
id dict_get(id d, id key);
id make_data(const void* p, size_t n);

// Guest paths the game sees (its bundle, its sandbox's folders).
extern const char* const kBundlePath;     // /var/containers/Bundle/Application/LCS/lcs.app
extern const char* const kHomePath;       // /var/mobile/Containers/Data/Application/LCS
// Where the host keeps them (set by the program before init).
void set_host_dirs(const std::string& bundle, const std::string& home);
const std::string& host_bundle_dir();
const std::string& host_home_dir();

// The run loop's queued work (performSelectorOnMainThread, NSOperationQueue mainQueue, timers,
// dispatch_async to the main queue): run by the main loop once a frame.
void post_main(std::function<void()> fn);
void run_main_queue();

}  // namespace lcs::ios::foundation
