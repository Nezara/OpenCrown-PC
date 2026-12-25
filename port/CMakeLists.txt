cmake_minimum_required(VERSION 3.24)
project(DragonsCrownPort C CXX)
if(WIN32)
  enable_language(RC)  # version resources (dcp_add_version_info)
endif()
set(OPENCROWN_VERSION "1.4.1")  # shown in the launcher, compared with GitHub releases by its updater; bump per release
# Test builds only (updater end-to-end test): -DOPENCROWN_VERSION_OVERRIDE=9.9.9. Never for a release.
set(OPENCROWN_VERSION_OVERRIDE "" CACHE STRING "Override OPENCROWN_VERSION (updater tests only)")
if(OPENCROWN_VERSION_OVERRIDE)
  set(OPENCROWN_VERSION "${OPENCROWN_VERSION_OVERRIDE}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
# Optional local dependency sources: an untracked tools/ folder next to the source trees (or -DDCP_TOOLS_DIR=...).
# What is found there is used instead of a download, so a fresh build dir configures offline with no extra flags.
get_filename_component(_dcp_tools "${CMAKE_CURRENT_SOURCE_DIR}/../tools" ABSOLUTE)
set(DCP_TOOLS_DIR "${_dcp_tools}" CACHE PATH "Folder with unpacked dependency sources (optional)")
foreach(_d "FREETYPE=freetype-VER-2-13-3" "MINIUPNPC=miniupnp-miniupnpc_2_2_8" "IMGUI=imgui-1.91.9b")
  string(REGEX MATCH "^([^=]+)=(.+)$" _m "${_d}")
  if(NOT FETCHCONTENT_SOURCE_DIR_${CMAKE_MATCH_1} AND EXISTS "${DCP_TOOLS_DIR}/${CMAKE_MATCH_2}")
    set(FETCHCONTENT_SOURCE_DIR_${CMAKE_MATCH_1} "${DCP_TOOLS_DIR}/${CMAKE_MATCH_2}" CACHE PATH "" FORCE)
  endif()
endforeach()
if(WIN32 AND NOT DCP_SDL3_DIR AND EXISTS "${DCP_TOOLS_DIR}/SDL3-3.4.18/x86_64-w64-mingw32")
  set(DCP_SDL3_DIR "${DCP_TOOLS_DIR}/SDL3-3.4.18/x86_64-w64-mingw32" CACHE PATH "SDL3 prefix (contains lib/cmake/SDL3)" FORCE)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra)
endif()
if(MINGW)
  add_link_options(-static)  # self-contained tools; no MinGW runtime DLLs needed on PATH
  # Release: no symbol table (smaller, and unsigned unstripped binaries score worse with antivirus heuristics)
  add_link_options($<$<CONFIG:Release>:-s>)
endif()

