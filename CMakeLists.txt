cmake_minimum_required(VERSION 3.25)
project(redshell LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(REDSHELL_BUILD_TESTS "Build the runtime unit tests" ON)
set(REDSHELL_GENERATED_DIR "" CACHE PATH "Output directory of `redshell lift` to build and link")
set(REDSHELL_GUEST_PROFILE "" CACHE FILEPATH "Optional Clang profile from a headless game session")

# Supported hosts: Linux (GCC/Clang), Windows x64 (Clang or MinGW-w64, Windows 10 1803+
# for placeholder memory mappings) and macOS (Apple Clang; Vulkan through MoltenVK).
# The runtime assumes a GNU-style compiler (__builtin_bswap*, GNU inline assembly).
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "RedShell needs Clang or GCC; MSVC's cl.exe is not supported")
endif()
if(MSVC)
    set(REDSHELL_WARNINGS /W4)
else()
    set(REDSHELL_WARNINGS -Wall -Wextra)
endif()
if(WIN32)
    # Windows 10 APIs (placeholders, fibers), a lean windows.h and no min/max macros.
    add_compile_definitions(_WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN NOMINMAX)
    # Lifted code may recurse deeply on the main thread; match Linux's 8 MiB default.
    if(MINGW)
        add_link_options("LINKER:--stack,8388608")
    else()
        add_link_options("LINKER:/STACK:8388608")
    endif()
endif()

find_package(SDL3 CONFIG REQUIRED)
find_package(Vulkan REQUIRED)
find_package(ZLIB REQUIRED)
find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
# shaderc comes from pkg-config on Linux; the Vulkan SDK on Windows and macOS ships it
# as shaderc_combined without a pkg-config file.
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
    pkg_check_modules(SHADERC QUIET IMPORTED_TARGET shaderc)
endif()
if(TARGET PkgConfig::SHADERC)
    set(REDSHELL_SHADERC PkgConfig::SHADERC)
else()
    find_package(Vulkan REQUIRED COMPONENTS shaderc_combined)
    set(REDSHELL_SHADERC Vulkan::shaderc_combined)
endif()

# Core runtime used by lifted code: CPU state, memory, helpers, dispatch, VFS.
add_library(redshell_runtime STATIC
    runtime/src/dispatch.cpp
    runtime/src/fpu.cpp
    runtime/src/frame_pacing.cpp
    runtime/src/frame_rate.cpp
    runtime/src/hooks.cpp
    runtime/src/input.cpp
    runtime/src/loader.cpp
    runtime/src/memory.cpp
    runtime/src/ops.cpp
    runtime/src/riivolution.cpp
    runtime/src/vfs.cpp
    runtime/src/wav.cpp
    runtime/src/hle/registry.cpp
)
target_include_directories(redshell_runtime PUBLIC runtime/include)
target_link_libraries(redshell_runtime PRIVATE OpenSSL::Crypto)
target_compile_options(redshell_runtime PRIVATE ${REDSHELL_WARNINGS})

# GX command processor, transform unit, texture decoders and TEV state (runtime/src/gx), no GPU API.
add_library(redshell_gx STATIC
    runtime/src/gx/fifo.cpp
    runtime/src/gx/interpolator.cpp
    runtime/src/gx/png.cpp
    runtime/src/gx/tev.cpp
    runtime/src/gx/texture.cpp
    runtime/src/gx/xf.cpp
)
target_include_directories(redshell_gx PUBLIC runtime/src)
target_link_libraries(redshell_gx PUBLIC redshell_runtime PRIVATE ZLIB::ZLIB)
target_compile_options(redshell_gx PRIVATE ${REDSHELL_WARNINGS})

# Clean-room high-level emulation of the Revolution OS and devices (runtime/src/hle).
add_library(redshell_hle STATIC
    runtime/src/hle/abi.cpp
    runtime/src/hle/audio.cpp
    runtime/src/hle/ax_mixer.cpp
    runtime/src/hle/console.cpp
    runtime/src/hle/diagnostics.cpp
    runtime/src/hle/dvd.cpp
    runtime/src/hle/es.cpp
    runtime/src/hle/fiber.cpp
    runtime/src/hle/format.cpp
    runtime/src/hle/gx.cpp
    runtime/src/hle/input.cpp
    runtime/src/hle/ios.cpp
    runtime/src/hle/kernel.cpp
    runtime/src/hle/nand.cpp
    runtime/src/hle/net.cpp
    runtime/src/hle/os_system.cpp
    runtime/src/hle/os_thread.cpp
    runtime/src/hle/system.cpp
    runtime/src/hle/vi.cpp
    runtime/src/hle/wc24.cpp
)
target_include_directories(redshell_hle PUBLIC runtime/src)
target_link_libraries(redshell_hle PUBLIC redshell_runtime redshell_gx ${CMAKE_DL_LIBS} PRIVATE OpenSSL::Crypto)
if(WIN32)
    # Winsock and adapter enumeration for the network devices.
    target_link_libraries(redshell_hle PRIVATE ws2_32 iphlpapi)
