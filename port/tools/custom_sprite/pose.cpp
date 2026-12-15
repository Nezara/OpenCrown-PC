#include "pose.h"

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
#include "custom_sprite/psd.h"

namespace dcp::sprite {

namespace {

constexpr int kMargin = 32;
const char* const kGuidesName = "guides (ignored)";
const char* const kPaintName = "Paint here";
const std::string kBoxPrefix = "box ";  // per-piece outline layers: never paint, ignored on import even when shown
const char* const kAllBoxesName = "all boxes (ignored)";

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

float edge(float ax, float ay, float bx, float by, float px, float py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); }

const int kTri[4][3] = {{0, 1, 2}, {0, 2, 3}, {0, 3, 4}, {0, 4, 1}};

// One piece occurrence rasterised on the canvas: raw texels, nearest sample, clamped to its box.
struct Raster {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    std::vector<uint8_t> rgba, in;
    bool inside(int x, int y) const { return x >= x0 && x < x1 && y >= y0 && y < y1 && in[size_t(y - y0) * (x1 - x0) + (x - x0)]; }
    const uint8_t* at(int x, int y) const { return &rgba[(size_t(y - y0) * (x1 - x0) + (x - x0)) * 4]; }
};

struct TexelMap { uint32_t texel; int32_t pixel; };  // sheet pixel index -> canvas pixel index (-1: off canvas)

struct Ctx {
    const ClassData& cd;
    const Image& sheet;
    const Pose& pose;
    std::vector<Raster> ras;
    std::vector<std::vector<TexelMap>> maps;
    std::vector<int> owner;   // per canvas pixel: occurrence that takes paint there (-1 none)
    std::vector<uint8_t> composite;
};

void rasterise(Ctx& c, size_t o) {
    const PosePiece& pc = c.pose.pieces[o];
    Box b;
    const PageData* pg;
    const Image* src = &c.sheet;
    int src_y = 0;
    if (pc.ref) {
        const int ri = c.cd.ref_index(pc.slot);
        if (ri < 0 || size_t(ri) >= c.cd.ref_img.size()) return;
        pg = &c.cd.ref_pages[size_t(ri)];
        src = &c.cd.ref_img[size_t(ri)];
        float u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
        for (int k = 1; k <= 4; ++k)
            u0 = std::min(u0, pc.v[size_t(k)].u), v0 = std::min(v0, pc.v[size_t(k)].v), u1 = std::max(u1, pc.v[size_t(k)].u),
            v1 = std::max(v1, pc.v[size_t(k)].v);
        b = {pc.slot, std::clamp(int(std::floor(u0 * pg->w)), 0, pg->w - 1), std::clamp(int(std::floor(v0 * pg->h)), 0, pg->h - 1),
             std::clamp(int(std::ceil(u1 * pg->w)), 1, pg->w), std::clamp(int(std::ceil(v1 * pg->h)), 1, pg->h), {}};
        if (b.x1 <= b.x0 || b.y1 <= b.y0) return;
    } else {
        b = c.cd.boxes[size_t(pc.box)];
        pg = c.cd.page(b.child);
        src_y = pg->y;
    }
    const int src_w = src->w;
    float mnx = 1e9f, mny = 1e9f, mxx = -1e9f, mxy = -1e9f;
    for (const auto& v : pc.v) mnx = std::min(mnx, v.x), mny = std::min(mny, v.y), mxx = std::max(mxx, v.x), mxy = std::max(mxy, v.y);
    Raster& r = c.ras[o];
    r.x0 = std::clamp(int(std::floor(mnx)), 0, c.pose.w);
    r.y0 = std::clamp(int(std::floor(mny)), 0, c.pose.h);
    r.x1 = std::clamp(int(std::ceil(mxx)) + 1, 0, c.pose.w);
    r.y1 = std::clamp(int(std::ceil(mxy)) + 1, 0, c.pose.h);
    if (r.x1 <= r.x0 || r.y1 <= r.y0) { r.x1 = r.x0, r.y1 = r.y0; return; }
    const int rw = r.x1 - r.x0, rh = r.y1 - r.y0;
    r.rgba.assign(size_t(rw) * rh * 4, 0);
    r.in.assign(size_t(rw) * rh, 0);
    for (const auto& t : kTri) {
        const PoseVert &A = pc.v[size_t(t[0])], &B = pc.v[size_t(t[1])], &C = pc.v[size_t(t[2])];
        float area = edge(A.x, A.y, B.x, B.y, C.x, C.y);
        if (std::fabs(area) < 1e-6f) continue;
        int bx0 = std::max(r.x0, int(std::floor(std::min({A.x, B.x, C.x})))), bx1 = std::min(r.x1, int(std::ceil(std::max({A.x, B.x, C.x}))) + 1);
        int by0 = std::max(r.y0, int(std::floor(std::min({A.y, B.y, C.y})))), by1 = std::min(r.y1, int(std::ceil(std::max({A.y, B.y, C.y}))) + 1);
        for (int y = by0; y < by1; ++y)
            for (int x = bx0; x < bx1; ++x) {
                size_t li = size_t(y - r.y0) * rw + (x - r.x0);
                if (r.in[li]) continue;
                float px = x + 0.5f, py = y + 0.5f;
                float w0 = edge(B.x, B.y, C.x, C.y, px, py) / area, w1 = edge(C.x, C.y, A.x, A.y, px, py) / area, w2 = 1 - w0 - w1;
                if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
                float u = w0 * A.u + w1 * B.u + w2 * C.u, v = w0 * A.v + w1 * B.v + w2 * C.v;
                int tx = std::clamp(int(std::floor(u * pg->w)), b.x0, b.x1 - 1), ty = std::clamp(int(std::floor(v * pg->h)), b.y0, b.y1 - 1);
                r.in[li] = 1;
                std::memcpy(&r.rgba[li * 4], &src->rgba[(size_t(src_y + ty) * src_w + tx) * 4], 4);
            }
    }
}

// Texels of the box inside the UV fan, each with the canvas pixel its centre lands on.
void texel_map(Ctx& c, size_t o) {
    const PosePiece& pc = c.pose.pieces[o];
    if (pc.ref) return;
    const Box& b = c.cd.boxes[size_t(pc.box)];
    const PageData* pg = c.cd.page(b.child);
    const int bw = b.x1 - b.x0, bh = b.y1 - b.y0;
    std::vector<uint8_t> seen(size_t(bw) * bh, 0);
    auto& out = c.maps[o];
    for (const auto& t : kTri) {
        const PoseVert &A = pc.v[size_t(t[0])], &B = pc.v[size_t(t[1])], &C = pc.v[size_t(t[2])];
        const float au = A.u * pg->w, av = A.v * pg->h, bu = B.u * pg->w, bv = B.v * pg->h, cu = C.u * pg->w, cv = C.v * pg->h;
        float area = edge(au, av, bu, bv, cu, cv);
        if (std::fabs(area) < 1e-6f) continue;
        int tx0 = std::max(b.x0, int(std::floor(std::min({au, bu, cu})))), tx1 = std::min(b.x1, int(std::ceil(std::max({au, bu, cu}))) + 1);
        int ty0 = std::max(b.y0, int(std::floor(std::min({av, bv, cv})))), ty1 = std::min(b.y1, int(std::ceil(std::max({av, bv, cv}))) + 1);
        for (int ty = ty0; ty < ty1; ++ty)
            for (int tx = tx0; tx < tx1; ++tx) {
                size_t li = size_t(ty - b.y0) * bw + (tx - b.x0);
                if (seen[li]) continue;
                float pu = tx + 0.5f, pv = ty + 0.5f;
                float w0 = edge(bu, bv, cu, cv, pu, pv) / area, w1 = edge(cu, cv, au, av, pu, pv) / area, w2 = 1 - w0 - w1;
                if (w0 < -1e-4f || w1 < -1e-4f || w2 < -1e-4f) continue;
                seen[li] = 1;
                float x = w0 * A.x + w1 * B.x + w2 * C.x, y = w0 * A.y + w1 * B.y + w2 * C.y;
                int px = int(std::floor(x)), py = int(std::floor(y));
                int32_t pix = px >= 0 && py >= 0 && px < c.pose.w && py < c.pose.h ? int32_t(py * c.pose.w + px) : -1;
                out.push_back({uint32_t(size_t(pg->y + ty) * c.cd.sheet_w + tx), pix});
            }
    }
}

void over(uint8_t* dst, const uint8_t* src, int opacity = 255) {
    float sa = src[3] / 255.f * opacity / 255.f;
    if (sa <= 0) return;
    float da = dst[3] / 255.f, oa = sa + da * (1 - sa);
    for (int k = 0; k < 3; ++k) dst[k] = uint8_t(std::clamp((src[k] * sa + dst[k] * da * (1 - sa)) / oa + 0.5f, 0.f, 255.f));
    dst[3] = uint8_t(std::clamp(oa * 255 + 0.5f, 0.f, 255.f));
}

void build(Ctx& c) {
    const size_t n = c.pose.pieces.size(), npx = size_t(c.pose.w) * c.pose.h;
    c.ras.assign(n, {});
    c.maps.assign(n, {});
    for (size_t o = 0; o < n; ++o) rasterise(c, o), texel_map(c, o);
    std::vector<int> any(npx, -1), opaque(npx, -1);
    c.composite.assign(npx * 4, 0);
    for (size_t o = 0; o < n; ++o) {
        const Raster& r = c.ras[o];
        for (int y = r.y0; y < r.y1; ++y)
            for (int x = r.x0; x < r.x1; ++x) {
                if (!r.inside(x, y)) continue;
                size_t q = size_t(y) * c.pose.w + x;
                any[q] = int(o);
                if (r.at(x, y)[3]) opaque[q] = int(o);
                over(&c.composite[q * 4], r.at(x, y));
            }
    }
    c.owner.resize(npx);
    for (size_t q = 0; q < npx; ++q) c.owner[q] = opaque[q] >= 0 ? opaque[q] : any[q];
}

bool same(const uint8_t* a, const uint8_t* b, int tol = 0) {
    if (a[3] == 0 && b[3] == 0) return true;
    for (int k = 0; k < 4; ++k)
        if (std::abs(int(a[k]) - int(b[k])) > tol) return false;
    return true;
}

// Sample a PSD layer at a canvas pixel (transparent outside it).
void sample(const psd::Layer& l, int x, int y, uint8_t out[4]) {
    std::memset(out, 0, 4);
    if (l.rgba.empty() || x < l.left || y < l.top || x >= l.right || y >= l.bottom) return;
    std::memcpy(out, &l.rgba[(size_t(y - l.top) * l.width() + (x - l.left)) * 4], 4);
    if (l.opacity != 255) out[3] = uint8_t((out[3] * l.opacity + 127) / 255);
}

void draw_line(std::vector<uint8_t>& img, int w, int h, float ax, float ay, float bx, float by) {
    int x0 = int(std::floor(ax)), y0 = int(std::floor(ay)), x1 = int(std::floor(bx)), y1 = int(std::floor(by));
    int dx = std::abs(x1 - x0), dy = -std::abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (int guard = 0; guard < 100000; ++guard) {
        if (x0 >= 0 && y0 >= 0 && x0 < w && y0 < h && ((x0 + y0) & 1) == 0) {
            uint8_t* p = &img[(size_t(y0) * w + x0) * 4];
            p[0] = 255, p[1] = 0, p[2] = 255, p[3] = 255;
        }
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * e;
        if (e2 >= dy) e += dy, x0 += sx;
        if (e2 <= dx) e += dx, y0 += sy;
    }
}

}  // namespace

