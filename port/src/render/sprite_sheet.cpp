#include "sprite_sheet.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#include "formats/cpk.h"
#include "formats/custom_sprite.h"
#include "formats/ftx.h"
#include "formats/png_io.h"
#include "render/bc7_codec.h"

namespace dcp::render {
namespace {

namespace fs = std::filesystem;

struct Diff { size_t off; uint8_t orig[16]; };
struct Child { int w = 0, h = 0; size_t tag_off = 0; std::vector<Diff> diffs; };
struct Tables { std::map<int, Child> body; };              // body child -> layout of the colour-00 texture
using Atlases = std::map<int, std::vector<uint8_t>>;       // body child -> linear BC7

struct ClassSlot {
    // worker only
    bool tables_tried = false;
    std::string stamp, why;
    // published (g.mu)
    std::shared_ptr<const Tables> tables;
    std::shared_ptr<const Atlases> built;
    int state = 0;
};

struct State {
    std::mutex mu;  // published fields + queue; held only for lookups and pointer swaps
    std::condition_variable cv;
    std::set<int> pending;
    bool worker = false;
    std::string app0, root;
    ClassSlot cls[6];
    std::atomic<uint64_t> gen{1};
    std::atomic<bool> odd_tag{false};  // a body texture whose tag is not at linear 0 (not seen in the game's files)
    std::unique_ptr<formats::CpkArchive> cpk;  // worker only
} g;

constexpr uint32_t kCacheMagic = 0x4353434f, kCacheVersion = 1;  // "OCSC"

fs::path path_of(const std::string& utf8) {
#ifdef _WIN32
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, w.data(), n);
    return fs::path(w);
#else
    return fs::path(utf8);
#endif
}

double ms_since(std::chrono::steady_clock::time_point a) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
}

uint64_t hash64(const uint8_t* p, size_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        std::memcpy(&v, p + i, 8);
        h = (h ^ v) * 0x100000001b3ull;
    }
    for (; i < n; ++i) h = (h ^ p[i]) * 0x100000001b3ull;
    return h ^ n;
}

bool read_bytes(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0) return false;
    f.seekg(0);
    out.resize(size_t(n));
    return n == 0 || bool(f.read(reinterpret_cast<char*>(out.data()), n));
}

std::vector<uint8_t> read_cpk(const std::string& name) {
    if (!g.cpk) g.cpk = std::make_unique<formats::CpkArchive>(fs::path(g.app0) / "DRACRO.CPK");
    const formats::CpkEntry* e = g.cpk->find(name);
    if (!e) throw std::runtime_error("no " + name + " in DRACRO.CPK");
    return g.cpk->read(*e);
}

std::string ftx_name(int cls, int colour) {
    char b[64];
    std::snprintf(b, sizeof b, "player/%s%02d.ftx", formats::custom_sprite::class_folder(cls), colour);
    return b;
}

// Linear body atlases of one colour file.
Atlases body_atlases(int cls, const std::vector<uint8_t>& file) {
    Atlases a;
    for (const auto& t : formats::parse_ftx(file))
        if (t.index == 0 && sprite_body_child(cls, int(t.chunk))) a[int(t.chunk)] = formats::ftx_detile(t);
    return a;
}

