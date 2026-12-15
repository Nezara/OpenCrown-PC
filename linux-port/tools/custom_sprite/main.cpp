// "OpenCrown Custom Sprite" (custom-sprite, Linux): edit a class's body sprite sheet as PNG layers and install it to
// <user dir>/CustomSprite/<Class>/ for the game (notes/custom_sprite.md; user dir = dcp::user_dir(), the same folder as
// saves / input.ini / launcher.ini, since the AppImage is read-only). Dear ImGui on SDL3 + OpenGL 3.3.
// Options: --root DIR (default: the user dir), --dump DIR (default: <user dir>/launcher.ini), --class N --colour N,
// --screenshot PNG [--frames N] [--tutorial STEP], --test (scripted extract / load / install check, prints results),
// --install (loads each --load layer onto the class, installs, exits).
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <sstream>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common/input_defaults.h"
#include "custom_sprite/body_parts.h"
#include "custom_sprite/exports.h"
#include "custom_sprite/pose.h"
#include "custom_sprite/psd.h"
#include "custom_sprite/sheet.h"
#include "dcp_viewer/anim.h"
#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl3.h"
#include "render/gl.h"

using namespace dcp::gl;
using dcp::formats::Image;
using dcp::sprite::ClassData;
using dcp::sprite::Layer;

namespace {

constexpr GLenum kUnpackRowLength = 0x0CF2;
const char* const kClassNames[6] = {"Fighter", "Amazon", "Elf", "Dwarf", "Sorceress", "Wizard"};
const ImVec4 kGold(0.93f, 0.76f, 0.38f, 1), kWarn(1.0f, 0.70f, 0.30f, 1), kBad(1.0f, 0.42f, 0.38f, 1),
    kGood(0.55f, 0.88f, 0.55f, 1), kDim(0.62f, 0.60f, 0.56f, 1);

double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::string user_dir() { return dcp::user_dir(); }  // saves / input.ini / launcher.ini dir (read-only AppImage)

std::string upper(std::string s) {
    for (auto& c : s) c = char(std::toupper((unsigned char)c));
    return s;
}

std::string native(std::string p) { return p; }  // shown paths: "/" separated already

std::string trim(std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// key = value lines
std::vector<std::pair<std::string, std::string>> read_ini(const std::string& path) {
    std::vector<std::pair<std::string, std::string>> out;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        line = trim(line);
        size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        out.push_back({trim(line.substr(0, eq)), trim(line.substr(eq + 1))});
    }
    return out;
}

struct AppIni {
    bool tutorial_done = false;
    int cls = 0, colour = 0;
};

AppIni load_app_ini(const std::string& path) {
    AppIni a;
    for (auto& [k, v] : read_ini(path)) {
        if (k == "tutorial_done") a.tutorial_done = v == "1" || v == "true";
        else if (k == "class") a.cls = std::clamp(std::atoi(v.c_str()), 0, 5);
        else if (k == "colour") a.colour = std::clamp(std::atoi(v.c_str()), 0, 4);
    }
    return a;
}

void save_app_ini(const std::string& path, const AppIni& a) {
    std::ofstream f(path, std::ios::trunc);
    f << "# OpenCrown Custom Sprite\ntutorial_done = " << (a.tutorial_done ? "true" : "false") << "\nclass = " << a.cls
      << "\ncolour = " << a.colour << "\n";
}

std::string format_size(uint64_t b) {
    char s[32];
    if (b >= (1u << 20)) std::snprintf(s, sizeof s, "%.1f MB", b / 1048576.0);
    else std::snprintf(s, sizeof s, "%.0f KB", b / 1024.0);
    return s;
}

uint64_t file_size(const std::string& p) {
    std::error_code ec;
    auto n = std::filesystem::file_size(std::filesystem::path(p), ec);
    return ec ? 0 : n;
}

// ---- GL helpers ----
GLuint make_texture(int w, int h, const void* rgba, bool nearest_mag, int row_length = 0) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(kUnpackRowLength, row_length);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glPixelStorei(kUnpackRowLength, 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, nearest_mag ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

void free_texture(GLuint& t) {
    if (t) glDeleteTextures(1, &t);
    t = 0;
}

// Uploads a linear BC7 page and reads it back as RGBA8 (our CPU decoder lacks some BC7 modes). Returns the texture.
GLuint decode_bc7(const dcp::sprite::PageData& p, std::vector<uint8_t>& rgba) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_BPTC_UNORM, p.w, p.h, 0, GLsizei(p.bc7.size()), p.bc7.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    rgba.assign(size_t(p.w) * p.h * 4, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    return t;
}

// Decodes every page into cd.original (and the weapon / shield atlases into cd.ref_img); returns the BC7 textures (per
// page) for the "original" preview, and the reference textures in *ref_tex (freed when null).
std::vector<GLuint> decode_pages(ClassData& cd, std::vector<GLuint>* ref_tex = nullptr) {
    std::vector<GLuint> tex;
    cd.original.w = cd.sheet_w;
    cd.original.h = cd.sheet_h;
    cd.original.rgba.assign(size_t(cd.sheet_w) * cd.sheet_h * 4, 0);
    std::vector<uint8_t> px;
    for (auto& p : cd.pages) {
        tex.push_back(decode_bc7(p, px));
        for (int y = 0; y < p.h; ++y)
            std::memcpy(&cd.original.rgba[(size_t(p.y + y) * cd.sheet_w) * 4], &px[size_t(y) * p.w * 4], size_t(p.w) * 4);
        std::vector<uint8_t>().swap(p.bc7);
    }
    cd.ref_img.clear();
    for (auto& p : cd.ref_pages) {
        Image img;
        img.w = p.w, img.h = p.h;
        GLuint t = decode_bc7(p, img.rgba);
        if (ref_tex) ref_tex->push_back(t);
        else free_texture(t);
        cd.ref_img.push_back(std::move(img));
        std::vector<uint8_t>().swap(p.bc7);
    }
    return tex;
}

// Start ticks of each frame of a motion's main track, walked like MbsPlayer::advance (stop / jump / wrap) until it
// holds or repeats. *loop = tick at which it loops (0 = it stops).
std::vector<double> frame_keys(const dcp::formats::Mbs& mbs, int m, double* loop) {
    std::vector<double> keys;
    *loop = 0;
    const auto& mo = mbs.motions[size_t(m)];
    if (!mo.track_count) return keys;
    const auto& tr = mbs.tracks[mo.first_track + (mo.main_track < mo.track_count ? mo.main_track : 0)];
    if (!tr.frame_count) return keys;
    int idx = std::clamp<int>(tr.start, 0, tr.frame_count - 1);
    std::vector<uint8_t> seen(tr.frame_count, 0);
    double t = 0;
    for (int guard = 0; guard < 512 && !seen[size_t(idx)]; ++guard) {
        seen[size_t(idx)] = 1;
        const auto& f = mbs.frames[tr.first_frame + idx];
        if (f.duration > 0 && (keys.empty() || t > keys.back())) keys.push_back(t);
        if (f.flags & 0x08) return keys;  // holds here
        t += f.duration;
        if ((f.flags & 0x04) && f.jump < tr.frame_count) idx = f.jump;
        else if (++idx >= tr.frame_count) idx = 0;
    }
    *loop = t;
    if (keys.empty()) keys.push_back(0);
    return keys;
}

// Frame index of a time on a key list (same rule as the frame slider).
int key_index(const std::vector<double>& keys, double loop, double ticks) {
    if (keys.empty()) return 0;
    double t = loop > 0 ? std::fmod(ticks, loop) : ticks;
    int k = 0;
    while (k + 1 < int(keys.size()) && keys[size_t(k) + 1] <= t + 1e-6) ++k;
    return k;
}

// Boxes drawn by one frame (body pieces with some alpha).
std::vector<int> frame_boxes(const ClassData& cd, const std::vector<dcp::viewer::DrawPart>& parts) {
    std::vector<int> out;
    for (const auto& d : parts) {
        if (d.texture < 0 || !cd.body_slot(d.texture)) continue;
        auto it = cd.box_of_id.find(d.id);
        if (it != cd.box_of_id.end()) out.push_back(it->second);
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// Re-imports stack[i] from its file onto the merge of the visible layers below it; keeps its visibility.
std::shared_ptr<Layer> reimport_layer(const ClassData& cd, const std::vector<std::shared_ptr<Layer>>& stack, size_t i) {
    std::vector<std::shared_ptr<const Layer>> below;
    for (size_t k = 0; k < i; ++k)
        if (stack[k]->visible) below.push_back(stack[k]);
    const Image base = dcp::sprite::merge(cd, below);
    auto L = dcp::sprite::load_any(stack[i]->path, cd, base);
    L->visible = stack[i]->visible;
    return L;
}

// File state for live reload: (exists, size, mtime) of the file and each sidecar.
struct Stamp {
    std::vector<int64_t> v;
    bool operator==(const Stamp& o) const { return v == o.v; }
    bool operator!=(const Stamp& o) const { return v != o.v; }
};
Stamp stamp_of(const std::string& path) {
    Stamp s;
    for (const auto& f : dcp::sprite::watch_paths(path)) {
        struct stat st;
        if (stat(f.c_str(), &st) != 0) { s.v.insert(s.v.end(), {0, 0, 0}); continue; }
        s.v.push_back(1);
        s.v.push_back(int64_t(st.st_size));
        s.v.push_back(int64_t(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec);
    }
    return s;
}

// xdg-open children (detached, no shell); reaped by reap_openers so they leave no zombies.
std::vector<pid_t> g_openers;
void reap_openers() {
    std::erase_if(g_openers, [](pid_t pid) { return waitpid(pid, nullptr, WNOHANG) != 0; });
}
void xdg_open(const std::string& p) {
    reap_openers();
    const char* argv[] = {"xdg-open", p.c_str(), nullptr};
    std::vector<char*> env;  // without LD_PRELOAD (Steam's overlay), like the launcher
    for (char** e = environ; *e; ++e)
        if (std::strncmp(*e, "LD_PRELOAD=", 11) != 0) env.push_back(*e);
    env.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addclosefrom_np(&fa, 3);
    pid_t pid;
    if (posix_spawnp(&pid, "xdg-open", &fa, nullptr, const_cast<char**>(argv), env.data()) == 0) g_openers.push_back(pid);
    else std::fprintf(stderr, "custom-sprite: xdg-open not found; open %s by hand\n", p.c_str());
    posix_spawn_file_actions_destroy(&fa);
}

// Error before / without the UI: a message box when a desktop is there, stderr always.
void error_box(const char* title, const char* msg) {
    std::fprintf(stderr, "%s: %s\n", title, msg);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, msg, nullptr);
}

const char* first_font(std::initializer_list<const char*> files) {
    struct stat st;
    for (const char* f : files)
        if (stat(f, &st) == 0 && S_ISREG(st.st_mode)) return f;
    return nullptr;
}

void open_in_editor(const std::string& path) { xdg_open(path); }  // the desktop's default app for the file type
void open_folder(const std::string& path) {  // the folder holding the file (xdg-open cannot select a file)
    const size_t slash = path.find_last_of('/');
    xdg_open(slash == std::string::npos ? std::string(".") : slash == 0 ? std::string("/") : path.substr(0, slash));
}

const char* kVs = R"(#version 330 core
layout(location=0) in vec2 aPos; layout(location=1) in vec2 aUv; layout(location=2) in vec4 aCol;
uniform mat4 uProj; out vec2 vUv; out vec4 vCol;
void main(){ vUv=aUv; vCol=aCol; gl_Position=uProj*vec4(aPos,0.0,1.0); })";
const char* kFs = R"(#version 330 core
in vec2 vUv; in vec4 vCol; uniform sampler2D uTex; out vec4 o;
void main(){ o=texture(uTex,vUv)*vCol; })";

GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    return s;
}

// Sprite preview: MBS body parts into an offscreen texture.
struct Preview {
    GLuint prog = 0, vao = 0, vbo = 0, fbo = 0, tex = 0;
    int w = 0, h = 0;
    GLint u_proj = -1;
    std::vector<dcp::viewer::DrawVert> batch;

    void init() {
        prog = glCreateProgram();
        glAttachShader(prog, compile(GL_VERTEX_SHADER, kVs));
        glAttachShader(prog, compile(GL_FRAGMENT_SHADER, kFs));
        glLinkProgram(prog);
        u_proj = glGetUniformLocation(prog, "uProj");
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &vbo);
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        using dcp::viewer::DrawVert;
        glVertexAttribPointer(0, 2, GL_FLOAT, 0, sizeof(DrawVert), (void*)offsetof(DrawVert, x));
        glVertexAttribPointer(1, 2, GL_FLOAT, 0, sizeof(DrawVert), (void*)offsetof(DrawVert, u));
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, 1, sizeof(DrawVert), (void*)offsetof(DrawVert, rgba));
        for (int i = 0; i < 3; ++i) glEnableVertexAttribArray(i);
        glBindVertexArray(0);
        glGenFramebuffers(1, &fbo);
    }
    void resize(int nw, int nh) {
        if (nw == w && nh == h && tex) return;
        free_texture(tex);
        w = std::max(nw, 8), h = std::max(nh, 8);
        tex = make_texture(w, h, nullptr, false);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    // Part byte +6 blend mode (see dcp_viewer); 3..5 approximate with destination alpha.
    static void set_blend(int b) {
        bool dst = b >= 3 && b <= 5;
        int row = dst ? b - 3 : (b == 6 ? 0 : b);
        GLenum f = dst ? GL_DST_ALPHA : GL_SRC_ALPHA;
        glBlendEquation(row == 2 ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
        glBlendFunc(f, row == 0 ? (dst ? GL_ONE_MINUS_DST_ALPHA : GL_ONE_MINUS_SRC_ALPHA) : GL_ONE);
    }
    // bg: 0 dark, 1 grey, 2 light, 3 checker. ref_tex: weapon / shield atlases (empty = not drawn).
    void render(const ClassData& cd, const std::vector<dcp::viewer::DrawPart>& parts, const std::vector<GLuint>& page_tex,
                const std::vector<GLuint>& ref_tex, float cx, float cy, float zoom, int bg, GLuint checker) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, w, h);
        glDisable(GL_SCISSOR_TEST);
        static const float bgc[4] = {0.16f, 0.45f, 0.82f, 0.30f};
        glClearColor(bgc[bg & 3], bgc[bg & 3] * (bg == 0 ? 0.94f : 1), bgc[bg & 3] * (bg == 0 ? 1.06f : 1), 1);
        glClear(GL_COLOR_BUFFER_BIT);
        float proj[16] = {};
        proj[0] = 2 * zoom / w;
        proj[5] = -2 * zoom / h;
        proj[10] = 1;
        proj[12] = -cx * proj[0];
        proj[13] = -cy * proj[5];
        proj[15] = 1;
        glUseProgram(prog);
        glUniformMatrix4fv(u_proj, 1, 0, proj);
        glUniform1i(glGetUniformLocation(prog, "uTex"), 0);
        glActiveTexture(GL_TEXTURE0);
        glBindVertexArray(vao);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glEnable(GL_BLEND);
        if (bg == 3 && checker) {  // checker squares of 12 px over the view
            const float hw = w / (2 * zoom), hh = h / (2 * zoom), su = w / 24.f, sv = h / 24.f;
            dcp::viewer::DrawVert q[4];
            const float xs[4] = {cx - hw, cx + hw, cx + hw, cx - hw}, ys[4] = {cy - hh, cy - hh, cy + hh, cy + hh};
            const float us[4] = {0, su, su, 0}, vs[4] = {0, 0, sv, sv};
            for (int k = 0; k < 4; ++k) {
                q[k] = {};
                q[k].x = xs[k], q[k].y = ys[k], q[k].u = us[k], q[k].v = vs[k];
                std::memset(q[k].rgba, 255, 4);
            }
            for (int i : {0, 1, 2, 0, 2, 3}) batch.push_back(q[i]);
            glBindTexture(GL_TEXTURE_2D, checker);
            glBlendEquation(GL_FUNC_ADD);
            glBlendFunc(GL_ONE, GL_ZERO);
            glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(batch.size() * sizeof(batch[0])), batch.data(), GL_STREAM_DRAW);
            glDrawArrays(GL_TRIANGLES, 0, GLsizei(batch.size()));
            batch.clear();
        }
        GLuint cur = 0;
        int blend = -1;
        auto flush = [&] {
            if (batch.empty()) return;
            glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(batch.size() * sizeof(batch[0])), batch.data(), GL_STREAM_DRAW);
            glDrawArrays(GL_TRIANGLES, 0, GLsizei(batch.size()));
            batch.clear();
        };
        for (const auto& p : parts) {
            if (p.texture < 0) continue;
            GLuint t = 0;
            if (cd.body_slot(p.texture)) {
                for (size_t i = 0; i < cd.pages.size(); ++i)
                    if (cd.pages[i].child == p.texture) t = page_tex[i];
            } else if (int ri = cd.ref_index(p.texture); ri >= 0 && size_t(ri) < ref_tex.size()) {
                t = ref_tex[size_t(ri)];  // weapon / shield reference
            }
            if (!t) continue;
            if (t != cur || p.blend != blend) {
                flush();
                glBindTexture(GL_TEXTURE_2D, t);
                set_blend(p.blend);
                cur = t;
                blend = p.blend;
            }
            static const int fan[12] = {0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5};
            for (int i : fan) batch.push_back(p.v[i]);
        }
        flush();
        glBindVertexArray(0);
        glBlendEquation(GL_FUNC_ADD);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
};

// Point (world) inside a part's fan -> its atlas UV. False when outside.
bool fan_uv(const dcp::viewer::DrawPart& d, float x, float y, float& u, float& v) {
    static const int tri[4][3] = {{0, 1, 2}, {0, 2, 3}, {0, 3, 4}, {0, 4, 1}};
    auto edge = [](float ax, float ay, float bx, float by, float px, float py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); };
    for (const auto& t : tri) {
        const auto &A = d.v[size_t(t[0])], &B = d.v[size_t(t[1])], &C = d.v[size_t(t[2])];
        float area = edge(A.x, A.y, B.x, B.y, C.x, C.y);
        if (std::fabs(area) < 1e-6f) continue;
        float w0 = edge(B.x, B.y, C.x, C.y, x, y) / area, w1 = edge(C.x, C.y, A.x, A.y, x, y) / area, w2 = 1 - w0 - w1;
        if (w0 < 0 || w1 < 0 || w2 < 0) continue;
        u = w0 * A.u + w1 * B.u + w2 * C.u, v = w0 * A.v + w1 * B.v + w2 * C.v;
        return true;
    }
    return false;
}

// ---- background jobs ----
struct Worker {
    std::thread th;
    std::atomic<bool> finished{false};
    bool busy = false;
    std::string label, error;
    std::function<void()> done;
    double t0 = 0;

    // fn runs on the worker and returns what to run on the main thread afterwards.
    void run(const std::string& what, std::function<std::function<void()>()> fn) {
        busy = true;
        finished = false;
        label = what;
        error.clear();
        done = nullptr;
        t0 = now_s();
        th = std::thread([this, fn] {
            try {
                done = fn();
            } catch (const std::exception& e) {
                error = e.what();
            }
            finished = true;
        });
    }
    // Returns true when a job just ended (done / error ready to use).
    bool poll() {
        if (!busy || !finished) return false;
        th.join();
        busy = false;
        return true;
    }
};

