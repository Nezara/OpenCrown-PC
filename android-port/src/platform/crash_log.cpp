#include "platform/crash_log.h"

#include <elf.h>
#include <fcntl.h>
#include <link.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

#include "hle/threads.h"

namespace platform {

namespace {

// Everything the handler uses is async-signal-safe: raw read / write, no malloc, no dladdr (the linker lock may be held
// by the crashed thread). Only the first crash in the process gets here, so the buffers can be static.
constexpr int kSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGFPE, SIGTRAP};
constexpr int kMaxAddrs = 34;  // pc, lr and the call chain

struct Module {
  char name[24];
  uintptr_t base, lo, hi;
};
Module g_mods[2];
int g_mod_count = 0;
int g_fd = -1;
struct sigaction g_old[65];
std::atomic<bool> g_entered{false};

struct Where {
  uintptr_t addr;
  const char* label;
  char name[48];
  uintptr_t off;
};
Where g_where[kMaxAddrs];
int g_where_count = 0;

char g_line[640];
size_t g_line_len = 0;

void put(const char* s) {
  while (*s && g_line_len + 1 < sizeof g_line) g_line[g_line_len++] = *s++;
}
void put_hex(uint64_t v, int min_digits = 1) {
  char b[17];
  int n = 0;
  do {
    b[n++] = "0123456789abcdef"[v & 15];
    v >>= 4;
  } while (v);
  while (n < min_digits && n < 16) b[n++] = '0';
  while (n > 0 && g_line_len + 1 < sizeof g_line) g_line[g_line_len++] = b[--n];
}
void put_dec(uint64_t v) {
  char b[21];
  int n = 0;
  do {
    b[n++] = char('0' + v % 10);
    v /= 10;
  } while (v);
  while (n > 0 && g_line_len + 1 < sizeof g_line) g_line[g_line_len++] = b[--n];
}
void flush_line() {
  if (g_line_len + 1 <= sizeof g_line) g_line[g_line_len++] = '\n';
  if (write(g_fd, g_line, g_line_len) < 0) {}
  g_line_len = 0;
}

const char* signal_name(int sig) {
  switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGABRT: return "SIGABRT";
    case SIGFPE: return "SIGFPE";
    case SIGTRAP: return "SIGTRAP";
    default: return "signal";
  }
}

