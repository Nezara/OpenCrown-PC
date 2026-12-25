cmake_minimum_required(VERSION 3.22)  # Ubuntu 22.04 stock cmake
project(OpenCrownLinux C CXX)
set(OPENCROWN_VERSION "1.4.1")  # Linux build; versioned separately from the Windows build in ../port
# Updater end-to-end tests build a fake newer release in a separate build dir (packaging/make-appimage.sh, OC_VERSION).
if(OPENCROWN_VERSION_OVERRIDE)
  set(OPENCROWN_VERSION "${OPENCROWN_VERSION_OVERRIDE}")
endif()

# Linux / Steam Deck build. Separate from the Windows tree (../port): own sources, own build, no shared files.
# Targets are added here as each part of src/ is ported (see README.md, Phase 1).
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "linux-port builds on Linux only (WSL2 works); the Windows build is ../port")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra)
# Release files must not carry this PC's paths (mbedTLS and assert() put __FILE__ into the binary): the source tree,
# the build dir and every FETCHCONTENT_SOURCE_DIR_* override are mapped to neutral names.
set(DCP_PREFIX_MAPS "${CMAKE_CURRENT_SOURCE_DIR}=." "${CMAKE_BINARY_DIR}=build")
get_cmake_property(_dcp_cache CACHE_VARIABLES)
foreach(_v IN LISTS _dcp_cache)
  if(_v MATCHES "^FETCHCONTENT_SOURCE_DIR_(.+)$" AND NOT "${${_v}}" STREQUAL "")
    list(APPEND DCP_PREFIX_MAPS "${${_v}}=deps/${CMAKE_MATCH_1}")
  endif()
endforeach()
foreach(_m IN LISTS DCP_PREFIX_MAPS)
  add_compile_options("-ffile-prefix-map=${_m}")
endforeach()
# Everything PIE: dcp_run must not load at 0x400000 itself, that is where the eboot wants to go (loader/elf.cpp).
include(CheckPIESupported)
check_pie_supported()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# File-format readers. Operate only on user-supplied game data; no game data lives in this tree.
add_library(dcp_formats STATIC
  src/formats/utf_table.cpp
  src/formats/crilayla.cpp
  src/formats/cpk.cpp
  src/formats/afs2.cpp
  src/formats/hca_header.cpp
  src/formats/eboot_image.cpp
  src/formats/hca_decoder.cpp
  src/formats/acb.cpp
  src/formats/gnm_detile.cpp
  src/formats/ftx.cpp
  src/formats/dds.cpp
  src/formats/mbs.cpp
  src/formats/mbs_helmet_off.cpp
  src/formats/mbs_shop_rows.cpp  # experimental: 6-row frame for the weapon-look row in Morgan's shop
  src/formats/mcb.cpp
  src/formats/bsb.cpp
  src/formats/png_io.cpp
  src/formats/custom_sprite.cpp)
target_include_directories(dcp_formats PUBLIC src)

# Dump tools (CLI).
foreach(tool dcp_cpk dcp_tex dcp_audio dcp_sprite)
  add_executable(${tool} tools/${tool}/main.cpp)
  target_link_libraries(${tool} PRIVATE dcp_formats)
endforeach()

# Loader: maps the user's eboot into this process, relocates, binds imports to shims / module exports / stubs.
add_library(dcp_loader STATIC src/loader/nid.cpp src/loader/elf.cpp src/loader/hle.cpp src/loader/cpu_compat.cpp)
target_include_directories(dcp_loader PUBLIC src)

include(FetchContent)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)  # third-party projects below declare old minimums