std::string piece_layer_name(const ClassData& cd, int id) {
    return parts::name(cd.game_class, parts::part_of_id(cd.game_class, id)) + " \xc2\xb7 piece " + std::to_string(id);
}

int piece_id_from_name(const std::string& name) {
    size_t at = name.rfind("piece ");
    if (at == std::string::npos) return -1;
    size_t i = at + 6, j = i;
    while (j < name.size() && std::isdigit((unsigned char)name[j])) ++j;
    if (j == i || j != name.size() || j - i > 9) return -1;
    return std::atoi(name.c_str() + i);
}

bool ignored_layer(const std::string& name) {
    static const std::string tail = "(ignored)";
    return name.rfind(kBoxPrefix, 0) == 0 || name.rfind("ref ", 0) == 0 ||
           (name.size() >= tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0);
}

Pose make_pose(const ClassData& cd, int motion, double ticks, const std::vector<viewer::DrawPart>& parts) {
    Pose p;
    p.cls = cd.name;
    p.colour = cd.colour;
    p.motion = motion;
    p.motion_name = motion >= 0 && size_t(motion) < cd.mbs.motions.size() ? cd.mbs.motions[motion].name : "";
    p.ticks = ticks;
    std::vector<const viewer::DrawPart*> use;
    for (const auto& d : parts) {
        const bool ref = d.texture >= 0 && cd.ref_slot(d.texture) && size_t(cd.ref_index(d.texture)) < cd.ref_img.size();
        if (!ref && (d.texture < 0 || !cd.body_slot(d.texture) || !cd.box_of_id.count(d.id))) continue;
        bool vis = false;
        for (int k = 0; k < 5; ++k) vis |= d.v[size_t(k)].rgba[3] != 0;
        if (vis) use.push_back(&d);
    }
    std::vector<float> ratios;
    float mnx = 1e9f, mny = 1e9f, mxx = -1e9f, mxy = -1e9f;
    bool body = false;
    for (const auto* d : use) {
        const bool ref = !cd.body_slot(d->texture);
        body |= !ref;
        const PageData* pg = ref ? &cd.ref_pages[size_t(cd.ref_index(d->texture))] : cd.page(d->texture);
        for (int k = 1; k <= 4; ++k) {
            const auto& a = d->v[size_t(k)];
            mnx = std::min(mnx, a.x), mny = std::min(mny, a.y), mxx = std::max(mxx, a.x), mxy = std::max(mxy, a.y);
            if (ref) continue;
            const auto& b = d->v[size_t(k % 4 + 1)];
            float lw = std::hypot(b.x - a.x, b.y - a.y), lt = std::hypot((b.u - a.u) * pg->w, (b.v - a.v) * pg->h);
            if (lw > 1e-3f && lt > 1e-3f) ratios.push_back(lt / lw);
        }
    }
    if (!body) return p;
    std::nth_element(ratios.begin(), ratios.begin() + ratios.size() / 2, ratios.end());
    p.scale = ratios.empty() ? 1.f : std::clamp(ratios[ratios.size() / 2], 0.25f, 8.f);
    p.ox = mnx - kMargin / p.scale;
    p.oy = mny - kMargin / p.scale;
    p.w = std::min(8192, int(std::ceil((mxx - mnx) * p.scale)) + 2 * kMargin);
    p.h = std::min(8192, int(std::ceil((mxy - mny) * p.scale)) + 2 * kMargin);
    for (const auto* d : use) {
        PosePiece pc;
        pc.id = d->id;
        pc.slot = d->texture;
        pc.ref = !cd.body_slot(d->texture);
        pc.box = pc.ref ? -1 : cd.box_of_id.at(d->id);
        for (int k = 0; k < 5; ++k) {
            const auto& v = d->v[size_t(k)];
            pc.v[size_t(k)] = {(v.x - p.ox) * p.scale, (v.y - p.oy) * p.scale, v.u, v.v};
        }
        p.pieces.push_back(pc);
    }
    return p;
}