uint64_t rss_mb() {
  char b[96];
  int fd = open("/proc/self/statm", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return 0;
  ssize_t n = read(fd, b, sizeof b - 1);
  close(fd);
  if (n <= 0) return 0;
  b[n] = 0;
  const char* p = b;
  while (*p && *p != ' ') ++p;  // first field: total size; second: resident pages
  while (*p == ' ') ++p;
  uint64_t pages = 0;
  while (*p >= '0' && *p <= '9') pages = pages * 10 + uint64_t(*p++ - '0');
  return pages * uint64_t(sysconf(_SC_PAGESIZE)) / (1024 * 1024);
}

void add_where(uintptr_t addr, const char* label) {
  if (g_where_count == kMaxAddrs) return;
  Where& w = g_where[g_where_count++];
  w.addr = addr;
  w.label = label;
  w.name[0] = 0;
  w.off = 0;
  for (int i = 0; i < g_mod_count; ++i)
    if (addr >= g_mods[i].lo && addr < g_mods[i].hi) {
      std::strncpy(w.name, g_mods[i].name, sizeof w.name - 1);
      w.off = addr - g_mods[i].base;
    }
}

// One line of /proc/self/maps: names every address it covers (file name + offset in the file). A GPU driver or system
// library shows up by name here, which is half the diagnosis on its own; anonymous memory is JIT code or data.
void maps_line(char* s) {
  uint64_t lo = 0, hi = 0, off = 0;
  char* p = s;
  auto hex = [&p] {
    uint64_t v = 0;
    for (;; ++p) {
      char c = *p;
      if (c >= '0' && c <= '9') v = v << 4 | uint64_t(c - '0');
      else if (c >= 'a' && c <= 'f') v = v << 4 | uint64_t(c - 'a' + 10);
      else return v;
    }
  };
  lo = hex();
  if (*p++ != '-') return;
  hi = hex();
  while (*p == ' ') ++p;
  while (*p && *p != ' ') ++p;  // perms
  while (*p == ' ') ++p;
  off = hex();
  for (int field = 0; field < 2; ++field) {  // device, inode
    while (*p == ' ') ++p;
    while (*p && *p != ' ') ++p;
  }
  while (*p == ' ') ++p;
  const char* base = p;
  for (const char* q = p; *q; ++q)
    if (*q == '/') base = q + 1;
  for (int i = 0; i < g_where_count; ++i) {
    Where& w = g_where[i];
    if (w.name[0] || w.addr < lo || w.addr >= hi) continue;
    std::strncpy(w.name, *base ? base : "anon", sizeof w.name - 1);
    w.off = w.addr - uintptr_t(lo) + uintptr_t(off);
  }
}

void resolve_from_maps() {
  static char buf[8192];
  int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;
  size_t have = 0;
  for (;;) {
    ssize_t n = read(fd, buf + have, sizeof buf - 1 - have);
    if (n <= 0) break;
    have += size_t(n);
    buf[have] = 0;
    char* start = buf;
    for (char* nl; (nl = std::strchr(start, '\n')) != nullptr; start = nl + 1) {
      *nl = 0;
      maps_line(start);
    }
    have = size_t(buf + have - start);
    std::memmove(buf, start, have);
    if (have == sizeof buf - 1) have = 0;  // a line this long is no mapping we want
  }
  close(fd);
}

void put_where(const Where& w) {
  put("[crash] ");
  put(w.label);
  put(" ");
  put(w.name[0] ? w.name : "unmapped");
  put("+0x");
  put_hex(w.off);
  put(" (0x");
  put_hex(w.addr);
  put(")");
  flush_line();
}

// process_vm_readv reports a bad address as an error instead of faulting, so a broken frame chain only ends the walk.
bool read_self(uintptr_t addr, void* out, size_t n) {
  iovec local{out, n}, remote{reinterpret_cast<void*>(addr), n};
  return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == ssize_t(n);
}

void report(int sig, const siginfo_t* info, void* raw) {
  char thread_name[17] = {};
  prctl(PR_GET_NAME, thread_name);
  put("[crash] ");
  put(signal_name(sig));
  put(" (");
  put_dec(uint64_t(sig));
  put(") code ");
  put_dec(uint64_t(info->si_code & 0xffff));
  put(" addr 0x");
  put_hex(uint64_t(reinterpret_cast<uintptr_t>(info->si_addr)));
  put(", host thread \"");
  put(thread_name);
  put("\" tid ");
  put_dec(uint64_t(syscall(SYS_gettid)));
  put(", rss ");
  put_dec(rss_mb());
  put(" MB");
  flush_line();

  hle::CrashGuestInfo guest{};
  if (hle::crash_guest_info(guest)) {
    put("[crash] guest thread \"");
    put(guest.name);
    put("\" pc 0x");
    put_hex(guest.pc, 8);
    put(" lr 0x");
    put_hex(guest.lr, 8);
    put(" sp 0x");
    put_hex(guest.sp, 8);
    put(" (as last synced)");
    flush_line();
  }

#if defined(__aarch64__)
  const auto& mc = static_cast<const ucontext_t*>(raw)->uc_mcontext;
  add_where(uintptr_t(mc.pc), "pc");
  add_where(uintptr_t(mc.regs[30]), "lr");
  static const char* const kFrame = "caller";
  uintptr_t fp = uintptr_t(mc.regs[29]);
  const uintptr_t stack_end = uintptr_t(mc.sp) + 8 * 1024 * 1024;
  for (int depth = 0; depth < kMaxAddrs - 2; ++depth) {
    if (fp < uintptr_t(mc.sp) || fp >= stack_end || (fp & 15) != 0) break;
    uintptr_t frame[2];
    if (!read_self(fp, frame, sizeof frame) || frame[1] == 0) break;
    add_where(frame[1] & 0x0000ffffffffffffull, kFrame);  // without any pointer tag / PAC bits
    if (frame[0] <= fp) break;
    fp = frame[0];
  }
  resolve_from_maps();
  for (int i = 0; i < g_where_count; ++i) put_where(g_where[i]);

  for (int r = 0; r < 31; ++r) {  // separated digits: bug reports replace long unbroken hex runs
    if (r % 4 == 0) put("[crash] ");
    put("x");
    put_dec(uint64_t(r));
    put("=");
    put_hex(mc.regs[r]);
    put(r % 4 == 3 || r == 30 ? "" : " ");
    if (r % 4 == 3 || r == 30) flush_line();
  }
  put("[crash] sp=");
  put_hex(mc.sp);
  flush_line();
#else
  (void)raw;
#endif
}

void on_signal(int sig, siginfo_t* info, void* raw) {
  if (!g_entered.exchange(true)) {
    int saved_errno = errno;
    report(sig, info, raw);
    errno = saved_errno;
  }
  // Hand on: Android's own handler (tombstone), or the default action. Returning runs the faulting instruction again.
  const struct sigaction& old = g_old[sig];
  if (old.sa_flags & SA_SIGINFO) {
    old.sa_sigaction(sig, info, raw);
    return;
  }
  signal(sig, SIG_DFL);
  raise(sig);
}

// libmain.so and libSDL3.so live inside base.apk (extractNativeLibs=false), so the mapped file name alone says nothing
// and the offset in it is not an ELF address; their load ranges are taken here, before anything can go wrong.
int note_module(dl_phdr_info* info, size_t, void* build_id) {
  const char* slash = info->dlpi_name ? std::strrchr(info->dlpi_name, '/') : nullptr;
  const char* name = slash ? slash + 1 : "";
  const bool is_main = !std::strcmp(name, "libmain.so");
  if (!is_main && std::strcmp(name, "libSDL3.so")) return 0;
  if (g_mod_count == 2) return 0;
  Module& m = g_mods[g_mod_count++];
  std::snprintf(m.name, sizeof m.name, "%s", name);
  m.base = info->dlpi_addr;
  m.lo = UINTPTR_MAX;
  m.hi = 0;
  for (int i = 0; i < info->dlpi_phnum; ++i) {
    const ElfW(Phdr)& ph = info->dlpi_phdr[i];
    if (ph.p_type == PT_LOAD) {
      const uintptr_t a = info->dlpi_addr + ph.p_vaddr;
      if (a < m.lo) m.lo = a;
      if (a + ph.p_memsz > m.hi) m.hi = a + ph.p_memsz;
    } else if (ph.p_type == PT_NOTE && is_main) {
      const char* p = reinterpret_cast<const char*>(info->dlpi_addr + ph.p_vaddr);
      const char* end = p + ph.p_memsz;
      while (p + sizeof(ElfW(Nhdr)) <= end) {
        const auto* n = reinterpret_cast<const ElfW(Nhdr)*>(p);
        const char* desc = p + sizeof *n + ((n->n_namesz + 3) & ~3u);
        if (n->n_type == NT_GNU_BUILD_ID) {
          char* out = static_cast<char*>(build_id);  // 8 bytes: enough to tell builds apart, short of the <hex> redaction
          for (unsigned b = 0; b < 8 && b < n->n_descsz; ++b)
            std::snprintf(out + 2 * b, 3, "%02x", static_cast<unsigned char>(desc[b]));
          break;
        }
        p = desc + ((n->n_descsz + 3) & ~3u);
      }
    }
  }
  return 0;
}

bool has_crash(const std::string& file) {
  std::ifstream f(file, std::ios::binary | std::ios::ate);
  if (!f) return false;
  const std::streamoff size = f.tellg(), tail = 64 * 1024;
  f.seekg(size > tail ? size - tail : 0);
  std::string s(static_cast<size_t>(size > tail ? tail : size), '\0');
  f.read(s.data(), std::streamsize(s.size()));
  return s.find("[crash] ") != std::string::npos || s.find("[run] stopped in ") != std::string::npos;
}

}  // namespace