endif()
target_compile_options(redshell_hle PRIVATE ${REDSHELL_WARNINGS})

# Native Vulkan + SDL3 host: window, swapchain, input and the Vulkan GX renderer.
add_library(redshell_host STATIC
    runtime/src/vk_host.cpp
    runtime/src/sdl_audio.cpp
    runtime/src/sdl_input.cpp
    runtime/src/gx/shaders.cpp
    runtime/src/gx/vk_renderer.cpp
)
target_link_libraries(redshell_host PUBLIC redshell_runtime redshell_gx Vulkan::Vulkan SDL3::SDL3
                      PRIVATE ${REDSHELL_SHADERC})
# Vulkan structs are initialized as `{sType}`, leaving the remaining fields zeroed.
target_compile_options(redshell_host PRIVATE ${REDSHELL_WARNINGS} -Wno-missing-field-initializers)

# Opens a window and presents cleared frames: `redshell_vk_smoke [frames]`.
add_executable(redshell_vk_smoke runtime/tools/vk_smoke.cpp)
target_link_libraries(redshell_vk_smoke PRIVATE redshell_host)

if(REDSHELL_BUILD_TESTS)
    enable_testing()
    find_package(GTest CONFIG REQUIRED)
    add_executable(redshell_tests
        runtime/tests/test_fpu.cpp
        runtime/tests/test_gx_fifo.cpp
        runtime/tests/test_gx_interpolator.cpp
        runtime/tests/test_audio.cpp
        runtime/tests/test_frame_pacing.cpp
        runtime/tests/test_frame_rate.cpp
        runtime/tests/test_gx_render.cpp
        runtime/tests/test_gx_state.cpp
        runtime/tests/test_gx_texture.cpp
        runtime/tests/test_es.cpp
        runtime/tests/test_fiber.cpp
        runtime/tests/test_hle_devices.cpp
        runtime/tests/test_input.cpp
        runtime/tests/test_hle_kernel.cpp
        runtime/tests/test_lifted.cpp
        runtime/tests/test_loader.cpp
        runtime/tests/test_memory.cpp
        runtime/tests/test_net.cpp
        runtime/tests/test_ops.cpp
        runtime/tests/test_riivolution.cpp
        runtime/tests/test_vfs.cpp
        runtime/tests/test_vk_host.cpp
        runtime/tests/fixtures/sample_guest/dispatch_table.cpp
        runtime/tests/fixtures/sample_guest/guest_layout.cpp
        runtime/tests/fixtures/sample_guest/shard_0000.cpp
    )
    target_include_directories(redshell_tests PRIVATE runtime/tests)
    target_compile_definitions(redshell_tests PRIVATE
        REDSHELL_HLE_IMPORTS="${CMAKE_CURRENT_SOURCE_DIR}/runtime/hle/imports.txt")
    target_link_libraries(redshell_tests PRIVATE redshell_hle redshell_host OpenSSL::Crypto GTest::gtest_main)
    include(GoogleTest)
    gtest_discover_tests(redshell_tests)
endif()

if(REDSHELL_GENERATED_DIR)
    # Builds the lifted game as `redshell_guest` and links a small checker against it.
    add_subdirectory(${REDSHELL_GENERATED_DIR} ${CMAKE_BINARY_DIR}/guest)
    add_executable(redshell_guest_check runtime/tools/guest_check.cpp)
    target_link_libraries(redshell_guest_check PRIVATE redshell_guest)

    # Headless boot (optionally rendering offscreen) and the windowed player. Exported
    # symbols let diagnostics name guest frames.
    add_library(redshell_session STATIC runtime/tools/boot_session.cpp)
    target_include_directories(redshell_session PUBLIC runtime/tools)
    target_link_libraries(redshell_session PUBLIC redshell_guest redshell_hle redshell_host)
    target_compile_options(redshell_session PRIVATE ${REDSHELL_WARNINGS})
    if(REDSHELL_GUEST_PROFILE)
        # The window, renderer and separate tool entry points lack matching headless profiles.
        foreach(target redshell_guest redshell_hle redshell_session)
            target_compile_options(${target} PRIVATE "-fprofile-instr-use=${REDSHELL_GUEST_PROFILE}")
        endforeach()
    endif()
    foreach(tool redshell_boot redshell_play)
        add_executable(${tool} runtime/tools/${tool}.cpp)
        target_link_libraries(${tool} PRIVATE redshell_session)
        target_compile_options(${tool} PRIVATE ${REDSHELL_WARNINGS})
        # Windows diagnostics name frames from unwind data and the function table, and an
        # exported symbol per lifted function would overflow the PE export table.
        if(NOT WIN32)
            set_target_properties(${tool} PROPERTIES ENABLE_EXPORTS ON)
        endif()
    endforeach()
    target_link_libraries(redshell_boot PRIVATE OpenSSL::Crypto)
endif()
