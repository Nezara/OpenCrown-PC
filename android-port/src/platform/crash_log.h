// Android: what is left behind when the game dies, for bug reports.
//   log_rotate()       moves the last run's log out of the way before the new run truncates it: log_crash.txt when that
//                      run crashed (kept across later launches until a report carried it), log_prev.txt otherwise.
//   crash_log_install() logs host crashes to the game log: signal, thread, memory, host registers, module+offset of the
//                      pc and the call chain, the guest thread. It then hands the signal on, so Android still gets its
//                      tombstone. Install before the first JIT: Dynarmic's fastmem handler has to sit on top of this one
//                      (it sees every fault first and forwards only the ones that are not its own).
// Symbolise an offset with the unstripped library of that build, build-android/native/libmain.so; the "[crashlog]" line
// at the top of the log has its build id:
//   llvm-addr2line -Cfie build-android/native/libmain.so 0x<offset>
#pragma once
#include <string>

namespace platform {

void log_rotate(const std::string& log_file);
void crash_log_install();  // after stderr points at the log file
void crash_test_from_env();  // DCP_CRASH_TEST=<seconds>: a real null write on a new thread after that long (test only)

}  // namespace platform