void log_rotate(const std::string& log_file) {
  const size_t slash = log_file.rfind('/');
  const std::string dir = slash == std::string::npos ? "" : log_file.substr(0, slash + 1);
  if (has_crash(log_file)) {
    std::rename(log_file.c_str(), (dir + "log_crash.txt").c_str());  // a newer crash replaces an older one
    std::remove((dir + "log_prev.txt").c_str());
  } else {
    std::rename(log_file.c_str(), (dir + "log_prev.txt").c_str());
  }
}

void crash_log_install() {
  g_fd = fileno(stderr);
  char build_id[17] = "unknown";
  dl_iterate_phdr(note_module, build_id);
  struct sigaction sa {};
  sa.sa_sigaction = on_signal;
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&sa.sa_mask);
  for (int sig : kSignals) sigaction(sig, &sa, &g_old[sig]);
  std::fprintf(stderr, "[crashlog] on, libmain build %s\n", build_id);
}

void crash_test_from_env() {
  const char* e = std::getenv("DCP_CRASH_TEST");
  if (!e || !*e) return;
  const int seconds = std::atoi(e);
  std::fprintf(stderr, "[crashlog] test: null write in %d s\n", seconds);
  std::thread([seconds] {
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    *reinterpret_cast<volatile int*>(uintptr_t(8)) = 1;
  }).detach();
}

}  // namespace platform