// File dialog results arrive on another thread.
struct DialogResult { int kind; std::string path; };
std::mutex g_dlg_mu;
std::deque<DialogResult> g_dlg;
enum DlgKind { kDlgExtract = 1, kDlgLoad, kDlgSaveFull, kDlgExtractPsd, kDlgExtractParts, kDlgSaveFullPsd };

void SDLCALL on_dialog(void* user, const char* const* files, int) {
    if (!files || !files[0]) return;
    std::lock_guard<std::mutex> lk(g_dlg_mu);
    g_dlg.push_back({int(intptr_t(user)), files[0]});
}

// ---- tutorial ----
enum Target { kTSheet, kTPreview, kTLayers, kTOpen, kTExtract, kTLoad, kTSaveFull, kTRecolour, kTInstall, kTWindow, kTargets };
struct TutStep { Target target; const char* title; const char* text; };
const TutStep kTut[] = {
    {kTSheet, "Full sprite sheet",
     "This is your character's whole body art, as the game stores it. Each piece of the body sits in its own box.\n\n"
     "Scroll to zoom, drag to move. Boxes of the current animation light up, the current frame's brightest. A green "
     "corner marks an edited piece; the header counts them. Show untouched and Next untouched find what is left."},
    {kTPreview, "Preview",
     "The character plays the current animation here. Pick the kind of animation, the animation, then a frame.\n\n"
     "Point at the character to see which piece is under the cursor (and its box on the sheet); click it to find it on "
     "the sheet. Scroll to zoom, drag to move, Fit to reset, and pick a background. Weapons are shown for reference "
     "only. Extract uses the frame you see."},
    {kTLayers, "Layers",
     "Your layers sit on top of the original sheet. When two layers own the same box, the upper one wins.\n\n"
     "Show / hide, move or remove layers, or open a layer's file in your paint program or its folder. With Auto "
     "reload on, saving the file in your paint program updates the layer here. Warnings appear under a layer."},
    {kTOpen, "Open class", "Pick the character and the colour your art starts from. Your layers for that colour come back."},
    {kTExtract, "Extract pose layer",
     "Three kinds:\n\n- Assembled pose (PSD): the character as it stands in the preview, one folder per piece "
     "(named after its body part) with its art and its box outline (hidden). Paint on \"Paint here\" or on the "
     "pieces.\n\n- Body part (PSD): every piece of one body part side by side, flat and unwarped.\n\n- On the sheet "
     "(PNG): the pose's pieces where they sit on the sheet, with pink dotted guides. It is also added as a layer."},
    {kTLoad, "Load image layer",
     "Brings an edited PSD or PNG back as a new layer on top; the boxes it changed flash on the sheet. Every box it owns "
     "is replaced completely: fully transparent pixels erase the old art (that's how you make hair shorter)."},
    {kTSaveFull, "Save full image",
     "Saves the whole sheet as it looks now, as a PNG with guides or a PSD with box outlines and piece numbers "
     "(hidden layers), to edit everything at once. Load it back like any layer."},
    {kTRecolour, "Recolour",
     "Shifts hue, saturation, brightness and contrast, or tints, the whole sheet or one body part. The preview "
     "updates as you drag; Add as layer saves it as a new layer."},
    {kTInstall, "Install custom sprite",
     "Writes your finished sheet where the game finds it. In the game, choose Custom Sprite on the Edit / Create "
     "character screen."},
    {kTWindow, "Editing your files",
     "Open the file in any paint program (Krita, GIMP, Photoshop, Photopea, ...). Keep the image size. Save a PSD as "
     "PSD (8 bits per channel), or export it flattened as a PNG next to it with the same name. Keep the .pose.txt / "
     ".parts.txt file beside it. Layers named \"(ignored)\", box and ref layers are never read. Then use Load image "
     "layer (or just save, with Auto reload)."},
    {kTWindow, "Limits",
     "Art can change or shrink inside a box, but never grow past it.\n\nPieces are shared between poses: change one, "
     "and every pose that uses it changes too. Some pieces are drawn only in a few frames of an animation, so an edit "
     "there shows only in those frames.\n\nOnly the body is edited, not weapons. Other players online see you with the "
     "default look."},
};
constexpr int kTutSteps = int(sizeof kTut / sizeof kTut[0]);
struct TRect { ImVec2 min, max; };

// ---- animation groups (by keywords in the game's motion names; first match wins) ----
struct AnimCat { const char* name; std::vector<const char*> keys; };
const AnimCat kAnimCat[] = {
    {"Idle", {"IDLE"}},
    {"Walk", {}},  // MOVE / TURN, matched after the others below
    {"Run", {}},
    {"Jump", {"JUMP", "FLOAT"}},
    {"Attack", {"ATTACK", "BASH", "THROW", "TACKLE", "SHOT", "SHOOT", "ARROW", "_AT_"}},
    {"Skills", {"ABILITY", "TEMPEST", "CYCLONE", "WAVE", "POWER", "MAGIC", "SPELL", "CAST", "SUMMON", "FRENZY", "PUMP"}},
    {"Guard", {"GUARD"}},
    {"Slide", {"SLIDING", "DASH", "ROLL"}},
    {"Hurt and knockdown", {"KNOCKBACK", "BLOWDOWN", "DIE", "WAKE", "PRESS", "STAN", "IMPACT", "DAMAGE"}},
    {"Items and food", {"GET", "USE", "TAKE", "EAT", "DRINK", "UI_ON", "ARMS_", "BARREL", "LOST"}},
    {"Hold", {"HOLD"}},
    {"Other", {}},
};
constexpr int kAnimCats = int(sizeof kAnimCat / sizeof kAnimCat[0]);

int anim_category(const std::string& name) {
    auto has = [&](const char* k) { return name.find(k) != std::string::npos; };
    static const int order[] = {5, 4, 3, 6, 7, 8, 9, 10};  // Skills, Attack, Jump, Guard, Slide, Hurt, Items, Hold
    for (int c : order)
        for (const char* k : kAnimCat[c].keys)
            if (has(k)) return c;
    if (has("RUN")) return 2;
    if (has("MOVE") || has("TURN")) return 1;
    if (has("IDLE")) return 0;
    return kAnimCats - 1;
}

// "K_IDLE_A" -> "K Idle A"
std::string anim_label(const std::string& name) {
    std::string out;
    bool start = true;
    for (char ch : name) {
        if (ch == '_') { out += ' '; start = true; continue; }
        out += start ? char(std::toupper((unsigned char)ch)) : char(std::tolower((unsigned char)ch));
        start = false;
    }
    return out.empty() ? "(unnamed)" : out;
}

// ---- app ----
struct App {
    std::string root, dump, ini_path, auto_load;
    AppIni ini;
    float scale = 1;
    SDL_Window* win = nullptr;

    std::shared_ptr<ClassData> cd;
    std::shared_ptr<const Image> merged;
    std::vector<GLuint> orig_tex, edit_tex;
    std::vector<std::shared_ptr<Layer>> layers;  // [0] = bottom (just above the original)
    std::vector<int> motions;
    int pose = 0;
    std::vector<uint8_t> pose_owns;
    std::vector<std::vector<int>> groups;  // per kAnimCats entry: indices into motions
    std::vector<double> key_t;             // start tick of each frame of the current animation's main track
    double loop_t = 0;                     // tick at which the main track loops (0 = it stops)
    Worker job;
    std::string status;
    ImVec4 status_col = kDim;
    bool merge_again = false;
    std::deque<std::function<void()>> queued;  // run when the worker is free
    std::vector<GLuint> ref_tex;               // weapon / shield atlases (reference)
    std::vector<uint8_t> edited;               // per box: the merge differs from the original
    struct FrameRef { int pose, key; std::vector<int> boxes; };
    std::vector<FrameRef> all_frames;          // every frame of every animation (worker, at Open class)

    // live reload
    bool auto_reload = true;
    struct Watch { Stamp known, seen; bool want = false; double fail_t0 = 0; };
    std::map<const Layer*, Watch> watch;
    double next_poll = 0;

    // import feedback
    std::vector<uint8_t> pulse;
    double pulse_t0 = -10;
    std::map<const Layer*, GLuint> outside_tex;
    std::set<const Layer*> outside_off;
    std::string last_export;
    bool restoring = false;

    // recolour
    bool rc_open = false, rc_dirty = false, rc_shown = false;
    double rc_t = 0;
    dcp::sprite::Recolour rc;

    // sheet view
    float sx = 0, sy = 0, szoom = 0;  // sheet point at the view's top-left, screen px per sheet px (0 = fit)
    bool guides = false, show_untouched = false;
    GLuint checker = 0;
    ImVec2 sheet_size{0, 0};
    int hover_box_sheet = -1, hover_box_pv = -1;  // box pointed at on the sheet / in the preview

    // preview
    Preview pv;
    std::unique_ptr<dcp::viewer::MbsPlayer> player;
    bool paused = false, show_edit = true, weapons = true;
    float bx0 = -100, by0 = -200, bx1 = 100, by1 = 50;  // pose bounds (world)
    double last_t = now_s();
    int pv_bg = 0;                       // 0 dark, 1 grey, 2 light, 3 checker
    float pv_zoom = 1, pv_px = 0, pv_py = 0;  // zoom on top of Fit, pan (world)
    std::vector<dcp::viewer::DrawPart> cur_parts;
    std::vector<uint8_t> frame_owns;     // boxes the frame on screen draws
    ImVec2 hover_probe{-1, -1};          // a point on the character (screenshots)

    // ui
    bool open_popup = false, confirm_open = false, extract_popup = false, save_full_popup = false;
    int extract_kind = 0;   // 0 assembled PSD, 1 on the sheet PNG, 2 body part PSD
    int extract_part = 0;   // body part index (count = Other)
    int save_full_kind = 0; // 0 PNG, 1 PSD
    double pose_ticks = 0;  // preview time in the current pose
    std::string preview_hint;
    int pick_cls = 0, pick_colour = 0;
    struct Pending { int kind; std::string path; } pending{0, {}};
    int tut = -1;
    TRect tut_rect[kTargets];
    ImVec2 tut_size{0, 0};
    ImVec2 tut_btn[3];  // Back, Next, Skip centres (click test)

    void set_status(const std::string& s, ImVec4 c) { status = s, status_col = c; }
    std::string work_dir() const { return dcp::sprite::class_dir(root, *cd) + "/work"; }

    void upload_edit(const Image* img = nullptr) {
        if (!img) img = merged.get();
        for (auto& t : edit_tex) free_texture(t);
        edit_tex.clear();
        for (const auto& p : cd->pages)
            edit_tex.push_back(make_texture(p.w, p.h, &img->rgba[size_t(p.y) * cd->sheet_w * 4], true, cd->sheet_w));
    }

    void later(std::function<void()> f) { queued.push_back(std::move(f)); }

    std::vector<dcp::sprite::ProjectEntry> project_entries() const {
        std::vector<dcp::sprite::ProjectEntry> e;
        for (const auto& L : layers) e.push_back({L->path, L->visible});
        return e;
    }
    // Layers added / removed / moved / shown / hidden: remember the stack, merge again.
    void stack_changed() {
        if (cd && !restoring) {
            std::string err;
            dcp::sprite::write_project(dcp::sprite::project_path(work_dir(), cd->colour), *cd, project_entries(), &err);
        }
        remerge();
    }
    void forget(const Layer* L) {
        watch.erase(L);
        outside_off.erase(L);
        auto it = outside_tex.find(L);
        if (it != outside_tex.end()) free_texture(it->second), outside_tex.erase(it);
    }
    void set_pulse(const std::vector<uint8_t>& boxes) { pulse = boxes, pulse_t0 = now_s(); }

    // Restores the layer stack of this class and colour from the project file.
    void restore_project() {
        std::vector<dcp::sprite::ProjectEntry> e;
        dcp::sprite::read_project(dcp::sprite::project_path(work_dir(), cd->colour), *cd, e);
        if (e.empty()) {
            if (!auto_load.empty()) load(auto_load), auto_load.clear();
            return;
        }
        auto c = cd;
        restoring = true;
        job.run("Restoring layers...", [this, c, e]() -> std::function<void()> {
            std::vector<std::shared_ptr<Layer>> got;
            std::vector<Stamp> st;
            int missing = 0;
            std::string first_err;
            int errs = 0;
            for (const auto& x : e) {
                if (!dcp::sprite::file_exists(x.path)) { ++missing; continue; }
                try {
                    std::vector<std::shared_ptr<const Layer>> below;
                    for (auto& l : got)
                        if (l->visible) below.push_back(l);
                    Stamp s0 = stamp_of(x.path);
                    auto L = dcp::sprite::load_any(x.path, *c, dcp::sprite::merge(*c, below));
                    L->visible = x.visible;
                    got.push_back(L), st.push_back(s0);
                } catch (const std::exception& ex) {
                    if (!errs++) first_err = x.path + ": " + ex.what();
                }
            }
            return [this, c, got, st, missing, errs, first_err] {
                restoring = false;
                if (cd != c) return;
                layers = got;
                for (size_t i = 0; i < layers.size(); ++i) watch[layers[i].get()].known = watch[layers[i].get()].seen = st[i];
                std::string msg = "Restored " + std::to_string(got.size()) + " layer" + (got.size() == 1 ? "" : "s") + " of " + cd->name +
                                  ", colour " + std::to_string(cd->colour + 1);
                if (missing) msg += "; " + std::to_string(missing) + " missing file" + (missing == 1 ? "" : "s") + " skipped";
                if (errs) msg += "; " + std::to_string(errs) + " could not load (" + first_err + ")";
                set_status(msg + ".", missing || errs ? kWarn : kGood);
                if (missing || errs) stack_changed();
                else remerge();
                if (!auto_load.empty()) later([this, p = auto_load] { load(p); }), auto_load.clear();
            };
        });
    }

    // Live reload: twice a second, re-import a layer whose file (or sidecar) changed and stayed the same for one poll.
    void poll_reload() {
        if (!auto_reload || !cd || restoring || now_s() < next_poll) return;
        next_poll = now_s() + 0.5;
        for (auto& L : layers) {
            auto& w = watch[L.get()];
            const Stamp st = stamp_of(L->path);
            if (w.known.v.empty()) { w.known = w.seen = st; continue; }
            if (st != w.known) {
                if (st == w.seen) w.want = true;
                w.seen = st;
            } else {
                w.want = false, w.seen = st, w.fail_t0 = 0;
            }
        }
        if (job.busy) return;
        for (size_t i = 0; i < layers.size(); ++i)
            if (watch[layers[i].get()].want) { reload(i); break; }
    }

    void reload(size_t i) {
        auto c = cd;
        auto snap = layers;
        auto old = layers[i];
        const Stamp st = watch[old.get()].seen;
        watch[old.get()].want = false;
        job.run("Reloading " + old->name + "...", [this, c, snap, old, i, st]() -> std::function<void()> {
            std::shared_ptr<Layer> L;
            std::string err;
            std::vector<uint8_t> changed;
            try {
                L = reimport_layer(*c, snap, i);
                changed.assign(c->boxes.size(), 0);  // boxes whose content in this layer changed
                for (size_t b = 0; b < c->boxes.size(); ++b) {
                    if (!L->owns[b] && !old->owns[b]) continue;
                    if (L->owns[b] != old->owns[b]) { changed[b] = 1; continue; }
                    const auto& x = c->boxes[b];
                    for (int y = 0; y < x.y1 - x.y0 && !changed[b]; ++y) {
                        size_t off = (size_t(c->sy0(x) + y) * c->sheet_w + x.x0) * 4;
                        changed[b] = std::memcmp(&L->img.rgba[off], &old->img.rgba[off], size_t(x.x1 - x.x0) * 4) != 0;
                    }
                }
            } catch (const std::exception& e) {
                err = e.what();
            }
            return [this, c, old, L, err, st, changed] {
                if (cd != c) return;
                auto it = std::find(layers.begin(), layers.end(), old);
                if (it == layers.end()) return;
                auto& w = watch[old.get()];
                if (!L) {  // maybe still being written: retry quietly, complain after 3 s
                    if (w.fail_t0 == 0) w.fail_t0 = now_s();
                    if (now_s() - w.fail_t0 > 3) {
                        set_status("Could not reload " + old->name + ": " + err, kBad);
                        w.known = st, w.fail_t0 = 0, w.want = false;
                    } else {
                        w.want = true;
                    }
                    return;
                }
                L->visible = old->visible;
                const bool off = outside_off.count(old.get()) != 0;
                forget(old.get());
                *it = L;
                watch[L.get()].known = watch[L.get()].seen = st;
                if (off) outside_off.insert(L.get());
                set_pulse(changed);
                const int n = int(std::count(changed.begin(), changed.end(), uint8_t(1)));
                set_status("Reloaded " + L->name + ": " + std::to_string(n) + " box" + (n == 1 ? "" : "es") + " changed (" +
                               std::to_string(L->owned_count()) + " owned).",
                           L->warnings.empty() ? kGood : kWarn);
                stack_changed();
            };
        });
    }

    void focus_sheet(int box) {
        if (!cd || box < 0 || sheet_size.x < 10) return;
        const auto& b = cd->boxes[size_t(box)];
        const float bw = float(b.x1 - b.x0), bh = float(b.y1 - b.y0);
        szoom = std::clamp(std::min(sheet_size.x / (bw * 3), sheet_size.y / (bh * 3)), 0.05f, 16.0f);
        sx = b.x0 + bw / 2 - sheet_size.x / szoom / 2;
        sy = cd->sy0(b) + bh / 2 - sheet_size.y / szoom / 2;
    }

    // Jumps to the animation frame that draws the most untouched body pieces.
    void next_untouched() {
        if (!cd || edited.size() != cd->boxes.size()) return;
        int best = -1, bestn = 0;
        for (size_t f = 0; f < all_frames.size(); ++f) {
            int n = 0;
            for (int b : all_frames[f].boxes) n += !edited[size_t(b)] && cd->box_part[size_t(b)] >= 0;
            if (n > bestn) bestn = n, best = int(f);
        }
        if (best < 0) {
            set_status("Every body piece is edited.", kGood);
            return;
        }
        set_pose(all_frames[size_t(best)].pose);
        seek_key(all_frames[size_t(best)].key);
        show_untouched = true;
        set_status("This frame draws " + std::to_string(bestn) + " untouched pieces (orange on the sheet).", kDim);
    }

    void close_recolour() {
        rc_open = false, rc_dirty = false;
        if (rc_shown && cd) upload_edit();
        rc_shown = false;
    }

    void recolour_preview() {
        auto c = cd;
        auto m = merged;
        auto r = rc;
        rc_dirty = false;
        job.run("Recolouring...", [this, c, m, r]() -> std::function<void()> {
            auto img = std::make_shared<const Image>(dcp::sprite::recolour(*c, *m, r, nullptr));
            return [this, c, img] {
                if (cd != c || !rc_open) return;
                upload_edit(img.get());
                rc_shown = true;
            };
        });
    }