std::string pose_txt_path(const std::string& path) {
    std::string base = path;
    size_t dot = base.find_last_of('.'), slash = base.find_last_of("/\\");
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) base.resize(dot);
    return base + ".pose.txt";
}

bool write_pose_txt(const std::string& path, const ClassData& cd, const Pose& p, std::string* err) {
    std::ofstream f(upath(path), std::ios::binary | std::ios::trunc);
    if (!f) {
        if (err) *err = "cannot write " + path;
        return false;
    }
    char b[512];
    f << "version 1\nclass " << p.cls << "\nbase_colour " << p.colour << "\nmotion " << p.motion << " " << p.motion_name << "\n";
    std::snprintf(b, sizeof b, "ticks %.3f\ncanvas %d %d\nscale %.9g\norigin %.9g %.9g\n", p.ticks, p.w, p.h, p.scale, p.ox, p.oy);
    f << b;
    f << "# piece <id> <slot> box <child> <x0> <y0> <x1> <y1> then centre + 4 corners: <x> <y> <u> <v>\n";
    f << "# ref <id> <slot> then centre + 4 corners: weapon / shield reference, not editable\n";
    for (const auto& pc : p.pieces) {
        if (pc.ref) {
            f << "ref " << pc.id << " " << pc.slot;
        } else {
            f << "piece " << pc.id << " " << pc.slot;
            const Box& bx = cd.boxes[size_t(pc.box)];
            f << " box " << bx.child << " " << bx.x0 << " " << bx.y0 << " " << bx.x1 << " " << bx.y1;
        }
        for (const auto& v : pc.v) {
            std::snprintf(b, sizeof b, " %.9g %.9g %.9g %.9g", v.x, v.y, v.u, v.v);
            f << b;
        }
        f << "\n";
    }
    f.flush();
    if (!f && err) *err = "write failed: " + path;
    return bool(f);
}

