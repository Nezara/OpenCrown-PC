#include "sheet.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>

#include <windows.h>

#include "formats/cpk.h"
#include "formats/ftx.h"
#include "custom_sprite/body_parts.h"

namespace dcp::sprite {

namespace fs = std::filesystem;
namespace cs = formats::custom_sprite;

namespace {

fs::path upath(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return fs::path(w);
}

struct Bits {
    std::vector<uint64_t> v;
    explicit Bits(size_t n) : v((n + 63) / 64, 0) {}
    void set(size_t i) { v[i >> 6] |= 1ull << (i & 63); }
    bool get(size_t i) const { return v[i >> 6] >> (i & 63) & 1; }
};

constexpr uint8_t kGuide[4] = {0xff, 0x00, 0xff, 0xff};

bool is_guide(const uint8_t* p) { return std::memcmp(p, kGuide, 4) == 0; }

// Calls fn(sheet_index, x, y) for each ring pixel (1 px outside the box) inside its page.
template <class F>
void for_ring(const ClassData& cd, const Box& b, F&& fn) {
    const PageData* pg = cd.page(b.child);
    auto at = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= pg->w || y >= pg->h) return;
        fn(size_t(pg->y + y) * size_t(cd.sheet_w) + size_t(x), x, y);
    };
    for (int x = b.x0 - 1; x <= b.x1; ++x) at(x, b.y0 - 1), at(x, b.y1);
    for (int y = b.y0; y < b.y1; ++y) at(b.x0 - 1, y), at(b.x1, y);
}

Bits coverage(const ClassData& cd, const std::vector<uint8_t>& owns) {
    Bits in(size_t(cd.sheet_w) * cd.sheet_h);
    for (size_t i = 0; i < cd.boxes.size(); ++i) {
        if (!owns[i]) continue;
        const Box& b = cd.boxes[i];
        for (int y = b.y0; y < b.y1; ++y) {
            size_t row = size_t(cd.sy0(b) + (y - b.y0)) * cd.sheet_w;
            for (int x = b.x0; x < b.x1; ++x) in.set(row + x);
        }
    }
    return in;
}

std::string trim(std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n"), e = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, e - a + 1);
}

}  // namespace

bool ClassData::body_slot(int slot) const {
    return std::find(body_slots.begin(), body_slots.end(), slot) != body_slots.end();
}

bool ClassData::ref_slot(int slot) const { return ref_index(slot) >= 0; }

int ClassData::ref_index(int child) const {
    for (size_t i = 0; i < ref_pages.size(); ++i)
        if (ref_pages[i].child == child) return int(i);
    return -1;
}

const PageData* ClassData::page(int child) const {
    for (const auto& p : pages)
        if (p.child == child) return &p;
    return nullptr;
}

std::vector<int> ClassData::pose_boxes(int motion) const {
    std::vector<uint8_t> seen(boxes.size(), 0);
    if (motion >= 0 && size_t(motion) < mbs.motions.size()) {
        const auto& mo = mbs.motions[motion];
        for (int t = 0; t < mo.track_count; ++t) {
            const auto& tr = mbs.tracks[mo.first_track + t];
            for (int f = 0; f < tr.frame_count; ++f) {
                const auto& cell = mbs.cells[mbs.frames[tr.first_frame + f].cell];
                for (uint32_t pi = 0; pi < cell.part_count; ++pi) {
                    const auto& p = mbs.parts[cell.first_part + pi];
                    if (p.untextured() || !body_slot(p.texture)) continue;
                    auto it = box_of_id.find(p.id);
                    if (it != box_of_id.end()) seen[size_t(it->second)] = 1;
                }
            }
        }
    }
    std::vector<int> out;
    for (size_t i = 0; i < seen.size(); ++i)
        if (seen[i]) out.push_back(int(i));
    return out;
}

std::vector<int> ClassData::playable_motions() const {
    std::vector<int> out;
    for (size_t m = 0; m < mbs.motions.size(); ++m)
        if (mbs.motions[m].track_count && !pose_boxes(int(m)).empty()) out.push_back(int(m));
    return out;
}

cs::Manifest ClassData::manifest() const {
    cs::Manifest m;
    m.cls = name;
    m.base_colour = colour;
    for (const auto& p : pages) m.pages.push_back({p.child, p.y, p.w, p.h});
    return m;
}

