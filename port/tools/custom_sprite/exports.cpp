#include "exports.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

#include <windows.h>

#include "custom_sprite/body_parts.h"
#include "custom_sprite/pose.h"
#include "custom_sprite/psd.h"

namespace dcp::sprite {

namespace {

constexpr int kPad = 24;  // space around each piece in the body-part canvas
const char* const kPaintName = "Paint here";

std::filesystem::path upath(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return std::filesystem::path(w);
}

std::string stem_of(const std::string& path) {
    auto s = upath(path).stem().u8string();
    return std::string(s.begin(), s.end());
}

std::string lower_ext(const std::string& path) {
    size_t dot = path.find_last_of('.'), slash = path.find_last_of("/\\");
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return "";
    std::string e = path.substr(dot);
    for (auto& c : e) c = char(std::tolower((unsigned char)c));
    return e;
}

std::string with_ext(const std::string& path, const char* ext) {
    std::string base = path;
    size_t dot = base.find_last_of('.'), slash = base.find_last_of("/\\");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) base.resize(dot);
    return base + ext;
}

void over(uint8_t* dst, const uint8_t* src, int opacity = 255) {
    float sa = src[3] / 255.f * opacity / 255.f;
    if (sa <= 0) return;
    float da = dst[3] / 255.f, oa = sa + da * (1 - sa);
    for (int k = 0; k < 3; ++k) dst[k] = uint8_t(std::clamp((src[k] * sa + dst[k] * da * (1 - sa)) / oa + 0.5f, 0.f, 255.f));
    dst[3] = uint8_t(std::clamp(oa * 255 + 0.5f, 0.f, 255.f));
}

bool same(const uint8_t* a, const uint8_t* b, int tol = 0) {
    if (a[3] == 0 && b[3] == 0) return true;
    for (int k = 0; k < 4; ++k)
        if (std::abs(int(a[k]) - int(b[k])) > tol) return false;
    return true;
}

bool box_dot(const uint8_t* p) { return p[0] == 255 && p[1] == 0 && p[2] == 255 && p[3] == 255; }

void sample(const psd::Layer& l, int x, int y, uint8_t out[4]) {
    std::memset(out, 0, 4);
    if (l.rgba.empty() || x < l.left || y < l.top || x >= l.right || y >= l.bottom) return;
    std::memcpy(out, &l.rgba[(size_t(y - l.top) * l.width() + (x - l.left)) * 4], 4);
    if (l.opacity != 255) out[3] = uint8_t((out[3] * l.opacity + 127) / 255);
}

// Dotted rectangle 1 px outside [x0,x1) x [y0,y1) on a w x h image.
void dotted_rect(std::vector<uint8_t>& img, int w, int h, int x0, int y0, int x1, int y1, const uint8_t col[4]) {
    auto put = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= w || y >= h || ((x + y) & 1)) return;
        std::memcpy(&img[(size_t(y) * w + x) * 4], col, 4);
    };
    for (int x = x0 - 1; x <= x1; ++x) put(x, y0 - 1), put(x, y1);
    for (int y = y0; y < y1; ++y) put(x0 - 1, y), put(x1, y);
}

// 3 x 5 digits, bit 2 = left column.
const uint8_t kDigits[10][5] = {{7, 5, 5, 5, 7}, {2, 6, 2, 2, 7}, {7, 1, 7, 4, 7}, {7, 1, 7, 1, 7}, {5, 5, 7, 1, 1},
                                {7, 4, 7, 1, 7}, {7, 4, 7, 5, 7}, {7, 1, 1, 1, 1}, {7, 5, 7, 5, 7}, {7, 5, 7, 1, 7}};