bool read_pose_txt(const std::string& path, Pose& p, std::string* err) {
    std::ifstream f(upath(path));
    if (!f) {
        if (err) *err = "no " + path;
        return false;
    }
    p = Pose{};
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
        else if (k == "motion") { s >> p.motion; std::getline(s >> std::ws, p.motion_name); }
        else if (k == "ticks") s >> p.ticks;
        else if (k == "canvas") s >> p.w >> p.h;
        else if (k == "scale") s >> p.scale;
        else if (k == "origin") s >> p.ox >> p.oy;
        else if (k == "piece") {
            PosePiece pc;
            std::string boxw;
            s >> pc.id >> pc.slot >> boxw >> pc.bchild >> pc.bx0 >> pc.by0 >> pc.bx1 >> pc.by1;
            for (auto& v : pc.v) s >> v.x >> v.y >> v.u >> v.v;
            if (!s) {
                if (err) *err = path + ": bad piece line";
                return false;
            }
            pc.box = -1;
            p.pieces.push_back(pc);
        } else if (k == "ref") {
            PosePiece pc;
            pc.ref = true;
            s >> pc.id >> pc.slot;
            for (auto& v : pc.v) s >> v.x >> v.y >> v.u >> v.v;
            if (!s) {
                if (err) *err = path + ": bad ref line";
                return false;
            }
            p.pieces.push_back(pc);
        }
    }
    if (version != 1 || p.cls.empty() || p.w <= 0 || p.h <= 0 || p.w > 8192 || p.h > 8192) {
        if (err) *err = path + " is not a pose file this app understands";
        return false;
    }
    return true;
}

