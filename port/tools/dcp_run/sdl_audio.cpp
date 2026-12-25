// dcp_run's SDL3 audio sink: mixes every open AudioOut port down to float stereo 48 kHz into one SDL audio stream.
// submit() blocks while more than the queue target is queued, which is what paces CRI's mixer thread; below the target
// it lets the game catch up only slowly, and a dry device is refilled with silence (see submit).
#include "sdl_audio.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include "hle/audio.h"

namespace {

constexpr int kQueueBatches = 4;  // ~21 ms at 256 frames: latency vs. underrun margin
// The device pulls whole buffers of its own size from the stream. With a target of only 4 batches (1024 frames) a pull
// can find less than one buffer queued when the device buffer is large (Bluetooth / USB headsets; PulseAudio's 768
// frames underran ~10x/s in the Linux build), and SDL pads the rest with silence (crackle). So the target is at least
// kDeviceBuffers device buffers.
constexpr int kDeviceBuffers = 3;
constexpr int kMaxTarget = 9600;  // 200 ms: the most the target grows to for a device that reads in bursts

// The device's buffer in frames of our 48 kHz stream, 0 = unknown. It changes with the output device (SDL moves the
// stream along when another default device is chosen).
int device_frames(SDL_AudioStream* s) {
    SDL_AudioSpec d{};
    int n = 0;
    if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(s), &d, &n) || d.freq <= 0) return 0;
    return int((int64_t(n) * 48000 + d.freq - 1) / d.freq);
}

// Not from the mixer thread: a write to the log can take 10 ms, which is itself enough for a break.
void log_async(const char* line) {
    std::thread([text = std::string(line)] { std::fputs(text.c_str(), stderr); }).detach();
}

class SdlSink final : public dcp::hle::AudioSink {
public:
    SdlSink(SDL_AudioStream* s, int target_frames, int dev_frames)
        : s_(s), target_(target_frames * 8), low_(dev_frames * 8) {}
    void open(int port, int channels, int) override { ch_[port] = channels; }
    void close(int port) override { ch_[port] = 0; }
    void submit(int count, const int* ports, const float* const* data, int frames) override {
        if (!prio_) prio_ = true, SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);  // the game's mixer thread
        mix_.assign(size_t(frames) * 2, 0.0f);
        for (int i = 0; i < count; ++i) {
            if (!data[i]) continue;
            int ch = ch_[ports[i]];
            for (int f = 0; f < frames; ++f) {
                const float* x = data[i] + size_t(f) * ch;
                float l = x[0], r = ch >= 2 ? x[1] : x[0];
                if (ch == 8) {  // FL FR C LFE SL SR BL BR -> stereo
                    l += 0.707f * x[2] + 0.707f * x[4] + 0.5f * x[6];
                    r += 0.707f * x[2] + 0.707f * x[5] + 0.5f * x[7];
                }
                mix_[f * 2] += l;
                mix_[f * 2 + 1] += r;
            }
        }
        bool was_loud = last_[0] != 0.0f || last_[1] != 0.0f;  // a dry device after silence is not a break
        int tail = 0;  // exact silence at the end of the batch
        while (tail < frames && mix_[size_t(frames - tail) * 2 - 1] == 0.0f && mix_[size_t(frames - tail) * 2 - 2] == 0.0f) ++tail;
        silent_ = tail < frames ? tail : silent_ < kHoleFrames ? silent_ + frames : silent_;
        for (float& v : mix_) {
            float m = std::fabs(v);
            if (m > peak_) peak_ = m;
            if (m > 1.0f) ++clipped_, v = v < 0.0f ? -1.0f : 1.0f;
        }
        if (tone_)  // DCP_AUDIO_TONE=1: a 440 Hz sine instead of the game mix, same pacing and SDL path (output check)
            for (int f = 0; f < frames; ++f, ++tone_pos_)
                mix_[f * 2] = mix_[f * 2 + 1] = 0.25f * std::sin(6.2831853f * 440.0f * float(tone_pos_ % 48000) / 48000.0f);
        const int batch = int(mix_.size() * sizeof(float));
        uint64_t t0 = SDL_GetTicksNS();
        // The game's ring holds little more than one of its 60 Hz ticks, so batches taken in a burst (catching up
        // after this thread was held up) come back zero-filled. Below the queue target it catches up at 1/8 over
        // real time at most.
        if (next_ > t0) SDL_DelayPrecise(next_ - t0);
        int queued = SDL_GetAudioStreamQueued(s_);
        while (queued > target_) {
            left_ = queued, left_at_ = SDL_GetTicksNS();
            SDL_Delay(1), queued = SDL_GetAudioStreamQueued(s_);
        }
        // The game's ring runs out when one of its frames comes late: the rest of the batch is silence, and the sound goes
        // on in the next batch exactly where it stopped. With enough queued for the device until then, the silence is
        // left out and nothing is heard of it. (Silence that lasts is the game's own.)
        int bytes = batch;
        if (tail >= kHoleStep && silent_ <= kHoleFrames && !tone_ && queued + batch - tail * 8 >= low_ + batch) {
            bytes -= tail * 8;
            ++holes_;
        }
        for (int f = 0; f < bytes / 8; ++f) {
            float l = mix_[f * 2], r = mix_[f * 2 + 1];
            // Exact zeros from a loud sample until the sound resumes shortly after: a hole that is heard, a click.
            if (l != 0.0f || r != 0.0f) gaps_ += zeros_ > 0 && zeros_ <= kGapFrames, zeros_ = 0;
            else if (zeros_ > 0) ++zeros_;
            else if (std::fabs(last_[0]) > kEdge || std::fabs(last_[1]) > kEdge) zeros_ = 1;
            last_[0] = l, last_[1] = r;
        }
        if (queued == 0 || queued + bytes < low_) {
            // The device has run dry (or is about to): the break is there already. Silence up to the target restores
            // the margin at once; the sound then comes back in over a short ramp.
            fit_target();
            int pad = target_ - queued - bytes;
            pad_.assign(pad > 0 ? size_t(pad) / sizeof(float) : 0, 0.0f);
            if (!pad_.empty()) SDL_PutAudioStreamData(s_, pad_.data(), int(pad_.size() * sizeof(float)));
            int ramp = frames < 128 ? frames : 128;
            for (int f = 0; f < ramp; ++f) mix_[f * 2] *= float(f) / ramp, mix_[f * 2 + 1] *= float(f) / ramp;
            dry_ += was_loud;
        }
        if (bytes) SDL_PutAudioStreamData(s_, mix_.data(), bytes);
        uint64_t put = SDL_GetTicksNS();
        if (last_put_ && put - last_put_ > late_) late_ = put - last_put_;
        last_put_ = put, left_ = SDL_GetAudioStreamQueued(s_), left_at_ = put;
        next_ = last_put_ + uint64_t(frames) * 1000000000ull / 48000 * 7 / 8;
        stat(queued, bytes, last_put_ - t0);
    }