// Draws a number at (x, y), 2 px per font pixel, yellow on a dark backing.
void draw_number(std::vector<uint8_t>& img, int w, int h, int x, int y, int value) {
    const std::string s = std::to_string(value);
    const int sc = 2, gw = 3 * sc + sc;
    auto put = [&](int px, int py, const uint8_t* c) {
        if (px < 0 || py < 0 || px >= w || py >= h) return;
        std::memcpy(&img[(size_t(py) * w + px) * 4], c, 4);
    };
    static const uint8_t bg[4] = {0, 0, 0, 200}, fg[4] = {255, 230, 60, 255};
    for (int py = y - 1; py < y + 5 * sc + 1; ++py)
        for (int px = x - 1; px < x + int(s.size()) * gw; ++px) put(px, py, bg);
    for (size_t i = 0; i < s.size(); ++i) {
        const uint8_t* g = kDigits[s[i] - '0'];
        for (int r = 0; r < 5; ++r)
            for (int cbit = 0; cbit < 3; ++cbit)
                if (g[r] >> (2 - cbit) & 1)
                    for (int dy = 0; dy < sc; ++dy)
                        for (int dx = 0; dx < sc; ++dx) put(x + int(i) * gw + cbit * sc + dx, y + r * sc + dy, fg);
    }
}

// The layer owns the boxes it wrote that now differ from `base`; copies those boxes from `out`.
void finish(const ClassData& cd, const Image& base, const Image& out, const std::vector<uint8_t>& wrote, Layer& L) {
    L.img.w = cd.sheet_w;
    L.img.h = cd.sheet_h;
    L.img.rgba.assign(size_t(cd.sheet_w) * cd.sheet_h * 4, 0);
    L.owns.assign(cd.boxes.size(), 0);
    for (size_t i = 0; i < cd.boxes.size(); ++i) {
        if (!wrote[i]) continue;
        const Box& b = cd.boxes[i];
        bool changed = false;
        for (int y = 0; y < b.y1 - b.y0 && !changed; ++y) {
            size_t off = (size_t(cd.sy0(b) + y) * cd.sheet_w + b.x0) * 4;
            changed = std::memcmp(&out.rgba[off], &base.rgba[off], size_t(b.x1 - b.x0) * 4) != 0;
        }
        if (!changed) continue;
        L.owns[i] = 1;
        for (int y = 0; y < b.y1 - b.y0; ++y) {
            size_t off = (size_t(cd.sy0(b) + y) * cd.sheet_w + b.x0) * 4;
            std::memcpy(&L.img.rgba[off], &out.rgba[off], size_t(b.x1 - b.x0) * 4);
        }
    }
}

// Canvas of the body-part layout from a sheet: each box copied 1:1 at its cell.
std::vector<uint8_t> parts_canvas(const ClassData& cd, const Image& sheet, const PartsLayout& p) {
    std::vector<uint8_t> c(size_t(p.w) * p.h * 4, 0);
    for (const auto& cell : p.cells) {
        const Box& b = cd.boxes[size_t(cell.box)];
        for (int y = 0; y < b.y1 - b.y0; ++y)
            std::memcpy(&c[(size_t(cell.y + y) * p.w + cell.x) * 4], &sheet.rgba[(size_t(cd.sy0(b) + y) * cd.sheet_w + b.x0) * 4],
                        size_t(b.x1 - b.x0) * 4);
    }
    return c;
}

}  // namespace

// ---------------- body-part export ----------------

std::vector<int> part_boxes(const ClassData& cd, int part) {
    std::vector<int> out;
    for (size_t i = 0; i < cd.boxes.size(); ++i)
        if (cd.box_part[i] == part) out.push_back(int(i));
    return out;
}