bool export_pose(const std::string& psd_path, const ClassData& cd, const Image& sheet, const Pose& pose, std::string* err,
                 Image* composite) {
    if (pose.pieces.empty()) {
        if (err) *err = "this pose frame draws no body pieces";
        return false;
    }
    Ctx c{cd, sheet, pose, {}, {}, {}, {}};
    build(c);
    psd::Doc d;
    d.w = pose.w;
    d.h = pose.h;
    psd::Layer all;  // every piece outline in one hidden layer
    all.name = kAllBoxesName;
    all.hidden = true;
    all.right = pose.w, all.bottom = pose.h;
    all.rgba.assign(size_t(pose.w) * pose.h * 4, 0);
    int nref = 0;
    // one closed folder per piece (bottom first: folder end, art, box outline (hidden), folder header)
    for (size_t o = 0; o < pose.pieces.size(); ++o) {
        const auto& pc = pose.pieces[o];
        if (pc.ref) {  // weapon / shield in draw order, outside the folders
            const Raster& r = c.ras[o];
            psd::Layer l;
            l.name = "ref " + std::to_string(++nref) + " (ignored)";
            l.left = r.x0, l.top = r.y0, l.right = r.x1, l.bottom = r.y1;
            l.rgba = r.rgba;
            if (l.rgba.empty()) l.left = l.top = l.right = l.bottom = 0;
            d.layers.push_back(std::move(l));
            continue;
        }
        for (int k = 1; k <= 4; ++k) {
            const auto &a = pc.v[size_t(k)], &b = pc.v[size_t(k % 4 + 1)];
            draw_line(all.rgba, pose.w, pose.h, a.x, a.y, b.x, b.y);
        }
        const std::string id = std::to_string(pc.id);
        psd::Layer end;
        end.name = "</Layer group>";
        end.section = 3;
        end.hidden = true;
        d.layers.push_back(std::move(end));
        // box outline: dotted quad, clipped to the canvas
        float fx0 = 1e9f, fy0 = 1e9f, fx1 = -1e9f, fy1 = -1e9f;
        for (int k = 1; k <= 4; ++k)
            fx0 = std::min(fx0, pc.v[size_t(k)].x), fy0 = std::min(fy0, pc.v[size_t(k)].y), fx1 = std::max(fx1, pc.v[size_t(k)].x),
            fy1 = std::max(fy1, pc.v[size_t(k)].y);
        psd::Layer box;
        box.name = kBoxPrefix + id;
        box.hidden = true;
        const int bx0 = std::clamp(int(std::floor(fx0)), 0, pose.w), by0 = std::clamp(int(std::floor(fy0)), 0, pose.h);
        const int bx1 = std::clamp(int(std::floor(fx1)) + 1, 0, pose.w), by1 = std::clamp(int(std::floor(fy1)) + 1, 0, pose.h);
        if (bx1 > bx0 && by1 > by0) {
            box.left = bx0, box.top = by0, box.right = bx1, box.bottom = by1;
            box.rgba.assign(size_t(bx1 - bx0) * (by1 - by0) * 4, 0);
            for (int k = 1; k <= 4; ++k) {
                const auto &a = pc.v[size_t(k)], &b = pc.v[size_t(k % 4 + 1)];
                draw_line(box.rgba, bx1 - bx0, by1 - by0, a.x - bx0, a.y - by0, b.x - bx0, b.y - by0);
            }
        }
        psd::Layer box_layer = std::move(box);
        const Raster& r = c.ras[o];
        psd::Layer l;
        l.name = piece_layer_name(cd, pc.id);
        l.left = r.x0, l.top = r.y0, l.right = r.x1, l.bottom = r.y1;
        l.rgba = r.rgba;
        if (l.rgba.empty()) l.left = l.top = l.right = l.bottom = 0;
        d.layers.push_back(std::move(l));
        d.layers.push_back(std::move(box_layer));
        psd::Layer head;
        head.name = piece_layer_name(cd, pc.id);
        head.section = 2;
        d.layers.push_back(std::move(head));
    }
    d.layers.push_back(std::move(all));
    psd::Layer paint;
    paint.name = kPaintName;
    d.layers.push_back(std::move(paint));
    d.composite = c.composite;
    if (!psd::write(psd_path, d, err)) return false;
    if (!write_pose_txt(pose_txt_path(psd_path), cd, pose, err)) return false;
    if (composite) {
        composite->w = pose.w;
        composite->h = pose.h;
        composite->rgba = c.composite;
    }
    return true;
}