std::unique_ptr<ClassData> load_class(const std::string& cpk_path, int game_class, int colour) {
    const char* name = cs::class_folder(game_class);
    if (!name) throw std::runtime_error("unknown class");
    auto cd = std::make_unique<ClassData>();
    cd->game_class = game_class;
    cd->colour = colour;
    cd->name = name;
    cd->body_slots = game_class == 3 ? std::vector<int>{0, 1} : std::vector<int>{0};
    formats::CpkArchive cpk(upath(cpk_path));
    auto read = [&](const std::string& n) {
        const formats::CpkEntry* e = cpk.find(n);
        if (!e) throw std::runtime_error("not in DRACRO.CPK: " + n);
        return cpk.read(*e);
    };
    cd->mbs_bytes = read("player/" + cd->name + "00.mbs");
    cd->mbs = formats::parse_mbs(cd->mbs_bytes);
    char fn[64];
    std::snprintf(fn, sizeof fn, "player/%s%02d.ftx", name, colour);
    auto ftx = read(fn);
    for (const auto& t : formats::parse_ftx(ftx)) {
        if (t.index != 0) continue;
        if (!cd->body_slot(int(t.chunk))) {
            // weapon (slot 1, Dwarf 2) and shield (slot 2): reference art for the preview and pose exports
            if ((t.chunk == 1 || t.chunk == 2) && t.tex.data_format() == 41) {
                PageData r;
                r.child = int(t.chunk);
                r.w = int(t.tex.width());
                r.h = int(t.tex.height());
                r.bc7 = formats::ftx_detile(t);
                cd->ref_pages.push_back(std::move(r));
            }
            continue;
        }
        if (t.tex.data_format() != 41) throw std::runtime_error(std::string(fn) + ": unexpected texture format");
        PageData p;
        p.child = int(t.chunk);
        p.w = int(t.tex.width());
        p.h = int(t.tex.height());
        p.bc7 = formats::ftx_detile(t);
        cd->pages.push_back(std::move(p));
    }
    std::sort(cd->pages.begin(), cd->pages.end(), [](const PageData& a, const PageData& b) { return a.child < b.child; });
    if (cd->pages.size() != cd->body_slots.size()) throw std::runtime_error(std::string(fn) + ": body atlas missing");
    for (auto& p : cd->pages) {
        p.y = cd->sheet_h;
        cd->sheet_h += p.h;
        cd->sheet_w = std::max(cd->sheet_w, p.w);
    }
    // Piece rects exactly as element_swap load_class: first part of each id, UV corners 1..4, floor / ceil, clamped.
    std::map<std::tuple<int, int, int, int, int>, int> by_rect;
    for (const auto& p : cd->mbs.parts) {
        if (p.untextured() || !cd->body_slot(p.texture) || cd->box_of_id.count(p.id) || p.uv >= cd->mbs.uvs.size()) continue;
        const PageData* pg = cd->page(p.texture);
        if (!pg) continue;
        float u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
        for (int k = 1; k <= 4; ++k) {
            u0 = std::min(u0, cd->mbs.uvs[p.uv].v[k][0]), v0 = std::min(v0, cd->mbs.uvs[p.uv].v[k][1]);
            u1 = std::max(u1, cd->mbs.uvs[p.uv].v[k][0]), v1 = std::max(v1, cd->mbs.uvs[p.uv].v[k][1]);
        }
        const int W = pg->w, H = pg->h;
        Box b{p.texture, std::clamp(int(std::floor(u0 * W)), 0, W), std::clamp(int(std::floor(v0 * H)), 0, H),
              std::clamp(int(std::ceil(u1 * W)), 0, W), std::clamp(int(std::ceil(v1 * H)), 0, H), {}};
        if (b.x1 <= b.x0 || b.y1 <= b.y0) continue;
        auto key = std::make_tuple(b.child, b.x0, b.y0, b.x1, b.y1);
        auto it = by_rect.find(key);
        int idx;
        if (it == by_rect.end()) {
            idx = int(cd->boxes.size());
            by_rect[key] = idx;
            cd->boxes.push_back(b);
        } else {
            idx = it->second;
        }
        cd->boxes[size_t(idx)].ids.push_back(p.id);
        cd->box_of_id[p.id] = idx;
    }
    cd->box_part.assign(cd->boxes.size(), -1);
    for (size_t i = 0; i < cd->boxes.size(); ++i)
        for (int id : cd->boxes[i].ids)
            if (int pt = parts::part_of_id(game_class, id); pt >= 0) { cd->box_part[i] = pt; break; }
    return cd;
}

int Layer::owned_count() const { return int(std::count(owns.begin(), owns.end(), uint8_t(1))); }