    void add_recolour_layer() {
        auto c = cd;
        auto m = merged;
        auto r = rc;
        std::string path;
        for (int n = 1; n < 10000; ++n) {
            path = work_dir() + "/recolour_" + std::to_string(n) + ".png";
            if (!dcp::sprite::file_exists(path)) break;
        }
        job.run("Adding recolour layer...", [this, c, m, r, path]() -> std::function<void()> {
            std::vector<uint8_t> owns;
            Image img = dcp::sprite::recolour(*c, *m, r, &owns);
            if (!std::count(owns.begin(), owns.end(), uint8_t(1))) throw std::runtime_error("This recolour changes nothing on that target.");
            std::string err;
            if (!dcp::sprite::write_layer(path, *c, dcp::sprite::make_layer_image(*c, img, owns, true), owns, &err))
                throw std::runtime_error(err);
            auto L = dcp::sprite::load_layer(path, *c, m.get());
            const Stamp st = stamp_of(path);
            return [this, c, L, path, st] {
                if (cd != c) return;
                layers.push_back(L);
                watch[L.get()].known = watch[L.get()].seen = st;
                set_pulse(L->owns);
                close_recolour();
                last_export = path;
                set_status("Added recolour layer " + L->name + " (" + std::to_string(L->owned_count()) + " boxes).", kGood);
                stack_changed();
            };
        });
    }

    void open_class(int cls, int colour) {
        if (job.busy) return;
        if (dump.empty()) {
            set_status("No game dump folder: pick it in the OpenCrown launcher first.", kBad);
            return;
        }
        std::string cpk = dump + "/DRACRO.CPK";
        job.run(std::string("Opening ") + kClassNames[cls] + "...", [this, cpk, cls, colour]() -> std::function<void()> {
            std::shared_ptr<ClassData> c(dcp::sprite::load_class(cpk, cls, colour).release());
            // every frame of every animation with the boxes it draws ("Next untouched")
            auto mots = c->playable_motions();
            auto frames = std::make_shared<std::vector<FrameRef>>();
            dcp::viewer::MbsPlayer pl(c->mbs);
            std::vector<dcp::viewer::DrawPart> parts;
            for (size_t i = 0; i < mots.size(); ++i) {
                double loop;
                auto keys = frame_keys(c->mbs, mots[i], &loop);
                for (size_t k = 0; k < keys.size(); ++k) {
                    pl.set_motion(mots[i]);
                    pl.advance(keys[k]);
                    parts.clear();
                    pl.emit({}, {255, 255, 255, 255}, parts);
                    frames->push_back({int(i), int(k), frame_boxes(*c, parts)});
                }
            }
            return [this, c, cls, colour, frames] {
                if (rc_open) close_recolour();
                for (auto& t : orig_tex) free_texture(t);
                for (auto& t : ref_tex) free_texture(t);
                ref_tex.clear();
                orig_tex = decode_pages(*c, &ref_tex);
                cd = c;
                merged = std::make_shared<const Image>(cd->original);
                edited.assign(cd->boxes.size(), 0);
                upload_edit();
                for (auto& L : layers) forget(L.get());
                layers.clear();
                all_frames = std::move(*frames);
                pulse.clear();
                last_export.clear();
                motions = cd->playable_motions();
                groups.assign(kAnimCats, {});
                for (size_t i = 0; i < motions.size(); ++i)
                    groups[size_t(anim_category(upper(cd->mbs.motions[motions[i]].name)))].push_back(int(i));
                pose = 0;
                for (size_t i = 0; i < motions.size(); ++i)  // start on an idle pose when there is one
                    if (upper(cd->mbs.motions[motions[i]].name).find("IDLE") != std::string::npos) { pose = int(i); break; }
                set_pose(pose);
                szoom = 0;
                ini.cls = cls, ini.colour = colour;
                save_app_ini(ini_path, ini);
                dcp::sprite::make_dirs(work_dir());
                set_status(std::string("Opened ") + cd->name + ", colour " + std::to_string(colour + 1) + ": " +
                               std::to_string(cd->boxes.size()) + " boxes, " + std::to_string(motions.size()) + " animations.",
                           kGood);
                later([this] { restore_project(); });
            };
        });
    }

    void set_pose(int i) {
        if (!cd || motions.empty()) return;
        pose = (i % int(motions.size()) + int(motions.size())) % int(motions.size());
        const int m = motions[pose];
        auto boxes = cd->pose_boxes(m);
        pose_owns.assign(cd->boxes.size(), 0);
        for (int b : boxes) pose_owns[size_t(b)] = 1;
        player = std::make_unique<dcp::viewer::MbsPlayer>(cd->mbs);
        player->set_motion(m);
        pose_ticks = 0;
        key_t = frame_keys(cd->mbs, m, &loop_t);
        // bounds over a few seconds of the pose
        dcp::viewer::MbsPlayer probe(cd->mbs);
        probe.set_motion(m);
        std::vector<dcp::viewer::DrawPart> parts;
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        for (int k = 0; k < 60; ++k) {
            parts.clear();
            probe.emit({}, {255, 255, 255, 255}, parts);
            for (const auto& p : parts) {
                if (p.texture < 0 || !cd->body_slot(p.texture)) continue;
                for (const auto& v : p.v) x0 = std::min(x0, v.x), y0 = std::min(y0, v.y), x1 = std::max(x1, v.x), y1 = std::max(y1, v.y);
            }
            probe.advance(4);
        }
        if (x1 > x0 && y1 > y0) bx0 = x0, by0 = y0, bx1 = x1, by1 = y1;
        else bx0 = -100, by0 = -200, bx1 = 100, by1 = 50;
    }

    void seek_key(int k) {
        if (!player || key_t.empty()) return;
        k = std::clamp(k, 0, int(key_t.size()) - 1);
        player->set_motion(motions[pose]);
        player->advance(key_t[size_t(k)]);
        pose_ticks = key_t[size_t(k)];
        paused = true;
    }

    int cur_key() const { return key_index(key_t, loop_t, pose_ticks); }

    int cur_group() const {
        for (int g = 0; g < int(groups.size()); ++g)
            for (int i : groups[size_t(g)])
                if (i == pose) return g;
        return 0;
    }

    void remerge() {
        if (!cd) return;
        if (job.busy) { merge_again = true; return; }
        merge_again = false;
        // Visibility is read on the worker: copy the flags so the UI can keep changing them.
        std::vector<std::shared_ptr<const Layer>> snap;
        for (const auto& l : layers) {
            if (!l->visible) continue;
            snap.push_back(l);
        }
        auto c = cd;
        job.run("Merging layers...", [this, c, snap]() -> std::function<void()> {
            auto m = std::make_shared<const Image>(dcp::sprite::merge(*c, snap));
            std::vector<uint8_t> ed(c->boxes.size(), 0);
            for (size_t i = 0; i < c->boxes.size(); ++i) {
                const auto& b = c->boxes[i];
                for (int y = 0; y < b.y1 - b.y0 && !ed[i]; ++y) {
                    size_t off = (size_t(c->sy0(b) + y) * c->sheet_w + b.x0) * 4;
                    ed[i] = std::memcmp(&m->rgba[off], &c->original.rgba[off], size_t(b.x1 - b.x0) * 4) != 0;
                }
            }
            return [this, c, m, ed] {
                if (cd != c) return;
                merged = m;
                edited = ed;
                if (rc_open) rc_dirty = true, rc_t = 0;
                else upload_edit();
            };
        });
    }

    void extract(const std::string& path) {
        auto c = cd;
        auto m = merged;
        auto owns = pose_owns;
        const std::string pname = cd->mbs.motions[motions[pose]].name;
        job.run("Extracting pose layer...", [this, c, m, owns, path, pname]() -> std::function<void()> {
            auto L = std::make_shared<Layer>();
            L->img = dcp::sprite::make_layer_image(*c, *m, owns, true);
            L->owns = owns;
            L->path = path;
            L->name = std::filesystem::path(path).stem().string();
            std::string err;
            if (!dcp::sprite::write_layer(path, *c, L->img, owns, &err)) throw std::runtime_error(err);
            uint64_t sz = file_size(path);
            const Stamp st = stamp_of(path);
            return [this, L, path, sz, pname, st] {
                layers.push_back(L);
                watch[L.get()].known = watch[L.get()].seen = st;
                last_export = path;
                set_status("Saved " + path + " (" + format_size(sz) + ", pose " + pname + "). Edit it, then Load image layer.", kGood);
                stack_changed();
            };
        });
    }

    void extract_psd(const std::string& path) {
        std::vector<dcp::viewer::DrawPart> parts;
        player->emit({}, {255, 255, 255, 255}, parts);
        auto pz = std::make_shared<dcp::sprite::Pose>(dcp::sprite::make_pose(*cd, motions[pose], pose_ticks, parts));
        auto c = cd;
        auto m = merged;
        job.run("Exporting assembled pose...", [this, c, m, pz, path]() -> std::function<void()> {
            std::string err;
            if (!dcp::sprite::export_pose(path, *c, *m, *pz, &err)) throw std::runtime_error(err);
            uint64_t sz = file_size(path);
            return [this, path, sz, pz] {
                last_export = path;
                preview_hint = "Your edits show only in frames that draw the same pieces; some pieces appear in a few frames only.";
                set_status("Saved " + path + " (" + format_size(sz) + ", " + std::to_string(pz->w) + " x " + std::to_string(pz->h) +
                               ", " + std::to_string(pz->pieces.size()) + " pieces). Paint it, then Load image layer.",
                           kGood);
            };
        });
    }

    void export_parts(const std::string& path, int part) {
        auto c = cd;
        auto m = merged;
        job.run("Exporting body part...", [this, c, m, path, part]() -> std::function<void()> {
            std::string err;
            const auto lay = dcp::sprite::make_parts_layout(*c, part);
            if (!dcp::sprite::export_parts(path, *c, *m, lay, &err)) throw std::runtime_error(err);
            uint64_t sz = file_size(path);
            return [this, path, sz, lay] {
                last_export = path;
                set_status("Saved " + path + " (" + format_size(sz) + ", " + lay.part_name + ", " + std::to_string(lay.cells.size()) +
                               " pieces). Paint it, then Load image layer.",
                           kGood);
            };
        });
    }

    void load(const std::string& path) {
        auto c = cd;
        auto m = merged;
        job.run("Loading image layer...", [this, c, m, path]() -> std::function<void()> {
            const Stamp st = stamp_of(path);
            auto L = dcp::sprite::load_any(path, *c, *m);
            return [this, c, L, st] {
                if (cd != c) return;
                layers.push_back(L);
                watch[L.get()].known = watch[L.get()].seen = st;
                set_pulse(L->owns);
                set_status("Loaded layer " + L->name + ": " + std::to_string(L->owned_count()) + " boxes changed.",
                           L->warnings.empty() ? kGood : kWarn);
                stack_changed();
            };
        });
    }

    void save_full(const std::string& path, bool as_psd) {
        auto c = cd;
        auto m = merged;
        job.run("Saving full image...", [this, c, m, path, as_psd]() -> std::function<void()> {
            std::string err;
            if (as_psd) {
                if (!dcp::sprite::export_sheet_psd(path, *c, *m, &err)) throw std::runtime_error(err);
            } else {
                std::vector<uint8_t> all(c->boxes.size(), 1);
                Image img = dcp::sprite::make_layer_image(*c, *m, all, true);
                if (!dcp::sprite::write_layer(path, *c, img, all, &err)) throw std::runtime_error(err);
            }
            uint64_t sz = file_size(path);
            return [this, path, sz] {
                last_export = path;
                set_status("Saved " + path + " (" + format_size(sz) + ").", kGood);
            };
        });
    }

    void install() {
        auto c = cd;
        auto m = merged;
        std::string r = root;
        job.run("Installing custom sprite...", [this, c, m, r]() -> std::function<void()> {
            std::string err;
            if (!dcp::sprite::install(r, *c, *m, &err)) throw std::runtime_error(err);
            std::string dir = dcp::sprite::class_dir(r, *c);
            uint64_t sz = file_size(dir + "/sheet.png");
            return [this, dir, sz] {
                set_status("Installed to " + native(dir) + " (sheet.png " + format_size(sz) +
                               "). In the game, choose Custom Sprite.", kGood);
            };
        });
    }

    void ask_save(int kind, const std::string& name) {
        std::string def = native(work_dir() + "/" + name);
        static const SDL_DialogFileFilter png[] = {{"PNG image", "png"}}, psd[] = {{"Photoshop image", "psd"}};
        const bool is_psd = kind == kDlgExtractPsd || kind == kDlgExtractParts || kind == kDlgSaveFullPsd;
        SDL_ShowSaveFileDialog(on_dialog, (void*)intptr_t(kind), win, is_psd ? psd : png, 1, def.c_str());
    }

    void handle_dialog(const DialogResult& r) {
        if (!cd || job.busy) return;
        std::string p = r.path;
        if (r.kind == kDlgLoad) { load(p); return; }
        const std::string ext = r.kind == kDlgExtractPsd || r.kind == kDlgExtractParts || r.kind == kDlgSaveFullPsd ? ".psd" : ".png";
        std::string lower = p;
        for (auto& ch : lower) ch = char(std::tolower((unsigned char)ch));
        if (lower.size() < 4 || lower.substr(lower.size() - 4) != ext) p += ext;
        if (dcp::sprite::file_exists(p) || dcp::sprite::file_exists(dcp::sprite::layer_txt_path(p)) ||
            dcp::sprite::file_exists(dcp::sprite::pose_txt_path(p)) || dcp::sprite::file_exists(dcp::sprite::parts_txt_path(p))) {
            pending = {r.kind, p};
            confirm_open = true;
            return;
        }
        run_save(r.kind, p);
    }
    void run_save(int kind, const std::string& p) {
        if (kind == kDlgExtract) extract(p);
        else if (kind == kDlgExtractPsd) extract_psd(p);
        else if (kind == kDlgSaveFull) save_full(p, false);
        else if (kind == kDlgSaveFullPsd) save_full(p, true);
        else if (kind == kDlgExtractParts) export_parts(p, extract_part >= dcp::sprite::parts::count(cd->game_class) ? -1 : extract_part);
    }

    std::string pose_file_name(const char* ext) const {
        char b[160];
        std::snprintf(b, sizeof b, "%s_pose%03d_%s%s", cd->name.c_str(), motions[pose], cd->mbs.motions[motions[pose]].name.c_str(), ext);
        std::string s = b;
        for (auto& ch : s)
            if (!(std::isalnum((unsigned char)ch) || ch == '_' || ch == '-' || ch == '.')) ch = '_';
        return s;
    }

    // ---- UI pieces ----
    void sheet_view(ImVec2 size);
    void preview_panel(ImVec2 size);
    void layers_panel(ImVec2 size);
    void recolour_panel();
    void bottom_bar();
    void popups();
    void tutorial();
    void frame();
};