# Version resource + manifest (port/res) for the shipped executables: antivirus heuristics distrust bare PEs.
function(dcp_add_version_info target desc file)
  if(NOT WIN32)
    return()
  endif()
  string(REGEX MATCHALL "[0-9]+" _v "${OPENCROWN_VERSION}")
  list(APPEND _v 0 0 0 0)
  list(GET _v 0 RC_V1)
  list(GET _v 1 RC_V2)
  list(GET _v 2 RC_V3)
  list(GET _v 3 RC_V4)
  set(RC_DESC "${desc}")
  set(RC_NAME "${target}")
  set(RC_FILE "${file}")
  set(RC_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/res/app.manifest")
  set(_rc "${CMAKE_CURRENT_BINARY_DIR}/${target}_version.rc")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/res/version.rc.in" "${_rc}" @ONLY)
  # Own object library: windres breaks on the game's include paths (spaces), so the .rc gets none of them.
  add_library(${target}_rc OBJECT "${_rc}")
  target_sources(${target} PRIVATE $<TARGET_OBJECTS:${target}_rc>)
endfunction()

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

add_executable(dcp_cpk tools/dcp_cpk/main.cpp)
target_link_libraries(dcp_cpk PRIVATE dcp_formats)

add_executable(dcp_tex tools/dcp_tex/main.cpp)
target_link_libraries(dcp_tex PRIVATE dcp_formats)

add_executable(dcp_audio tools/dcp_audio/main.cpp)
target_link_libraries(dcp_audio PRIVATE dcp_formats)

add_executable(dcp_sprite tools/dcp_sprite/main.cpp)
target_link_libraries(dcp_sprite PRIVATE dcp_formats)

# Stage 3 loader prototype (Windows x64): maps the user's eboot into this process, relocates, binds imports to stubs.
add_library(dcp_loader STATIC src/loader/nid.cpp src/loader/elf.cpp src/loader/hle.cpp src/loader/cpu_compat.cpp)
target_include_directories(dcp_loader PUBLIC src)

# FreeType (FTL / GPLv2, we use it under the FTL) for the libSceFont shim. Fetched at configure time; no optional deps.
# Offline / if the download fails: -DFETCHCONTENT_SOURCE_DIR_FREETYPE=<unpacked freetype source>.
include(FetchContent)
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
FetchContent_Declare(freetype
  URL https://github.com/freetype/freetype/archive/refs/tags/VER-2-13-3.tar.gz
  DOWNLOAD_EXTRACT_TIMESTAMP ON)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
FetchContent_MakeAvailable(freetype)
# FreeType's version resource breaks windres when the build path has spaces; it is only metadata, drop it.
get_target_property(_ft_src freetype SOURCES)
list(FILTER _ft_src EXCLUDE REGEX "\.rc$")
set_target_properties(freetype PROPERTIES SOURCES "${_ft_src}")

# Guest texture write tracking (render/texwatch.h): used by the file shim (dcp_hle) and the GL texture cache (dcp_render).
add_library(dcp_texwatch STATIC src/render/texwatch.cpp)
target_include_directories(dcp_texwatch PUBLIC src)

# miniupnpc (BSD-3) for UPnP IGD port mapping of the P2P UDP port (net/upnp.*, best effort). Pinned release tag;
# offline: -DFETCHCONTENT_SOURCE_DIR_MINIUPNPC=<unpacked miniupnp repo root> (the CMake project is in miniupnpc/).
set(UPNPC_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(UPNPC_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(UPNPC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(UPNPC_BUILD_SAMPLE OFF CACHE BOOL "" FORCE)
set(UPNPC_NO_INSTALL ON CACHE BOOL "" FORCE)
FetchContent_Declare(miniupnpc
  URL https://github.com/miniupnp/miniupnp/archive/refs/tags/miniupnpc_2_2_8.tar.gz
  SOURCE_SUBDIR miniupnpc
  DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(miniupnpc)
target_compile_options(libminiupnpc-static PRIVATE -w)  # third-party

# P2P transport under the libSceRudp shim (Carrier interface + own reliable UDP framing); host C++, testable alone.
add_library(dcp_net STATIC src/net/net.cpp src/net/udp_carrier.cpp src/net/relay.cpp src/net/stun.cpp src/net/upnp.cpp src/net/rudp.cpp src/net/json.cpp src/net/ws.cpp
  src/net/lobby_client.cpp src/net/lobby_server.cpp src/net/tls.cpp src/net/online_check.cpp src/net/identity.cpp
  src/net/friends.cpp src/net/bug_report.cpp src/net/chat.cpp src/net/crypto.cpp)
target_include_directories(dcp_net PUBLIC src)
target_link_libraries(dcp_net PUBLIC ws2_32 secur32 bcrypt PRIVATE libminiupnpc-static)
target_sources(dcp_net PRIVATE src/net/dn_carrier.cpp src/net/dn_peers.cpp)  # 'DN' carrier for the DCP PC lobby
# Second lobby dialect: the shared DCP PC lobby. The hello names our version.
target_sources(dcp_net PRIVATE src/net/saulob_dialect.cpp)
set_source_files_properties(src/net/saulob_dialect.cpp PROPERTIES COMPILE_DEFINITIONS "OPENCROWN_VERSION=\"${OPENCROWN_VERSION}\"")

# HLE shims for the PS4 system libraries (kernel + services). -fno-exceptions keeps SysV shims free of EH cleanups.
add_library(dcp_hle STATIC src/hle/kernel/pure.cpp src/hle/kernel/memory.cpp src/hle/kernel/thread.cpp
  src/hle/kernel/file.cpp src/hle/kernel/misc.cpp src/hle/services.cpp src/hle/savedata.cpp src/hle/dialogs.cpp
  src/hle/pad.cpp src/hle/audio.cpp src/hle/video.cpp src/hle/gnm.cpp src/hle/font.cpp src/hle/net.cpp src/hle/np.cpp
  src/hle/matching2.cpp src/hle/net_test.cpp src/hle/net_trace.cpp src/hle/skip_offers.cpp src/hle/confirm_button.cpp src/render/capture.cpp)
target_include_directories(dcp_hle PUBLIC src)
target_compile_options(dcp_hle PRIVATE -fno-exceptions)
target_link_libraries(dcp_hle PUBLIC dcp_loader winmm freetype dcp_texwatch dcp_net)
target_sources(dcp_hle PRIVATE src/hle/own_camera.cpp)  # separate cameras online (hle/own_camera.h)
target_sources(dcp_hle PRIVATE src/hle/matching2_saulob.cpp)  # Matching2 on the shared lobby
target_sources(dcp_hle PRIVATE src/hle/helmet_off.cpp)  # experimental: Fighter without helmet (hle/helmet_off.h)
target_sources(dcp_hle PRIVATE src/hle/custom_colours.cpp)  # experimental: Customize colour 5 (hle/custom_colours.h)
target_sources(dcp_hle PRIVATE src/hle/weapon_transmog.cpp)  # experimental: weapon looks (hle/weapon_transmog.h)
target_sources(dcp_hle PRIVATE src/hle/weapon_transmog_shop.cpp)  # experimental: Morgan's Weapon Look row
target_sources(dcp_hle PRIVATE src/hle/camp_bots.cpp)  # NPC allies cook in the camp (hle/camp_bots.h)
target_link_libraries(dcp_hle PUBLIC dcp_formats)

# Optional viewer (SDL3 + OpenGL 3.3). Point DCP_SDL3_DIR at an SDL3 MinGW dev tree (x86_64-w64-mingw32); skipped if absent.
set(DCP_SDL3_DIR "" CACHE PATH "SDL3 prefix (contains lib/cmake/SDL3)")
find_package(SDL3 CONFIG QUIET HINTS "${DCP_SDL3_DIR}" PATHS "${DCP_SDL3_DIR}/lib/cmake/SDL3")
# Stage 4 renderer: shared by dcp_viewer and dcp_run --render. Two devices under one replay (src/render/device.h): OpenGL
# 3.3 (GL entry points come from the caller's loader) and, with SDL3, SDL_gpu (Vulkan / D3D12; shaders prebuilt into
# src/render/shaders/generated by tools/build_shaders.ps1, so no Vulkan SDK is needed here).
add_library(dcp_render STATIC src/render/bc7_codec.cpp src/render/gl.cpp src/render/gl_device.cpp src/render/png.cpp src/render/backend.cpp src/render/prompts.cpp src/render/element_swap.cpp
  src/render/sprite_sheet.cpp)  # experimental: Custom Sprite (render/sprite_sheet.h)
target_include_directories(dcp_render PUBLIC src)
target_link_libraries(dcp_render PUBLIC dcp_formats dcp_texwatch freetype)
if(SDL3_FOUND)
  target_sources(dcp_render PRIVATE src/render/gpu_device.cpp)
  target_compile_definitions(dcp_render PUBLIC DCP_HAVE_SDL_GPU)
  target_link_libraries(dcp_render PUBLIC SDL3::SDL3)
endif()

# dcp_run: --render (GL window / screenshots) only when SDL3 is available; headless layer-3 behaviour otherwise.
add_executable(dcp_run tools/dcp_run/main.cpp)
target_link_libraries(dcp_run PRIVATE dcp_loader dcp_hle)
if(SDL3_FOUND)
  target_sources(dcp_run PRIVATE tools/dcp_run/render_loop.cpp tools/dcp_run/sdl_audio.cpp tools/dcp_run/sdl_input.cpp)
  target_compile_definitions(dcp_run PRIVATE DCP_HAVE_RENDER)
  # F12 frame capture (picture + draw list) for local debugging; never in release builds (make-zip.sh refuses it).
  option(DCP_DEV_CAPTURE "dcp_run: F12 frame capture (local dev builds only)" OFF)
  if(DCP_DEV_CAPTURE)
    target_compile_definitions(dcp_run PRIVATE DCP_DEV_CAPTURE)
    target_sources(dcp_run PRIVATE tools/dcp_run/dev_camp.cpp tools/dcp_run/dev_camp_log.cpp)  # F8 in town: camp round; DCP_DEV_CAMP_LOG (dev_camp.h)
  endif()
  target_link_libraries(dcp_run PRIVATE dcp_render SDL3::SDL3 ole32)
  add_custom_command(TARGET dcp_run POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3::SDL3> $<TARGET_FILE_DIR:dcp_run>)
endif()

if(SDL3_FOUND)
  add_executable(dcp_viewer tools/dcp_viewer/main.cpp tools/dcp_viewer/anim.cpp)
  target_link_libraries(dcp_viewer PRIVATE dcp_formats dcp_render SDL3::SDL3)
  add_custom_command(TARGET dcp_viewer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3::SDL3> $<TARGET_FILE_DIR:dcp_viewer>)
else()
  message(STATUS "SDL3 not found (set DCP_SDL3_DIR); dcp_viewer skipped")
endif()

# Launcher self-updater (tools/launcher/update.h): GitHub releases check, verified download, zip install. No SDL.
add_library(dcp_update STATIC tools/launcher/update.cpp tools/launcher/update_win.cpp)
target_link_libraries(dcp_update PUBLIC dcp_net winhttp bcrypt)

# End-user launcher (GUI, no console): dump folder, controls (input.ini), display options, starts dcp_run.
# Dear ImGui (MIT) fetched at configure time; offline: -DFETCHCONTENT_SOURCE_DIR_IMGUI=<unpacked imgui source>.
if(SDL3_FOUND)
  FetchContent_Declare(imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.91.9b.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
  FetchContent_MakeAvailable(imgui)
  add_library(dcp_imgui STATIC ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_opengl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlgpu3.cpp)  # sdlgpu3: dcp_run's name-entry box on the SDL GPU renderer
  target_include_directories(dcp_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
  target_compile_options(dcp_imgui PRIVATE -w)  # third-party
  target_link_libraries(dcp_imgui PUBLIC SDL3::SDL3 opengl32)
  # dcp_run's name-entry box (the PS4 keyboard dialog's stand-in).
  target_sources(dcp_run PRIVATE tools/dcp_run/ime_box.cpp tools/dcp_run/chat_box.cpp)
  target_link_libraries(dcp_run PRIVATE dcp_imgui)

  add_executable(DragonsCrownPro WIN32 tools/launcher/main.cpp)
  target_link_libraries(DragonsCrownPro PRIVATE dcp_imgui dcp_formats dcp_net dcp_update shell32 windowscodecs ole32 uuid)
  set_target_properties(DragonsCrownPro PROPERTIES OUTPUT_NAME "OpenCrownPC Launcher")
  target_compile_definitions(DragonsCrownPro PRIVATE OPENCROWN_VERSION="${OPENCROWN_VERSION}")
  add_custom_command(TARGET DragonsCrownPro POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3::SDL3> $<TARGET_FILE_DIR:DragonsCrownPro>)

  # Custom Sprite editor: user body art per class -> <OpenCrown root>/CustomSprite/<Class>/ (notes/custom_sprite.md).
  add_executable(CustomSprite WIN32 tools/custom_sprite/main.cpp tools/custom_sprite/sheet.cpp
    tools/custom_sprite/pose.cpp tools/custom_sprite/psd.cpp tools/custom_sprite/exports.cpp
    tools/dcp_viewer/anim.cpp src/render/gl.cpp)
  target_include_directories(CustomSprite PRIVATE tools)
  target_link_libraries(CustomSprite PRIVATE dcp_imgui dcp_formats shell32 ole32)
  set_target_properties(CustomSprite PROPERTIES OUTPUT_NAME "CustomSprite")
  add_custom_command(TARGET CustomSprite POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL3::SDL3> $<TARGET_FILE_DIR:CustomSprite>)
endif()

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
add_executable(test_pad_mapping tests/test_pad_mapping.cpp)  # launcher controller setup lines
add_test(NAME pad_mapping COMMAND test_pad_mapping)
add_executable(test_pad_assign tests/test_pad_assign.cpp)  # launcher player controllers -> player map
add_test(NAME pad_assign COMMAND test_pad_assign)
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
add_executable(test_hle tests/test_hle.cpp)
target_link_libraries(test_hle PRIVATE dcp_hle)
add_test(NAME hle COMMAND test_hle)
add_executable(test_bc7 tests/test_bc7.cpp)  # BC7 decoder (all modes) + mode-6 encoder
target_link_libraries(test_bc7 PRIVATE dcp_render)
add_test(NAME bc7 COMMAND test_bc7)

add_executable(test_net tests/test_net.cpp)
target_link_libraries(test_net PRIVATE dcp_net)
add_test(NAME net COMMAND test_net)
add_executable(test_dn tests/test_dn.cpp)  # 'DN' carrier + peer table + relay frames on loopback
target_link_libraries(test_dn PRIVATE dcp_net)
add_test(NAME dn COMMAND test_dn)
# Mock lobby server (notes/map/lobby_protocol.md) for local multiplayer tests, and its protocol test.
add_executable(dcp_lobby tools/dcp_lobby/main.cpp)
target_link_libraries(dcp_lobby PRIVATE dcp_net)
add_executable(test_lobby tests/test_lobby.cpp)
target_link_libraries(test_lobby PRIVATE dcp_net)
add_test(NAME lobby COMMAND test_lobby)
add_executable(test_saulob_dialect tests/test_saulob_dialect.cpp)  # shared-lobby translation tables + crypto vectors
target_link_libraries(test_saulob_dialect PRIVATE dcp_net)
add_test(NAME saulob_dialect COMMAND test_saulob_dialect)
add_executable(test_texwatch tests/test_texwatch.cpp)  # concurrent faults on one protected page
target_link_libraries(test_texwatch PRIVATE dcp_texwatch)
add_test(NAME texwatch COMMAND test_texwatch)
add_executable(test_updater tests/test_updater.cpp)  # launcher updater logic + zip install, no network
target_link_libraries(test_updater PRIVATE dcp_update)
add_test(NAME updater COMMAND test_updater)

# Version info + manifest on the executables that ship in the release zip.
dcp_add_version_info(dcp_run "OpenCrown game" "dcp_run.exe")
if(TARGET DragonsCrownPro)
  dcp_add_version_info(DragonsCrownPro "OpenCrown launcher" "OpenCrownPC Launcher.exe")
endif()
if(TARGET CustomSprite)
  dcp_add_version_info(CustomSprite "OpenCrown Custom Sprite editor" "CustomSprite.exe")
endif()
