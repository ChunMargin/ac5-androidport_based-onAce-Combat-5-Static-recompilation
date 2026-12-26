# Based on upstream PS2 runtime by sal063 (Apache-2.0).
# Android port modifications Copyright (c) 2026 Noe Marley Ginting.
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20)
project(aeroee C CXX)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(GEN_OPT "-O1")
set(CMAKE_C_FLAGS_RELEASE "-O2")
set(CMAKE_CXX_FLAGS_RELEASE "-O2")

option(PS2_DIAG "compile the entry histogram and the guest-store watch in" OFF)
option(PS2_ANDROID_STUB "Build Android smoke-test stub when generated/ is absent" OFF)
option(PS2_CLEANROOM "Build clean-room binary processor (no generated/ or bundled ps2_image.bin)" OFF)

if(ANDROID)
  option(PS2_HOOK_ENTRIES "patchable entry sleds in generated code, for mod hooks" OFF)
else()
  option(PS2_HOOK_ENTRIES "patchable entry sleds in generated code, for mod hooks" ON)
endif()

find_package(Threads REQUIRED)

if(NOT ANDROID)
  find_package(Vulkan REQUIRED)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(SDL3 REQUIRED sdl3)
endif()

set(PS2_GENERATED_DIR "generated" CACHE STRING
    "recompiler output directory, relative to the source tree")
set(GEN_DIR "${CMAKE_SOURCE_DIR}/${PS2_GENERATED_DIR}")

if(PS2_CLEANROOM)
  message(STATUS "PS2_CLEANROOM=ON: building clean-room runtime (no generated/ or bundled ps2_image.bin)")
  set(GENERATED_SOURCES
      runtime/src/ps2_cleanroom.c
      runtime/src/ps2_r5900_interp.c
      runtime/src/ps2_arm64_jit.c)
elseif(EXISTS "${GEN_DIR}/ps2_func_table.c")
  file(GLOB GENERATED_SOURCES CONFIGURE_DEPENDS "${GEN_DIR}/ps2_code_*.c")
  list(APPEND GENERATED_SOURCES
       "${GEN_DIR}/ps2_func_table.c"
       "${GEN_DIR}/ps2_image.c"
       "${GEN_DIR}/ps2_symbols.c")
elseif(ANDROID AND PS2_ANDROID_STUB)
  message(STATUS "PS2_ANDROID_STUB=ON and no generated/ found; building Android smoke-test stub")
  set(GENERATED_SOURCES "${CMAKE_SOURCE_DIR}/runtime/src/ps2_stub_gen.c")
else()
  message(FATAL_ERROR
    "No generated sources found. Android builds default to -DPS2_CLEANROOM=ON; "
    "or provide pre-generated sources in generated/.")
endif()