// Where the tag (hle/custom_colours writes it over the first 16 tiled pixel bytes) lands after detiling, and the
// blocks it changes. Worker.
void load_tables(int cls) {
    auto t0 = std::chrono::steady_clock::now();
    auto file = read_cpk(ftx_name(cls, 0));
    std::vector<uint8_t> tagged = file;
    auto tex = formats::parse_ftx(file), ttex = formats::parse_ftx(tagged);
    auto tb = std::make_shared<Tables>();
    for (size_t i = 0; i < tex.size() && i < ttex.size(); ++i) {
        const auto& t = tex[i];
        const int child = int(t.chunk);
        if (t.index != 0 || !sprite_body_child(cls, child) || t.pixels.size() < 16) continue;
        uint8_t tag[16];
        sprite_sheet_tag(tag, cls, child);
        std::memcpy(const_cast<uint8_t*>(ttex[i].pixels.data()), tag, 16);
        auto lin = formats::ftx_detile(t), tl = formats::ftx_detile(ttex[i]);
        if (lin.size() != tl.size() || lin.size() % 16) continue;
        Child c{int(t.tex.width()), int(t.tex.height()), SIZE_MAX, {}};
        for (size_t off = 0; off + 16 <= lin.size(); off += 16)
            if (std::memcmp(lin.data() + off, tl.data() + off, 16)) {
                Diff d{off, {}};
                std::memcpy(d.orig, lin.data() + off, 16);
                c.diffs.push_back(d);
                if (!std::memcmp(tl.data() + off, tag, 16)) c.tag_off = off;
            }
        if (c.tag_off == SIZE_MAX) {
            std::fprintf(stderr, "custom_sprite: %s child %d: tag not found after detiling; skipped\n",
                         formats::custom_sprite::class_folder(cls), child);
            continue;
        }
        if (c.tag_off) g.odd_tag = true;
        tb->body[child] = std::move(c);
    }
    std::string sizes;
    for (auto& [child, c] : tb->body) sizes += " " + std::to_string(child) + ":" + std::to_string(c.w) + "x" + std::to_string(c.h);
    std::fprintf(stderr, "custom_sprite: %s body atlases%s (%.0f ms)\n", formats::custom_sprite::class_folder(cls), sizes.c_str(),
                 ms_since(t0));
    std::lock_guard<std::mutex> lk(g.mu);
    g.cls[cls].tables = std::move(tb);
    ++g.gen;  // re-upload what went up before the tables (tag block blanked)
}

struct Key { uint64_t png_size, png_mtime, png_hash, txt_hash, base_hash; };

// The cache holds the blocks that differ from the base colour's atlas.
bool load_cache(const fs::path& p, const Key& k, const formats::custom_sprite::Manifest& m, Atlases& a, size_t* changed) {
    std::vector<uint8_t> b;
    if (!read_bytes(p, b)) return false;
    size_t at = 0;
    auto get = [&](void* dst, size_t n) {
        if (at + n > b.size()) return false;
        std::memcpy(dst, b.data() + at, n);
        at += n;
        return true;
    };
    uint32_t magic, ver, npages;
    Key ck;
    if (!get(&magic, 4) || !get(&ver, 4) || magic != kCacheMagic || ver != kCacheVersion || !get(&ck, sizeof ck) ||
        std::memcmp(&ck, &k, sizeof k) || !get(&npages, 4) || npages != m.pages.size())
        return false;
    Atlases out = a;
    *changed = 0;
    for (uint32_t i = 0; i < npages; ++i) {
        int32_t child, w, h;
        uint32_t n;
        if (!get(&child, 4) || !get(&w, 4) || !get(&h, 4) || !get(&n, 4)) return false;
        auto it = out.find(child);
        if (it == out.end() || size_t(w) * size_t(h) != it->second.size()) return false;
        const uint32_t blocks = uint32_t(w / 4) * uint32_t(h / 4);
        for (uint32_t j = 0; j < n; ++j) {
            uint32_t idx;
            if (!get(&idx, 4) || idx >= blocks || !get(it->second.data() + size_t(idx) * 16, 16)) return false;
        }
        *changed += n;
    }
    a = std::move(out);
    return true;
}

void write_cache(const fs::path& p, const Key& k, const std::map<int, std::vector<uint32_t>>& changed, const Atlases& a,
                 const std::map<int, std::pair<int, int>>& sizes) {
    std::vector<uint8_t> b;
    auto put = [&](const void* src, size_t n) { b.insert(b.end(), static_cast<const uint8_t*>(src), static_cast<const uint8_t*>(src) + n); };
    const uint32_t magic = kCacheMagic, ver = kCacheVersion, npages = uint32_t(changed.size());
    put(&magic, 4), put(&ver, 4), put(&k, sizeof k), put(&npages, 4);
    for (auto& [child, list] : changed) {
        const int32_t c = child, w = sizes.at(child).first, h = sizes.at(child).second;
        const uint32_t n = uint32_t(list.size());
        put(&c, 4), put(&w, 4), put(&h, 4), put(&n, 4);
        const auto& d = a.at(child);
        for (uint32_t idx : list) put(&idx, 4), put(d.data() + size_t(idx) * 16, 16);
    }
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f || !f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()))) {
            std::fprintf(stderr, "custom_sprite: cannot write the cache %s\n", tmp.string().c_str());
            return;
        }
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec) std::fprintf(stderr, "custom_sprite: cannot write the cache: %s\n", ec.message().c_str());
}