private:
    // Dry: does the target still fit the device? A target below the device's buffers would pad silence at every pull.
    void fit_target() {
        const int dev = device_frames(s_) * 8, was = target_;
        if (dev > 0) low_ = dev;
        if (dev * kDeviceBuffers > target_) target_ = dev * kDeviceBuffers;
        // Emptied faster than real time and one buffer explain: it reads in bigger pieces than it says.
        else if (target_ < kMaxTarget * 8 && int64_t((SDL_GetTicksNS() - left_at_) * 48000 / 1000000000ull) * 8 + low_ < left_)
            target_ = target_ * 2 < kMaxTarget * 8 ? target_ * 2 : kMaxTarget * 8;
        if (target_ == was) return;
        char line[96];
        std::snprintf(line, sizeof line, "audio: device buffer %d frames, queue target now %d frames\n", dev / 8, target_ / 8);
        log_async(line);
    }

    // Once a second: batches put, queue depth before each put (min / max, bytes), times the device ran dry mid-sound,
    // time spent waiting, the longest time from one put to the next, zero-fills by the game mid-sound (heard / left
    // out), samples over full scale (hard-clipped here) and the peak. DCP_AUDIO_LOG=1 prints every second; without it
    // only seconds with a break are printed (past start-up; 30 lines, then one a minute), so a bug report's log says
    // which it was.
    void stat(int queued, int bytes, uint64_t wait_ns) {
        uint64_t now = SDL_GetTicksNS();
        if (!start_) start_ = now;
        if (!n_) t0_ = now, qmin_ = queued, qmax_ = queued;
        ++n_, wait_ += wait_ns, put_ += bytes / 8;
        qmin_ = queued < qmin_ ? queued : qmin_, qmax_ = queued > qmax_ ? queued : qmax_;
        if (now - t0_ < 1000000000ull) return;
        bool settled = now - start_ > 3000000000ull;
        bool bad = settled && (dry_ > 0 || gaps_ > 0);
        if (bad) ++bad_secs_;
        if (log_ || (bad && (bad_secs_ <= 30 || now - last_bad_log_ >= 60000000000ull))) {
            char line[256];
            std::snprintf(line, sizeof line,
                          "audio: %d batches (%d frames) in %.3f s, queued %d..%d B, dry %d, wait %.1f ms, longest put "
                          "interval %.1f ms, game zero-fills %d (%d left out), clipped %d, peak %.2f%s\n",
                          n_, put_, (now - t0_) / 1e9, qmin_, qmax_, dry_, wait_ / 1e6, late_ / 1e6, gaps_, holes_,
                          clipped_, peak_, bad ? " (break)" : "");
            log_async(line);
            if (bad) last_bad_log_ = now;
        }
        n_ = put_ = dry_ = gaps_ = holes_ = clipped_ = 0, wait_ = late_ = 0, peak_ = 0.0f;
    }

    static constexpr float kEdge = 0.02f;
    static constexpr int kGapFrames = 4096;
    static constexpr int kHoleStep = 32;      // the game's ring runs out on a multiple of this
    static constexpr int kHoleFrames = 1024;  // longer silence is not a hole
    SDL_AudioStream* s_;
    int target_, low_;  // bytes (f32 stereo): queue target, one device buffer
    int left_ = 0;      // bytes queued when last looked, at left_at_
    bool log_ = std::getenv("DCP_AUDIO_LOG") != nullptr;
    bool tone_ = std::getenv("DCP_AUDIO_TONE") != nullptr;
    bool prio_ = false;
    uint64_t tone_pos_ = 0;
    int silent_ = kHoleFrames + 1;  // frames of exact silence up to the end of the last batch
    int n_ = 0, put_ = 0, dry_ = 0, qmin_ = 0, qmax_ = 0, gaps_ = 0, holes_ = 0, zeros_ = 0, clipped_ = 0, bad_secs_ = 0;
    float peak_ = 0.0f, last_[2] = {};
    uint64_t t0_ = 0, wait_ = 0, late_ = 0, start_ = 0, last_bad_log_ = 0, last_put_ = 0, next_ = 0, left_at_ = 0;
    int ch_[8] = {};
    std::vector<float> mix_, pad_;
};

