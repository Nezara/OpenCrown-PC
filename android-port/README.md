# OpenCrown Mobile (Android)

OpenCrown Mobile runs the **PS Vita** version of Dragon's Crown (US PCSE00019 or the Asian PCSH00050, base game plus
the 1.09 update) on Android. The game's own ARM code from the player's dump runs under a JIT (Dynarmic, ARM32 on
ARM64); every system module the game imports is our own implementation (HLE), and the GXM graphics are translated to
Vulkan. No game files are included; players supply their own decrypted dump. It plays online with OpenCrown on
Windows and Linux, and saves move between them without conversion.

`android-port/` is a separate tree: it shares no files with `port/` or `linux-port/`.

## Build on Windows (development host)

The same code builds as a desktop program (`mobile_run`, Dynarmic's x64 backend) for development and tests.
Toolchain: MinGW-w64 g++ (C++20, e.g. WinLibs), CMake and Ninja.

Dependencies are fetched by CMake (FetchContent, pinned by SHA-256 or release tag): Dynarmic (Vita3K fork), the Boost
1.86.0 headers (for Dynarmic; `cmake/BoostConfig.cmake` supplies `Boost::boost`), FreeType, Vulkan-Headers,
SPIRV-Headers, Mbed TLS and miniupnpc; SDL 3.4.18 comes from its MinGW development package. If your CMake can't
download over HTTPS, unpack the sources once and point CMake at them:

```
cmake -S android-port -B android-port/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DFETCHCONTENT_SOURCE_DIR_BOOST=<tools>/boost-1.86.0 \
  -DFETCHCONTENT_SOURCE_DIR_DYNARMIC=<tools>/dynarmic-1fcd216467c889644921db949c218cf46f59ff3b \
  -DFETCHCONTENT_SOURCE_DIR_FREETYPE=<tools>/freetype-VER-2-13-3 \
  -DFETCHCONTENT_SOURCE_DIR_VULKAN_HEADERS=<tools>/vulkan-headers-1.3.296 \
  -DFETCHCONTENT_SOURCE_DIR_SPIRV_HEADERS=<tools>/spirv-headers-1.3.296.0 \
  -DFETCHCONTENT_SOURCE_DIR_MBEDTLS=<tools>/mbedtls-3.6.2 \
  -DFETCHCONTENT_SOURCE_DIR_MINIUPNPC=<tools>/miniupnp-miniupnpc_2_2_8 \
  -DDCP_SDL3_DIR=<tools>/SDL3-3.4.18/x86_64-w64-mingw32
cmake --build android-port/build
```

Optional shader check: configure a second build folder with the same flags plus `-DDCP_SPIRV_TOOLS=ON
-DFETCHCONTENT_SOURCE_DIR_SPIRV_TOOLS=<tools>/spirv-tools-1.3.296.0` and build `spirv_test` (SPIRV-Tools validator;
never linked into the game).

## Build the APK

Needs the Android SDK command-line tools with NDK 27.3.13750724, platform 35 and build-tools 35.0.0, JDK 21, and the
SDL 3.4.18 source. No Gradle:

```
DCP_TOOLS=<tools> android-port/android/build_apk.sh [install]      # Git Bash; install = adb install -r afterwards
```

`DCP_TOOLS` is the folder holding `android-sdk/`, `SDL3-3.4.18/`, `jdk-21.0.12.1+1/` and the unpacked dependency
sources listed above (their licence files go into the APK; a path without spaces:
cmd.exe tools such as d8.bat break on them); `ANDROID_SDK`, `ANDROID_NDK`, `DCP_SDL3_SOURCE` and `JAVA_HOME`
override single paths. The script builds `libmain.so` + `libSDL3.so` with the NDK (arm64-v8a, API 28), compiles SDL's
Java glue and `android/java` with javac, dexes with d8, links `android/AndroidManifest.xml` with aapt2, packs the APK
(`android/pack_apk.py`; `packaging/THIRD-PARTY-NOTICES.txt` plus every licence text go in as one asset), zipaligns and signs
it. Signing needs your own key: `DCP_KEYSTORE`, `DCP_KEYSTORE_PASS_FILE` and `DCP_KEY_ALIAS` (the script never
creates one).

On the device the app keeps everything in `Internal storage/OpenCrown/`: the dump in `dump/Game/` and `dump/Update/`,
saves, settings and `log.txt`. The run before stays next to it as `log_prev.txt`, or `log_crash.txt` when that run
crashed (`[crash]` lines with module + offset of the call chain; resolve them with `llvm-addr2line -Cfie
build-android/native/libmain.so 0x<offset>` on the unstripped library of the same build). The log is mirrored to
logcat (`adb logcat -s OpenCrownLog`).

## Run on Windows

```
mobile_run <Update>/eboot.bin [--app0 <dir>]... [--root <dir>] [--window] [--lobby ws(s)://<url>] [--online-name <name>]
```

- `--app0`: the game folders, searched in order (default: the eboot's folder, plus a sibling `Game/` when that folder
  is `Update/`).
- `--root`: one folder for `saves/`, `input.ini`, `identity.ini` (online account) and `cache/`.
- `--window`: show the game (otherwise it runs headless); `--touch-controls` draws the on-screen controls.
- `--lobby` (or `$DCP_LOBBY_URL`): play online through that lobby; `--lobby-dialect saulob` speaks the shared
  server's protocol. Without a lobby the game stays offline.
- `--input <script>`: a frame-timed pad script (`<flip> <BUTTON|BUTTON|...|0>` per line, names in `src/hle/ctrl.h`).
- `--trace` / `--trace-only a,b`: log import calls; `--keep-going`: return 0 from unimplemented imports instead of
  stopping.

The full option list is at the top of `tools/mobile_run/main.cpp`. On Android the same program is `libmain.so`
behind SDL's activity; the launcher (`android/java/.../LauncherActivity.java`) passes the same arguments.

Two players on one PC: start `dcp_lobby --port 18080`, then two `mobile_run` with different `--root` folders and
`--lobby ws://127.0.0.1:18080/`.

## Tests

`test_net`, `test_lobby` (against an in-process mock lobby, or `$DCP_LOBBY_TEST_URL`), `test_dn`,
`test_saulob_dialect`, `test_lobby_server`, `test_touch_layout` and `test_touch_controls` build with the desktop tree
and need no game files. Developer checks that read your own dump: `usse_test` (shader translation over every GXP),
`texture_test`, `customize_check`, `at9_test` (ATRAC9 decoder).

## Layout

| folder | what's inside |
|---|---|
| `src/guest` | loads the decrypted SELF, guest memory, imports, the Dynarmic CPU core, threads and the HLE dispatch |
| `src/hle` | our implementations of the Vita system modules (kernel, GXM, display, audio, input, touch, saves, IME, network / Matching2 / Rudp, ...) and the game patches (story skip, separate cameras, Customize, Transmogrify, camp cooking) |
| `src/gpu` | the GXM -> Vulkan renderer and the USSE -> SPIR-V shader translator (`gpu/usse`), FSR 1 shaders |
| `src/codec` | our ATRAC9 decoder |
| `src/net` | lobby client, peer-to-peer transport, STUN / UPnP, friends, bug reports (as in `port/`) |
| `src/customize`, `src/patch` | Customize looks for the Vita sprite banks; the Patcher (orchestral soundtrack from a PS4/PS5 dump) |
| `src/platform` | SDL app, touch controls and layout, crash log, the JNI side of the launcher |
| `android/` | the Java launcher and activity, manifest, icons, `build_apk.sh` |
| `tools/` | `mobile_run`, `dcp_lobby` (local mock lobby), shader / texture / audio checks, the NID name generator |
| `data/nids.txt` | NID names from the vitasdk vita-headers database (MIT), used by `tools/nidnames.py` for `src/hle/nids.h` |
| `tests/` | unit tests (no game files) |

Research notes for the Vita 1.09 eboot are in `notes/map/vita_*_109.md`; the shader format is in
`notes/map/usse_gxp.md`.