// Sheet pixels -> BC7: blocks equal to the base atlas keep its bytes, the rest is encoded (mode 6), on all cores.
std::vector<uint32_t> encode_page(const formats::Image& img, int y0, std::vector<uint8_t>& atlas, int w, int h) {
    const int bw = w / 4, bh = h / 4;
    std::vector<uint8_t> changed(size_t(bw) * bh);
    std::atomic<int> next{0};
    auto work = [&] {
        uint8_t px[64], dec[64];
        for (int by; (by = next++) < bh;)
            for (int bx = 0; bx < bw; ++bx) {
                for (int r = 0; r < 4; ++r)
                    std::memcpy(px + 16 * r, img.rgba.data() + (size_t(y0 + by * 4 + r) * img.w + size_t(bx) * 4) * 4, 16);
                uint8_t* blk = atlas.data() + (size_t(by) * bw + bx) * 16;
                if (!bc7_decode_block(blk, dec)) std::memset(dec, 0, 64);  // reserved mode decodes to zero
                if (!std::memcmp(px, dec, 64)) continue;
                bc7_encode_block(px, blk);
                changed[size_t(by) * bw + bx] = 1;
            }
    };
    const int n = std::clamp(int(std::thread::hardware_concurrency()), 1, 16);
    std::vector<std::thread> ts;
    for (int i = 1; i < n; ++i) ts.emplace_back(work);
    work();
    for (auto& t : ts) t.join();
    std::vector<uint32_t> list;
    for (size_t i = 0; i < changed.size(); ++i)
        if (changed[i]) list.push_back(uint32_t(i));
    return list;
}

void publish(int cls, std::shared_ptr<const Atlases> built, int state) {
    std::lock_guard<std::mutex> lk(g.mu);
    ClassSlot& s = g.cls[cls];
    const bool bump = s.built != built;
    s.built = std::move(built), s.state = state;
    if (bump) ++g.gen;
}

void no_sheet(int cls, const std::string& why) {
    ClassSlot& s = g.cls[cls];
    if (s.why != why) {
        s.why = why;
        std::fprintf(stderr, "custom_sprite: %s: %s; default look (colour 00)\n", formats::custom_sprite::class_folder(cls), why.c_str());
    }
    publish(cls, nullptr, -1);
}

uint64_t mtime_of(const fs::path& p) {
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    return ec ? 0 : uint64_t(t.time_since_epoch().count());
}

