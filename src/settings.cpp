// NOLINTBEGIN: also built into the web page (web/src/blot_settings.cpp), whose lint rules are not this file's.
#include "settings.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>

namespace fs = std::filesystem;

namespace {

std::string trim(std::string s) {
    auto ws = [](unsigned char c) { return std::isspace(c); };
    s.erase(s.begin(), std::find_if_not(s.begin(), s.end(), ws));
    s.erase(std::find_if_not(s.rbegin(), s.rend(), ws).base(), s.end());
    return s;
}

std::string key_of(const std::string& line) {
    auto eq = line.find('=');
    return eq == std::string::npos ? "" : trim(line.substr(0, eq));
}

std::map<std::string, std::string> config_values(const Settings& s) {
    std::ostringstream sat;
    sat << s.saturation;
    return {{"folder", s.folder}, {"interval", std::to_string(s.interval)}, {"scan", std::to_string(s.scan)},
            {"fit", s.fit}, {"saturation", sat.str()}, {"orientation", s.orientation}, {"flip", s.flip ? "1" : "0"}};
}

void write_atomic(const fs::path& path, const std::string& text) {
    fs::path tmp = path;
    tmp += ".tmp";
    std::ofstream(tmp) << text;
    fs::rename(tmp, path);
}

}  // namespace

fs::path state_dir() {
    const char* s = getenv("BLOT_STATE");
    return s ? s : "/var/lib/blot";
}

fs::path config_path() {
    const char* c = getenv("BLOT_CONFIG");
    return c ? c : "/etc/blot/blot.conf";
}

bool is_config_key(const std::string& kv) { return config_values(Settings{}).count(key_of(kv)) > 0; }

bool apply_setting(Settings& s, const std::string& kv) {
    auto eq = kv.find('=');
    if (eq == std::string::npos) return false;
    std::string k = trim(kv.substr(0, eq)), v = trim(kv.substr(eq + 1));
    try {
        size_t used = 0;
        auto whole_int = [&] { int n = std::stoi(v, &used); return used == v.size() ? n : throw std::invalid_argument(v); };
        if (k == "folder" && !v.empty()) s.folder = v;
        else if (k == "interval") s.interval = std::max(30, whole_int());
        else if (k == "scan") s.scan = std::max(0, whole_int());
        else if (k == "fit" && (v == "blur" || v == "crop")) s.fit = v;
        else if (k == "saturation") s.saturation = std::clamp(std::stof(v), 0.f, 1.f);
        else if (k == "orientation" && (v == "landscape" || v == "portrait")) s.orientation = v;
        else if (k == "flip" && (v == "0" || v == "1")) s.flip = v == "1";
        else if (k == "mode" && (v == "folder" || v == "single")) s.mode = v;
        else if (k == "single") s.single = v;
        else return false;
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

Settings load_settings(std::vector<std::string>* errors) {
    Settings s;
    std::ifstream conf(config_path());
    int n = 0;
    for (std::string line; std::getline(conf, line);) {
        n++;
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        if ((!is_config_key(line) || !apply_setting(s, line)) && errors)
            errors->push_back(config_path().string() + ":" + std::to_string(n) + ": ignored \"" + line + "\"");
    }
    std::ifstream state(state_dir() / "state");
    for (std::string line; std::getline(state, line);)
        if (!is_config_key(line)) apply_setting(s, line);
    return s;
}

std::string format_settings(const Settings& s) {
    std::ostringstream o;
    for (auto& [k, v] : config_values(s)) o << k << '=' << v << '\n';
    o << "mode=" << s.mode << "\nsingle=" << s.single << '\n';
    return o.str();
}

void save_config(const Settings& s) {
    auto values = config_values(s);
    std::ostringstream out;
    std::ifstream in(config_path());
    for (std::string line; std::getline(in, line);) {
        std::string t = trim(line), k = key_of(t);
        if (!t.empty() && t[0] != '#' && values.count(k)) {
            out << k << '=' << values[k] << '\n';
            values.erase(k);
        } else {
            out << line << '\n';
        }
    }
    for (auto& [k, v] : values) out << k << '=' << v << '\n';  // keys the file didn't have yet
    write_atomic(config_path(), out.str());
}

void save_state(const Settings& s) {
    fs::create_directories(state_dir());
    write_atomic(state_dir() / "state", "mode=" + s.mode + "\nsingle=" + s.single + "\n");
}
// NOLINTEND