void App::sheet_view(ImVec2 size) {
    ImGui::BeginChild("sheet", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    tut_rect[kTSheet] = {ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize()};
    hover_box_sheet = -1;
    ImGui::TextColored(kGold, "Full sprite sheet");
    ImGui::SameLine();
    ImGui::Checkbox("Guides", &guides);
    ImGui::SetItemTooltip("Outline every box with a dotted line.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Fit")) szoom = 0;
    if (cd) {
        ImGui::SameLine();
        ImGui::Checkbox("Show untouched", &show_untouched);
        ImGui::SetItemTooltip("Mark the body pieces no layer has changed yet (orange).");
        ImGui::SameLine();
        ImGui::BeginDisabled(job.busy || all_frames.empty());
        if (ImGui::SmallButton("Next untouched")) next_untouched();
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Go to the animation frame that shows the most untouched pieces.");
        int body = 0, body_ed = 0, other = 0, other_ed = 0;
        for (size_t i = 0; i < cd->boxes.size(); ++i) {
            const bool e = i < edited.size() && edited[i];
            if (cd->box_part[i] >= 0) ++body, body_ed += e;
            else ++other, other_ed += e;
        }
        ImGui::SameLine();
        ImGui::TextColored(body_ed ? kGood : kDim, "%d of %d pieces edited", body_ed, body);
        ImGui::SetItemTooltip("Body pieces whose art differs from the original.\nNot counted: %d other pieces (effects, motion blur), "
                              "%d of them edited.\nSheet %d x %d, %zu boxes, %d in this animation.",
                              other, other_ed, cd->sheet_w, cd->sheet_h, cd->boxes.size(),
                              int(std::count(pose_owns.begin(), pose_owns.end(), uint8_t(1))));
        if (other) {
            ImGui::SameLine();
            ImGui::TextColored(kDim, "(+%d of %d other)", other_ed, other);
        }
    }
    ImVec2 p0 = ImGui::GetCursorScreenPos(), avail = ImGui::GetContentRegionAvail();
    if (avail.x < 10 || avail.y < 10 || !cd) {
        if (!cd) ImGui::TextColored(kDim, job.busy ? "Loading..." : "Use Open class to start.");
        ImGui::EndChild();
        return;
    }
    sheet_size = avail;
    ImGui::InvisibleButton("canvas", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    ImGuiIO& io = ImGui::GetIO();
    const float W = float(cd->sheet_w), H = float(cd->sheet_h);
    if (szoom <= 0) {
        szoom = std::min(avail.x / W, avail.y / H) * 0.98f;
        sx = -(avail.x / szoom - W) / 2;
        sy = -(avail.y / szoom - H) / 2;
    }
    if (hovered && io.MouseWheel != 0) {
        ImVec2 m = io.MousePos - p0;
        float wx = sx + m.x / szoom, wy = sy + m.y / szoom;
        szoom = std::clamp(szoom * std::pow(1.2f, io.MouseWheel), 0.02f, 32.0f);
        sx = wx - m.x / szoom;
        sy = wy - m.y / szoom;
    }
    if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(0, 1) || ImGui::IsMouseDragging(1, 1) || ImGui::IsMouseDragging(2, 1))) {
        sx -= io.MouseDelta.x / szoom;
        sy -= io.MouseDelta.y / szoom;
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(p0, p0 + avail, true);
    auto to_screen = [&](float x, float y) { return ImVec2(p0.x + (x - sx) * szoom, p0.y + (y - sy) * szoom); };
    for (size_t i = 0; i < cd->pages.size(); ++i) {
        const auto& pg = cd->pages[i];
        ImVec2 a = to_screen(0, float(pg.y)), b = to_screen(float(pg.w), float(pg.y + pg.h));
        dl->AddImage(ImTextureID(uintptr_t(checker)), a, b, ImVec2(0, 0), ImVec2(pg.w / 32.0f, pg.h / 32.0f));
        dl->AddImage(ImTextureID(uintptr_t(edit_tex[i])), a, b);
        dl->AddRect(a - ImVec2(1, 1), b + ImVec2(1, 1), IM_COL32(120, 110, 90, 255));
    }
    auto box_rect = [&](const dcp::sprite::Box& b, ImVec2& a, ImVec2& c) {
        a = to_screen(float(b.x0), float(cd->sy0(b)));
        c = to_screen(float(b.x1), float(cd->sy0(b) + b.y1 - b.y0));
    };
    auto visible = [&](ImVec2 a, ImVec2 c) { return c.x >= p0.x && c.y >= p0.y && a.x <= p0.x + avail.x && a.y <= p0.y + avail.y; };
    auto dotted = [&](ImVec2 a, ImVec2 c, ImU32 col) {
        const float step = 6;
        auto line = [&](ImVec2 u, ImVec2 v) {
            float len = std::max(std::fabs(v.x - u.x), std::fabs(v.y - u.y));
            int n = std::max(1, int(len / step));
            if (n > 400) { dl->AddLine(u, v, col); return; }
            for (int k = 0; k < n; k += 2) {
                float t0 = float(k) / n, t1 = std::min(1.f, float(k + 1) / n);
                dl->AddLine(u + (v - u) * t0, u + (v - u) * t1, col);
            }
        };
        line(a, ImVec2(c.x, a.y)), line(ImVec2(c.x, a.y), c), line(c, ImVec2(a.x, c.y)), line(ImVec2(a.x, c.y), a);
    };
    if (guides)
        for (const auto& b : cd->boxes) {
            ImVec2 a, c;
            box_rect(b, a, c);
            if (visible(a, c)) dotted(a, c, IM_COL32(255, 0, 255, 200));
        }
    const bool have_frame = frame_owns.size() == cd->boxes.size();
    for (size_t i = 0; i < cd->boxes.size(); ++i) {
        ImVec2 a, c;
        box_rect(cd->boxes[i], a, c);
        if (!visible(a, c)) continue;
        const bool ed = i < edited.size() && edited[i];
        if (show_untouched && !ed && cd->box_part[i] >= 0) dl->AddRectFilled(a, c, IM_COL32(255, 120, 30, 70));
        if (have_frame && frame_owns[i]) {  // drawn by the frame on screen
            dl->AddRectFilled(a, c, IM_COL32(255, 210, 80, 50));
            dl->AddRect(a, c, IM_COL32(255, 220, 90, 255), 0, 0, 1.5f);
        } else if (pose_owns[i]) {          // elsewhere in this animation
            dl->AddRectFilled(a, c, IM_COL32(255, 210, 80, 14));
            dl->AddRect(a, c, IM_COL32(255, 210, 80, 110));
        }
        if (ed) {  // green corner: edited
            const float t = std::clamp(std::min(c.x - a.x, c.y - a.y) * 0.35f, 3.f, 9.f);
            dl->AddTriangleFilled(ImVec2(c.x - t, a.y), ImVec2(c.x, a.y), ImVec2(c.x, a.y + t), IM_COL32(90, 230, 110, 255));
        }
    }
    const double pt = now_s() - pulse_t0;
    if (pt < 1.8 && pulse.size() == cd->boxes.size()) {  // boxes the last load / reload changed
        const int al = int(255 * (0.5 + 0.5 * std::cos(pt * 10)) * (1 - pt / 1.8));
        for (size_t i = 0; i < cd->boxes.size(); ++i) {
            if (!pulse[i]) continue;
            ImVec2 a, c;
            box_rect(cd->boxes[i], a, c);
            if (!visible(a, c)) continue;
            dl->AddRectFilled(a, c, IM_COL32(255, 255, 255, al / 4));
            dl->AddRect(a - ImVec2(2, 2), c + ImVec2(2, 2), IM_COL32(255, 255, 255, al), 0, 0, 3);
        }
    }
    if (hover_box_pv >= 0 && size_t(hover_box_pv) < cd->boxes.size()) {  // the piece under the cursor in the preview
        ImVec2 a, c;
        box_rect(cd->boxes[size_t(hover_box_pv)], a, c);
        dl->AddRectFilled(a, c, IM_COL32(255, 60, 200, 70));
        dl->AddRect(a - ImVec2(1, 1), c + ImVec2(1, 1), IM_COL32(255, 60, 200, 255), 0, 0, 2.5f);
    }
    if (hovered) {
        float mx = sx + (io.MousePos.x - p0.x) / szoom, my = sy + (io.MousePos.y - p0.y) / szoom;
        int best = -1;
        long best_area = 0;
        for (size_t i = 0; i < cd->boxes.size(); ++i) {
            const auto& b = cd->boxes[i];
            float y0 = float(cd->sy0(b));
            if (mx >= b.x0 && mx < b.x1 && my >= y0 && my < y0 + (b.y1 - b.y0)) {
                long area = long(b.x1 - b.x0) * (b.y1 - b.y0);
                if (best < 0 || area < best_area) best = int(i), best_area = area;
            }
        }
        if (best >= 0) {
            hover_box_sheet = best;
            const auto& b = cd->boxes[size_t(best)];
            ImVec2 a, c;
            box_rect(b, a, c);
            dl->AddRectFilled(a, c, IM_COL32(80, 200, 255, 60));
            dl->AddRect(a, c, IM_COL32(80, 200, 255, 255), 0, 0, 2);
            std::string ids;
            for (size_t k = 0; k < b.ids.size() && k < 8; ++k) ids += (k ? ", " : "") + std::to_string(b.ids[k]);
            if (b.ids.size() > 8) ids += ", ...";
            int owner = -1;
            for (int L = int(layers.size()) - 1; L >= 0 && owner < 0; --L)
                if (layers[size_t(L)]->visible && layers[size_t(L)]->owns[size_t(best)]) owner = L;
            const bool in_frame = have_frame && frame_owns[size_t(best)];
            ImGui::SetTooltip("%s: piece %s\nPage %d, x %d..%d, y %d..%d (%d x %d)\n%s\n%s\nFrom: %s",
                              dcp::sprite::parts::name(cd->game_class, cd->box_part[size_t(best)]).c_str(), ids.c_str(), b.child, b.x0,
                              b.x1, b.y0, b.y1, b.x1 - b.x0, b.y1 - b.y0,
                              in_frame ? "In the frame on screen (outlined in the preview)"
                                       : pose_owns[size_t(best)] ? "Used by this animation, not this frame" : "Not in this animation",
                              size_t(best) < edited.size() && edited[size_t(best)] ? "Edited" : "Untouched",
                              owner < 0 ? "Original sheet" : layers[size_t(owner)]->name.c_str());
        }
    }
    dl->PopClipRect();
    ImGui::EndChild();
}

void App::preview_panel(ImVec2 size) {
    ImGui::BeginChild("preview", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    tut_rect[kTPreview] = {ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize()};
    ImGui::TextColored(kGold, "Preview");
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 140 * scale);
    if (ImGui::RadioButton("Original", !show_edit)) show_edit = false;
    ImGui::SameLine();
    if (ImGui::RadioButton("Edited", show_edit)) show_edit = true;
    const bool have = cd && player && !motions.empty();
    if (have) {
        const float label_w = ImGui::CalcTextSize("Animation").x + ImGui::GetStyle().ItemSpacing.x * 2.5f;
        const float arrows_w = 2 * ImGui::GetFrameHeight() + 2 * ImGui::GetStyle().ItemSpacing.x;
        // animation: group, then the animation in that group
        const int g = cur_group();
        const auto& grp = groups[size_t(g)];
        const int in_g = int(std::find(grp.begin(), grp.end(), pose) - grp.begin());
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Animation");
        ImGui::SameLine(label_w);
        ImGui::SetNextItemWidth(std::max(80.f, (ImGui::GetContentRegionAvail().x - arrows_w) * 0.42f));
        char gl[64];
        std::snprintf(gl, sizeof gl, "%s (%zu)", kAnimCat[g].name, grp.size());
        if (ImGui::BeginCombo("##group", gl)) {
            for (int k = 0; k < kAnimCats; ++k) {
                if (groups[size_t(k)].empty()) continue;
                char b[64];
                std::snprintf(b, sizeof b, "%s (%zu)", kAnimCat[k].name, groups[size_t(k)].size());
                if (ImGui::Selectable(b, k == g) && k != g) set_pose(groups[size_t(k)][0]);
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Kind of animation");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(80.f, ImGui::GetContentRegionAvail().x - arrows_w));
        if (ImGui::BeginCombo("##anim", anim_label(cd->mbs.motions[motions[pose]].name).c_str(), ImGuiComboFlags_HeightLarge)) {
            for (int i : grp) {
                ImGui::PushID(i);
                if (ImGui::Selectable(anim_label(cd->mbs.motions[motions[size_t(i)]].name).c_str(), i == pose) && i != pose) set_pose(i);
                if (i == pose) ImGui::SetItemDefaultFocus();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("Animation (game name: %s)", cd->mbs.motions[motions[pose]].name.c_str());
        ImGui::SameLine();
        if (ImGui::ArrowButton("##aprev", ImGuiDir_Left) && !grp.empty()) set_pose(grp[size_t((in_g + int(grp.size()) - 1) % int(grp.size()))]);
        ImGui::SetItemTooltip("Previous animation");
        ImGui::SameLine();
        if (ImGui::ArrowButton("##anext", ImGuiDir_Right) && !grp.empty()) set_pose(grp[size_t((in_g + 1) % int(grp.size()))]);
        ImGui::SetItemTooltip("Next animation");
        // frame within the animation
        const int nk = int(key_t.size()), ck = cur_key();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Frame");
        ImGui::SameLine(label_w);
        if (ImGui::Button(paused ? "Play" : "Pause")) paused = !paused;
        ImGui::SameLine();
        ImGui::BeginDisabled(nk < 2);
        int pick = ck + 1;
        ImGui::SetNextItemWidth(std::max(60.f, ImGui::GetContentRegionAvail().x - arrows_w));
        if (ImGui::SliderInt("##frame", &pick, 1, std::max(1, nk), "%d", ImGuiSliderFlags_AlwaysClamp)) seek_key(pick - 1);
        ImGui::SetItemTooltip("Frame %d of %d. Drag to pick a frame (pauses).", ck + 1, nk);
        ImGui::SameLine();
        if (ImGui::ArrowButton("##fprev", ImGuiDir_Left)) seek_key((ck + nk - 1) % std::max(1, nk));
        ImGui::SetItemTooltip("Previous frame");
        ImGui::SameLine();
        if (ImGui::ArrowButton("##fnext", ImGuiDir_Right)) seek_key((ck + 1) % std::max(1, nk));
        ImGui::SetItemTooltip("Next frame");
        ImGui::EndDisabled();
        // view: fit, background, weapons
        if (ImGui::SmallButton("Fit##pv")) pv_zoom = 1, pv_px = pv_py = 0;
        ImGui::SetItemTooltip("Scroll to zoom, drag to move; Fit resets.");
        static const ImVec4 sw[4] = {ImVec4(0.16f, 0.15f, 0.17f, 1), ImVec4(0.45f, 0.45f, 0.45f, 1), ImVec4(0.82f, 0.82f, 0.82f, 1),
                                     ImVec4(0.55f, 0.55f, 0.55f, 1)};
        static const char* swn[4] = {"Dark background", "Grey background", "Light background", "Checker background"};
        for (int k = 0; k < 4; ++k) {
            ImGui::SameLine();
            ImGui::PushID(k);
            const float hgt = ImGui::GetTextLineHeight();
            if (ImGui::ColorButton(swn[k], sw[k], ImGuiColorEditFlags_NoTooltip | (k == 3 ? ImGuiColorEditFlags_AlphaPreview : 0),
                                   ImVec2(hgt * 1.3f, hgt)))
                pv_bg = k;
            if (k == 3) {  // checker marks
                ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(), m = (a + b) * 0.5f;
                ImGui::GetWindowDrawList()->AddRectFilled(a, m, IM_COL32(200, 200, 200, 255));
                ImGui::GetWindowDrawList()->AddRectFilled(m, b, IM_COL32(200, 200, 200, 255));
            }
            if (pv_bg == k) ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin() - ImVec2(2, 2), ImGui::GetItemRectMax() + ImVec2(2, 2),
                                                                 ImGui::GetColorU32(kGold), 2, 0, 2);
            ImGui::SetItemTooltip("%s", swn[k]);
            ImGui::PopID();
        }
        ImGui::SameLine();
        ImGui::Checkbox("Weapons", &weapons);
        ImGui::SetItemTooltip(cd->ref_pages.empty() ? "No weapon art found for this class." : "Show the default weapon / shield (reference only, never edited).");
        ImGui::SameLine();
        ImGui::TextColored(kDim, "Frame %d of %d", ck + 1, nk);
        if (!preview_hint.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, kDim);
            ImGui::TextWrapped("%s", preview_hint.c_str());
            ImGui::PopStyleColor();
        }
    } else {
        ImGui::TextColored(kDim, "No class open.");
    }
    ImVec2 avail = ImGui::GetContentRegionAvail();
    hover_box_pv = -1;
    if (have && avail.x > 8 && avail.y > 8) {
        double t = now_s();
        if (!paused) {
            double dt = std::min(t - last_t, 0.1) * dcp::viewer::kTicksPerSecond;
            player->advance(dt);
            pose_ticks += dt;
        }
        ImGuiIO& io = ImGui::GetIO();
        const ImVec2 fs = io.DisplayFramebufferScale;
        pv.resize(int(avail.x * fs.x), int(avail.y * fs.y));
        cur_parts.clear();
        player->emit({}, {255, 255, 255, 255}, cur_parts);
        frame_owns.assign(cd->boxes.size(), 0);
        for (int b : frame_boxes(*cd, cur_parts)) frame_owns[size_t(b)] = 1;
        const float fit = 0.88f * std::min(pv.w / std::max(1.f, bx1 - bx0), pv.h / std::max(1.f, by1 - by0));
        const float zoom = fit * pv_zoom, cx = (bx0 + bx1) / 2 + pv_px, cy = (by0 + by1) / 2 + pv_py;
        static const std::vector<GLuint> no_refs;
        pv.render(*cd, cur_parts, show_edit ? edit_tex : orig_tex, weapons ? ref_tex : no_refs, cx, cy, zoom, pv_bg, checker);
        const ImVec2 o = ImGui::GetCursorScreenPos();
        ImGui::Image(ImTextureID(uintptr_t(pv.tex)), avail, ImVec2(0, 1), ImVec2(1, 0));
        ImGui::SetCursorScreenPos(o);
        ImGui::InvisibleButton("pvcanvas", avail, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
        const bool hov = ImGui::IsItemHovered();
        auto to_world = [&](ImVec2 p) { return ImVec2(cx + ((p.x - o.x) * fs.x - pv.w / 2.f) / zoom, cy + ((p.y - o.y) * fs.y - pv.h / 2.f) / zoom); };
        auto to_screen = [&](float wx, float wy) {
            return ImVec2(o.x + ((wx - cx) * zoom + pv.w / 2.f) / fs.x, o.y + ((wy - cy) * zoom + pv.h / 2.f) / fs.y);
        };
        if (hov && io.MouseWheel != 0) {  // zoom about the cursor
            const ImVec2 wp = to_world(io.MousePos);
            pv_zoom = std::clamp(pv_zoom * std::pow(1.2f, io.MouseWheel), 0.2f, 24.f);
            const float nz = fit * pv_zoom;
            pv_px = wp.x - ((io.MousePos.x - o.x) * fs.x - pv.w / 2.f) / nz - (bx0 + bx1) / 2;
            pv_py = wp.y - ((io.MousePos.y - o.y) * fs.y - pv.h / 2.f) / nz - (by0 + by1) / 2;
        }
        const bool dragging = ImGui::IsItemActive() && (ImGui::IsMouseDragging(0, 3) || ImGui::IsMouseDragging(1, 1) || ImGui::IsMouseDragging(2, 1));
        if (dragging) pv_px -= io.MouseDelta.x * fs.x / zoom, pv_py -= io.MouseDelta.y * fs.y / zoom;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->PushClipRect(o, o + avail, true);
        // paint an import ignored (outside the pieces), on the frame it was exported from
        const int ck = cur_key();
        for (const auto& L : layers) {
            const auto& op = L->outside;
            if (!L->visible || op.mask.rgba.empty() || outside_off.count(L.get()) || op.motion != motions[pose] ||
                key_index(key_t, loop_t, op.ticks) != ck)
                continue;
            GLuint& tex = outside_tex[L.get()];
            if (!tex) tex = make_texture(op.mask.w, op.mask.h, op.mask.rgba.data(), true);
            dl->AddImage(ImTextureID(uintptr_t(tex)), to_screen(op.ox, op.oy), to_screen(op.ox + op.mask.w / op.scale, op.oy + op.mask.h / op.scale));
        }
        auto outline = [&](const dcp::viewer::DrawPart& d, ImU32 col, float th) {
            ImVec2 q[4];
            for (int k = 0; k < 4; ++k) q[k] = to_screen(d.v[size_t(k) + 1].x, d.v[size_t(k) + 1].y);
            dl->AddPolyline(q, 4, col, ImDrawFlags_Closed, th);
        };
        auto body = [&](const dcp::viewer::DrawPart& d) { return d.texture >= 0 && cd->body_slot(d.texture) && cd->box_of_id.count(d.id); };
        if (hover_box_sheet >= 0)  // the box pointed at on the sheet, where this frame draws it
            for (const auto& d : cur_parts)
                if (body(d) && cd->box_of_id.at(d.id) == hover_box_sheet) outline(d, IM_COL32(80, 200, 255, 255), 2);
        // a point on the character (largest piece's centre), for scripted screenshots
        float best_a = 0;
        for (const auto& d : cur_parts) {
            if (!body(d)) continue;
            const float a = std::fabs((d.v[3].x - d.v[1].x) * (d.v[4].y - d.v[2].y) - (d.v[4].x - d.v[2].x) * (d.v[3].y - d.v[1].y));
            if (a > best_a) best_a = a, hover_probe = to_screen(d.v[0].x, d.v[0].y);
        }
        if (hov && !dragging) {  // topmost body piece with art under the cursor
            const ImVec2 wp = to_world(io.MousePos);
            const Image& src = show_edit ? *merged : cd->original;
            int hit = -1;
            for (int i = int(cur_parts.size()) - 1; i >= 0 && hit < 0; --i) {
                const auto& d = cur_parts[size_t(i)];
                float u, v;
                if (!body(d) || !fan_uv(d, wp.x, wp.y, u, v)) continue;
                const auto* pg = cd->page(d.texture);
                const int tx = std::clamp(int(std::floor(u * pg->w)), 0, pg->w - 1), ty = std::clamp(int(std::floor(v * pg->h)), 0, pg->h - 1);
                if (src.rgba[(size_t(pg->y + ty) * cd->sheet_w + tx) * 4 + 3]) hit = i;
            }
            if (hit >= 0) {
                const auto& d = cur_parts[size_t(hit)];
                hover_box_pv = cd->box_of_id.at(d.id);
                outline(d, IM_COL32(255, 60, 200, 255), 2.5f);
                const auto& b = cd->boxes[size_t(hover_box_pv)];
                ImGui::SetTooltip("%s\nBox on page %d: x %d..%d, y %d..%d (%d x %d)\n%s\nClick to find it on the sheet.",
                                  dcp::sprite::piece_layer_name(*cd, d.id).c_str(), b.child, b.x0, b.x1, b.y0, b.y1, b.x1 - b.x0,
                                  b.y1 - b.y0, size_t(hover_box_pv) < edited.size() && edited[size_t(hover_box_pv)] ? "Edited" : "Untouched");
                if (ImGui::IsMouseReleased(0) && io.MouseDragMaxDistanceSqr[0] < 16) focus_sheet(hover_box_pv);
            }
        }
        dl->PopClipRect();
    }
    last_t = now_s();
    ImGui::EndChild();
}

void App::layers_panel(ImVec2 size) {
    ImGui::BeginChild("layers", size, ImGuiChildFlags_Borders);
    tut_rect[kTLayers] = {ImGui::GetWindowPos(), ImGui::GetWindowPos() + ImGui::GetWindowSize()};
    ImGui::TextColored(kGold, "Layers");
    ImGui::SameLine();
    ImGui::TextColored(kDim, "(top wins)");
    ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - ImGui::CalcTextSize("Auto reload").x -
                                                         ImGui::GetFrameHeight() - ImGui::GetStyle().ItemInnerSpacing.x));
    ImGui::Checkbox("Auto reload", &auto_reload);
    ImGui::SetItemTooltip("When a layer's file is saved in your paint program, load it again here.");
    ImGui::Separator();
    bool changed = false;
    int remove = -1, up = -1, down = -1;
    ImGui::BeginDisabled(job.busy);
    for (int i = int(layers.size()) - 1; i >= 0; --i) {
        auto& L = *layers[size_t(i)];
        ImGui::PushID(i);
        if (ImGui::Checkbox("##vis", &L.visible)) changed = true;
        ImGui::SetItemTooltip("Show / hide this layer");
        ImGui::SameLine();
        ImGui::Text("%s", L.name.c_str());
        ImGui::SetItemTooltip("%s", native(L.path).c_str());
        ImGui::SameLine();
        ImGui::TextColored(kDim, "%d boxes", L.owned_count());
        float bw = ImGui::GetFrameHeight();
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetContentRegionMax().x - 3 * (bw + ImGui::GetStyle().ItemSpacing.x)));
        ImGui::BeginDisabled(i == int(layers.size()) - 1);
        if (ImGui::ArrowButton("##up", ImGuiDir_Up)) up = i;
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Move up");
        ImGui::SameLine();
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##down", ImGuiDir_Down)) down = i;
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Move down");
        ImGui::SameLine();
        if (ImGui::Button("x", ImVec2(bw, bw))) remove = i;
        ImGui::SetItemTooltip("Remove this layer (the file stays)");
        ImGui::Indent(bw + ImGui::GetStyle().ItemSpacing.x);
        if (ImGui::SmallButton("Open in editor")) open_in_editor(L.path);
        ImGui::SetItemTooltip("Open the file in the desktop's default program for it (xdg-open).");
        ImGui::SameLine();
        if (ImGui::SmallButton("Open folder")) open_folder(L.path);
        ImGui::SetItemTooltip("Open the folder holding the file in the file manager.");
        ImGui::PushStyleColor(ImGuiCol_Text, kWarn);
        for (const auto& w : L.warnings) {
            const bool outside = !L.outside.mask.rgba.empty() && w.find("outside the pieces") != std::string::npos;
            if (outside) {
                const bool on = !outside_off.count(&L);
                ImGui::TextWrapped("%s %s", on ? "[shown]" : "[hidden]", w.c_str());
                if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                ImGui::SetItemTooltip("Click to show / hide this paint in red in the preview (on the exported animation frame).");
                if (ImGui::IsItemClicked()) {
                    if (on) outside_off.insert(&L);
                    else outside_off.erase(&L);
                }
            } else {
                ImGui::TextWrapped("%s", w.c_str());
            }
        }
        ImGui::PopStyleColor();
        ImGui::Unindent(bw + ImGui::GetStyle().ItemSpacing.x);
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("[locked]");
    ImGui::SameLine();
    if (cd) ImGui::Text("Original sheet (colour %d)", cd->colour + 1);
    else ImGui::Text("Original sheet");
    if (layers.empty() && cd) ImGui::TextColored(kDim, "No layers yet: extract a pose or load an image.");
    if (up >= 0) std::swap(layers[size_t(up)], layers[size_t(up + 1)]), changed = true;
    if (down >= 0) std::swap(layers[size_t(down)], layers[size_t(down - 1)]), changed = true;
    if (remove >= 0) forget(layers[size_t(remove)].get()), layers.erase(layers.begin() + remove), changed = true;
    if (changed) stack_changed();
    ImGui::EndChild();
}