set(RUNTIME_SOURCES
    runtime/src/ps2_core.c
    runtime/src/ps2_hostprof.c
    runtime/src/ps2_hw.c
    runtime/src/ps2_gfxq.c
    runtime/src/ps2_gs.c
    runtime/src/ps2_vu.c
    runtime/src/ps2_ipu.c
    runtime/src/ps2_kernel.c
    runtime/src/ps2_spu2.c
    runtime/src/ps2_nustream.c
    runtime/src/ps2_memcard.c
    runtime/src/ps2_audio.c
    runtime/src/ps2_sif.c
    runtime/src/ps2_vfs.c
    runtime/src/ps2_hle_test.c
    runtime/src/ps2_hle_sif.c
    runtime/src/ps2_hle_cdvd.c
    runtime/src/ps2_hle_pad.c
    runtime/src/ps2_hle_iop.c
    runtime/src/ps2_video.c
    runtime/src/ps2_state.c
    runtime/src/ps2_capture.c
    runtime/src/ps2_statecap.c
    runtime/src/ps2_settings.c
    runtime/src/ps2_aspect.c
    runtime/src/ps2_mod.c
    runtime/src/ps2_hook.c
    runtime/src/ps2_modapi.c
    runtime/src/ps2_patch.c
    runtime/src/ps2_params.c
    runtime/src/ps2_lua.c
    runtime/src/ps2_ui.cpp
    runtime/src/ps2_ui_mobile.cpp
    runtime/src/ps2_android.c
    runtime/src/ps2_android_agent.cpp
    runtime/src/ps2_touch.cpp
    runtime/src/rn/rn_census.c
    runtime/src/rn/rn_2d.c
    runtime/src/rn/rn_hud_layout.c
    runtime/src/rn/rn_dump.c
    runtime/src/rn/rn_vp.c
    runtime/src/rn/rn_vp_model.c
    runtime/src/rn/rn_vp_terrain.c
    runtime/src/rn/rn_vp_shadow.c
    runtime/src/rn/rn_vp_sprite.c
    runtime/src/rn/rn_vp_load.c
    runtime/src/rn/rn_vp_lit.c
    runtime/src/rn/rn_vp_fx.c
    runtime/src/rn/rn_vp_flat.c
    runtime/src/rn/rn_vpfuzz.c
    runtime/src/rn/rn_intent.c
    runtime/src/rn/rn_fixes.c
    runtime/src/rn/rn_sun.c
    runtime/src/rn/rn_sky.c
    runtime/src/rn/rn_tri3d.c
    runtime/src/rn/rn_billboard.c
    runtime/src/rn/rn_worldtri.c
    runtime/src/rn/rn_screen.c
    runtime/src/rn/rn_tap.c
    runtime/src/ps2_main.c)