Image make_layer_image(const ClassData& cd, const Image& src, const std::vector<uint8_t>& owns, bool guides) {
    Image img;
    img.w = cd.sheet_w;
    img.h = cd.sheet_h;
    img.rgba.assign(size_t(img.w) * img.h * 4, 0);
    for (size_t i = 0; i < cd.boxes.size(); ++i) {
        if (!owns[i]) continue;
        const Box& b = cd.boxes[i];
        for (int y = 0; y < b.y1 - b.y0; ++y) {
            size_t off = (size_t(cd.sy0(b) + y) * img.w + b.x0) * 4;
            std::memcpy(&img.rgba[off], &src.rgba[off], size_t(b.x1 - b.x0) * 4);
        }
    }
    if (guides) {
        Bits in = coverage(cd, owns);
        for (size_t i = 0; i < cd.boxes.size(); ++i) {
            if (!owns[i]) continue;
            for_ring(cd, cd.boxes[i], [&](size_t idx, int x, int y) {
                if (((x + y) & 1) == 0 && !in.get(idx)) std::memcpy(&img.rgba[idx * 4], kGuide, 4);
            });
        }
    }
    return img;
}

std::string layer_txt_path(const std::string& png_path) {
    std::string base = png_path;
    size_t dot = base.find_last_of('.'), slash = base.find_last_of("/\\");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) base.resize(dot);
    return base + ".layer.txt";
}

bool write_layer(const std::string& png_path, const ClassData& cd, const Image& img, const std::vector<uint8_t>& owns,
                 std::string* err) {
    if (!formats::png_write(png_path, img, err)) return false;
    std::ofstream f(upath(layer_txt_path(png_path)), std::ios::binary | std::ios::trunc);
    if (!f) {
        if (err) *err = "cannot write " + layer_txt_path(png_path);
        return false;
    }
    f << "version 1\nclass " << cd.name << "\n";
    for (size_t i = 0; i < cd.boxes.size(); ++i)
        if (owns[i]) {
            const Box& b = cd.boxes[i];
            f << "box " << b.child << " " << b.x0 << " " << b.y0 << " " << b.x1 << " " << b.y1 << "\n";
        }
    f.flush();
    if (!f) {
        if (err) *err = "write failed: " + layer_txt_path(png_path);
        return false;
    }
    return true;
}