PartsLayout make_parts_layout(const ClassData& cd, int part) {
    PartsLayout p;
    p.cls = cd.name;
    p.colour = cd.colour;
    p.part = part;
    p.part_name = parts::name(cd.game_class, part);
    auto boxes = part_boxes(cd, part);
    if (boxes.empty()) return p;
    double area = 0;
    int widest = 0;
    for (int b : boxes) {
        const Box& x = cd.boxes[size_t(b)];
        area += double(x.x1 - x.x0 + kPad) * (x.y1 - x.y0 + kPad);
        widest = std::max(widest, x.x1 - x.x0 + kPad);
    }
    // shelf packing, tallest first, rows about 1.3 x the square side
    const int row_w = std::max(widest + kPad, int(std::sqrt(area) * 1.3));
    std::stable_sort(boxes.begin(), boxes.end(), [&](int a, int b) {
        return cd.boxes[size_t(a)].y1 - cd.boxes[size_t(a)].y0 > cd.boxes[size_t(b)].y1 - cd.boxes[size_t(b)].y0;
    });
    int x = kPad, y = kPad, row_h = 0;
    for (int b : boxes) {
        const Box& bx = cd.boxes[size_t(b)];
        const int w = bx.x1 - bx.x0, h = bx.y1 - bx.y0;
        if (x > kPad && x + w + kPad > row_w) x = kPad, y += row_h + kPad, row_h = 0;
        PartsCell c;
        c.id = bx.ids.empty() ? 0 : bx.ids[0];
        c.box = b;
        c.x = x, c.y = y;
        c.bchild = bx.child, c.bx0 = bx.x0, c.by0 = bx.y0, c.bx1 = bx.x1, c.by1 = bx.y1;
        p.cells.push_back(c);
        x += w + kPad;
        row_h = std::max(row_h, h);
        p.w = std::max(p.w, x);
    }
    p.h = y + row_h + kPad;
    return p;
}

std::string parts_txt_path(const std::string& path) { return with_ext(path, ".parts.txt"); }

bool write_parts_txt(const std::string& path, const PartsLayout& p, std::string* err) {
    std::ofstream f(upath(path), std::ios::binary | std::ios::trunc);
    if (!f) {
        if (err) *err = "cannot write " + path;
        return false;
    }
    f << "version 1\nclass " << p.cls << "\nbase_colour " << p.colour << "\npart " << p.part << " " << p.part_name << "\ncanvas "
      << p.w << " " << p.h << "\n# cell <id> box <child> <x0> <y0> <x1> <y1> at <canvas x> <canvas y>\n";
    for (const auto& c : p.cells)
        f << "cell " << c.id << " box " << c.bchild << " " << c.bx0 << " " << c.by0 << " " << c.bx1 << " " << c.by1 << " at " << c.x
          << " " << c.y << "\n";
    f.flush();
    if (!f && err) *err = "write failed: " + path;
    return bool(f);
}

bool read_parts_txt(const std::string& path, PartsLayout& p, std::string* err) {
    std::ifstream f(upath(path));
    if (!f) {
        if (err) *err = "no " + path;
        return false;
    }
    p = PartsLayout{};
    std::string line;
    int version = 0;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream s(line);
        std::string k;
        if (!(s >> k) || k[0] == '#') continue;
        if (k == "version") s >> version;
        else if (k == "class") s >> p.cls;
        else if (k == "base_colour") s >> p.colour;
        else if (k == "part") { s >> p.part; std::getline(s >> std::ws, p.part_name); }
        else if (k == "canvas") s >> p.w >> p.h;
        else if (k == "cell") {
            PartsCell c;
            std::string bw, at;
            s >> c.id >> bw >> c.bchild >> c.bx0 >> c.by0 >> c.bx1 >> c.by1 >> at >> c.x >> c.y;
            if (!s) {
                if (err) *err = path + ": bad cell line";
                return false;
            }
            p.cells.push_back(c);
        }
    }
    if (version != 1 || p.cls.empty() || p.w <= 0 || p.h <= 0 || p.w > 30000 || p.h > 30000) {
        if (err) *err = path + " is not a body-part file this app understands";
        return false;
    }
    return true;
}

