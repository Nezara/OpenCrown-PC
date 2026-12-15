#include "custom_sprite.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#endif

namespace dcp::formats::custom_sprite {

namespace {

#ifdef _WIN32
std::wstring wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
#define DCP_PATH(p) std::filesystem::path(wide(p))
#else
#define DCP_PATH(p) (p)
#endif

bool fail(std::string* err, const std::string& msg) {
    if (err) *err = msg;
    return false;
}

}  // namespace

const char* class_folder(int game_class) {
    static const char* const kNames[6] = {"Fighter", "Amazon", "Elf", "Dwarf", "Sorceress", "Wizard"};
    return game_class >= 0 && game_class < 6 ? kNames[game_class] : nullptr;
}

bool read_manifest(const std::string& path, Manifest& m, std::string* err) {
    std::ifstream f(DCP_PATH(path));
    if (!f) return fail(err, "cannot open " + path);
    m = Manifest{};
    m.version = 0;
    std::string line;
    int ln = 0;
    while (std::getline(f, line)) {
        ++ln;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream s(line);
        std::string key;
        if (!(s >> key) || key[0] == '#') continue;
        auto bad = [&] { return fail(err, path + " line " + std::to_string(ln) + ": bad '" + key + "' line"); };
        if (key == "version") {
            if (!(s >> m.version)) return bad();
        } else if (key == "class") {
            if (!(s >> m.cls)) return bad();
        } else if (key == "base_colour") {
            if (!(s >> m.base_colour) || m.base_colour < 0 || m.base_colour > 4) return bad();
        } else if (key == "page") {
            Page p;
            if (!(s >> p.child >> p.y >> p.w >> p.h) || p.child < 0 || p.y < 0 || p.w <= 0 || p.h <= 0) return bad();
            m.pages.push_back(p);
        }  // unknown keys: ignored (newer writers)
    }
    if (m.version != 1) return fail(err, path + ": unsupported version " + std::to_string(m.version));
    if (m.cls.empty()) return fail(err, path + ": no class");
    if (m.pages.empty()) return fail(err, path + ": no pages");
    return true;
}

bool write_manifest(const std::string& path, const Manifest& m, std::string* err) {
    std::ofstream f(DCP_PATH(path), std::ios::binary | std::ios::trunc);
    if (!f) return fail(err, "cannot write " + path);
    f << "version " << m.version << "\nclass " << m.cls << "\nbase_colour " << m.base_colour << "\n";
    for (const auto& p : m.pages) f << "page " << p.child << " " << p.y << " " << p.w << " " << p.h << "\n";
    f.flush();
    if (!f) return fail(err, "write failed: " + path);
    return true;
}

}  // namespace dcp::formats::custom_sprite