void App::recolour_panel() {
    if (!rc_open || !cd) return;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(400 * scale, 0), ImGuiCond_Appearing);
    bool open = true, close = false;
    if (ImGui::Begin("Recolour", &open, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
        bool ch = false;
        const int np = dcp::sprite::parts::count(cd->game_class);
        auto tname = [&](int t) { return t == -2 ? std::string("All") : dcp::sprite::parts::name(cd->game_class, t); };
        ImGui::SetNextItemWidth(220 * scale);
        if (ImGui::BeginCombo("Target", tname(rc.target).c_str())) {
            for (int t = -2; t < np; ++t) {
                const int tt = t == -1 ? -3 : t;  // list Other last
                if (tt == -3) continue;
                if (ImGui::Selectable(tname(tt).c_str(), rc.target == tt)) rc.target = tt, ch = true;
            }
            if (ImGui::Selectable("Other (effects, motion blur)", rc.target == -1)) rc.target = -1, ch = true;
            ImGui::EndCombo();
        }
        ImGui::SetNextItemWidth(220 * scale);
        ch |= ImGui::SliderFloat("Hue", &rc.hue, -180, 180, "%.0f deg");
        ImGui::SetNextItemWidth(220 * scale);
        ch |= ImGui::SliderFloat("Saturation", &rc.sat, -100, 100, "%.0f %%");
        ImGui::SetNextItemWidth(220 * scale);
        ch |= ImGui::SliderFloat("Brightness", &rc.bright, -100, 100, "%.0f %%");
        ImGui::SetNextItemWidth(220 * scale);
        ch |= ImGui::SliderFloat("Contrast", &rc.contrast, -100, 100, "%.0f %%");
        ImGui::SetNextItemWidth(220 * scale);
        ch |= ImGui::ColorEdit3("Tint", rc.tint, ImGuiColorEditFlags_NoInputs);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150 * scale);
        ch |= ImGui::SliderFloat("Strength", &rc.tint_strength, 0, 1, "%.2f");
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextWrapped("The preview and the sheet show the result as you drag. Transparency never changes. Nothing is saved "
                           "until you add it as a layer.");
        ImGui::PopStyleColor();
        if (ch) rc_dirty = true, rc_t = now_s();
        ImGui::BeginDisabled(job.busy || rc.identity());
        if (ImGui::Button("Add as layer", ImVec2(130 * scale, 0))) add_recolour_layer();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Reset", ImVec2(90 * scale, 0))) {
            const int t = rc.target;
            rc = {};
            rc.target = t;
            rc_dirty = true, rc_t = 0;
        }
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(90 * scale, 0))) close = true;
    }
    ImGui::End();
    if (!open || close) close_recolour();
}