bool export_parts(const std::string& psd_path, const ClassData& cd, const Image& sheet, const PartsLayout& p, std::string* err,
                  Image* composite) {
    if (p.cells.empty()) {
        if (err) *err = "this body part has no pieces";
        return false;
    }
    psd::Doc d;
    d.w = p.w, d.h = p.h;
    d.composite = parts_canvas(cd, sheet, p);
    static const uint8_t pink[4] = {255, 0, 255, 255};
    psd::Layer all;
    all.name = "all boxes (ignored)";
    all.hidden = true;
    all.right = p.w, all.bottom = p.h;
    all.rgba.assign(size_t(p.w) * p.h * 4, 0);
    for (const auto& c : p.cells) {
        const Box& b = cd.boxes[size_t(c.box)];
        const int w = b.x1 - b.x0, h = b.y1 - b.y0;
        dotted_rect(all.rgba, p.w, p.h, c.x, c.y, c.x + w, c.y + h, pink);
        psd::Layer end;
        end.name = "</Layer group>";
        end.section = 3;
        end.hidden = true;
        d.layers.push_back(std::move(end));
        psd::Layer art;
        art.name = piece_layer_name(cd, c.id);
        art.left = c.x, art.top = c.y, art.right = c.x + w, art.bottom = c.y + h;
        art.rgba.resize(size_t(w) * h * 4);
        for (int y = 0; y < h; ++y)
            std::memcpy(&art.rgba[size_t(y) * w * 4], &d.composite[(size_t(c.y + y) * p.w + c.x) * 4], size_t(w) * 4);
        d.layers.push_back(std::move(art));
        psd::Layer box;
        box.name = "box " + std::to_string(c.id);
        box.hidden = true;
        box.left = c.x - 1, box.top = c.y - 1, box.right = c.x + w + 1, box.bottom = c.y + h + 1;
        box.rgba.assign(size_t(w + 2) * (h + 2) * 4, 0);
        dotted_rect(box.rgba, w + 2, h + 2, 1, 1, w + 1, h + 1, pink);
        d.layers.push_back(std::move(box));
        psd::Layer head;
        head.name = piece_layer_name(cd, c.id);
        head.section = 2;
        d.layers.push_back(std::move(head));
    }
    d.layers.push_back(std::move(all));
    psd::Layer paint;
    paint.name = kPaintName;
    d.layers.push_back(std::move(paint));
    if (!psd::write(psd_path, d, err)) return false;
    if (!write_parts_txt(parts_txt_path(psd_path), p, err)) return false;
    if (composite) composite->w = p.w, composite->h = p.h, composite->rgba = d.composite;
    return true;
}