std::shared_ptr<Layer> load_layer(const std::string& png_path, const ClassData& cd, const Image* base) {
    auto L = std::make_shared<Layer>();
    L->path = png_path;
    {
        fs::path p = upath(png_path);
        auto stem = p.stem().u8string();
        L->name.assign(stem.begin(), stem.end());
    }
    std::string err;
    if (!formats::png_read(png_path, L->img, &err)) throw std::runtime_error(err);
    if (L->img.w != cd.sheet_w || L->img.h != cd.sheet_h)
        throw std::runtime_error("The image is " + std::to_string(L->img.w) + " x " + std::to_string(L->img.h) +
                                 "; it must be " + std::to_string(cd.sheet_w) + " x " + std::to_string(cd.sheet_h) +
                                 " (the full sheet size). Don't crop or resize it.");
    const size_t npx = size_t(cd.sheet_w) * cd.sheet_h;
    L->owns.assign(cd.boxes.size(), 0);
    const std::string txt = layer_txt_path(png_path);
    std::ifstream f(upath(txt));
    if (f) {
        std::map<std::tuple<int, int, int, int, int>, int> by_rect;
        for (size_t i = 0; i < cd.boxes.size(); ++i) {
            const Box& b = cd.boxes[i];
            by_rect[{b.child, b.x0, b.y0, b.x1, b.y1}] = int(i);
        }
        std::string line;
        int unknown = 0;
        while (std::getline(f, line)) {
            std::istringstream s(trim(line));
            std::string k;
            if (!(s >> k)) continue;
            if (k == "class") {
                std::string c;
                s >> c;
                if (c != cd.name) throw std::runtime_error("This layer belongs to the " + c + ", not the " + cd.name + ".");
            } else if (k == "box") {
                int c, x0, y0, x1, y1;
                if (!(s >> c >> x0 >> y0 >> x1 >> y1)) { ++unknown; continue; }
                auto it = by_rect.find({c, x0, y0, x1, y1});
                if (it == by_rect.end()) ++unknown;
                else L->owns[size_t(it->second)] = 1;
            }
        }
        if (unknown) L->warnings.push_back(std::to_string(unknown) + " boxes in the .layer.txt don't exist; skipped.");
    } else {
        Bits ring(npx);
        for (const auto& b : cd.boxes) for_ring(cd, b, [&](size_t idx, int, int) { ring.set(idx); });
        // Boxes can overlap (rounded UV rects). A box counts only when the image paints it somewhere no other painted box
        // covers, so the sliver a neighbour shares never claims (and so wipes) that neighbour.
        auto painted = [&](size_t idx) {
            const uint8_t* p = &L->img.rgba[idx * 4];
            return p[3] && !(is_guide(p) && ring.get(idx));
        };
        std::vector<uint8_t> has(cd.boxes.size(), 0);
        for (size_t i = 0; i < cd.boxes.size(); ++i) {
            const Box& b = cd.boxes[i];
            for (int y = 0; y < b.y1 - b.y0 && !has[i]; ++y) {
                size_t row = size_t(cd.sy0(b) + y) * cd.sheet_w;
                for (int x = b.x0; x < b.x1; ++x)
                    if (painted(row + x)) { has[i] = 1; break; }
            }
        }
        std::vector<uint8_t> cover(npx, 0);
        for (size_t i = 0; i < cd.boxes.size(); ++i) {
            if (!has[i]) continue;
            const Box& b = cd.boxes[i];
            for (int y = 0; y < b.y1 - b.y0; ++y) {
                size_t row = size_t(cd.sy0(b) + y) * cd.sheet_w;
                for (int x = b.x0; x < b.x1; ++x) cover[row + x] = uint8_t(std::min(cover[row + x] + 1, 255));
            }
        }
        for (size_t i = 0; i < cd.boxes.size(); ++i) {
            if (!has[i]) continue;
            const Box& b = cd.boxes[i];
            bool own = false, changed = !base;
            for (int y = 0; y < b.y1 - b.y0 && !(own && changed); ++y) {
                size_t row = size_t(cd.sy0(b) + y) * cd.sheet_w;
                for (int x = b.x0; x < b.x1; ++x) {
                    size_t idx = row + x;
                    if (!painted(idx)) continue;
                    if (cover[idx] == 1) own = true;
                    if (!changed && std::memcmp(&L->img.rgba[idx * 4], &base->rgba[idx * 4], 4)) changed = true;
                }
            }
            L->owns[i] = own && changed;
        }
        L->warnings.push_back(base ? "No .layer.txt: it owns the boxes where its paint differs from the sheet."
                                   : "No .layer.txt: it owns every box with paint in it.");
    }
    Bits in = coverage(cd, L->owns), oring(npx);
    for (size_t i = 0; i < cd.boxes.size(); ++i)
        if (L->owns[i]) for_ring(cd, cd.boxes[i], [&](size_t idx, int, int) { oring.set(idx); });
    size_t ignored = 0;
    for (size_t i = 0; i < npx; ++i) {
        const uint8_t* p = &L->img.rgba[i * 4];
        if (!p[3]) continue;
        bool guide = is_guide(p) && oring.get(i);
        if (in.get(i)) {
            if (guide) L->keep.insert(uint32_t(i));
        } else if (!guide) {
            ++ignored;
        }
    }
    if (ignored)
        L->warnings.push_back(std::to_string(ignored) + " painted pixels outside its boxes were ignored.");
    if (!L->owned_count()) L->warnings.push_back("It owns no boxes, so it changes nothing.");
    return L;
}

Image merge(const ClassData& cd, const std::vector<std::shared_ptr<const Layer>>& layers) {
    Image out = cd.original;
    for (const auto& L : layers) {
        if (!L || !L->visible) continue;
        for (size_t i = 0; i < cd.boxes.size(); ++i) {
            if (!L->owns[i]) continue;
            const Box& b = cd.boxes[i];
            for (int y = 0; y < b.y1 - b.y0; ++y) {
                size_t px = size_t(cd.sy0(b) + y) * out.w + b.x0, n = size_t(b.x1 - b.x0);
                if (L->keep.empty()) {
                    std::memcpy(&out.rgba[px * 4], &L->img.rgba[px * 4], n * 4);
                    continue;
                }
                for (size_t x = 0; x < n; ++x)
                    if (!L->keep.count(uint32_t(px + x))) std::memcpy(&out.rgba[(px + x) * 4], &L->img.rgba[(px + x) * 4], 4);
            }
        }
    }
    return out;
}

std::string class_dir(const std::string& root, const ClassData& cd) { return root + "/CustomSprite/" + cd.name; }

bool make_dirs(const std::string& path) {
    std::error_code ec;
    fs::create_directories(upath(path), ec);
    return fs::is_directory(upath(path), ec);
}

bool file_exists(const std::string& path) {
    std::error_code ec;
    return fs::exists(upath(path), ec);
}

bool install(const std::string& root, const ClassData& cd, const Image& merged, std::string* err) {
    const std::string dir = class_dir(root, cd);
    if (!make_dirs(dir)) {
        if (err) *err = "cannot create " + dir;
        return false;
    }
    if (!formats::png_write(dir + "/sheet.png", merged, err)) return false;
    return cs::write_manifest(dir + "/sheet.txt", cd.manifest(), err);
}

}  // namespace dcp::sprite