void App::bottom_bar() {
    const bool ready = cd && !job.busy;
    ImVec2 bs(0, ImGui::GetFrameHeight() * 1.4f);
    auto button = [&](const char* label, Target t, bool enabled, const char* tip) {
        ImGui::BeginDisabled(!enabled);
        bool r = ImGui::Button(label, bs);
        ImGui::EndDisabled();
        tut_rect[t] = {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
        ImGui::SetItemTooltip("%s", tip);
        ImGui::SameLine();
        return r;
    };
    if (button("Open class", kTOpen, !job.busy, "Pick the character and base colour.")) {
        pick_cls = cd ? cd->game_class : ini.cls;
        pick_colour = cd ? cd->colour : ini.colour;
        open_popup = true;
    }
    if (button("Extract pose layer", kTExtract, ready && !motions.empty(), "Save the current pose or a body part to paint on."))
        extract_popup = true;
    if (button("Load image layer", kTLoad, ready, "Load an edited PSD or PNG as a new layer on top.")) {
        std::string def = native(work_dir()) + "/";
        static const SDL_DialogFileFilter f[] = {{"PSD or PNG image", "psd;png"}};
        SDL_ShowOpenFileDialog(on_dialog, (void*)intptr_t(kDlgLoad), win, f, 1, def.c_str(), false);
    }
    if (button("Save full image", kTSaveFull, ready, "Save the whole merged sheet (PNG with guides, or PSD).")) save_full_popup = true;
    if (button("Recolour", kTRecolour, ready && !rc_open, "Shift the colours of the whole sheet or one body part.")) {
        rc_open = true;
        rc_dirty = !rc.identity(), rc_t = 0;
    }
    if (button("Install custom sprite", kTInstall, ready, "Write sheet.png + sheet.txt for the game.")) install();
    ImGui::NewLine();
    if (job.busy) {
        static const char* spin = "|/-\\";
        ImGui::TextColored(kGold, "%c %s %.1f s", spin[int(now_s() * 8) & 3], job.label.c_str(), now_s() - job.t0);
    } else {
        if (!last_export.empty()) {
            if (ImGui::SmallButton("Open in editor##last")) open_in_editor(last_export);
            ImGui::SetItemTooltip("%s", native(last_export).c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Open folder##last")) open_folder(last_export);
            ImGui::SetItemTooltip("%s", native(last_export).c_str());
            ImGui::SameLine();
        }
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(status_col, "%s", status.c_str());
        ImGui::PopTextWrapPos();
    }
}

void App::popups() {
    if (extract_popup) ImGui::OpenPopup("Extract pose layer"), extract_popup = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Extract pose layer", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Which kind?");
        ImGui::RadioButton("Assembled pose (PSD, one folder per piece)", &extract_kind, 0);
        ImGui::TextColored(kDim, "    Best for painting: the character as in the preview, at the current frame.");
        ImGui::RadioButton("Body part (PSD, its pieces side by side)", &extract_kind, 2);
        ImGui::TextColored(kDim, "    Every piece of one body part, flat and unwarped, for detail work.");
        if (extract_kind == 2 && cd) {
            const int np = dcp::sprite::parts::count(cd->game_class);
            extract_part = std::clamp(extract_part, 0, np);
            auto label = [&](int k) {
                const int part = k >= np ? -1 : k;
                return dcp::sprite::parts::name(cd->game_class, part) + " (" + std::to_string(dcp::sprite::part_boxes(*cd, part).size()) + " pieces)";
            };
            ImGui::Indent(24 * scale);
            ImGui::SetNextItemWidth(260 * scale);
            if (ImGui::BeginCombo("Body part", label(extract_part).c_str())) {
                for (int k = 0; k <= np; ++k)
                    if (ImGui::Selectable(label(k).c_str(), k == extract_part)) extract_part = k;
                ImGui::EndCombo();
            }
            ImGui::Unindent(24 * scale);
        }
        ImGui::RadioButton("On the sheet (PNG)", &extract_kind, 1);
        ImGui::TextColored(kDim, "    The pose's pieces where they sit on the sheet, with guides.");
        ImGui::Spacing();
        if (ImGui::Button("Extract", ImVec2(120 * scale, 0))) {
            if (extract_kind == 0) {
                paused = true;  // keep the exported frame on screen
                ask_save(kDlgExtractPsd, pose_file_name(".psd"));
            } else if (extract_kind == 1) {
                ask_save(kDlgExtract, pose_file_name(".png"));
            } else {
                const int np = dcp::sprite::parts::count(cd->game_class);
                ask_save(kDlgExtractParts, cd->name + "_part_" + dcp::sprite::parts::name(cd->game_class, extract_part >= np ? -1 : extract_part) + ".psd");
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120 * scale, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (save_full_popup) ImGui::OpenPopup("Save full image"), save_full_popup = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Save full image", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::RadioButton("PNG with guides", &save_full_kind, 0);
        ImGui::TextColored(kDim, "    The sheet with pink dotted guides around every box.");
        ImGui::RadioButton("PSD with layers", &save_full_kind, 1);
        ImGui::TextColored(kDim, "    sheet, box outlines and piece numbers (hidden), and Paint here.");
        ImGui::Spacing();
        if (ImGui::Button("Save", ImVec2(120 * scale, 0))) {
            if (save_full_kind == 1) ask_save(kDlgSaveFullPsd, cd->name + "_full.psd");
            else ask_save(kDlgSaveFull, cd->name + "_full.png");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120 * scale, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (open_popup) ImGui::OpenPopup("Open class"), open_popup = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Open class", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Character");
        for (int c = 0; c < 6; ++c) {
            if (c % 3) ImGui::SameLine();
            if (ImGui::RadioButton(kClassNames[c], pick_cls == c)) pick_cls = c;
        }
        ImGui::Spacing();
        ImGui::Text("Base colour (as in the game's colour choice)");
        for (int c = 0; c < 5; ++c) {
            if (c) ImGui::SameLine();
            char l[16];
            std::snprintf(l, sizeof l, "%d", c + 1);
            if (ImGui::RadioButton(l, pick_colour == c)) pick_colour = c;
        }
        if (!layers.empty()) ImGui::TextColored(kDim, "Your layers are remembered and come back when you open this colour again.");
        ImGui::Spacing();
        if (ImGui::Button("Open", ImVec2(120 * scale, 0))) {
            open_class(pick_cls, pick_colour);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120 * scale, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (confirm_open) ImGui::OpenPopup("Replace file?"), confirm_open = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("Replace file?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s already exists.", native(pending.path).c_str());
        ImGui::Text("Replace it (and its .layer.txt / .pose.txt / .parts.txt)?");
        if (ImGui::Button("Replace", ImVec2(120 * scale, 0))) {
            run_save(pending.kind, pending.path);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120 * scale, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

void App::tutorial() {
    if (tut < 0) return;
    const TutStep& st = kTut[tut];
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImVec2 a = tut_rect[st.target].min, b = tut_rect[st.target].max;
    if (st.target == kTWindow) a = b = vp->GetCenter();
    // blocker + dim with a hole around the target
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    // never focus the blocker each frame: a focus change clears the callout button's press before its release
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##tutdim", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                          ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                                          ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::PopStyleVar();
    ImGui::InvisibleButton("##block", vp->Size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 dim = IM_COL32(0, 0, 0, 170);
    const float pad = 4 * scale;
    ImVec2 ha = a - ImVec2(pad, pad), hb = b + ImVec2(pad, pad);
    ImVec2 v0 = vp->Pos, v1 = vp->Pos + vp->Size;
    if (st.target == kTWindow) dl->AddRectFilled(v0, v1, dim);
    else {
        dl->AddRectFilled(v0, ImVec2(v1.x, ha.y), dim);
        dl->AddRectFilled(ImVec2(v0.x, hb.y), v1, dim);
        dl->AddRectFilled(ImVec2(v0.x, ha.y), ImVec2(ha.x, hb.y), dim);
        dl->AddRectFilled(ImVec2(hb.x, ha.y), ImVec2(v1.x, hb.y), dim);
        dl->AddRect(ha, hb, ImGui::GetColorU32(kGold), 6 * scale, 0, 3 * scale);
    }
    ImGui::End();
    // callout
    const float cw = 380 * scale, gap = 18 * scale;
    ImVec2 cs = tut_size.x > 0 ? tut_size : ImVec2(cw, 200 * scale);
    ImVec2 pos;
    if (st.target == kTWindow) pos = vp->GetCenter() - cs * 0.5f;
    else if (a.y > v0.y + vp->Size.y * 0.7f) pos = ImVec2(a.x, a.y - cs.y - gap);           // bottom buttons: above
    else if (b.x + gap + cs.x < v1.x) pos = ImVec2(b.x + gap, a.y);                         // right of it
    else if (a.x - gap - cs.x > v0.x) pos = ImVec2(a.x - gap - cs.x, a.y);                  // left of it
    else pos = ImVec2(a.x + (b.x - a.x - cs.x) / 2, a.y + (b.y - a.y - cs.y) / 2);          // inside (big target)
    pos.x = std::clamp(pos.x, v0.x + 8, v1.x - cs.x - 8);
    pos.y = std::clamp(pos.y, v0.y + 8, v1.y - cs.y - 8);
    ImGui::SetNextWindowPos(pos);
    ImGui::SetNextWindowSize(ImVec2(cw, 0));
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.13f, 0.10f, 0.07f, 0.98f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 2 * scale);
    ImGui::PushStyleColor(ImGuiCol_Border, kGold);
    ImGui::Begin("##tutbox", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                          ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::TextColored(kGold, "%s", st.title);
    ImGui::SameLine(cw - 70 * scale);
    ImGui::TextColored(kDim, "%d / %d", tut + 1, kTutSteps);
    ImGui::Separator();
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(st.text);
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    bool end = false;
    ImGui::BeginDisabled(tut == 0);
    auto centre = [] { return (ImGui::GetItemRectMin() + ImGui::GetItemRectMax()) * 0.5f; };
    const int step = tut;
    if (ImGui::Button("Back")) --tut;
    tut_btn[0] = centre();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(step == kTutSteps - 1 ? "Done" : "Next")) {
        if (step == kTutSteps - 1) end = true;
        else ++tut;
    }
    tut_btn[1] = centre();
    ImGui::SameLine();
    if (ImGui::Button("Skip")) end = true;
    tut_btn[2] = centre();
    tut_size = ImGui::GetWindowSize();
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) end = true;
    if (end) {
        tut = -1;
        tut_size = {0, 0};
        if (!ini.tutorial_done) {
            ini.tutorial_done = true;
            save_app_ini(ini_path, ini);
        }
    }
}

void App::frame() {
    if (job.poll()) {
        if (!job.error.empty()) set_status(job.error, kBad);
        else if (job.done) {
            auto done = std::move(job.done);  // the callback may start the next job
            job.done = nullptr;
            done();
        }
        if (merge_again) remerge();
    }
    poll_reload();
    if (!job.busy && rc_open && rc_dirty && now_s() - rc_t > 0.15) recolour_preview();
    while (!job.busy && !queued.empty()) {
        auto f = std::move(queued.front());
        queued.pop_front();
        f();
    }
    {
        std::deque<DialogResult> d;
        {
            std::lock_guard<std::mutex> lk(g_dlg_mu);
            d.swap(g_dlg);
        }
        for (auto& r : d) handle_dialog(r);
    }
    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::Begin("##main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::TextColored(kGold, "OpenCrown Custom Sprite");
    ImGui::SameLine();
    if (cd) ImGui::TextColored(kDim, "  %s, colour %d   |   %s", cd->name.c_str(), cd->colour + 1, native(work_dir()).c_str());
    ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::GetFrameHeight());
    if (ImGui::Button("?", ImVec2(ImGui::GetFrameHeight(), 0))) tut = 0;
    ImGui::SetItemTooltip("Tutorial");
    tut_rect[kTWindow] = {vp->Pos, vp->Pos + vp->Size};

    ImVec2 avail = ImGui::GetContentRegionAvail();
    const float bottom_h = ImGui::GetFrameHeight() * 1.4f + ImGui::GetTextLineHeightWithSpacing() * 2 + ImGui::GetStyle().ItemSpacing.y * 2;
    const float right_w = std::max(360 * scale, avail.x * 0.32f);
    const float mid_h = avail.y - bottom_h;
    sheet_view(ImVec2(avail.x - right_w - ImGui::GetStyle().ItemSpacing.x, mid_h));
    ImGui::SameLine();
    ImGui::BeginGroup();
    const float pv_h = mid_h * 0.55f;
    preview_panel(ImVec2(right_w, pv_h));
    layers_panel(ImVec2(right_w, mid_h - pv_h - ImGui::GetStyle().ItemSpacing.y));
    ImGui::EndGroup();
    bottom_bar();
    popups();
    ImGui::End();
    recolour_panel();
    tutorial();
}

void apply_theme(float scale) {
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding = 0, st.ChildRounding = 6, st.FrameRounding = 4, st.PopupRounding = 6, st.GrabRounding = 4;
    st.FramePadding = ImVec2(9, 5), st.ItemSpacing = ImVec2(8, 7), st.WindowPadding = ImVec2(12, 10);
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = ImVec4(0.93f, 0.89f, 0.80f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.06f, 0.06f, 1);
    c[ImGuiCol_ChildBg] = ImVec4(0.10f, 0.09f, 0.08f, 1);
    c[ImGuiCol_PopupBg] = ImVec4(0.10f, 0.09f, 0.08f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.45f, 0.34f, 0.18f, 0.6f);
    c[ImGuiCol_FrameBg] = ImVec4(0, 0, 0, 0.45f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.20f, 0.14f, 0.08f, 0.70f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.28f, 0.19f, 0.10f, 0.80f);
    c[ImGuiCol_Button] = ImVec4(0.32f, 0.21f, 0.12f, 0.85f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.50f, 0.34f, 0.17f, 0.95f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.62f, 0.43f, 0.20f, 1);
    c[ImGuiCol_CheckMark] = kGold;
    c[ImGuiCol_Separator] = ImVec4(0.55f, 0.42f, 0.22f, 0.55f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.6f);
    st.ScaleAllSizes(scale);
}

std::string read_dump_dir(const std::string& user) {
    for (auto& [k, v] : read_ini(user + "/launcher.ini"))
        if (k == "dump") return v;
    return "";
}

// ---- --test: the button actions without the UI, on a real class ----
int run_test(App& app, int cls, int colour) {
    auto t = [] { return now_s(); };
    int fails = 0;
    auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", what);
        fails += !ok;
    };
    double t0 = t();
    std::shared_ptr<ClassData> cd(dcp::sprite::load_class(app.dump + "/DRACRO.CPK", cls, colour).release());
    double t1 = t();
    app.orig_tex = decode_pages(*cd);
    double t2 = t();
    std::printf("class %s colour %d: sheet %dx%d, %zu pages, %zu boxes, %zu motions; read+detile %.0f ms, GL decode %.0f ms\n",
                cd->name.c_str(), colour, cd->sheet_w, cd->sheet_h, cd->pages.size(), cd->boxes.size(), cd->mbs.motions.size(),
                (t1 - t0) * 1e3, (t2 - t1) * 1e3);
    for (const auto& p : cd->pages) std::printf("  page child %d y %d %dx%d\n", p.child, p.y, p.w, p.h);
    for (const auto& p : cd->ref_pages) std::printf("  reference (weapon / shield) child %d %dx%d\n", p.child, p.w, p.h);
    {
        int parts_n[16] = {}, other = 0;
        for (int bp : cd->box_part) (bp >= 0 && bp < 16 ? parts_n[bp] : other)++;
        std::printf("  body parts:");
        for (int k = 0; k < dcp::sprite::parts::count(cls); ++k) std::printf(" %s %d,", dcp::sprite::parts::name(cls, k).c_str(), parts_n[k]);
        std::printf(" Other %d\n", other);
    }
    size_t opaque = 0;
    for (size_t i = 3; i < cd->original.rgba.size(); i += 4) opaque += cd->original.rgba[i] != 0;
    std::printf("  non-transparent pixels %.1f%%\n", 100.0 * opaque / (cd->original.rgba.size() / 4));
    auto motions = cd->playable_motions();
    int m = motions.empty() ? 0 : motions[std::min<size_t>(10, motions.size() - 1)];
    for (int mm : motions)
        if (upper(cd->mbs.motions[mm].name).find("IDLE") != std::string::npos) { m = mm; break; }
    auto pb = cd->pose_boxes(m);
    std::vector<uint8_t> owns(cd->boxes.size(), 0);
    for (int b : pb) owns[size_t(b)] = 1;
    std::printf("pose: motion %d '%s', %zu boxes; %zu playable motions\n", m, cd->mbs.motions[m].name.c_str(), pb.size(), motions.size());
    const std::string work = dcp::sprite::class_dir(app.root, *cd) + "/work";
    check(dcp::sprite::make_dirs(work), "make work dir");
    std::string err;
    // extract
    t0 = t();
    Image layer = dcp::sprite::make_layer_image(*cd, cd->original, owns, true);
    check(dcp::sprite::write_layer(work + "/test_pose.png", *cd, layer, owns, &err), "write pose layer");
    std::printf("  extract: %.0f ms, test_pose.png %s\n", (t() - t0) * 1e3, format_size(file_size(work + "/test_pose.png")).c_str());
    // load back unmodified
    t0 = t();
    auto L1 = dcp::sprite::load_layer(work + "/test_pose.png", *cd);
    std::printf("  load: %.0f ms, owns %d, keep %zu, warnings %zu\n", (t() - t0) * 1e3, L1->owned_count(), L1->keep.size(), L1->warnings.size());
    for (auto& w : L1->warnings) std::printf("    warning: %s\n", w.c_str());
    check(L1->owns == owns, "loaded layer owns the pose boxes");
    check(L1->warnings.empty(), "no warnings (guides not counted as painted)");
    t0 = t();
    Image m1 = dcp::sprite::merge(*cd, {L1});
    std::printf("  merge: %.0f ms\n", (t() - t0) * 1e3);
    check(m1.rgba == cd->original.rgba, "unmodified layer: merged == original");
    t0 = t();
    check(dcp::sprite::install(app.root, *cd, m1, &err), "install");
    const std::string dir = dcp::sprite::class_dir(app.root, *cd);
    std::printf("  install: %.0f ms, sheet.png %s\n", (t() - t0) * 1e3, format_size(file_size(dir + "/sheet.png")).c_str());
    Image back;
    t0 = t();
    check(dcp::formats::png_read(dir + "/sheet.png", back, &err), "read sheet.png");
    std::printf("  read sheet.png: %.0f ms\n", (t() - t0) * 1e3);
    check(back.w == cd->sheet_w && back.h == cd->sheet_h && back.rgba == cd->original.rgba, "sheet.png == original, right size");
    dcp::formats::custom_sprite::Manifest man;
    check(dcp::formats::custom_sprite::read_manifest(dir + "/sheet.txt", man, &err) && man.cls == cd->name &&
              man.base_colour == colour && man.pages.size() == cd->pages.size(),
          "sheet.txt reads back");
    // erase one box (alpha 0), paint some pixels outside, as a second layer
    int ebox = pb.empty() ? 0 : pb[0];
    for (int b : pb)  // biggest pose box
        if ((cd->boxes[b].x1 - cd->boxes[b].x0) * (cd->boxes[b].y1 - cd->boxes[b].y0) >
            (cd->boxes[ebox].x1 - cd->boxes[ebox].x0) * (cd->boxes[ebox].y1 - cd->boxes[ebox].y0)) ebox = b;
    const auto& eb = cd->boxes[size_t(ebox)];
    Image er = layer;
    for (int y = 0; y < eb.y1 - eb.y0; ++y)
        std::memset(&er.rgba[(size_t(cd->sy0(eb) + y) * er.w + eb.x0) * 4], 0, size_t(eb.x1 - eb.x0) * 4);
    std::vector<uint8_t> in(size_t(er.w) * er.h, 0);
    for (size_t i = 0; i < cd->boxes.size(); ++i)
        if (owns[i])
            for (int y = 0; y < cd->boxes[i].y1 - cd->boxes[i].y0; ++y)
                for (int x = cd->boxes[i].x0; x < cd->boxes[i].x1; ++x) in[size_t(cd->sy0(cd->boxes[i]) + y) * er.w + x] = 1;
    int painted = 0;
    for (size_t i = 0; i < in.size() && painted < 100; i += 7919)
        if (!in[i] && er.rgba[i * 4 + 3] == 0) {
            er.rgba[i * 4] = 10, er.rgba[i * 4 + 3] = 255;
            ++painted;
        }
    check(dcp::sprite::write_layer(work + "/test_erase.png", *cd, er, owns, &err), "write erase layer");
    auto L2 = dcp::sprite::load_layer(work + "/test_erase.png", *cd);
    for (auto& w : L2->warnings) std::printf("    warning: %s\n", w.c_str());
    check(L2->warnings.size() == 1 && L2->warnings[0].find(std::to_string(painted) + " painted") == 0, "outside paint counted");
    Image m2 = dcp::sprite::merge(*cd, {L1, L2});
    bool clear = true, rest = true;
    for (int y = 0; y < cd->sheet_h; ++y)
        for (int x = 0; x < cd->sheet_w; ++x) {
            size_t i = (size_t(y) * cd->sheet_w + x) * 4;
            bool inbox = x >= eb.x0 && x < eb.x1 && y >= cd->sy0(eb) && y < cd->sy0(eb) + eb.y1 - eb.y0;
            if (inbox) clear &= m2.rgba[i + 3] == 0;
            else rest &= std::memcmp(&m2.rgba[i], &cd->original.rgba[i], 4) == 0;
        }
    std::printf("  erased box %d: page %d x %d..%d y %d..%d\n", ebox, eb.child, eb.x0, eb.x1, eb.y0, eb.y1);
    check(clear, "erased box is transparent in the merge");
    check(rest, "everything else unchanged (other layer pixels outside boxes ignored)");
    check(dcp::sprite::install(app.root, *cd, m2, &err), "install erased");
    check(dcp::formats::png_read(dir + "/sheet.png", back, &err) && back.rgba == m2.rgba, "installed sheet.png == erased merge");
    // hidden layer = original again; topmost wins when reordered
    {
        auto L2h = std::make_shared<Layer>(*L2);
        L2h->visible = false;
        check(dcp::sprite::merge(*cd, {L1, L2h}).rgba == cd->original.rgba, "hidden layer ignored");
        check(dcp::sprite::merge(*cd, {L2, L1}).rgba == cd->original.rgba, "top layer wins");
    }
    // PNG without .layer.txt: owns the boxes with paint
    {
        std::error_code ec;
        std::filesystem::copy_file(std::filesystem::path(work + "/test_pose.png"),
                                   std::filesystem::path(work + "/test_notxt.png"),
                                   std::filesystem::copy_options::overwrite_existing, ec);
        auto L3 = dcp::sprite::load_layer(work + "/test_notxt.png", *cd, &cd->original);
        std::printf("  no .layer.txt, untouched: owns %d\n", L3->owned_count());
        check(L3->owned_count() == 0 && dcp::sprite::merge(*cd, {L3}).rgba == cd->original.rgba,
              "no-txt layer, untouched: owns nothing, merged == original");
        // paint the inside of the biggest pose box; only it may change, overlapping neighbours stay intact
        Image np = layer;
        const auto& tb = cd->boxes[size_t(ebox)];
        std::vector<uint8_t> hit(size_t(np.w) * np.h, 0);
        for (int y = tb.y0 + 4; y < tb.y1 - 4; ++y)
            for (int x = tb.x0 + 4; x < tb.x1 - 4; ++x) {
                size_t i = size_t(cd->page(tb.child)->y + y) * np.w + x;
                uint8_t* q = &np.rgba[i * 4];
                q[0] = 200, q[1] = 40, q[2] = 160, q[3] = 255;
                hit[i] = 1;
            }
        check(dcp::formats::png_write(work + "/test_notxt2.png", np, &err), "write painted no-txt PNG");
        auto L3b = dcp::sprite::load_layer(work + "/test_notxt2.png", *cd, &cd->original);
        Image m3 = dcp::sprite::merge(*cd, {L3b});
        bool only_paint = true;
        for (size_t i = 0; i < hit.size() && only_paint; ++i)
            if (!hit[i]) only_paint = std::memcmp(&m3.rgba[i * 4], &cd->original.rgba[i * 4], 4) == 0;
        std::printf("  no .layer.txt, box %d painted: owns %d\n", ebox, L3b->owned_count());
        check(L3b->owns[size_t(ebox)] && only_paint, "no-txt layer, painted: only the painted pixels change");
    }
    // full image round trip
    {
        std::vector<uint8_t> all(cd->boxes.size(), 1);
        t0 = t();
        Image full = dcp::sprite::make_layer_image(*cd, m2, all, true);
        check(dcp::sprite::write_layer(work + "/test_full.png", *cd, full, all, &err), "write full image");
        std::printf("  full image: %.0f ms, %s\n", (t() - t0) * 1e3, format_size(file_size(work + "/test_full.png")).c_str());
        auto L4 = dcp::sprite::load_layer(work + "/test_full.png", *cd);
        Image m4 = dcp::sprite::merge(*cd, {L4});
        // pixels of the original outside every box are not in the sheet layer: compare boxes only
        bool same = true;
        for (const auto& b : cd->boxes)
            for (int y = 0; y < b.y1 - b.y0 && same; ++y) {
                size_t off = (size_t(cd->sy0(b) + y) * cd->sheet_w + b.x0) * 4;
                same = std::memcmp(&m4.rgba[off], &m2.rgba[off], size_t(b.x1 - b.x0) * 4) == 0;
            }
        check(same && L4->warnings.empty(), "full image loads back to the same boxes");
    }
    // ---- assembled pose (PSD + .pose.txt) ----
    {
        namespace sp = dcp::sprite;
        dcp::viewer::MbsPlayer pl(cd->mbs);
        pl.set_motion(m);
        std::vector<dcp::viewer::DrawPart> parts;
        pl.emit({}, {255, 255, 255, 255}, parts);
        const sp::Pose pose = sp::make_pose(*cd, m, 0, parts);
        std::printf("assembled pose '%s': canvas %dx%d, scale %.3f px per unit, %zu piece layers\n", pose.motion_name.c_str(), pose.w,
                    pose.h, pose.scale, pose.pieces.size());
        const std::string psd_path = work + "/test_assembled.psd";
        Image comp;
        t0 = t();
        check(sp::export_pose(psd_path, *cd, cd->original, pose, &err, &comp), "export assembled PSD");
        std::printf("  export: %.0f ms, %s\n", (t() - t0) * 1e3, format_size(file_size(psd_path)).c_str());
        dcp::formats::png_write(work + "/test_assembled_composite.png", comp, &err);
        auto with_pose = [&](const std::string& path) { return sp::write_pose_txt(sp::pose_txt_path(path), *cd, pose, &err); };
        auto boxes_of = [&](const Layer& L) {
            std::string s;
            for (size_t i = 0; i < L.owns.size(); ++i)
                if (L.owns[i]) s += " " + std::to_string(cd->boxes[i].ids[0]);
            return s;
        };
        auto only_in = [&](const Layer& L, const std::vector<uint8_t>& allowed) {
            for (size_t i = 0; i < L.owns.size(); ++i)
                if (L.owns[i] && !allowed[i]) return false;
            return true;
        };
        // untouched
        t0 = t();
        auto P1 = sp::import_pose(psd_path, *cd, cd->original);
        std::printf("  import untouched: %.0f ms, owns %d\n", (t() - t0) * 1e3, P1->owned_count());
        for (auto& w : P1->warnings) std::printf("    warning: %s\n", w.c_str());
        check(sp::merge(*cd, {P1}).rgba == cd->original.rgba, "untouched PSD re-import: merged sheet identical");
        dcp::sprite::psd::Doc doc;
        std::vector<size_t> art_of(pose.pieces.size(), 0);  // layer index of each piece's art
        int nrefs = 0;
        {
            bool ok = dcp::sprite::psd::read(psd_path, doc, &err) && doc.layers.size() >= 2 && doc.layers.back().name == "Paint here" &&
                      doc.layers[doc.layers.size() - 2].name == "all boxes (ignored)" && doc.layers[doc.layers.size() - 2].hidden;
            size_t at = 0;
            for (size_t o = 0; ok && o < pose.pieces.size(); ++o) {
                if (pose.pieces[o].ref) {
                    ++nrefs;
                    ok = at < doc.layers.size() && doc.layers[at].name == "ref " + std::to_string(nrefs) + " (ignored)" && !doc.layers[at].section;
                    art_of[o] = at++;
                    continue;
                }
                ok = at + 4 <= doc.layers.size();
                if (!ok) break;
                const auto* g = &doc.layers[at];
                const std::string id = std::to_string(pose.pieces[o].id), nm = sp::piece_layer_name(*cd, pose.pieces[o].id);
                ok = g[0].section == 3 && g[2].name == "box " + id && g[2].hidden && g[2].pixels && g[1].name == nm && !g[1].hidden &&
                     g[3].section == 2 && g[3].name == nm && sp::piece_id_from_name(nm) == pose.pieces[o].id;
                art_of[o] = at + 1;
                at += 4;
            }
            ok = ok && at + 2 == doc.layers.size();
            std::printf("  layers: %zu (%d weapon / shield reference layers), e.g. '%s'\n", doc.layers.size(), nrefs,
                        doc.layers.size() > 1 ? doc.layers[1].name.c_str() : "");
            check(ok, "PSD reads back: a folder per piece named by body part (art + hidden box), ref layers, all boxes, Paint here");
        }
        {  // shown box outlines must not count as paint
            auto doc2 = doc;
            for (auto& l : doc2.layers)
                if (l.name.rfind("box ", 0) == 0) l.hidden = false;
            const std::string p2 = work + "/test_boxes_shown.psd";
            dcp::sprite::psd::write(p2, doc2, &err);
            std::filesystem::copy_file(sp::pose_txt_path(psd_path), sp::pose_txt_path(p2), std::filesystem::copy_options::overwrite_existing);
            auto PB = sp::import_pose(p2, *cd, cd->original);
            check(PB->owned_count() == 0, "box outlines turned on: still owns 0 boxes");
        }
        {
            bool ok = doc.composite.size() == comp.rgba.size();
            for (size_t i = 0; ok && i < comp.rgba.size(); i += 4)
                ok = doc.composite[i + 3] == comp.rgba[i + 3] &&
                     (comp.rgba[i + 3] != 255 || std::memcmp(&doc.composite[i], &comp.rgba[i], 4) == 0);
            check(ok, "PSD merged image == our composite (alpha exact, opaque colours exact)");
        }
        // head area: Fighter head pieces (1100..1135, 1200..1235, element_swap's "head"): the middle 40% of their
        // outline; other classes: the top 18% of the figure
        auto is_head = [&](int id) { return cls == 0 && ((id >= 1100 && id <= 1135) || (id >= 1200 && id <= 1235)); };
        float mnx = 1e9f, mny = 1e9f, mxx = -1e9f, mxy = -1e9f;
        for (const auto& pc : pose.pieces)
            if (!pc.ref && (cls != 0 || is_head(pc.id)))
                for (const auto& v : pc.v) mnx = std::min(mnx, v.x), mny = std::min(mny, v.y), mxx = std::max(mxx, v.x), mxy = std::max(mxy, v.y);
        int hx0, hx1, hy0, hy1;
        if (cls == 0) {
            float cx = (mnx + mxx) / 2, cy = (mny + mxy) / 2, hw = (mxx - mnx) * 0.2f, hh = (mxy - mny) * 0.2f;
            hx0 = int(cx - hw), hx1 = int(cx + hw), hy0 = int(cy - hh), hy1 = int(cy + hh);
        } else {
            hx0 = int(mnx), hx1 = int(mxx), hy0 = int(mny), hy1 = int(mny + 0.18f * (mxy - mny));
        }
        std::vector<uint8_t> head(cd->boxes.size(), 0);
        for (const auto& pc : pose.pieces) {
            if (pc.ref) continue;
            if (cls == 0) {
                if (is_head(pc.id)) head[size_t(pc.box)] = 1;
                continue;
            }
            float a = 1e9f, b = 1e9f, c2 = -1e9f, d = -1e9f;
            for (const auto& v : pc.v) a = std::min(a, v.x), b = std::min(b, v.y), c2 = std::max(c2, v.x), d = std::max(d, v.y);
            if (c2 >= hx0 && a <= hx1 && d >= hy0 && b <= hy1) head[size_t(pc.box)] = 1;
        }
        // paint only where every piece covering the pixel (point in its quad) is a head piece
        auto in_quad = [](const dcp::sprite::PosePiece& pc, float x, float y) {
            bool in = false;
            for (int i = 1, j = 4; i <= 4; j = i++) {
                const auto &a = pc.v[size_t(i)], &b = pc.v[size_t(j)];
                if ((a.y > y) != (b.y > y) && x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x) in = !in;
            }
            return in;
        };
        std::vector<uint8_t> mask(size_t(hx1 - hx0) * (hy1 - hy0), 0);
        size_t mask_px = 0;
        for (int y = hy0; y < hy1; ++y)
            for (int x = hx0; x < hx1; ++x) {
                bool any = false, ok = true;
                for (const auto& pc : pose.pieces)
                    if (in_quad(pc, x + 0.5f, y + 0.5f)) any = true, ok &= !pc.ref && head[size_t(pc.box)] != 0;
                if (any && ok) mask[size_t(y - hy0) * (hx1 - hx0) + (x - hx0)] = 1, ++mask_px;
            }
        std::printf("  head paint mask: %zu px\n", mask_px);
        {
            auto d2 = doc;
            auto& pl2 = d2.layers.back();
            pl2.left = hx0, pl2.top = hy0, pl2.right = hx1, pl2.bottom = hy1;
            pl2.rgba.assign(size_t(hx1 - hx0) * (hy1 - hy0) * 4, 0);
            for (size_t i = 0; i < pl2.rgba.size(); i += 4)
                if (mask[i / 4]) pl2.rgba[i] = 220, pl2.rgba[i + 1] = 30, pl2.rgba[i + 2] = 40, pl2.rgba[i + 3] = 255;
            const std::string pp = work + "/test_paint.psd";
            check(dcp::sprite::psd::write(pp, d2, &err) && with_pose(pp), "write painted PSD");
            auto P2 = sp::import_pose(pp, *cd, cd->original);
            std::printf("  paint over head (%d..%d x %d..%d): owns %d boxes (pieces%s), %d boxes reach the area\n", hx0, hx1, hy0, hy1,
                        P2->owned_count(), boxes_of(*P2).c_str(), int(std::count(head.begin(), head.end(), uint8_t(1))));
            for (auto& w : P2->warnings) std::printf("    warning: %s\n", w.c_str());
            check(P2->owned_count() > 0 && only_in(*P2, head), "paint on 'Paint here' changes only head pieces");
            Image mm = sp::merge(*cd, {P2});
            size_t red = 0;
            for (size_t i = 0; i < mm.rgba.size(); i += 4)
                red += mm.rgba[i] == 220 && mm.rgba[i + 1] == 30 && mm.rgba[i + 2] == 40 && mm.rgba[i + 3] == 255;
            std::printf("  texels now painted red: %zu\n", red);
            check(red > 0, "paint reached the sheet");
        }
        // erase part of one piece layer (a piece used once in the pose, the biggest)
        {
            std::map<int, int> uses;
            for (const auto& pc : pose.pieces)
                if (!pc.ref) ++uses[pc.box];
            size_t pick = SIZE_MAX;
            long best = 0;
            for (size_t o = 0; o < pose.pieces.size(); ++o) {
                if (pose.pieces[o].ref) continue;
                const auto& L = doc.layers[art_of[o]];
                long area = long(L.width()) * L.height();
                if (uses[pose.pieces[o].box] == 1 && area > best) best = area, pick = o;
            }
            best = 0;
            for (size_t o = 0; o < pose.pieces.size(); ++o) {  // prefer a head / hair piece
                if (pose.pieces[o].ref) continue;
                const auto& L = doc.layers[art_of[o]];
                long area = long(L.width()) * L.height();
                if (uses[pose.pieces[o].box] == 1 && is_head(pose.pieces[o].id) && area > best) best = area, pick = o;
            }
            auto d3 = doc;
            if (pick == SIZE_MAX) pick = 0;
            auto& L = d3.layers[art_of[pick]];
            for (int y = 0; y < L.height(); ++y)
                for (int x = 0; x < L.width() / 2; ++x) std::memset(&L.rgba[(size_t(y) * L.width() + x) * 4], 0, 4);
            const std::string pe = work + "/test_erase_piece.psd";
            check(dcp::sprite::psd::write(pe, d3, &err) && with_pose(pe), "write erased-piece PSD");
            auto P3 = sp::import_pose(pe, *cd, cd->original);
            Image mm = sp::merge(*cd, {P3});
            size_t changed = 0;
            bool all_clear = true;
            for (size_t i = 0; i < mm.rgba.size(); i += 4)
                if (std::memcmp(&mm.rgba[i], &cd->original.rgba[i], 4)) ++changed, all_clear &= mm.rgba[i + 3] == 0;
            std::printf("  erase left half of layer 'piece %d' (%dx%d): owns %d (pieces%s), %zu texels changed\n", pose.pieces[pick].id,
                        L.width(), L.height(), P3->owned_count(), boxes_of(*P3).c_str(), changed);
            for (auto& w : P3->warnings) std::printf("    warning: %s\n", w.c_str());
            check(P3->owned_count() == 1 && P3->owns[size_t(pose.pieces[pick].box)] && changed > 0 && all_clear,
                  "erasing a piece layer: only its texels change, to alpha 0");
            // the same with old plain "piece <id>" names
            auto d4 = d3, d5 = doc;
            for (auto* dd : {&d4, &d5})
                for (auto& l : dd->layers)
                    if (int id = sp::piece_id_from_name(l.name); id >= 0) l.name = "piece " + std::to_string(id);
            const std::string po = work + "/test_old_names.psd", po2 = work + "/test_old_names_untouched.psd";
            check(dcp::sprite::psd::write(po, d4, &err) && with_pose(po) && dcp::sprite::psd::write(po2, d5, &err) && with_pose(po2),
                  "write old-name PSDs");
            auto P3o = sp::import_pose(po, *cd, cd->original);
            auto P3u = sp::import_pose(po2, *cd, cd->original);
            check(P3o->owns == P3->owns && sp::merge(*cd, {P3o}).rgba == mm.rgba && P3u->owned_count() == 0,
                  "old 'piece <id>' layer names import the same (untouched: 0 boxes)");
        }
        // weapon / shield reference layers are never read
        if (nrefs) {
            auto d7 = doc;
            for (auto& l : d7.layers)
                if (l.name.rfind("ref ", 0) == 0)
                    for (size_t i = 0; i < l.rgba.size(); i += 4) l.rgba[i] = 255, l.rgba[i + 1] = 0, l.rgba[i + 2] = 0, l.rgba[i + 3] = 255;
            const std::string pr = work + "/test_ref_painted.psd";
            check(dcp::sprite::psd::write(pr, d7, &err) && with_pose(pr), "write ref-painted PSD");
            auto PR = sp::import_pose(pr, *cd, cd->original);
            // flattened: paint where a reference is opaque and no body piece has any art
            Image f3 = comp;
            size_t on_ref = 0;
            std::vector<uint8_t> body_px(size_t(comp.w) * comp.h, 0);
            for (const auto& l : doc.layers) {
                if (l.section || l.rgba.empty() || sp::ignored_layer(l.name) || sp::piece_id_from_name(l.name) < 0) continue;
                for (int y = l.top; y < l.bottom; ++y)
                    for (int x = l.left; x < l.right; ++x)
                        if (l.rgba[(size_t(y - l.top) * l.width() + (x - l.left)) * 4 + 3]) body_px[size_t(y) * comp.w + x] = 1;
            }
            for (const auto& l : doc.layers) {
                if (l.name.rfind("ref ", 0) != 0) continue;
                for (int y = l.top; y < l.bottom; ++y)
                    for (int x = l.left; x < l.right; ++x) {
                        const uint8_t* r = &l.rgba[(size_t(y - l.top) * l.width() + (x - l.left)) * 4];
                        uint8_t* q = &f3.rgba[(size_t(y) * f3.w + x) * 4];
                        if (r[3] == 255 && !body_px[size_t(y) * f3.w + x] && q[0] != 255)
                            q[0] = 255, q[1] = 0, q[2] = 0, q[3] = 255, ++on_ref;
                    }
            }
            const std::string fr = work + "/test_ref_flat.png";
            check(dcp::formats::png_write(fr, f3, &err) && with_pose(fr), "write ref-painted flattened PNG");
            auto PF = sp::import_pose(fr, *cd, cd->original);
            std::printf("  references: %d layers; ref layers painted: owns %d; flattened paint on %zu ref pixels: owns %d, %zu counted outside\n",
                        nrefs, PR->owned_count(), on_ref, PF->owned_count(), PF->outside.count);
            check(PR->owned_count() == 0 && PF->owned_count() == 0 && (on_ref == 0 || PF->outside.count == on_ref),
                  "weapon / shield reference layers and pixels take no paint");
        } else {
            std::printf("  references: none in this pose (no weapon / shield drawn)\n");
        }
        // flattened PNG round trip
        {
            const std::string fp = work + "/test_assembled.png";  // same base name: uses test_assembled.pose.txt
            check(dcp::formats::png_write(fp, comp, &err), "write flattened PNG");
            auto P4 = sp::import_pose(fp, *cd, cd->original);
            for (auto& w : P4->warnings) std::printf("    warning: %s\n", w.c_str());
            check(P4->owned_count() == 0 && sp::merge(*cd, {P4}).rgba == cd->original.rgba, "flattened PNG untouched: merged identical");
            Image f2 = comp;
            for (int y = hy0; y < hy1; ++y)
                for (int x = hx0; x < hx1; ++x) {
                    uint8_t* q = &f2.rgba[(size_t(y) * f2.w + x) * 4];
                    if (mask[size_t(y - hy0) * (hx1 - hx0) + (x - hx0)]) q[0] = 30, q[1] = 200, q[2] = 60, q[3] = 255;
                }
            const std::string fp2 = work + "/test_flat_paint.png";
            check(dcp::formats::png_write(fp2, f2, &err) && with_pose(fp2), "write painted flattened PNG");
            auto P5 = sp::import_pose(fp2, *cd, cd->original);
            std::printf("  flattened paint: owns %d boxes\n", P5->owned_count());
            check(P5->owned_count() > 0 && only_in(*P5, head), "flattened paint changes only head pieces");
            app.layers = {P5};
        }
        // demo for screenshots: a translucent band painted across the figure
        {
            auto d6 = doc;
            auto& pl6 = d6.layers.back();
            pl6.left = 0, pl6.top = 0, pl6.right = pose.w, pl6.bottom = pose.h;
            pl6.rgba.assign(size_t(pose.w) * pose.h * 4, 0);
            for (int y = 0; y < pose.h; ++y)
                for (int x = 0; x < pose.w; ++x)
                    if (std::fabs(x - 0.6f * y - pose.w * 0.2f) < 45) {
                        uint8_t* q = &pl6.rgba[(size_t(y) * pose.w + x) * 4];
                        q[0] = 40, q[1] = 200, q[2] = 255, q[3] = 200;
                    }
            const std::string dp = work + "/demo_paint.psd";
            check(dcp::sprite::psd::write(dp, d6, &err) && with_pose(dp), "write demo PSD");
            auto P6 = sp::import_pose(dp, *cd, cd->original);
            std::printf("  demo band: owns %d boxes\n", P6->owned_count());
            for (auto& w : P6->warnings) std::printf("    warning: %s\n", w.c_str());
        }
    }
    namespace sp = dcp::sprite;
    // ---- body-part export round trip ----
    {
        int part = 0;
        for (int k = 1; k < sp::parts::count(cls); ++k)
            if (sp::part_boxes(*cd, k).size() > sp::part_boxes(*cd, part).size()) part = k;
        const auto lay = sp::make_parts_layout(*cd, part);
        const std::string pp = work + "/test_part.psd";
        Image pcomp;
        check(sp::export_parts(pp, *cd, cd->original, lay, &err, &pcomp), "export body-part PSD");
        dcp::formats::png_write(work + "/test_part_composite.png", pcomp, &err);
        std::printf("body part '%s': %zu pieces, canvas %dx%d, %s\n", lay.part_name.c_str(), lay.cells.size(), lay.w, lay.h,
                    format_size(file_size(pp)).c_str());
        auto Q1 = sp::import_parts(pp, *cd, cd->original);
        check(Q1->owned_count() == 0 && sp::merge(*cd, {Q1}).rgba == cd->original.rgba, "body part untouched: owns 0 boxes");
        sp::psd::Doc pd;
        check(sp::psd::read(pp, pd, &err) && pd.layers.size() == lay.cells.size() * 4 + 2 && pd.layers.back().name == "Paint here",
              "body-part PSD reads back: a folder per piece + all boxes + Paint here");
        auto copy_side = [&](const std::string& to) {
            std::error_code ec;
            std::filesystem::copy_file(std::filesystem::path(sp::parts_txt_path(pp)), std::filesystem::path(sp::parts_txt_path(to)),
                                       std::filesystem::copy_options::overwrite_existing, ec);
            return !ec;
        };
        // painted pixels of a cell -> the sheet pixels they must change
        auto expect_only = [&](const Image& got, const sp::PartsCell& c, int inset) {
            const auto& b = cd->boxes[size_t(c.box)];
            for (int y = 0; y < cd->sheet_h; ++y)
                for (int x = 0; x < cd->sheet_w; ++x) {
                    const size_t i = (size_t(y) * cd->sheet_w + x) * 4;
                    const bool in = x >= b.x0 + inset && x < b.x1 - inset && y >= cd->sy0(b) + inset && y < cd->sy0(b) + b.y1 - b.y0 - inset;
                    if (!in && std::memcmp(&got.rgba[i], &cd->original.rgba[i], 4)) return false;
                }
            return true;
        };
        const auto& c0 = lay.cells[0];
        {  // paint on one piece's layer
            auto d = pd;
            for (auto& l : d.layers)
                if (!l.section && sp::piece_id_from_name(l.name) == c0.id && l.name.rfind("box ", 0) != 0)
                    for (int y = 2; y < l.height() - 2; ++y)
                        for (int x = 2; x < l.width() - 2; ++x) {
                            uint8_t* q = &l.rgba[(size_t(y) * l.width() + x) * 4];
                            q[0] = 20, q[1] = 220, q[2] = 90, q[3] = 255;
                        }
            const std::string p2 = work + "/test_part_paint.psd";
            check(sp::psd::write(p2, d, &err) && copy_side(p2), "write painted body-part PSD");
            auto Q2 = sp::import_parts(p2, *cd, cd->original);
            check(Q2->owned_count() == 1 && Q2->owns[size_t(c0.box)] && expect_only(sp::merge(*cd, {Q2}), c0, 2),
                  "body part: paint on one piece changes only it");
        }
        if (lay.cells.size() > 1) {  // "Paint here" over another cell
            const auto& c1 = lay.cells[1];
            const auto& b1 = cd->boxes[size_t(c1.box)];
            auto d = pd;
            auto& l = d.layers.back();
            l.left = c1.x + 2, l.top = c1.y + 2, l.right = c1.x + (b1.x1 - b1.x0) - 2, l.bottom = c1.y + (b1.y1 - b1.y0) - 2;
            if (l.right > l.left && l.bottom > l.top) {
                l.rgba.assign(size_t(l.width()) * l.height() * 4, 0);
                for (size_t i = 0; i < l.rgba.size(); i += 4) l.rgba[i] = 250, l.rgba[i + 1] = 200, l.rgba[i + 3] = 255;
                const std::string p3 = work + "/test_part_painthere.psd";
                check(sp::psd::write(p3, d, &err) && copy_side(p3), "write body-part PSD with Paint here");
                auto Q3 = sp::import_parts(p3, *cd, cd->original);
                check(Q3->owned_count() == 1 && Q3->owns[size_t(c1.box)] && expect_only(sp::merge(*cd, {Q3}), c1, 2),
                      "body part: 'Paint here' goes to the piece under it only");
            }
        }
        {  // flattened PNG + sidecar
            const std::string f1 = work + "/test_part.png";
            check(dcp::formats::png_write(f1, pcomp, &err), "write flattened body-part PNG");
            auto Q4 = sp::import_parts(f1, *cd, cd->original);
            Image f2 = pcomp;
            const auto& b0 = cd->boxes[size_t(c0.box)];
            for (int y = c0.y + 2; y < c0.y + (b0.y1 - b0.y0) - 2; ++y)
                for (int x = c0.x + 2; x < c0.x + (b0.x1 - b0.x0) - 2; ++x) {
                    uint8_t* q = &f2.rgba[(size_t(y) * f2.w + x) * 4];
                    q[0] = 10, q[1] = 10, q[2] = 250, q[3] = 255;
                }
            const std::string f3 = work + "/test_part_flat_paint.png";
            check(dcp::formats::png_write(f3, f2, &err) && copy_side(f3), "write painted flattened body-part PNG");
            auto Q5 = sp::import_parts(f3, *cd, cd->original);
            check(Q4->owned_count() == 0 && Q5->owned_count() == 1 && Q5->owns[size_t(c0.box)] && expect_only(sp::merge(*cd, {Q5}), c0, 2),
                  "body part flattened: untouched 0 boxes, paint changes only its piece");
        }
    }
    // ---- full sheet as PSD ----
    {
        const std::string sp1 = work + "/test_sheet.psd";
        double ts = t();
        check(sp::export_sheet_psd(sp1, *cd, cd->original, &err), "export sheet PSD");
        std::printf("sheet PSD: %.0f ms, %s\n", (t() - ts) * 1e3, format_size(file_size(sp1)).c_str());
        auto S1 = sp::import_sheet_psd(sp1, *cd, cd->original);
        check(S1->owned_count() == 0 && sp::merge(*cd, {S1}).rgba == cd->original.rgba, "sheet PSD untouched: owns 0 boxes");
        sp::psd::Doc sd;
        check(sp::psd::read(sp1, sd, &err) && sd.layers.size() == 4 && sd.layers[0].name == "sheet" && sd.layers[1].hidden &&
                  sd.layers[2].name == "piece numbers (ignored)" && sd.layers[2].hidden && sd.layers[3].name == "Paint here",
              "sheet PSD reads back: sheet, boxes, piece numbers, Paint here");
        auto d = sd;
        d.layers[1].hidden = d.layers[2].hidden = false;  // outlines and numbers shown: still ignored
        const auto& b = cd->boxes[size_t(ebox)];
        auto& l = d.layers[3];
        l.left = b.x0 + 3, l.top = cd->sy0(b) + 3, l.right = b.x1 - 3, l.bottom = cd->sy0(b) + (b.y1 - b.y0) - 3;
        l.rgba.assign(size_t(l.width()) * l.height() * 4, 0);
        for (size_t i = 0; i < l.rgba.size(); i += 4) l.rgba[i] = 255, l.rgba[i + 1] = 128, l.rgba[i + 3] = 255;
        const std::string sp2 = work + "/test_sheet_paint.psd";
        check(sp::psd::write(sp2, d, &err), "write painted sheet PSD");
        auto S2 = sp::import_sheet_psd(sp2, *cd, cd->original);
        Image ms = sp::merge(*cd, {S2});
        bool only = true;
        for (int y = 0; y < cd->sheet_h && only; ++y)
            for (int x = 0; x < cd->sheet_w; ++x) {
                const size_t i = (size_t(y) * cd->sheet_w + x) * 4;
                const bool in = x >= l.left && x < l.right && y >= l.top && y < l.bottom;
                if (in ? ms.rgba[i] != 255 || ms.rgba[i + 1] != 128 : std::memcmp(&ms.rgba[i], &cd->original.rgba[i], 4) != 0) { only = false; break; }
            }
        std::printf("  sheet PSD painted inside box %d (outlines + numbers shown): owns %d\n", ebox, S2->owned_count());
        check(S2->owns[size_t(ebox)] && only, "sheet PSD: only the painted pixels change, shown outlines / numbers ignored");
    }
    // ---- project file ----
    {
        const std::string pj = sp::project_path(work, colour);
        std::vector<sp::ProjectEntry> e = {{work + "/test_pose.png", true}, {work + "/test assembled \xc3\xa9.psd", false}}, back;
        check(sp::write_project(pj, *cd, e, &err) && sp::read_project(pj, *cd, back) && back.size() == 2 && back[0].path == e[0].path &&
                  back[0].visible && back[1].path == e[1].path && !back[1].visible,
              "project file round trip (order, visibility, non-ASCII path)");
        std::filesystem::remove(std::filesystem::path(pj));
    }
    // ---- live reload path ----
    {
        const std::string rp = work + "/test_reload.png";
        check(dcp::sprite::write_layer(rp, *cd, layer, owns, &err), "write reload layer");
        std::vector<std::shared_ptr<Layer>> stack = {L2, sp::load_any(rp, *cd, sp::merge(*cd, {L2}))};
        const Stamp s0 = stamp_of(rp);
        stack[1]->visible = false;
        Image np = layer;
        const auto& tb = cd->boxes[size_t(ebox)];
        for (int y = tb.y0 + 4; y < tb.y1 - 4; ++y)
            for (int x = tb.x0 + 4; x < tb.x1 - 4; ++x) {
                uint8_t* q = &np.rgba[(size_t(cd->page(tb.child)->y + y) * np.w + x) * 4];
                q[0] = 5, q[1] = 180, q[2] = 200, q[3] = 255;
            }
        check(dcp::formats::png_write(rp, np, &err), "rewrite reload layer");
        const bool stamp_moved = stamp_of(rp) != s0;
        auto R = reimport_layer(*cd, stack, 1);
        R->visible = true;
        Image mr = sp::merge(*cd, {R});
        size_t painted_px = 0;
        for (size_t i = 0; i < mr.rgba.size(); i += 4) painted_px += mr.rgba[i] == 5 && mr.rgba[i + 1] == 180 && mr.rgba[i + 2] == 200;
        std::printf("  reload: stamp changed %d, owns %d, %zu painted texels\n", int(stamp_moved), R->owned_count(), painted_px);
        check(stamp_moved && !reimport_layer(*cd, stack, 1)->visible && R->owns == owns && painted_px > 0,
              "reload: rewritten file re-imports in place (visibility kept, paint arrives)");
    }
    // ---- recolour ----
    {
        sp::Recolour r;
        r.target = 0;
        r.hue = 90, r.sat = 20, r.tint[0] = 1, r.tint[1] = 0.5f, r.tint[2] = 0.2f, r.tint_strength = 0.3f;
        std::vector<uint8_t> rown;
        double tr = t();
        Image rc = sp::recolour(*cd, cd->original, r, &rown);
        const double rms = (t() - tr) * 1e3;
        bool alpha = true, outside_same = true, only_target = true;
        std::vector<uint8_t> tgt(size_t(cd->sheet_w) * cd->sheet_h, 0);
        for (size_t i = 0; i < cd->boxes.size(); ++i) {
            if (rown[i] && cd->box_part[i] != 0) only_target = false;
            if (cd->box_part[i] != 0) continue;
            const auto& b = cd->boxes[i];
            for (int y = 0; y < b.y1 - b.y0; ++y) std::memset(&tgt[size_t(cd->sy0(b) + y) * cd->sheet_w + b.x0], 1, size_t(b.x1 - b.x0));
        }
        for (size_t q = 0; q < tgt.size(); ++q) {
            alpha &= rc.rgba[q * 4 + 3] == cd->original.rgba[q * 4 + 3];
            if (!tgt[q]) outside_same &= std::memcmp(&rc.rgba[q * 4], &cd->original.rgba[q * 4], 4) == 0;
        }
        const int n = int(std::count(rown.begin(), rown.end(), uint8_t(1)));
        std::printf("recolour %s: %d boxes, %.0f ms\n", sp::parts::name(cls, 0).c_str(), n, rms);
        const std::string rp = work + "/test_recolour.png";
        check(dcp::sprite::write_layer(rp, *cd, dcp::sprite::make_layer_image(*cd, rc, rown, true), rown, &err), "write recolour layer");
        auto RL = dcp::sprite::load_layer(rp, *cd, &cd->original);
        Image mrc = sp::merge(*cd, {RL});
        bool layer_ok = RL->owns == rown;
        for (size_t q = 0; q < tgt.size() && layer_ok; ++q)
            if (tgt[q]) layer_ok = mrc.rgba[q * 4 + 3] == cd->original.rgba[q * 4 + 3];
        check(n > 0 && alpha && outside_same && only_target && layer_ok, "recolour: alpha unchanged, only the target part's boxes owned");
    }
    std::printf(fails ? "FAILED (%d)\n" : "all checks passed\n", fails);
    return fails ? 1 : 0;
}

int run_install(App& app, int cls, int colour, const std::vector<std::string>& loads, const std::string& render = {},
                const std::string& render_dir = {}) {
    const double t0 = now_s();
    std::shared_ptr<ClassData> cd(dcp::sprite::load_class(app.dump + "/DRACRO.CPK", cls, colour).release());
    app.orig_tex = decode_pages(*cd);
    std::vector<std::shared_ptr<const Layer>> layers;
    for (const auto& path : loads) {
        const Image base = dcp::sprite::merge(*cd, layers);  // each file goes on top of the ones before it
        auto L = dcp::sprite::load_any(path, *cd, base);
        std::printf("loaded %s: %d boxes\n", path.c_str(), L->owned_count());
        for (auto& w : L->warnings) std::printf("  warning: %s\n", w.c_str());
        layers.push_back(L);
    }
    std::string err;
    if (!render.empty()) {  // dev: "NAME[:ticks],..." -> <dir>/<NAME>.png, the assembled body of that animation frame
        const Image sheet = dcp::sprite::merge(*cd, layers);
        std::filesystem::create_directories(std::filesystem::u8path(render_dir));
        std::stringstream ss(render);
        std::string item;
        while (std::getline(ss, item, ',')) {
            double ticks = 0;
            if (size_t c = item.find(':'); c != std::string::npos) ticks = std::atof(item.c_str() + c + 1), item.resize(c);
            int m = -1;
            for (size_t i = 0; i < cd->mbs.motions.size(); ++i)
                if (cd->mbs.motions[i].name == item) { m = int(i); break; }
            if (m < 0) { std::printf("render: no animation %s\n", item.c_str()); continue; }
            dcp::viewer::MbsPlayer pl(cd->mbs);
            pl.set_motion(m);
            pl.advance(ticks);
            std::vector<dcp::viewer::DrawPart> parts;
            pl.emit({}, {255, 255, 255, 255}, parts);
            const auto pose = dcp::sprite::make_pose(*cd, m, ticks, parts);
            Image comp;
            const std::string base = render_dir + "/" + item + (ticks > 0 ? "_" + std::to_string(int(ticks)) : "");
            if (!dcp::sprite::export_pose(base + ".psd", *cd, sheet, pose, &err, &comp)) { std::printf("render %s: %s\n", item.c_str(), err.c_str()); continue; }
            dcp::formats::png_write(base + ".png", comp, &err);
            std::printf("rendered %s (%dx%d)\n", base.c_str(), comp.w, comp.h);
        }
        return 0;
    }
    if (!dcp::sprite::install(app.root, *cd, dcp::sprite::merge(*cd, layers), &err)) {
        std::fprintf(stderr, "install failed: %s\n", err.c_str());
        return 1;
    }
    std::printf("installed %s colour %d to %s in %.0f ms\n", cd->name.c_str(), colour, dcp::sprite::class_dir(app.root, *cd).c_str(),
                (now_s() - t0) * 1e3);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    App app;
    std::string shot, auto_load, render, render_dir = ".", shot_popup;
    bool shot_hover = false;
    std::vector<std::string> loads;
    int frames = 30, test = 0, do_install = 0, cls = -1, colour = -1, tut_step = -1, click_test = 0;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (a == "--root") app.root = next();
        else if (a == "--dump") app.dump = next();
        else if (a == "--class") cls = std::clamp(std::atoi(next().c_str()), 0, 5);
        else if (a == "--colour") colour = std::clamp(std::atoi(next().c_str()), 0, 4);
        else if (a == "--screenshot") shot = next();
        else if (a == "--frames") frames = std::max(1, std::atoi(next().c_str()));
        else if (a == "--tutorial") tut_step = std::atoi(next().c_str());
        else if (a == "--test") test = 1;
        else if (a == "--load") auto_load = next(), loads.push_back(auto_load);
        else if (a == "--install") do_install = 1;
        else if (a == "--tutorial-click-test") click_test = 1;
        else if (a == "--render") render = next(), do_install = 1;
        else if (a == "--render-dir") render_dir = next();
        else if (a == "--shot-hover") shot_hover = true;               // screenshots: point at the character
        else if (a == "--shot-popup") shot_popup = next();             // screenshots: extract | savefull | recolour | frame0
        else if (a == "--help" || a == "-h") {
            std::printf("OpenCrown Custom Sprite: paint your own body art per class (art goes to %s/CustomSprite/<Class>/).\n"
                        "Options: --root DIR, --dump DIR (default: launcher.ini), --class 0..5, --colour 0..4,\n"
                        "  --test, --install [--load LAYER]..., --render OUT [--render-dir DIR], --tutorial-click-test,\n"
                        "  --screenshot PNG [--frames N] [--tutorial STEP]\n",
                        user_dir().c_str());
            return 0;
        }
    }
    const std::string user = user_dir();
    if (app.root.empty()) app.root = user;  // CustomSprite/ lives in the user dir (the AppImage is read-only)
    if (app.dump.empty()) app.dump = read_dump_dir(user);
    std::replace(app.root.begin(), app.root.end(), '\\', '/');
    std::replace(app.dump.begin(), app.dump.end(), '\\', '/');
    app.ini_path = user + "/custom_sprite.ini";
    app.ini = load_app_ini(app.ini_path);
    app.auto_load = auto_load;

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        error_box("OpenCrown Custom Sprite", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
    if (!(scale > 0)) scale = 1;
    app.scale = scale;
    int ww = int(1400 * scale), wh = int(860 * scale);
    SDL_Rect ub;
    if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &ub) && ub.w > 0)
        ww = std::min(ww, ub.w), wh = std::min(wh, ub.h - int(40 * scale));
    const bool hidden = test || do_install || click_test || !shot.empty();
    SDL_Window* win = SDL_CreateWindow("OpenCrown Custom Sprite", ww, wh,
                                       SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (hidden ? SDL_WINDOW_HIDDEN : 0));
    if (!win) {
        error_box("OpenCrown Custom Sprite", SDL_GetError());
        return 1;
    }
    app.win = win;
    SDL_GLContext gl = SDL_GL_CreateContext(win);
    if (!gl) {
        error_box("OpenCrown Custom Sprite (OpenGL 3.3 needed)", SDL_GetError());
        return 1;
    }
    SDL_GL_MakeCurrent(win, gl);
    SDL_GL_SetSwapInterval(1);
    if (const char* miss = dcp::gl::load([](const char* n) { return (void*)SDL_GL_GetProcAddress(n); })) {
        error_box("OpenCrown Custom Sprite: missing OpenGL function", miss);
        return 1;
    }
    SDL_SetWindowMinimumSize(win, int(1000 * scale), int(640 * scale));

    if (test || do_install) {
        if (app.dump.empty()) { std::fprintf(stderr, "no dump folder\n"); return 1; }
        int r = 1;
        try {
            r = do_install ? run_install(app, cls < 0 ? 0 : cls, colour < 0 ? 0 : colour, loads, render, render_dir)
                           : run_test(app, cls < 0 ? 0 : cls, colour < 0 ? 0 : colour);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "error: %s\n", e.what());
        }
        SDL_GL_DestroyContext(gl);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return r;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    apply_theme(scale);
    // A system sans, same list as the launcher (Noto / Ubuntu / Liberation / DejaVu); else ImGui's built-in font.
    const char* kFont = first_font({"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
                                    "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                                    "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
                                    "/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf",
                                    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                                    "/usr/share/fonts/liberation-sans/LiberationSans-Regular.ttf",
                                    "/usr/share/fonts/TTF/LiberationSans-Regular.ttf",
                                    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                    "/usr/share/fonts/TTF/DejaVuSans.ttf",
                                    "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"});
    if (!kFont || !io.Fonts->AddFontFromFileTTF(kFont, 17.0f * scale)) {
        ImFontConfig fc;
        fc.SizePixels = 13.0f * scale;
        io.Fonts->AddFontDefault(&fc);
    }
    ImGui_ImplSDL3_InitForOpenGL(win, gl);
    ImGui_ImplOpenGL3_Init("#version 330");

    app.pv.init();
    {
        const uint8_t a = 70, b = 95;
        uint8_t px[16] = {a, a, a, 255, b, b, b, 255, b, b, b, 255, a, a, a, 255};
        app.checker = make_texture(2, 2, px, true);
        glBindTexture(GL_TEXTURE_2D, app.checker);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    if (app.dump.empty()) app.set_status("No game dump folder found. Pick it in the OpenCrown launcher first, then restart.", kBad);
    else app.open_class(cls >= 0 ? cls : app.ini.cls, colour >= 0 ? colour : app.ini.colour);
    if (!app.ini.tutorial_done && shot.empty()) app.tut = 0;
    if (tut_step >= 0) app.tut = std::min(tut_step, kTutSteps - 1);
    if (click_test) app.tut = 0, app.ini.tutorial_done = true;  // never writes the ini
    if (!hidden) SDL_ShowWindow(win);

    bool quit = false;
    int frame_no = 0, ready_frames = 0;
    while (!quit) {
        SDL_Event e;
        reap_openers();
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT) quit = true;
            else if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(win)) quit = true;
            else if (e.type == SDL_EVENT_DROP_FILE && e.drop.data && app.cd && !app.job.busy) app.load(e.drop.data);
        }
        if (SDL_GetWindowFlags(win) & SDL_WINDOW_MINIMIZED) {
            SDL_Delay(30);
            continue;
        }
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        if (!shot.empty() && app.cd && !app.job.busy && app.queued.empty()) {
            static bool popped = false;
            if (!popped && ready_frames >= 2) {
                popped = true;
                if (shot_popup == "extract") app.extract_popup = true, app.extract_kind = 2;
                else if (shot_popup == "savefull") app.save_full_popup = true;
                else if (shot_popup == "recolour") app.rc_open = true, app.rc.hue = 120, app.rc.target = 0, app.rc_dirty = true;
                else if (shot_popup == "frame0") app.seek_key(0);  // the frame a pose export at tick 0 was made from
            }
            if (shot_hover && ready_frames >= 3 && app.hover_probe.x >= 0) ImGui::GetIO().AddMousePosEvent(app.hover_probe.x, app.hover_probe.y);
        }
        if (click_test && app.cd && !app.job.busy && ++ready_frames > 10) {
            // button (0 Back, 1 Next, 2 Skip), expected step after the click (-1 = closed); a -2 button restarts at step 3
            static std::vector<std::array<int, 2>> plan;
            if (plan.empty()) {  // Next, Next, Back, then Next to the end, Done; restart at step 4, Skip
                plan = {{1, 1}, {1, 2}, {0, 1}};
                for (int st = 2; st < kTutSteps; ++st) plan.push_back({1, st});
                plan.push_back({1, -1});
                plan.push_back({-2, 3});
                plan.push_back({2, -1});
            }
            static int k = 0, phase = 0, fails = 0;
            const int n = int(plan.size());
            ImGuiIO& io = ImGui::GetIO();
            if (k >= n) {
                std::printf("tutorial click test: %d of %d clicks ok\n", n - fails, n);
                quit = true;
            } else if (plan[k][0] == -2) {
                app.tut = 3, ++k, phase = -3;  // let the callout lay out before aiming at it
            } else {
                const ImVec2 p = app.tut_btn[plan[k][0]];
                if (phase == 0) io.AddMousePosEvent(p.x, p.y);
                else if (phase == 1) io.AddMouseButtonEvent(0, true);
                else if (phase == 2) io.AddMouseButtonEvent(0, false);
                else if (phase == 5) {
                    const bool ok = app.tut == plan[k][1];
                    if (!ok) ++fails;
                    std::printf("%s click %s -> step %d (want %d)\n", ok ? "PASS" : "FAIL",
                                plan[k][0] == 0 ? "Back" : plan[k][0] == 1 ? "Next" : "Skip", app.tut, plan[k][1]);
                    if (!ok) app.tut = plan[k][1] < 0 ? -1 : plan[k][1];
                    ++k, phase = -1;
                }
                ++phase;
            }
        }
        ImGui::NewFrame();
        app.frame();
        ImGui::Render();
        int fw, fh;
        SDL_GetWindowSizeInPixels(win, &fw, &fh);
        glViewport(0, 0, fw, fh);
        glClearColor(0.07f, 0.06f, 0.06f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        ++frame_no;
        if (!shot.empty()) {
            if (app.cd && !app.job.busy && app.queued.empty() && !app.restoring) ++ready_frames;
            if (ready_frames >= frames || frame_no > 3000) {
                Image img;
                img.w = fw, img.h = fh;
                img.rgba.resize(size_t(fw) * fh * 4);
                std::vector<uint8_t> px(img.rgba.size());
                glPixelStorei(GL_PACK_ALIGNMENT, 1);
                glReadPixels(0, 0, fw, fh, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
                for (int y = 0; y < fh; ++y) std::memcpy(&img.rgba[size_t(y) * fw * 4], &px[size_t(fh - 1 - y) * fw * 4], size_t(fw) * 4);
                for (size_t i = 3; i < img.rgba.size(); i += 4) img.rgba[i] = 255;
                std::string err;
                bool ok = dcp::formats::png_write(shot, img, &err);
                std::printf("%s %s (%dx%d)\n", ok ? "wrote" : "FAILED", shot.c_str(), fw, fh);
                quit = true;
            }
        }
        SDL_GL_SwapWindow(win);
    }
    if (app.job.busy) app.job.th.join();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DestroyContext(gl);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