// Windows lists audio sessions in the volume mixer by display name, falling back to the exe name ("dcp_run"), so the
// game was hard to find there. SDL's WASAPI stream uses the process's default session on the default endpoint: name
// that one. Best effort; the session keeps working without it.
void name_audio_session() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool uninit = SUCCEEDED(hr);  // RPC_E_CHANGED_MODE: COM already up on this thread in another mode, still usable
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioSessionManager* mgr = nullptr;
    IAudioSessionControl* ctl = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&en))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&mgr))) &&
        SUCCEEDED(mgr->GetAudioSessionControl(nullptr, 0, &ctl)))
        ok = SUCCEEDED(ctl->SetDisplayName(L"Dragon's Crown Pro", nullptr));
    if (ctl) ctl->Release();
    if (mgr) mgr->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    if (uninit) CoUninitialize();
    std::fprintf(stderr, "audio: volume mixer name %s\n", ok ? "set" : "not set");
}

}  // namespace

bool install_sdl_audio() {
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        std::fprintf(stderr, "audio: SDL_InitSubSystem: %s (falling back to silent paced output)\n", SDL_GetError());
        return false;
    }
    SDL_AudioSpec spec{SDL_AUDIO_F32, 2, 48000};
    // DCP_AUDIO_DEVICE=<name substring>: open that playback device instead of the default (tests per device).
    SDL_AudioDeviceID id = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (const char* want = std::getenv("DCP_AUDIO_DEVICE"); want && *want) {
        int n = 0;
        SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n);
        for (int i = 0; ids && i < n; ++i)
            if (const char* name = SDL_GetAudioDeviceName(ids[i]); name && std::strstr(name, want)) { id = ids[i]; break; }
        SDL_free(ids);
        if (id == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) std::fprintf(stderr, "audio: no device matches '%s', using the default\n", want);
    }
    SDL_AudioStream* s = SDL_OpenAudioDeviceStream(id, &spec, nullptr, nullptr);
    if (!s) {
        std::fprintf(stderr, "audio: open: %s (falling back to silent paced output)\n", SDL_GetError());
        return false;
    }
    SDL_ResumeAudioStreamDevice(s);
    name_audio_session();
    SDL_AudioSpec dev{};
    int dev_frames = 0;
    if (SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(s), &dev, &dev_frames))
        std::fprintf(stderr, "audio: device %s, %d Hz, %d ch, format 0x%x, %d sample frames per buffer\n",
                     SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(s)), dev.freq, dev.channels, unsigned(dev.format),
                     dev_frames);
    dev_frames = device_frames(s);
    int target = kQueueBatches * 256;
    if (dev_frames * kDeviceBuffers > target) target = dev_frames * kDeviceBuffers;
    if (const char* e = std::getenv("DCP_AUDIO_QUEUE"); e && std::atoi(e) > 0) target = std::atoi(e);  // frames, for tests
    dcp::hle::set_audio_sink(std::make_unique<SdlSink>(s, target, dev_frames));
    std::fprintf(stderr, "audio: SDL3 %s, f32 stereo 48 kHz, queue target %d frames\n", SDL_GetCurrentAudioDriver(), target);
    return true;
}