if(NOT (ANDROID AND PS2_CLEANROOM))
  set(LUA_DIR "${CMAKE_SOURCE_DIR}/third_party/lua")
  file(GLOB LUA_SOURCES CONFIGURE_DEPENDS "${LUA_DIR}/*.c")
  add_library(lua54 STATIC ${LUA_SOURCES})
  target_include_directories(lua54 PUBLIC "${LUA_DIR}")
  set_source_files_properties(${LUA_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
  target_compile_options(lua54 PRIVATE -O2)
endif()

set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/third_party/imgui")
set(IMGUI_SOURCES
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp
    ${IMGUI_DIR}/backends/imgui_impl_vulkan.cpp)
set_source_files_properties(${IMGUI_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
list(APPEND RUNTIME_SOURCES ${IMGUI_SOURCES})

if(PS2_CLEANROOM)
  set_source_files_properties(runtime/src/ps2_cleanroom.c PROPERTIES COMPILE_OPTIONS "-O2")
  set_source_files_properties(runtime/src/ps2_r5900_interp.c PROPERTIES COMPILE_OPTIONS "-O3")
  set_source_files_properties(runtime/src/ps2_arm64_jit.c PROPERTIES COMPILE_OPTIONS "-O3")
else()
  set(GEN_COMPILE_OPTIONS "${GEN_OPT}" "-DPS2_GENERATED_CODE=1")
  if(PS2_HOOK_ENTRIES)
    list(APPEND GEN_COMPILE_OPTIONS "-fpatchable-function-entry=8")
  endif()
  set_source_files_properties(${GENERATED_SOURCES} PROPERTIES
                              COMPILE_OPTIONS "${GEN_COMPILE_OPTIONS}")
endif()

set(HOT_SOURCES
    runtime/src/ps2_core.c
    runtime/src/ps2_kernel.c
    runtime/src/ps2_vu.c
    runtime/src/ps2_gs.c
    runtime/src/ps2_hw.c
    runtime/src/ps2_ipu.c
    runtime/src/ps2_video.c
    runtime/src/ps2_gfxq.c
    runtime/src/ps2_spu2.c
    runtime/src/ps2_nustream.c
    runtime/src/rn/rn_census.c
    runtime/src/rn/rn_2d.c
    runtime/src/rn/rn_hud_layout.c
    runtime/src/rn/rn_dump.c
    runtime/src/rn/rn_vp.c
    runtime/src/rn/rn_vp_model.c
    runtime/src/rn/rn_vp_terrain.c
    runtime/src/rn/rn_vp_shadow.c
    runtime/src/rn/rn_vp_sprite.c
    runtime/src/rn/rn_vp_load.c
    runtime/src/rn/rn_vp_lit.c
    runtime/src/rn/rn_vp_fx.c
    runtime/src/rn/rn_vp_flat.c
    runtime/src/rn/rn_vpfuzz.c
    runtime/src/rn/rn_intent.c
    runtime/src/rn/rn_fixes.c
    runtime/src/rn/rn_sun.c
    runtime/src/rn/rn_sky.c
    runtime/src/rn/rn_tri3d.c
    runtime/src/rn/rn_billboard.c
    runtime/src/rn/rn_worldtri.c
    runtime/src/rn/rn_screen.c
    runtime/src/rn/rn_tap.c)
set_source_files_properties(${HOT_SOURCES} PROPERTIES COMPILE_OPTIONS "-O3")

if(ANDROID)
  set(PS2_SDL3_DIR "${CMAKE_SOURCE_DIR}/third_party/SDL3" CACHE PATH "Path to SDL3 source tree")
  if(EXISTS "${PS2_SDL3_DIR}/CMakeLists.txt")
    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    add_subdirectory("${PS2_SDL3_DIR}" "${CMAKE_BINARY_DIR}/SDL3" EXCLUDE_FROM_ALL)
    if(TARGET SDL3-shared)
      set_target_properties(SDL3-shared PROPERTIES LINKER_LANGUAGE CXX)
      target_link_libraries(SDL3-shared PRIVATE c++_shared)
    endif()
  else()
    find_package(SDL3 REQUIRED CONFIG)
  endif()

  set(PS2_LIBCHDR_DIR "${CMAKE_SOURCE_DIR}/third_party/libchdr" CACHE PATH "Path to libchdr source tree")
  set(PS2_HAVE_CHD OFF)
  if(EXISTS "${PS2_LIBCHDR_DIR}/CMakeLists.txt")
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    set(INSTALL_STATIC_LIBS OFF CACHE BOOL "" FORCE)
    set(WITH_SYSTEM_ZLIB ON CACHE BOOL "" FORCE)
    set(WITH_SYSTEM_ZSTD OFF CACHE BOOL "" FORCE)
    set(CHDR_WANT_TESTS OFF CACHE BOOL "" FORCE)
    set(CHDR_WANT_RAW_DATA_SECTOR ON CACHE BOOL "" FORCE)
    set(CHDR_WANT_SUBCODE ON CACHE BOOL "" FORCE)
    set(CHDR_VERIFY_BLOCK_CRC ON CACHE BOOL "" FORCE)
    add_subdirectory("${PS2_LIBCHDR_DIR}" "${CMAKE_BINARY_DIR}/libchdr" EXCLUDE_FROM_ALL)
    set_target_properties(chdr-static PROPERTIES POSITION_INDEPENDENT_CODE ON)
    foreach(_chdr_tgt chdr-static chdr-lzma zstd miniz)
      if(TARGET ${_chdr_tgt})
        target_compile_options(${_chdr_tgt} PRIVATE -O3 -w)
      endif()
    endforeach()
    set(PS2_HAVE_CHD ON)
    list(APPEND RUNTIME_SOURCES runtime/src/ps2_chd.c)
    set_source_files_properties(runtime/src/ps2_chd.c PROPERTIES COMPILE_OPTIONS "-O3")
  endif()

  list(APPEND RUNTIME_SOURCES runtime/src/ps2_android_replay.c runtime/src/ps2_menu_touch.c runtime/src/ps2_cam_touch.c runtime/src/ps2_mc_import.c runtime/src/ps2_gyro.c)
  if(PS2_CLEANROOM)
    list(REMOVE_ITEM RUNTIME_SOURCES
         runtime/src/ps2_lua.c
         runtime/src/ps2_mod.c
         runtime/src/ps2_modapi.c
         runtime/src/ps2_patch.c
         runtime/src/ps2_params.c)
  endif()
  add_library(main SHARED ${RUNTIME_SOURCES} ${GENERATED_SOURCES})
  target_include_directories(main PRIVATE runtime/include "${GEN_DIR}"
                                          ${IMGUI_DIR} ${IMGUI_DIR}/backends)
  if(PS2_CLEANROOM)
    target_link_libraries(main PRIVATE SDL3::SDL3 vulkan log android c++_shared
                                       Threads::Threads m ${CMAKE_DL_LIBS})
  else()
    target_link_libraries(main PRIVATE SDL3::SDL3 vulkan log android c++_shared
                                       Threads::Threads m ${CMAKE_DL_LIBS} lua54)
  endif()
  if(PS2_HAVE_CHD)
    target_link_libraries(main PRIVATE chdr-static z)
    target_compile_definitions(main PRIVATE PS2_ENABLE_CHD=1)
  endif()
  target_compile_definitions(main PRIVATE VK_USE_PLATFORM_ANDROID_KHR=1 _GNU_SOURCE=1)
  if(PS2_CLEANROOM)
    target_compile_definitions(main PRIVATE PS2_CLEANROOM=1 PS2_NO_MODS=1)
  endif()
  if(PS2_DIAG)
    target_compile_definitions(main PRIVATE PS2_DIAG=1)
  endif()
  target_compile_options(main PRIVATE
      -fno-strict-aliasing
      -fwrapv
      -fvisibility=hidden
      -moutline-atomics
      -Wall -Wextra
      -Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable
      $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)
else()
  add_executable(ac5 ${RUNTIME_SOURCES} ${GENERATED_SOURCES})
  target_include_directories(ac5 PRIVATE runtime/include "${GEN_DIR}"
                                         ${IMGUI_DIR} ${IMGUI_DIR}/backends
                                         ${SDL3_INCLUDE_DIRS} ${Vulkan_INCLUDE_DIRS})
  target_link_directories(ac5 PRIVATE ${SDL3_LIBRARY_DIRS})
  target_link_libraries(ac5 PRIVATE Threads::Threads m ${CMAKE_DL_LIBS}
                                    ${SDL3_LIBRARIES} Vulkan::Vulkan lua54)
  target_link_options(ac5 PRIVATE -static-libstdc++ -static-libgcc)

  if(PS2_CLEANROOM)
    target_compile_definitions(ac5 PRIVATE PS2_CLEANROOM=1)
  endif()
  if(PS2_DIAG)
    target_compile_definitions(ac5 PRIVATE PS2_DIAG=1)
  endif()

  target_compile_options(ac5 PRIVATE
      -fno-strict-aliasing
      -fwrapv
      -Wall -Wextra
      -Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable
      $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)

  set(REPLAY_SOURCES ${RUNTIME_SOURCES})
  list(REMOVE_ITEM REPLAY_SOURCES runtime/src/ps2_main.c
                                  runtime/src/ps2_lua.c
                                  runtime/src/ps2_modapi.c
                                  runtime/src/ps2_mod.c
                                  runtime/src/ps2_hook.c
                                  runtime/src/ps2_patch.c
                                  runtime/src/ps2_params.c
                                  runtime/src/rn/rn_intent.c
                                  runtime/src/rn/rn_fixes.c
                                  runtime/src/rn/rn_tap.c)
  list(APPEND REPLAY_SOURCES runtime/src/ps2_replay.c)

  add_executable(gsreplay ${REPLAY_SOURCES})
  target_include_directories(gsreplay PRIVATE runtime/include "${GEN_DIR}"
                                              "${LUA_DIR}"
                                              ${IMGUI_DIR} ${IMGUI_DIR}/backends
                                              ${SDL3_INCLUDE_DIRS}
                                              ${Vulkan_INCLUDE_DIRS})
  target_link_directories(gsreplay PRIVATE ${SDL3_LIBRARY_DIRS})
  target_link_libraries(gsreplay PRIVATE Threads::Threads m
                                         ${SDL3_LIBRARIES} Vulkan::Vulkan)
  target_link_options(gsreplay PRIVATE -static-libstdc++ -static-libgcc)
  if(PS2_DIAG)
    target_compile_definitions(gsreplay PRIVATE PS2_DIAG=1)
  endif()

  target_compile_options(gsreplay PRIVATE
      -fno-strict-aliasing -fwrapv
      -Wall -Wextra
      -Wno-unused-parameter -Wno-unused-variable -Wno-unused-but-set-variable
      $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)
endif()

find_program(GLSLC glslc
  HINTS
    "${ANDROID_NDK}/shader-tools/windows-x86_64"
    "${ANDROID_NDK}/shader-tools/linux-x86_64"
    "${ANDROID_NDK}/shader-tools/darwin-x86_64"
    "${CMAKE_ANDROID_NDK}/shader-tools/windows-x86_64"
    "${CMAKE_ANDROID_NDK}/shader-tools/linux-x86_64"
    "${CMAKE_ANDROID_NDK}/shader-tools/darwin-x86_64"
    "$ENV{ANDROID_NDK_HOME}/shader-tools/windows-x86_64"
    "$ENV{VULKAN_SDK}/Bin")
if(NOT GLSLC)
  message(FATAL_ERROR "glslc not found; it ships with the Vulkan SDK or Android NDK shader-tools")
endif()

if(ANDROID AND DEFINED PS2_ANDROID_ASSETS_DIR)
  set(SHADER_OUT "${PS2_ANDROID_ASSETS_DIR}/shaders")
else()
  set(SHADER_OUT "${CMAKE_BINARY_DIR}/shaders")
endif()
file(MAKE_DIRECTORY "${SHADER_OUT}")
set(SPV_FILES)
foreach(SH gs.vert gs.frag gs_zcopy.frag colclip.frag present.vert present.frag
           rn_vis.frag rn_sun.vert rn_sun.frag mesh.vert mesh.frag)
  set(SH_DEPS "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}")
  if(SH STREQUAL "gs.vert" OR SH STREQUAL "gs.frag" OR SH STREQUAL "mesh.vert" OR SH STREQUAL "mesh.frag")
    list(APPEND SH_DEPS "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl")
  endif()
  add_custom_command(
    OUTPUT "${SHADER_OUT}/${SH}.spv"
    COMMAND "${GLSLC}" -O "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}"
            -o "${SHADER_OUT}/${SH}.spv"
    DEPENDS ${SH_DEPS}
    COMMENT "glslc ${SH}")
  list(APPEND SPV_FILES "${SHADER_OUT}/${SH}.spv")
endforeach()
foreach(SH gs mesh)
  add_custom_command(
    OUTPUT "${SHADER_OUT}/${SH}_nodual.frag.spv"
    COMMAND "${GLSLC}" -O -DNO_DUAL_SRC_BLEND "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            -o "${SHADER_OUT}/${SH}_nodual.frag.spv"
    DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
    COMMENT "glslc ${SH}.frag (-DNO_DUAL_SRC_BLEND)")
  list(APPEND SPV_FILES "${SHADER_OUT}/${SH}_nodual.frag.spv")
  add_custom_command(
    OUTPUT "${SHADER_OUT}/${SH}_opaque.frag.spv"
    COMMAND "${GLSLC}" -O -DNO_DISCARD "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            -o "${SHADER_OUT}/${SH}_opaque.frag.spv"
    DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
    COMMENT "glslc ${SH}.frag (-DNO_DISCARD)")
  list(APPEND SPV_FILES "${SHADER_OUT}/${SH}_opaque.frag.spv")
  add_custom_command(
    OUTPUT "${SHADER_OUT}/${SH}_nodual_opaque.frag.spv"
    COMMAND "${GLSLC}" -O -DNO_DUAL_SRC_BLEND -DNO_DISCARD "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            -o "${SHADER_OUT}/${SH}_nodual_opaque.frag.spv"
    DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
    COMMENT "glslc ${SH}.frag (-DNO_DUAL_SRC_BLEND -DNO_DISCARD)")
  list(APPEND SPV_FILES "${SHADER_OUT}/${SH}_nodual_opaque.frag.spv")
  add_custom_command(
    OUTPUT "${SHADER_OUT}/${SH}_date.frag.spv"
    COMMAND "${GLSLC}" -O -DDATE_SUBPASS "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            -o "${SHADER_OUT}/${SH}_date.frag.spv"
    DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
    COMMENT "glslc ${SH}.frag (-DDATE_SUBPASS)")
  list(APPEND SPV_FILES "${SHADER_OUT}/${SH}_date.frag.spv")
  add_custom_command(
    OUTPUT "${SHADER_OUT}/${SH}_nodual_date.frag.spv"
    COMMAND "${GLSLC}" -O -DNO_DUAL_SRC_BLEND -DDATE_SUBPASS "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            -o "${SHADER_OUT}/${SH}_nodual_date.frag.spv"
    DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/${SH}.frag"
            "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
    COMMENT "glslc ${SH}.frag (-DNO_DUAL_SRC_BLEND -DDATE_SUBPASS)")
  list(APPEND SPV_FILES "${SHADER_OUT}/${SH}_nodual_date.frag.spv")
endforeach()
add_custom_command(
  OUTPUT "${SHADER_OUT}/gs_fast.frag.spv"
  COMMAND "${GLSLC}" -O -DNO_DISCARD -DGS_FAST_LINEAR "${CMAKE_SOURCE_DIR}/runtime/shaders/gs.frag"
          -o "${SHADER_OUT}/gs_fast.frag.spv"
  DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/gs.frag"
          "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
  COMMENT "glslc gs.frag (-DNO_DISCARD -DGS_FAST_LINEAR)")
list(APPEND SPV_FILES "${SHADER_OUT}/gs_fast.frag.spv")
add_custom_command(
  OUTPUT "${SHADER_OUT}/gs_nodual_fast.frag.spv"
  COMMAND "${GLSLC}" -O -DNO_DUAL_SRC_BLEND -DNO_DISCARD -DGS_FAST_LINEAR "${CMAKE_SOURCE_DIR}/runtime/shaders/gs.frag"
          -o "${SHADER_OUT}/gs_nodual_fast.frag.spv"
  DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/gs.frag"
          "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
  COMMENT "glslc gs.frag (-DNO_DUAL_SRC_BLEND -DNO_DISCARD -DGS_FAST_LINEAR)")
list(APPEND SPV_FILES "${SHADER_OUT}/gs_nodual_fast.frag.spv")
add_custom_command(
  OUTPUT "${SHADER_OUT}/gs_nodual_af3_roaa.frag.spv"
  COMMAND "${GLSLC}" -O -DNO_DUAL_SRC_BLEND -DNO_DISCARD -DAF3_ROAA_SUBPASS "${CMAKE_SOURCE_DIR}/runtime/shaders/gs.frag"
          -o "${SHADER_OUT}/gs_nodual_af3_roaa.frag.spv"
  DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/gs.frag"
          "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
  COMMENT "glslc gs.frag (-DNO_DUAL_SRC_BLEND -DNO_DISCARD -DAF3_ROAA_SUBPASS)")
list(APPEND SPV_FILES "${SHADER_OUT}/gs_nodual_af3_roaa.frag.spv")
add_custom_command(
  OUTPUT "${SHADER_OUT}/gs_nodual_af3_roaa_fast.frag.spv"
  COMMAND "${GLSLC}" -O -DNO_DUAL_SRC_BLEND -DNO_DISCARD -DAF3_ROAA_SUBPASS -DGS_FAST_LINEAR "${CMAKE_SOURCE_DIR}/runtime/shaders/gs.frag"
          -o "${SHADER_OUT}/gs_nodual_af3_roaa_fast.frag.spv"
  DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/gs.frag"
          "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
  COMMENT "glslc gs.frag (-DNO_DUAL_SRC_BLEND -DNO_DISCARD -DAF3_ROAA_SUBPASS -DGS_FAST_LINEAR)")
list(APPEND SPV_FILES "${SHADER_OUT}/gs_nodual_af3_roaa_fast.frag.spv")
add_custom_command(
  OUTPUT "${SHADER_OUT}/mesh_noclip.vert.spv"
  COMMAND "${GLSLC}" -O -DNO_CLIP_DISTANCE "${CMAKE_SOURCE_DIR}/runtime/shaders/mesh.vert"
          -o "${SHADER_OUT}/mesh_noclip.vert.spv"
  DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/mesh.vert"
          "${CMAKE_SOURCE_DIR}/runtime/shaders/gs_push.glsl"
  COMMENT "glslc mesh.vert (-DNO_CLIP_DISTANCE)")
list(APPEND SPV_FILES "${SHADER_OUT}/mesh_noclip.vert.spv")
add_custom_target(shaders ALL DEPENDS ${SPV_FILES})

if(ANDROID)
  add_dependencies(main shaders)
  if(PS2_CLEANROOM AND DEFINED PS2_ANDROID_ASSETS_DIR)
    file(REMOVE "${PS2_ANDROID_ASSETS_DIR}/ps2_image.bin")
    add_custom_target(clean_stale_ps2_image
      COMMAND ${CMAKE_COMMAND} -E remove -f "${PS2_ANDROID_ASSETS_DIR}/ps2_image.bin"
      COMMENT "Removing stale ps2_image.bin for clean-room APK")
    add_dependencies(main clean_stale_ps2_image)
  elseif(NOT PS2_CLEANROOM AND DEFINED PS2_ANDROID_ASSETS_DIR AND EXISTS "${GEN_DIR}/ps2_image.bin")
    add_custom_command(
      OUTPUT "${PS2_ANDROID_ASSETS_DIR}/ps2_image.bin"
      COMMAND ${CMAKE_COMMAND} -E make_directory "${PS2_ANDROID_ASSETS_DIR}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "${GEN_DIR}/ps2_image.bin" "${PS2_ANDROID_ASSETS_DIR}/ps2_image.bin"
      DEPENDS "${GEN_DIR}/ps2_image.bin"
      COMMENT "Copying ps2_image.bin into Android assets")
    add_custom_target(copy_ps2_image ALL DEPENDS "${PS2_ANDROID_ASSETS_DIR}/ps2_image.bin")
    add_dependencies(main copy_ps2_image)
  endif()
else()
  add_dependencies(ac5 shaders)
  add_dependencies(gsreplay shaders)
endif()

include(CheckCSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-std=c23")
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
  check_c_source_compiles("
  void g(void){}
  void f(void){ __attribute__((musttail)) return g(); }
  int main(void){ f(); return 0; }" HAVE_MUSTTAIL)
else()
  check_c_source_compiles("
  void g(void){}
  void f(void){ [[gnu::musttail]] return g(); }
  int main(void){ f(); return 0; }" HAVE_MUSTTAIL)
endif()
if(NOT HAVE_MUSTTAIL)
  message(WARNING
    "This compiler has no musttail attribute. Cross-function guest loops will "
    "consume stack. GCC 15+ or Clang 13+ is required for a correct build.")
endif()