std::shared_ptr<Layer> import_parts(const std::string& path, const ClassData& cd, const Image& sheet) {
    PartsLayout p;
    std::string err;
    if (!read_parts_txt(parts_txt_path(path), p, &err)) throw std::runtime_error(err);
    if (p.cls != cd.name) throw std::runtime_error("This body-part file belongs to the " + p.cls + ", not the " + cd.name + ".");
    if (p.colour != cd.colour)
        throw std::runtime_error("This file was exported from colour " + std::to_string(p.colour + 1) + ". Open the " + cd.name +
                                 " in colour " + std::to_string(p.colour + 1) + " to load it.");
    std::map<int, size_t> cell_of_box;
    for (size_t i = 0; i < p.cells.size(); ++i) {
        auto& c = p.cells[i];
        auto it = cd.box_of_id.find(c.id);
        if (it == cd.box_of_id.end()) throw std::runtime_error("The body-part file lists a piece this class doesn't have.");
        c.box = it->second;
        const Box& b = cd.boxes[size_t(c.box)];
        if (b.child != c.bchild || b.x0 != c.bx0 || b.y0 != c.by0 || b.x1 != c.bx1 || b.y1 != c.by1 || c.x < 0 || c.y < 0 ||
            c.x + (b.x1 - b.x0) > p.w || c.y + (b.y1 - b.y0) > p.h)
            throw std::runtime_error("The body-part file doesn't match this game data (piece " + std::to_string(c.id) + ").");
        cell_of_box[c.box] = i;
    }
    auto cell_at = [&](int x, int y) -> int {
        for (size_t i = 0; i < p.cells.size(); ++i) {
            const auto& c = p.cells[i];
            if (x >= c.x && y >= c.y && x < c.x + (c.bx1 - c.bx0) && y < c.y + (c.by1 - c.by0)) return int(i);
        }
        return -1;
    };
    auto L = std::make_shared<Layer>();
    L->path = path;
    L->name = stem_of(path);
    Image out = sheet;
    std::vector<uint8_t> wrote(cd.boxes.size(), 0);
    size_t outside = 0;
    const size_t npx = size_t(p.w) * p.h;
    auto texel = [&](const PartsCell& c, int x, int y) {  // canvas pixel inside the cell -> sheet pixel index
        const Box& b = cd.boxes[size_t(c.box)];
        return size_t(cd.sy0(b) + (y - c.y)) * cd.sheet_w + b.x0 + (x - c.x);
    };
    std::vector<uint8_t> flat;
    psd::Doc doc;
    if (lower_ext(path) == ".psd") {
        if (!psd::read(path, doc, &err)) throw std::runtime_error(err);
        if (doc.w != p.w || doc.h != p.h)
            throw std::runtime_error("The PSD canvas is " + std::to_string(doc.w) + " x " + std::to_string(doc.h) + "; it needs " +
                                     std::to_string(p.w) + " x " + std::to_string(p.h) + ". Don't crop or resize it.");
        for (auto& w : doc.warnings) L->warnings.push_back(w);
        bool any_pixels = false;
        for (const auto& l : doc.layers) any_pixels |= l.pixels && !l.rgba.empty();
        if (!any_pixels) {
            if (doc.composite.size() != npx * 4) throw std::runtime_error("The PSD has no pixel layers and no merged image.");
            flat = doc.composite;
            L->warnings.push_back("No layers in the PSD: used the flattened image.");
        }
    } else {
        Image img;
        if (!formats::png_read(path, img, &err)) throw std::runtime_error(err);
        if (img.w != p.w || img.h != p.h)
            throw std::runtime_error("The image is " + std::to_string(img.w) + " x " + std::to_string(img.h) + "; it needs " +
                                     std::to_string(p.w) + " x " + std::to_string(p.h) + ". Don't crop or resize it.");
        flat = std::move(img.rgba);
    }
    if (flat.empty()) {
        std::vector<const psd::Layer*> paint;
        for (const auto& l : doc.layers) {
            if (!l.pixels || ignored_layer(l.name)) continue;
            const int id = piece_id_from_name(l.name);
            auto bi = id >= 0 ? cd.box_of_id.find(id) : cd.box_of_id.end();
            if (bi != cd.box_of_id.end() && cell_of_box.count(bi->second)) {
                if (l.hidden) continue;
                // piece layer: only the texels that differ from the sheet change
                const auto& c = p.cells[cell_of_box[bi->second]];
                const int w = c.bx1 - c.bx0, h = c.by1 - c.by0;
                for (int y = c.y; y < c.y + h; ++y)
                    for (int x = c.x; x < c.x + w; ++x) {
                        uint8_t P[4];
                        sample(l, x, y, P);
                        uint8_t* t = &out.rgba[texel(c, x, y) * 4];
                        if (same(P, &sheet.rgba[texel(c, x, y) * 4])) continue;
                        if (P[3]) std::memcpy(t, P, 4);
                        else std::memset(t, 0, 4);
                        wrote[size_t(c.box)] = 1;
                    }
                for (int y = std::max(0, l.top); y < std::min(p.h, l.bottom); ++y)
                    for (int x = std::max(0, l.left); x < std::min(p.w, l.right); ++x) {
                        uint8_t P[4];
                        sample(l, x, y, P);
                        if (P[3] && !(x >= c.x && y >= c.y && x < c.x + w && y < c.y + h)) ++outside;
                    }
                continue;
            }
            if (l.hidden) continue;
            paint.push_back(&l);
        }
        if (!paint.empty()) {  // other layers composite onto the piece whose cell they are over
            std::vector<uint8_t> pimg(npx * 4, 0);
            for (const auto* l : paint)
                for (int y = std::max(0, l->top); y < std::min(p.h, l->bottom); ++y)
                    for (int x = std::max(0, l->left); x < std::min(p.w, l->right); ++x) {
                        uint8_t P[4];
                        sample(*l, x, y, P);
                        if (P[3]) over(&pimg[(size_t(y) * p.w + x) * 4], P);
                    }
            for (int y = 0; y < p.h; ++y)
                for (int x = 0; x < p.w; ++x) {
                    const uint8_t* P = &pimg[(size_t(y) * p.w + x) * 4];
                    if (!P[3]) continue;
                    const int ci = cell_at(x, y);
                    if (ci < 0) { ++outside; continue; }
                    over(&out.rgba[texel(p.cells[size_t(ci)], x, y) * 4], P);
                    wrote[size_t(p.cells[size_t(ci)].box)] = 1;
                }
        }
    } else {
        constexpr int kTol = 2;
        const auto base = parts_canvas(cd, sheet, p);
        for (int y = 0; y < p.h; ++y)
            for (int x = 0; x < p.w; ++x) {
                const size_t q = size_t(y) * p.w + x;
                const uint8_t* F = &flat[q * 4];
                if (same(F, &base[q * 4], kTol) || box_dot(F)) continue;
                const int ci = cell_at(x, y);
                if (ci < 0) { ++outside; continue; }
                const auto& c = p.cells[size_t(ci)];
                uint8_t* t = &out.rgba[texel(c, x, y) * 4];
                if (F[3]) std::memcpy(t, F, 4);
                else std::memset(t, 0, 4);
                wrote[size_t(c.box)] = 1;
            }
    }
    if (outside) L->warnings.push_back(std::to_string(outside) + " painted pixels fall outside the pieces and were ignored.");
    finish(cd, sheet, out, wrote, *L);
    if (!L->owned_count()) L->warnings.push_back("Nothing changed compared to the export.");
    return L;
}

