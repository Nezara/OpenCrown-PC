// Relay port (relay.h). One mutex per Port; the sender and the deliver callbacks run with it released.
#include "net/relay.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace dcp::net::relay {
namespace {

int64_t now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
void put16(std::vector<uint8_t>* f, uint16_t v) { f->push_back(uint8_t(v)), f->push_back(uint8_t(v >> 8)); }

}  // namespace

void begin_frame(std::vector<uint8_t>* f) {
    f->assign({'D', 'C', 'R', uint8_t(kVersion)});
}
void add_record(std::vector<uint8_t>* f, uint16_t member, const uint8_t* d, size_t n) {
    put16(f, member);
    put16(f, uint16_t(n));
    f->insert(f->end(), d, d + n);
}
bool parse_frame(const uint8_t* f, size_t len, const std::function<void(uint16_t, const uint8_t*, size_t)>& fn) {
    if (len < kFrameHeader || f[0] != 'D' || f[1] != 'C' || f[2] != 'R' || f[3] != kVersion) return false;
    size_t at = kFrameHeader;
    while (at < len) {  // checked as a whole first: a bad frame delivers nothing
        if (len - at < kRecordHeader) return false;
        size_t n = size_t(f[at + 2]) | size_t(f[at + 3]) << 8;
        if (!n || n > kMaxDatagram || len - at - kRecordHeader < n) return false;
        at += kRecordHeader + n;
    }
    for (at = kFrameHeader; at < len;) {
        uint16_t m = uint16_t(f[at] | f[at + 1] << 8);
        size_t n = size_t(f[at + 2]) | size_t(f[at + 3]) << 8;
        fn(m, f + at + kRecordHeader, n);
        at += kRecordHeader + n;
    }
    return true;
}

void Port::set_sender(Sender fn) {
    std::lock_guard<std::mutex> lk(mu_);
    sender_ = std::move(fn);
}
void Port::set_server(const ServerCaps& c) {
    std::lock_guard<std::mutex> lk(mu_);
    caps_ = c;
    caps_.batch_ms = std::clamp(c.batch_ms, 5, 200);
    caps_.max_frame = std::clamp(c.max_frame, int(kFrameHeader + kRecordHeader + kMaxDatagram), 60000);
    caps_.bytes_per_s = std::max(c.bytes_per_s, 16384);
    budget_ = caps_.bytes_per_s, bucket_ms_ = now_ms();
    pending_.clear();
}
void Port::set_paused(bool paused) {
    std::lock_guard<std::mutex> lk(mu_);
    paused_ = paused;
    if (paused) pending_.clear();  // belonged to the old socket's seat
}
void Port::set_peer(uint16_t member, bool capable) {
    std::lock_guard<std::mutex> lk(mu_);
    peers_[member] = capable;
}
void Port::clear_peer(uint16_t member) {
    std::lock_guard<std::mutex> lk(mu_);
    peers_.erase(member);
}
void Port::clear_peers() {
    std::lock_guard<std::mutex> lk(mu_);
    peers_.clear();
    pending_.clear();
}

void Port::receive(const uint8_t* frame, size_t len) {
    std::vector<Deliver> fns;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!caps_.on) return;
        for (auto& [id, fn] : deliver_) fns.push_back(fn);
    }
    size_t n_dg = 0;
    bool ok = parse_frame(frame, len, [&](uint16_t from, const uint8_t* d, size_t n) {
        ++n_dg;
        for (auto& fn : fns) fn(from, d, n);
    });
    if (!ok) return;
    std::lock_guard<std::mutex> lk(mu_);
    ++stats_.frames_in, stats_.datagrams_in += n_dg, stats_.bytes_in += len;
}

bool Port::usable(uint16_t member) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = peers_.find(member);
    return member && caps_.on && !paused_ && sender_ && it != peers_.end() && it->second;
}
const char* Port::why_not(uint16_t member) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = peers_.find(member);
    if (!member) return "the peer's lobby seat is not known";
    if (!caps_.on || !sender_) return "this lobby has no relay";
    if (it == peers_.end() || !it->second) return "the peer's build has no relay";
    if (paused_) return "the lobby link is down";
    return "";
}

// Caller holds mu_. Moves the gathered frame to *out (sent by the caller with the lock released).
void Port::flush_locked(std::vector<uint8_t>* out) {
    if (pending_.size() <= kFrameHeader) return;
    out->swap(pending_);
    pending_.clear();
    last_flush_ms_ = now_ms();
}

bool Port::send(uint16_t member, const uint8_t* d, size_t n) {
    std::vector<uint8_t> first, second;
    Sender fn;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = peers_.find(member);
        if (!member || !caps_.on || paused_ || !sender_ || it == peers_.end() || !it->second || !n || n > kMaxDatagram)
            return false;
        int64_t t = now_ms();
        // 80% of the lobby's budget, so its own bucket never trips; a carrier resends what is dropped here.
        budget_ = std::min<double>(caps_.bytes_per_s, budget_ + double(t - bucket_ms_) * caps_.bytes_per_s * 0.8 / 1000.0);
        bucket_ms_ = t;
        const size_t cost = kRecordHeader + n;
        if (budget_ < double(cost + kFrameHeader)) {
            ++stats_.dropped_out;
            return false;
        }
        budget_ -= double(cost);
        if (pending_.size() + cost > size_t(caps_.max_frame)) flush_locked(&first);
        if (pending_.size() < kFrameHeader) begin_frame(&pending_), budget_ -= double(kFrameHeader);
        add_record(&pending_, member, d, n);
        ++stats_.datagrams_out;
        if (t - last_flush_ms_ >= caps_.batch_ms) flush_locked(&second);  // quiet link: no added delay
        fn = sender_;
    }
    for (auto* f : {&first, &second}) {
        if (f->empty()) continue;
        bool ok = fn(f->data(), f->size());
        std::lock_guard<std::mutex> lk(mu_);
        if (ok) ++stats_.frames_out, stats_.bytes_out += f->size();
        else ++stats_.dropped_out;
    }
    return true;
}

void Port::tick(bool now) {
    std::vector<uint8_t> f;
    Sender fn;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (pending_.size() <= kFrameHeader || (!now && now_ms() - last_flush_ms_ < caps_.batch_ms)) return;
        flush_locked(&f);
        fn = sender_;
    }
    if (f.empty() || !fn) return;
    bool ok = fn(f.data(), f.size());
    std::lock_guard<std::mutex> lk(mu_);
    if (ok) ++stats_.frames_out, stats_.bytes_out += f.size();
    else ++stats_.dropped_out;
}

int Port::add_deliver(Deliver fn) {
    std::lock_guard<std::mutex> lk(mu_);
    deliver_[next_deliver_] = std::move(fn);
    return next_deliver_++;
}
void Port::remove_deliver(int id) {
    std::lock_guard<std::mutex> lk(mu_);
    deliver_.erase(id);
}
Stats Port::stats() {
    std::lock_guard<std::mutex> lk(mu_);
    return stats_;
}
ServerCaps Port::server() {
    std::lock_guard<std::mutex> lk(mu_);
    return caps_;
}

Port& global() {
    static Port p;
    return p;
}
bool forced() {
    static const bool on = [] {
        const char* e = std::getenv("DCP_FORCE_RELAY");
        return e && *e && std::strcmp(e, "0") != 0;
    }();
    return on;
}

}  // namespace dcp::net::relay