std::shared_ptr<Layer> import_pose(const std::string& path, const ClassData& cd, const Image& sheet) {
    Pose pose;
    std::string err;
    if (!read_pose_txt(pose_txt_path(path), pose, &err)) throw std::runtime_error(err);
    if (pose.cls != cd.name) throw std::runtime_error("This pose belongs to the " + pose.cls + ", not the " + cd.name + ".");
    if (pose.colour != cd.colour)
        throw std::runtime_error("This pose was exported from colour " + std::to_string(pose.colour + 1) + ". Open the " +
                                 cd.name + " in colour " + std::to_string(pose.colour + 1) + " to load it.");
    for (auto& pc : pose.pieces) {
        if (pc.ref) continue;
        auto it = cd.box_of_id.find(pc.id);
        if (it == cd.box_of_id.end() || !cd.body_slot(pc.slot)) throw std::runtime_error("The pose file lists a piece this class doesn't have.");
        pc.box = it->second;
        const Box& b = cd.boxes[size_t(pc.box)];
        if (b.child != pc.bchild || b.x0 != pc.bx0 || b.y0 != pc.by0 || b.x1 != pc.bx1 || b.y1 != pc.by1)
            throw std::runtime_error("The pose file doesn't match this game data (piece " + std::to_string(pc.id) + ").");
    }
    Ctx c{cd, sheet, pose, {}, {}, {}, {}};
    build(c);
    const size_t npx = size_t(pose.w) * pose.h, n = pose.pieces.size();
    auto L = std::make_shared<Layer>();
    L->path = path;
    L->name = stem_of(path);
    Image out = sheet;
    std::vector<uint8_t> wrote(cd.boxes.size(), 0);  // boxes this import wrote texels of
    size_t outside = 0;
    int dup_conflicts = 0;
    // where ignored paint was (canvas), for the preview overlay
    std::vector<uint8_t> out_mask(npx, 0);
    auto mark = [&](size_t q) {
        if (!out_mask[q]) out_mask[q] = 1, ++outside;
    };
    auto takes_paint = [&](size_t q) { return c.owner[q] >= 0 && !pose.pieces[size_t(c.owner[q])].ref; };

    std::vector<uint8_t> flat;  // flattened mode: the edited canvas
    psd::Doc doc;
    const bool is_psd = lower_ext(path) == ".psd";
    if (is_psd) {
        if (!psd::read(path, doc, &err)) throw std::runtime_error(err);
        if (doc.w != pose.w || doc.h != pose.h)
            throw std::runtime_error("The PSD canvas is " + std::to_string(doc.w) + " x " + std::to_string(doc.h) + "; the pose needs " +
                                     std::to_string(pose.w) + " x " + std::to_string(pose.h) + ". Don't crop or resize it.");
        for (auto& w : doc.warnings) L->warnings.push_back(w);
        bool any_pixels = false;
        for (const auto& l : doc.layers) any_pixels |= l.pixels && !l.rgba.empty();
        if (!any_pixels) {
            if (doc.composite.size() != npx * 4) throw std::runtime_error("The PSD has no pixel layers and no merged image.");
            flat = doc.composite;
            L->warnings.push_back("No layers in the PSD: used the flattened image.");
        }
    } else {
        formats::Image img;
        if (!formats::png_read(path, img, &err)) throw std::runtime_error(err);
        if (img.w != pose.w || img.h != pose.h)
            throw std::runtime_error("The image is " + std::to_string(img.w) + " x " + std::to_string(img.h) + "; the pose needs " +
                                     std::to_string(pose.w) + " x " + std::to_string(pose.h) + ". Don't crop or resize it.");
        flat = std::move(img.rgba);
    }

    if (flat.empty()) {
        // piece layers, matched by name in order
        std::map<int, std::vector<size_t>> occ_of_id, layer_of_id;
        for (size_t o = 0; o < n; ++o)
            if (!pose.pieces[o].ref) occ_of_id[pose.pieces[o].id].push_back(o);
        std::vector<const psd::Layer*> paint;
        for (const auto& l : doc.layers) {
            if (!l.pixels) continue;
            if (ignored_layer(l.name)) continue;
            const int id = piece_id_from_name(l.name);
            if (id >= 0 && occ_of_id.count(id)) {
                layer_of_id[id].push_back(size_t(&l - doc.layers.data()));
                continue;
            }
            if (l.hidden) continue;
            paint.push_back(&l);
        }
        std::vector<const psd::Layer*> layer_of_occ(n, nullptr);
        for (auto& [id, occs] : occ_of_id) {
            auto& ls = layer_of_id[id];
            if (ls.size() != occs.size())
                L->warnings.push_back("piece " + std::to_string(id) + ": " + std::to_string(ls.size()) + " layers for " +
                                      std::to_string(occs.size()) + " in the pose; matched in order.");
            for (size_t k = 0; k < occs.size() && k < ls.size(); ++k) layer_of_occ[occs[k]] = &doc.layers[ls[k]];
        }
        // per box: the topmost occurrence that changed anything wins
        std::map<int, std::vector<std::pair<uint32_t, std::array<uint8_t, 4>>>> by_box;
        for (size_t o = 0; o < n; ++o) {
            const psd::Layer* l = layer_of_occ[o];
            if (!l || l->hidden) continue;
            const Raster& r = c.ras[o];
            std::vector<std::pair<uint32_t, std::array<uint8_t, 4>>> ch;
            for (const auto& m : c.maps[o]) {
                if (m.pixel < 0) continue;
                int x = m.pixel % pose.w, y = m.pixel / pose.w;
                uint8_t P[4], E[4] = {0, 0, 0, 0};
                sample(*l, x, y, P);
                if (r.inside(x, y)) std::memcpy(E, r.at(x, y), 4);
                if (!same(P, E)) {
                    std::array<uint8_t, 4> v{P[0], P[1], P[2], P[3]};
                    if (!P[3]) v = {0, 0, 0, 0};
                    ch.push_back({m.texel, v});
                }
            }
            for (int y = std::max(0, l->top); y < std::min(pose.h, l->bottom); ++y)
                for (int x = std::max(0, l->left); x < std::min(pose.w, l->right); ++x) {
                    uint8_t P[4];
                    sample(*l, x, y, P);
                    if (P[3] && !r.inside(x, y)) mark(size_t(y) * pose.w + x);
                }
            if (ch.empty()) continue;
            int b = pose.pieces[o].box;
            auto it = by_box.find(b);
            if (it != by_box.end() && it->second != ch) ++dup_conflicts;
            by_box[b] = std::move(ch);
        }
        for (auto& [b, ch] : by_box)
            for (auto& [t, v] : ch) std::memcpy(&out.rgba[size_t(t) * 4], v.data(), 4), wrote[size_t(b)] = 1;
        if (!paint.empty()) {
            std::vector<uint8_t> pimg(npx * 4, 0);
            for (const auto* l : paint)
                for (int y = std::max(0, l->top); y < std::min(pose.h, l->bottom); ++y)
                    for (int x = std::max(0, l->left); x < std::min(pose.w, l->right); ++x) {
                        uint8_t P[4];
                        sample(*l, x, y, P);
                        if (P[3]) over(&pimg[(size_t(y) * pose.w + x) * 4], P);
                    }
            for (size_t q = 0; q < npx; ++q)
                if (pimg[q * 4 + 3] && !takes_paint(q)) mark(q);
            for (size_t o = 0; o < n; ++o)
                for (const auto& m : c.maps[o])
                    if (m.pixel >= 0 && c.owner[size_t(m.pixel)] == int(o) && pimg[size_t(m.pixel) * 4 + 3])
                        over(&out.rgba[size_t(m.texel) * 4], &pimg[size_t(m.pixel) * 4]), wrote[size_t(pose.pieces[o].box)] = 1;
        }
    } else {
        // flattened: diff against our own flattened render; changes go to the topmost piece there
        constexpr int kTol = 2;
        auto box_dot = [](const uint8_t* p) { return p[0] == 255 && p[1] == 0 && p[2] == 255 && p[3] == 255; };  // shown box outlines
        for (size_t q = 0; q < npx; ++q)
            if (!same(&flat[q * 4], &c.composite[q * 4], kTol) && !box_dot(&flat[q * 4]) && !takes_paint(q)) mark(q);
        for (size_t o = 0; o < n; ++o)
            for (const auto& m : c.maps[o]) {
                if (m.pixel < 0 || c.owner[size_t(m.pixel)] != int(o)) continue;
                const uint8_t* F = &flat[size_t(m.pixel) * 4];
                if (same(F, &c.composite[size_t(m.pixel) * 4], kTol) || box_dot(F)) continue;
                uint8_t* t = &out.rgba[size_t(m.texel) * 4];
                wrote[size_t(pose.pieces[o].box)] = 1;
                if (F[3]) std::memcpy(t, F, 4);
                else std::memset(t, 0, 4);
            }
    }
    if (outside) {
        L->warnings.push_back(std::to_string(outside) + " painted pixels fall outside the pieces and were ignored (art can't grow past its piece)." +
                              " Click to show them in red in the preview.");
        auto& op = L->outside;
        op.motion = pose.motion, op.ticks = pose.ticks, op.scale = pose.scale, op.ox = pose.ox, op.oy = pose.oy, op.count = outside;
        op.mask.w = pose.w, op.mask.h = pose.h;
        op.mask.rgba.assign(npx * 4, 0);
        for (size_t q = 0; q < npx; ++q)
            if (out_mask[q]) op.mask.rgba[q * 4] = 255, op.mask.rgba[q * 4 + 1] = 40, op.mask.rgba[q * 4 + 2] = 40, op.mask.rgba[q * 4 + 3] = 200;
    }
    if (dup_conflicts)
        L->warnings.push_back(std::to_string(dup_conflicts) + " pieces are drawn twice in this pose and were painted differently; the top one was used.");
    // the new layer owns the boxes that changed
    L->img.w = cd.sheet_w;
    L->img.h = cd.sheet_h;
    L->img.rgba.assign(size_t(cd.sheet_w) * cd.sheet_h * 4, 0);
    L->owns.assign(cd.boxes.size(), 0);
    for (size_t i = 0; i < cd.boxes.size(); ++i) {
        const Box& b = cd.boxes[i];
        if (!wrote[i]) continue;  // overlapping neighbours of a written box stay unowned
        bool changed = false;
        for (int y = 0; y < b.y1 - b.y0 && !changed; ++y) {
            size_t off = (size_t(cd.sy0(b) + y) * cd.sheet_w + b.x0) * 4;
            changed = std::memcmp(&out.rgba[off], &sheet.rgba[off], size_t(b.x1 - b.x0) * 4) != 0;
        }
        if (!changed) continue;
        L->owns[i] = 1;
        for (int y = 0; y < b.y1 - b.y0; ++y) {
            size_t off = (size_t(cd.sy0(b) + y) * cd.sheet_w + b.x0) * 4;
            std::memcpy(&L->img.rgba[off], &out.rgba[off], size_t(b.x1 - b.x0) * 4);
        }
    }
    if (!L->owned_count()) L->warnings.push_back("Nothing changed compared to the export.");
    return L;
}

}  // namespace dcp::sprite