// ---------------- full sheet PSD ----------------

bool export_sheet_psd(const std::string& psd_path, const ClassData& cd, const Image& sheet, std::string* err) {
    psd::Doc d;
    d.w = cd.sheet_w, d.h = cd.sheet_h;
    d.composite = sheet.rgba;
    psd::Layer art;
    art.name = "sheet";
    art.right = d.w, art.bottom = d.h;
    art.rgba = sheet.rgba;
    d.layers.push_back(std::move(art));
    static const uint8_t pink[4] = {255, 0, 255, 255};
    psd::Layer boxes;
    boxes.name = "boxes (ignored)";
    boxes.hidden = true;
    boxes.right = d.w, boxes.bottom = d.h;
    boxes.rgba.assign(size_t(d.w) * d.h * 4, 0);
    psd::Layer nums = boxes;
    nums.name = "piece numbers (ignored)";
    for (const auto& b : cd.boxes) {
        dotted_rect(boxes.rgba, d.w, d.h, b.x0, cd.sy0(b), b.x1, cd.sy0(b) + b.y1 - b.y0, pink);
        if (!b.ids.empty()) draw_number(nums.rgba, d.w, d.h, b.x0 + 2, cd.sy0(b) + 2, b.ids[0]);
    }
    d.layers.push_back(std::move(boxes));
    d.layers.push_back(std::move(nums));
    psd::Layer paint;
    paint.name = kPaintName;
    d.layers.push_back(std::move(paint));
    return psd::write(psd_path, d, err);
}