void process(int cls) {
    ClassSlot& s = g.cls[cls];
    const char* name = formats::custom_sprite::class_folder(cls);
    if (!s.tables_tried) {
        s.tables_tried = true;
        try {
            load_tables(cls);
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "custom_sprite: %s: class data not loaded: %s\n", name, ex.what());
        }
    }
    std::shared_ptr<const Tables> tables;
    {
        std::lock_guard<std::mutex> lk(g.mu);
        tables = s.tables;
    }
    if (!tables || tables->body.empty()) return no_sheet(cls, "no class data");
    const std::string dir = g.root + "/CustomSprite/" + name;
    const fs::path png = path_of(dir + "/sheet.png"), txt = path_of(dir + "/sheet.txt"), cache = path_of(dir + "/sheet.cache");
    std::error_code ec;
    const bool have_png = fs::is_regular_file(png, ec), have_txt = fs::is_regular_file(txt, ec);
    if (!have_png || !have_txt) {
        s.stamp.clear();
        return no_sheet(cls, std::string("no ") + (have_png ? "sheet.txt" : "sheet.png") + " in " + dir);
    }
    const uint64_t png_size = fs::file_size(png, ec), png_mtime = mtime_of(png);
    const std::string stamp = std::to_string(png_size) + " " + std::to_string(png_mtime) + " " + std::to_string(fs::file_size(txt, ec)) +
                              " " + std::to_string(mtime_of(txt));
    if (stamp == s.stamp) return;  // unchanged since the last check
    s.stamp = stamp;
    const auto t0 = std::chrono::steady_clock::now();
    try {
        formats::custom_sprite::Manifest m;
        std::string err;
        if (!formats::custom_sprite::read_manifest(dir + "/sheet.txt", m, &err)) return no_sheet(cls, "sheet.txt: " + err);
        if (_stricmp(m.cls.c_str(), name)) return no_sheet(cls, "sheet.txt is for class " + m.cls);
        std::vector<uint8_t> png_bytes, txt_bytes;
        if (!read_bytes(png, png_bytes) || !read_bytes(txt, txt_bytes)) return no_sheet(cls, "cannot read sheet.png / sheet.txt");
        formats::Image img;  // decoded only when the cache does not match; the size from IHDR
        auto be32 = [&](size_t o) { return int(uint32_t(png_bytes[o]) << 24 | uint32_t(png_bytes[o + 1]) << 16 | uint32_t(png_bytes[o + 2]) << 8 | png_bytes[o + 3]); };
        if (png_bytes.size() < 33 || std::memcmp(png_bytes.data(), "\x89PNG\r\n\x1a\n", 8) || std::memcmp(png_bytes.data() + 12, "IHDR", 4))
            return no_sheet(cls, "sheet.png is not a PNG");
        img.w = be32(16), img.h = be32(20);
        std::map<int, std::pair<int, int>> sizes;
        for (auto& [child, c] : tables->body) sizes[child] = {c.w, c.h};
        std::set<int> seen;
        for (const auto& p : m.pages) {
            auto it = sizes.find(p.child);
            char b[160];
            if (it == sizes.end() || !seen.insert(p.child).second) {
                std::snprintf(b, sizeof b, "sheet.txt page for child %d: not a body atlas (or twice)", p.child);
                return no_sheet(cls, b);
            }
            if (p.w != it->second.first || p.h != it->second.second || p.y + p.h > img.h || p.w > img.w) {
                std::snprintf(b, sizeof b, "page %d is %dx%d at y %d, the atlas is %dx%d (sheet %dx%d)", p.child, p.w, p.h, p.y,
                              it->second.first, it->second.second, img.w, img.h);
                return no_sheet(cls, b);
            }
        }
        if (seen.size() != sizes.size()) return no_sheet(cls, "sheet.txt does not list every body atlas");
        auto base_file = read_cpk(ftx_name(cls, m.base_colour));
        Atlases a = body_atlases(cls, base_file);
        for (auto& [child, wh] : sizes) {
            auto it = a.find(child);
            if (it == a.end() || it->second.size() != size_t(wh.first) * size_t(wh.second))
                return no_sheet(cls, "colour " + std::to_string(m.base_colour) + " has another atlas layout");
        }
        const Key key{png_size, png_mtime, hash64(png_bytes.data(), png_bytes.size()), hash64(txt_bytes.data(), txt_bytes.size()),
                      hash64(base_file.data(), base_file.size())};
        const double prep_ms = ms_since(t0);
        size_t changed = 0;
        const char* how = "from sheet.cache";
        double enc_ms = 0, dec_ms = 0;
        if (!load_cache(cache, key, m, a, &changed)) {
            how = "encoded";
            const int iw = img.w, ih = img.h;
            if (!formats::png_decode(png_bytes, img, &err)) return no_sheet(cls, "sheet.png: " + err);
            if (img.w != iw || img.h != ih || img.rgba.size() != size_t(img.w) * size_t(img.h) * 4) return no_sheet(cls, "sheet.png: bad size");
            dec_ms = ms_since(t0) - prep_ms;
            const auto te = std::chrono::steady_clock::now();
            std::map<int, std::vector<uint32_t>> lists;
            for (const auto& p : m.pages) {
                lists[p.child] = encode_page(img, p.y, a[p.child], p.w, p.h);
                changed += lists[p.child].size();
            }
            enc_ms = ms_since(te);
            write_cache(cache, key, lists, a, sizes);
        }
        s.why.clear();
        std::fprintf(stderr, "custom_sprite: %s sheet ready (%s; base colour %02d, %zu changed blocks; files %.0f ms, "
                     "PNG decode %.0f ms, encode %.0f ms, total %.0f ms)\n", name, how, m.base_colour, changed, prep_ms, dec_ms, enc_ms, ms_since(t0));
        publish(cls, std::make_shared<const Atlases>(std::move(a)), 1);
    } catch (const std::exception& ex) {
        no_sheet(cls, std::string("error: ") + ex.what());
    }
}

