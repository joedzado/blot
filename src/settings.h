#pragma once
// NOLINTBEGIN: also built into the web page (web/src/blot_settings.cpp), whose lint rules are not this file's.
#include <filesystem>
#include <string>
#include <vector>

// Config is key=value lines in $BLOT_CONFIG (default /etc/blot/blot.conf), meant to
// be edited or replaced by hand (`scp blot.conf pi:/etc/blot/blot.conf`). Saving
// updates values in place, keeping comments and layout.
// Runtime state (single photo vs. slideshow) lives separately in
// $BLOT_STATE/state (default /var/lib/blot/state) so replacing the config
// never clobbers it.
struct Settings {
    // config
    std::string folder = "/var/lib/blot/photos";
    int interval = 300;  // seconds per photo
    int scan = 30;       // seconds between checks for new photos; 0 = off
    std::string fit = "blur";  // blur | crop
    float saturation = 0.5f;
    std::string orientation = "landscape";  // landscape | portrait: how the frame hangs
    bool flip = false;                      // frame is mounted upside down
    // state
    std::string mode = "folder";  // folder | single
    std::string single;           // photo shown in single mode
};

std::filesystem::path state_dir();
std::filesystem::path config_path();

// Problems in the config file (bad keys or values) are appended to `errors`;
// those lines keep their defaults.
Settings load_settings(std::vector<std::string>* errors = nullptr);
void save_config(const Settings& s);
void save_state(const Settings& s);
// Apply one "key=value"; false if the key or value is invalid.
bool apply_setting(Settings& s, const std::string& kv);
bool is_config_key(const std::string& kv);
std::string format_settings(const Settings& s);
// NOLINTEND