std::shared_ptr<Layer> import_sheet_psd(const std::string& path, const ClassData& cd, const Image& base) {
    psd::Doc doc;
    std::string err;
    if (!psd::read(path, doc, &err)) throw std::runtime_error(err);
    if (doc.w != cd.sheet_w || doc.h != cd.sheet_h)
        throw std::runtime_error("The PSD is " + std::to_string(doc.w) + " x " + std::to_string(doc.h) + "; a full sheet is " +
                                 std::to_string(cd.sheet_w) + " x " + std::to_string(cd.sheet_h) +
                                 ". (Pose and body-part PSDs need their .pose.txt / .parts.txt beside them.)");
    auto L = std::make_shared<Layer>();
    L->path = path;
    L->name = stem_of(path);
    for (auto& w : doc.warnings) L->warnings.push_back(w);
    const size_t npx = size_t(doc.w) * doc.h;
    Image img;
    img.w = doc.w, img.h = doc.h;
    img.rgba.assign(npx * 4, 0);
    bool any = false;
    for (const auto& l : doc.layers) {
        if (!l.pixels || l.hidden || l.rgba.empty() || ignored_layer(l.name)) continue;
        any = true;
        for (int y = std::max(0, l.top); y < std::min(doc.h, l.bottom); ++y)
            for (int x = std::max(0, l.left); x < std::min(doc.w, l.right); ++x) {
                uint8_t P[4];
                sample(l, x, y, P);
                if (P[3]) over(&img.rgba[(size_t(y) * doc.w + x) * 4], P);
            }
    }
    if (!any) {
        if (doc.composite.size() != npx * 4) throw std::runtime_error("The PSD has no visible pixel layers and no merged image.");
        img.rgba = doc.composite;
        L->warnings.push_back("No visible layers in the PSD: used the flattened image.");
    }
    // treat it like a sheet image: own the boxes that differ from the sheet under it
    std::vector<uint8_t> wrote(cd.boxes.size(), 0);
    for (size_t i = 0; i < cd.boxes.size(); ++i) {
        const Box& b = cd.boxes[i];
        for (int y = 0; y < b.y1 - b.y0 && !wrote[i]; ++y)
            for (int x = b.x0; x < b.x1; ++x) {
                const size_t q = size_t(cd.sy0(b) + y) * cd.sheet_w + x;
                if (!same(&img.rgba[q * 4], &base.rgba[q * 4])) { wrote[i] = 1; break; }
            }
    }
    // transparent pixels compare equal whatever their colour: keep the sheet's bytes there
    for (size_t q = 0; q < npx; ++q)
        if (!img.rgba[q * 4 + 3] && !base.rgba[q * 4 + 3]) std::memcpy(&img.rgba[q * 4], &base.rgba[q * 4], 4);
    finish(cd, base, img, wrote, *L);
    if (!L->owned_count()) L->warnings.push_back("Nothing differs from the sheet, so it changes nothing.");
    return L;
}

// ---------------- any file ----------------

std::shared_ptr<Layer> load_any(const std::string& path, const ClassData& cd, const Image& base) {
    if (file_exists(pose_txt_path(path))) return import_pose(path, cd, base);
    if (file_exists(parts_txt_path(path))) return import_parts(path, cd, base);
    if (lower_ext(path) == ".psd") return import_sheet_psd(path, cd, base);
    return load_layer(path, cd, &base);
}

std::vector<std::string> watch_paths(const std::string& path) {
    return {path, layer_txt_path(path), pose_txt_path(path), parts_txt_path(path)};
}

// ---------------- project ----------------

std::string project_path(const std::string& work_dir, int colour) {
    return work_dir + "/project_colour" + std::to_string(colour + 1) + ".txt";
}

bool write_project(const std::string& path, const ClassData& cd, const std::vector<ProjectEntry>& e, std::string* err) {
    std::ofstream f(upath(path), std::ios::binary | std::ios::trunc);
    if (!f) {
        if (err) *err = "cannot write " + path;
        return false;
    }
    f << "version 1\nclass " << cd.name << "\ncolour " << cd.colour << "\n# layer <visible 0/1> <file>, bottom first\n";
    for (const auto& x : e) f << "layer " << (x.visible ? 1 : 0) << " " << x.path << "\n";
    f.flush();
    if (!f && err) *err = "write failed: " + path;
    return bool(f);
}

bool read_project(const std::string& path, const ClassData& cd, std::vector<ProjectEntry>& e) {
    e.clear();
    std::ifstream f(upath(path));
    if (!f) return false;
    std::string line, cls;
    int colour = -1;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream s(line);
        std::string k;
        if (!(s >> k) || k[0] == '#') continue;
        if (k == "class") s >> cls;
        else if (k == "colour") s >> colour;
        else if (k == "layer") {
            ProjectEntry x;
            int v = 1;
            s >> v;
            std::getline(s >> std::ws, x.path);
            x.visible = v != 0;
            if (!x.path.empty()) e.push_back(x);
        }
    }
    if (cls != cd.name || colour != cd.colour) e.clear();
    return true;
}