void worker() {
    for (;;) {
        int cls;
        {
            std::unique_lock<std::mutex> lk(g.mu);
            g.cv.wait(lk, [] { return !g.pending.empty(); });
            cls = *g.pending.begin();
            g.pending.erase(g.pending.begin());
        }
        process(cls);
    }
}

std::unique_lock<std::mutex> timed_lock(const char* where) {
    auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(g.mu);
    if (const double w = ms_since(t0); w > 5) std::fprintf(stderr, "custom_sprite: waited %.0f ms for a lock (%s)\n", w, where);
    return lk;
}

void post(int cls) {  // g.mu held
    g.pending.insert(cls);
    if (!g.worker) {
        g.worker = true;
        std::thread(worker).detach();
    }
    g.cv.notify_one();
}

}  // namespace

void sprite_sheet_init(const std::string& app0, const std::string& root) {
    std::lock_guard<std::mutex> lk(g.mu);
    g.app0 = app0, g.root = root;
}

void sprite_sheet_prepare(int game_class) {
    if (game_class < 0 || game_class > 5) return;
    auto lk = timed_lock("prepare");
    if (!g.root.empty()) post(game_class);
}

int sprite_sheet_state(int game_class) {
    if (game_class < 0 || game_class > 5) return -1;
    std::string root;
    {
        auto lk = timed_lock("state");
        if (g.cls[game_class].state) return g.cls[game_class].state;
        root = g.root;
    }
    std::error_code ec;
    return fs::is_regular_file(path_of(root + "/CustomSprite/" + formats::custom_sprite::class_folder(game_class) + "/sheet.png"), ec) ? 0 : -1;
}

uint64_t sprite_sheet_generation() { return g.gen.load(); }

bool sprite_sheet_apply(uint8_t* data, size_t size, int width, int height, bool bc7) {
    if (!bc7 || size < 16 || width < 256 || height < 256) return false;
    auto is_tag = [&](size_t at) {
        return at + 16 <= size && !std::memcmp(data + at, kSpriteTagHead, 12) && data[at + 14] == kSpriteTagEnd[0] &&
               data[at + 15] == kSpriteTagEnd[1] && data[at + 12] < 6 && sprite_body_child(data[at + 12], data[at + 13]);
    };
    size_t at = SIZE_MAX;
    if (is_tag(0)) at = 0;
    else if (g.odd_tag.load()) {
        auto lk = timed_lock("tag lookup");
        for (auto& s : g.cls)
            if (s.tables)
                for (auto& [child, c] : s.tables->body)
                    if (c.w == width && c.h == height && is_tag(c.tag_off)) at = c.tag_off;
    }
    if (at == SIZE_MAX) return false;
    const auto t0 = std::chrono::steady_clock::now();
    const int cls = data[at + 12], child = data[at + 13];
    std::shared_ptr<const Tables> tables;
    std::shared_ptr<const Atlases> built;
    {
        auto lk = timed_lock("upload");
        tables = g.cls[cls].tables, built = g.cls[cls].built;
        if (!tables) post(cls);
    }
    const char* name = formats::custom_sprite::class_folder(cls);
    const char* how;
    if (built && built->count(child) && built->at(child).size() == size) {
        std::memcpy(data, built->at(child).data(), size);
        how = "custom sprite";
    } else if (const Child* c = tables && tables->body.count(child) ? &tables->body.at(child) : nullptr;
               c && c->w == width && c->h == height && c->tag_off == at) {
        for (const Diff& d : c->diffs)
            if (d.off + 16 <= size) std::memcpy(data + d.off, d.orig, 16);
        how = "colour 00 (no sheet)";
    } else {
        std::memset(data + at, 0, 16);
        how = "tag blanked, class data not loaded yet";
    }
    std::fprintf(stderr, "custom_sprite: %s atlas %d %dx%d: %s (generation %llu) in %.1f ms\n", name, child, width, height, how,
                 (unsigned long long)g.gen.load(), ms_since(t0));
    return true;
}

}  // namespace dcp::render