# FreeType (FTL / GPLv2, we use it under the FTL) for the libSceFont shim. Fetched at configure time; no optional deps.
# Offline / if the download fails: -DFETCHCONTENT_SOURCE_DIR_FREETYPE=<unpacked freetype source>.
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
FetchContent_Declare(freetype
  URL https://github.com/freetype/freetype/archive/refs/tags/VER-2-13-3.tar.gz)
FetchContent_MakeAvailable(freetype)

# miniupnpc (BSD-3) for UPnP IGD port mapping of the P2P UDP port (net/upnp.*, best effort). Pinned release tag;
# offline: -DFETCHCONTENT_SOURCE_DIR_MINIUPNPC=<unpacked miniupnp repo root> (the CMake project is in miniupnpc/).
set(UPNPC_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(UPNPC_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(UPNPC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(UPNPC_BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
set(UPNPC_NO_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(miniupnpc
  URL https://github.com/miniupnp/miniupnp/archive/refs/tags/miniupnpc_2_2_8.tar.gz
  SOURCE_SUBDIR miniupnpc)
FetchContent_MakeAvailable(miniupnpc)
target_compile_options(libminiupnpc-static PRIVATE -w)  # third-party

# mbedTLS 3.6 LTS (Apache-2.0) for the wss:// lobby link (net/tls.cpp) and SHA-256 (net/identity.cpp), static.
# The release tarball carries the generated sources (no Python needed). Offline: -DFETCHCONTENT_SOURCE_DIR_MBEDTLS=<dir>.
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(GEN_FILES OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(DISABLE_PACKAGE_CONFIG_AND_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(mbedtls
  URL https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2)
FetchContent_MakeAvailable(mbedtls)
target_compile_options(freetype PRIVATE -w)  # third-party
foreach(t mbedtls mbedx509 mbedcrypto)
  target_compile_options(${t} PRIVATE -w)  # third-party
endforeach()

# Guest texture write tracking (render/texwatch.h): used by the file shim (dcp_hle) and the GL texture cache (dcp_render).
add_library(dcp_texwatch STATIC src/render/texwatch.cpp)
target_include_directories(dcp_texwatch PUBLIC src)

# P2P transport under the libSceRudp shim (Carrier interface + own reliable UDP framing); host C++, testable alone.
add_library(dcp_net STATIC src/net/net.cpp src/net/udp_carrier.cpp src/net/relay.cpp src/net/stun.cpp src/net/upnp.cpp src/net/rudp.cpp
  src/net/json.cpp src/net/ws.cpp src/net/lobby_client.cpp src/net/lobby_server.cpp src/net/tls.cpp
  src/net/online_check.cpp src/net/identity.cpp src/net/friends.cpp src/net/bug_report.cpp
  src/net/http.cpp src/net/update.cpp src/net/chat.cpp src/net/crypto.cpp)
target_include_directories(dcp_net PUBLIC src)
target_link_libraries(dcp_net PUBLIC Threads::Threads PRIVATE libminiupnpc-static mbedtls mbedx509 mbedcrypto)
target_sources(dcp_net PRIVATE src/net/dn_carrier.cpp src/net/dn_peers.cpp)  # 'DN' carrier for the DCP PC lobby
# Second lobby dialect: the shared DCP PC lobby. The hello names our version.
target_sources(dcp_net PRIVATE src/net/saulob_dialect.cpp)
set_source_files_properties(src/net/saulob_dialect.cpp PROPERTIES COMPILE_DEFINITIONS "OPENCROWN_VERSION=\"${OPENCROWN_VERSION}\"")

# HLE shims for the PS4 system libraries (kernel + services). -fno-exceptions: nothing may unwind through game frames.
add_library(dcp_hle STATIC src/hle/kernel/pure.cpp src/hle/kernel/memory.cpp src/hle/kernel/thread.cpp
  src/hle/kernel/file.cpp src/hle/kernel/misc.cpp src/hle/services.cpp src/hle/savedata.cpp src/hle/dialogs.cpp
  src/hle/pad.cpp src/hle/audio.cpp src/hle/video.cpp src/hle/gnm.cpp src/hle/font.cpp src/hle/net.cpp src/hle/np.cpp
  src/hle/matching2.cpp src/hle/net_test.cpp src/hle/skip_offers.cpp src/hle/confirm_button.cpp src/hle/own_camera.cpp src/render/capture.cpp
  src/hle/helmet_off.cpp src/hle/custom_colours.cpp  # experimental: Fighter without helmet, Customize colour 5
  src/hle/camp_bots.cpp  # NPC allies cook in the camp
  src/hle/weapon_transmog.cpp src/hle/weapon_transmog_shop.cpp)  # experimental: weapon looks + Morgan's Transmogrify row
target_sources(dcp_hle PRIVATE src/hle/matching2_saulob.cpp)  # Matching2 on the shared lobby
target_include_directories(dcp_hle PUBLIC src)
target_compile_options(dcp_hle PRIVATE -fno-exceptions)
# Customize looks (render/element_swap.h): formats only, no SDL, so the headless dcp_run and dcp_viewer link it too.
add_library(dcp_eswap STATIC src/render/bc7_codec.cpp src/render/element_swap.cpp
  src/render/sprite_sheet.cpp)  # experimental: Custom Sprite (render/sprite_sheet.h)
target_include_directories(dcp_eswap PUBLIC src)
target_link_libraries(dcp_eswap PUBLIC dcp_formats Threads::Threads)
target_link_libraries(dcp_hle PUBLIC dcp_loader freetype dcp_texwatch dcp_net Threads::Threads dcp_formats dcp_eswap)

# SDL3 (zlib) for the window, GL context, audio and input of dcp_run --render and dcp_viewer: same release as the
# Windows build (3.4.18), built static so the binaries (and the future AppImage) need no system SDL3. SDL still loads
# X11 / Wayland / libdecor / PulseAudio / PipeWire / ALSA / libudev / dbus / libGL at run time (dlopen), so only their
# dev headers are needed to build: see build.sh. GL entry points come through SDL_GL_GetProcAddress (no -lGL).
# Offline: -DFETCHCONTENT_SOURCE_DIR_SDL3=<unpacked SDL3 source>. -DDCP_RENDER=OFF builds a headless dcp_run only.
option(DCP_RENDER "dcp_run --render and dcp_viewer (fetches SDL3)" ON)
if(DCP_RENDER)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  set(SDL_TESTS OFF CACHE BOOL "" FORCE)
  set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
  set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(SDL3
    URL https://github.com/libsdl-org/SDL/releases/download/release-3.4.18/SDL3-3.4.18.tar.gz)
  FetchContent_MakeAvailable(SDL3)
  target_compile_options(SDL3-static PRIVATE -w)  # third-party

  # Stage 4 renderer: shared by dcp_viewer and dcp_run --render. Two devices under one replay (src/render/device.h):
  # OpenGL 3.3 (GL entry points come from the caller's loader) and SDL_gpu on Vulkan (SPIR-V prebuilt into
  # src/render/shaders/generated, so no shader compiler / Vulkan SDK is needed; SDL dlopens libvulkan at run time).
  add_library(dcp_render STATIC src/render/gl.cpp src/render/gl_device.cpp src/render/gpu_device.cpp src/render/png.cpp
    src/render/backend.cpp src/render/prompts.cpp)
  target_include_directories(dcp_render PUBLIC src)
  target_compile_definitions(dcp_render PUBLIC DCP_HAVE_SDL_GPU)
  target_link_libraries(dcp_render PUBLIC dcp_formats dcp_eswap dcp_texwatch freetype SDL3::SDL3-static)
endif()

# dcp_run: --render (GL window / screenshots) with DCP_RENDER, headless layer-3 behaviour otherwise.
add_executable(dcp_run tools/dcp_run/main.cpp)
target_link_libraries(dcp_run PRIVATE dcp_loader dcp_hle ${CMAKE_DL_LIBS})
if(DCP_RENDER)
  target_sources(dcp_run PRIVATE tools/dcp_run/render_loop.cpp tools/dcp_run/sdl_audio.cpp tools/dcp_run/sdl_input.cpp)
  target_compile_definitions(dcp_run PRIVATE DCP_HAVE_RENDER)
  target_link_libraries(dcp_run PRIVATE dcp_render SDL3::SDL3-static)

  # Asset viewer (CPK browser, textures, sprite animations).
  add_executable(dcp_viewer tools/dcp_viewer/main.cpp tools/dcp_viewer/anim.cpp)
  target_link_libraries(dcp_viewer PRIVATE dcp_formats dcp_render SDL3::SDL3-static)

  # End-user launcher (GUI): dump folder, controls (input.ini), display options, online, starts dcp_run next to it.
  # Dear ImGui (MIT), same release as the Windows build; offline: -DFETCHCONTENT_SOURCE_DIR_IMGUI=<unpacked source>.
  # No -lGL: imgui_impl_opengl3's own loader dlopens libGL.so.1, the launcher's few GL calls go through SDL_GL_GetProcAddress.
  FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.tar.gz)
  FetchContent_MakeAvailable(imgui)
  add_library(dcp_imgui STATIC ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3.cpp)  # sdlgpu3: dcp_run's name-entry box / chat on the SDL GPU renderer
  target_include_directories(dcp_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
  target_compile_options(dcp_imgui PRIVATE -w)  # third-party
  target_link_libraries(dcp_imgui PUBLIC SDL3::SDL3-static ${CMAKE_DL_LIBS})
  # dcp_run's name-entry box (the PS4 keyboard dialog's stand-in) and the room chat overlay.
  target_sources(dcp_run PRIVATE tools/dcp_run/ime_box.cpp tools/dcp_run/chat_box.cpp)
  target_link_libraries(dcp_run PRIVATE dcp_imgui)

  add_executable(opencrown_launcher tools/launcher/main.cpp)
  target_link_libraries(opencrown_launcher PRIVATE dcp_imgui dcp_formats dcp_net)
  set_target_properties(opencrown_launcher PROPERTIES OUTPUT_NAME "opencrown-launcher")
  target_compile_definitions(opencrown_launcher PRIVATE OPENCROWN_VERSION="${OPENCROWN_VERSION}")

  # Custom Sprite editor: user body art per class -> <user dir>/CustomSprite/<Class>/ (notes/custom_sprite.md; the
  # user dir = dcp::user_dir(), since the AppImage is read-only). Started from the launcher or `AppRun --custom-sprite`.
  add_executable(custom_sprite tools/custom_sprite/main.cpp tools/custom_sprite/sheet.cpp
    tools/custom_sprite/pose.cpp tools/custom_sprite/psd.cpp tools/custom_sprite/exports.cpp
    tools/dcp_viewer/anim.cpp src/render/gl.cpp)
  target_include_directories(custom_sprite PRIVATE tools src)
  target_link_libraries(custom_sprite PRIVATE dcp_imgui dcp_formats Threads::Threads)
  set_target_properties(custom_sprite PROPERTIES OUTPUT_NAME "custom-sprite")
endif()

# Mock lobby server (notes/map/lobby_protocol.md) for local multiplayer tests.
add_executable(dcp_lobby tools/dcp_lobby/main.cpp)
target_link_libraries(dcp_lobby PRIVATE dcp_net)

enable_testing()
add_executable(test_formats tests/test_formats.cpp)
target_link_libraries(test_formats PRIVATE dcp_formats)
add_test(NAME formats COMMAND test_formats)
add_executable(test_loader tests/test_loader.cpp)
target_link_libraries(test_loader PRIVATE dcp_loader)
add_test(NAME loader COMMAND test_loader)
add_executable(test_cpu_compat tests/test_cpu_compat.cpp)  # MOVBE / BMI1 / LZCNT replacements vs the native instructions
target_link_libraries(test_cpu_compat PRIVATE dcp_loader)
add_test(NAME cpu_compat COMMAND test_cpu_compat)
add_executable(test_hle tests/test_hle.cpp)
target_link_libraries(test_hle PRIVATE dcp_hle)
add_test(NAME hle COMMAND test_hle)
add_executable(test_bc7 tests/test_bc7.cpp)  # BC7 decoder (all modes) + mode-6 encoder
target_link_libraries(test_bc7 PRIVATE dcp_eswap)
add_test(NAME bc7 COMMAND test_bc7)
add_executable(test_save_check tests/test_save_check.cpp)  # launcher check for unreadable (encrypted) saves
add_test(NAME save_check COMMAND test_save_check)
add_executable(test_lobby_server tests/test_lobby_server.cpp)  # launcher Server choice: ini migration, URL + dialect
add_test(NAME lobby_server COMMAND test_lobby_server)
add_executable(test_transmog tests/test_transmog.cpp)  # weapon transmog keys, side file lines, online block
target_include_directories(test_transmog PRIVATE src)
add_test(NAME transmog COMMAND test_transmog)
add_executable(test_shop_rows tests/test_shop_rows.cpp)  # 6-row Morgan's shop frame (formats/mbs_shop_rows.h)
target_link_libraries(test_shop_rows PRIVATE dcp_formats)
add_test(NAME shop_rows COMMAND test_shop_rows)
add_executable(test_net tests/test_net.cpp)  # loopback only
target_link_libraries(test_net PRIVATE dcp_net)
add_test(NAME net COMMAND test_net)
add_executable(test_dn tests/test_dn.cpp)  # 'DN' carrier + peer table + relay frames on loopback
target_link_libraries(test_dn PRIVATE dcp_net)
add_test(NAME dn COMMAND test_dn)
add_executable(test_lobby tests/test_lobby.cpp)  # against the in-process mock lobby (loopback) unless $DCP_LOBBY_TEST_URL
target_link_libraries(test_lobby PRIVATE dcp_net)
add_test(NAME lobby COMMAND test_lobby)
add_executable(test_saulob_dialect tests/test_saulob_dialect.cpp)  # shared-lobby translation tables + crypto vectors
target_link_libraries(test_saulob_dialect PRIVATE dcp_net)
add_test(NAME saulob_dialect COMMAND test_saulob_dialect)
add_executable(test_touch tests/test_touch.cpp)  # touch screen / Steam Deck input logic (header only)
add_test(NAME touch COMMAND test_touch)
add_executable(test_pad_assign tests/test_pad_assign.cpp)  # launcher player controllers -> player map
add_test(NAME pad_assign COMMAND test_pad_assign)
add_executable(test_texwatch tests/test_texwatch.cpp)  # concurrent faults on one protected page
target_link_libraries(test_texwatch PRIVATE dcp_texwatch)
add_test(NAME texwatch COMMAND test_texwatch)
add_executable(test_update tests/test_update.cpp)  # launcher self-updater: logic + HTTP client on loopback only
target_link_libraries(test_update PRIVATE dcp_net)
add_test(NAME update COMMAND test_update)