// ---------------- recolour ----------------

bool recolour_target(const ClassData& cd, int box, int target) { return target == -2 || cd.box_part[size_t(box)] == target; }

Image recolour(const ClassData& cd, const Image& sheet, const Recolour& r, std::vector<uint8_t>* owns) {
    Image out = sheet;
    if (owns) owns->assign(cd.boxes.size(), 0);
    if (r.identity()) return out;
    const size_t npx = size_t(cd.sheet_w) * cd.sheet_h;
    std::vector<uint8_t> in(npx, 0);
    for (size_t i = 0; i < cd.boxes.size(); ++i) {
        if (!recolour_target(cd, int(i), r.target)) continue;
        const Box& b = cd.boxes[i];
        for (int y = 0; y < b.y1 - b.y0; ++y) std::memset(&in[size_t(cd.sy0(b) + y) * cd.sheet_w + b.x0], 1, size_t(b.x1 - b.x0));
    }
    const float tl = std::max(1e-3f, 0.299f * r.tint[0] + 0.587f * r.tint[1] + 0.114f * r.tint[2]);
    for (size_t q = 0; q < npx; ++q) {
        uint8_t* p = &out.rgba[q * 4];
        if (!in[q] || !p[3]) continue;
        float c[3] = {p[0] / 255.f, p[1] / 255.f, p[2] / 255.f};
        // HSV: hue shift, saturation scale
        float mx = std::max({c[0], c[1], c[2]}), mn = std::min({c[0], c[1], c[2]}), d = mx - mn, h = 0, s = mx > 0 ? d / mx : 0, v = mx;
        if (d > 1e-6f) {
            if (mx == c[0]) h = std::fmod((c[1] - c[2]) / d, 6.f);
            else if (mx == c[1]) h = (c[2] - c[0]) / d + 2;
            else h = (c[0] - c[1]) / d + 4;
            h *= 60;
        }
        h = std::fmod(h + r.hue + 720.f, 360.f);
        s = std::clamp(s * (1 + r.sat / 100.f), 0.f, 1.f);
        float C = v * s, X = C * (1 - std::fabs(std::fmod(h / 60.f, 2.f) - 1)), m = v - C, rr = 0, gg = 0, bb = 0;
        if (h < 60) rr = C, gg = X;
        else if (h < 120) rr = X, gg = C;
        else if (h < 180) gg = C, bb = X;
        else if (h < 240) gg = X, bb = C;
        else if (h < 300) rr = X, bb = C;
        else rr = C, bb = X;
        c[0] = rr + m, c[1] = gg + m, c[2] = bb + m;
        for (auto& x : c) {
            x += r.bright / 100.f;
            x = (x - 0.5f) * (1 + r.contrast / 100.f) + 0.5f;
        }
        if (r.tint_strength > 0) {  // towards the tint colour at the pixel's brightness
            const float lum = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
            for (int k = 0; k < 3; ++k) c[k] += (std::clamp(r.tint[k] * lum / tl, 0.f, 1.f) - c[k]) * r.tint_strength;
        }
        for (int k = 0; k < 3; ++k) p[k] = uint8_t(std::clamp(c[k] * 255.f + 0.5f, 0.f, 255.f));
    }
    if (owns)
        for (size_t i = 0; i < cd.boxes.size(); ++i) {
            if (!recolour_target(cd, int(i), r.target)) continue;
            const Box& b = cd.boxes[i];
            for (int y = 0; y < b.y1 - b.y0 && !(*owns)[i]; ++y) {
                size_t off = (size_t(cd.sy0(b) + y) * cd.sheet_w + b.x0) * 4;
                (*owns)[i] = std::memcmp(&out.rgba[off], &sheet.rgba[off], size_t(b.x1 - b.x0) * 4) != 0;
            }
        }
    return out;
}

}  // namespace dcp::sprite
