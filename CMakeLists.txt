cmake_minimum_required(VERSION 3.28)

# On macOS, rockbottom + maya build with Homebrew GCC — the same toolchain
# maya's own CI uses (macos-gcc / g++-14). If the user hasn't picked a compiler
# and the default is Apple Clang (which CMake won't accept for cxx_std_26),
# steer to Homebrew's newest g++ so a plain `cmake -B build` just works. The
# Apple SDK headers parse under GCC thanks to the _Static_assert shim in
# src/core/platform/darwin/mach_util.hpp.
if(APPLE AND NOT DEFINED CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
    file(GLOB _rb_gxx /opt/homebrew/bin/g++-1[0-9] /usr/local/bin/g++-1[0-9])
    list(SORT _rb_gxx ORDER DESCENDING)
    if(_rb_gxx)
        list(GET _rb_gxx 0 _rb_gxx0)
        set(CMAKE_CXX_COMPILER "${_rb_gxx0}" CACHE FILEPATH "Homebrew g++ for macOS" FORCE)
    endif()
endif()

# macOS DEPLOYMENT FLOOR. A published `rb` must launch on the Macs people
# actually run, not only the one it was linked on. Without this, the linker
# stamps a minimum-macOS load command equal to the BUILDER's SDK (the CI runner
# is macos-14), and dyld then refuses the binary on macOS 12/13 with
# "built for newer version of macOS" — before main(), the exact class of
# build-host-leak the standalone story exists to prevent. 11.0 (Big Sur) is the
# oldest release still seen in the wild and the first Apple-Silicon macOS, so it
# is the honest floor for a universal-enough arm64 build. Override with
# -DCMAKE_OSX_DEPLOYMENT_TARGET=... for a narrower target.
if(APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING
        "Oldest macOS the published rb must run on" FORCE)
endif()

# The deployment floor above is only HALF the story: GCC emits the
# -mmacosx-version-min load command from CMAKE_OSX_DEPLOYMENT_TARGET only when
# CMake also resolved a sysroot. That check lives just after project(), because
# CMake does not populate CMAKE_OSX_SYSROOT until the compiler is configured.

# The ONE place the version is written. `rb --version`, the generated
# core/version.hpp, the release asset names and the git tag all derive from it;
# nothing else hardcodes a version string.
project(rockbottom VERSION 0.8.0 LANGUAGES CXX)

# NOTE on the macOS deployment floor: the CMAKE_OSX_DEPLOYMENT_TARGET default
# above is what makes the linker stamp a -mmacosx-version-min load command, so a
# published `rb` launches on older Macs than the one it was built on. Whether
# that actually happened is not something to guess at configure time — an
# earlier version of this file FATAL_ERROR'd on an empty CMAKE_OSX_SYSROOT, but
# that variable is a toolchain-specific proxy (Homebrew GCC finds the SDK via
# its own -isysroot autodetection and legitimately leaves the CMake variable
# empty, which is exactly how every release before this one built). The
# authoritative check is cmake/assert_standalone.cmake, which runs POST-BUILD
# and inspects the real load command in the actual binary; it fails the build
# with a precise message if the floor is missing. That is the right place for
# it, so there is no configure-time guard here.

# rockbottom targets the same modern standard maya uses.
#
# MSVC: CMake has no cxx_std_26 for cl yet, so ask for 23 here; maya's
# INTERFACE options add /std:c++latest (plus /utf-8 and the conforming
# preprocessor) to every target that links it, which is what actually makes
# rb's TUs C++26 under cl — the same arrangement maya's own MSVC CI uses.
if(MSVC)
    set(CMAKE_CXX_STANDARD 23)
else()
    set(CMAKE_CXX_STANDARD 26)
endif()
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# C++26 IS A HARD FLOOR NOW, and this block used to soften it.
#
# It used to fall back to C++23 when CMake didn't advertise cxx_std_26 (Ubuntu
# 24 LTS ships CMake 3.28, which mishandles the feature — issue #1). That was
# right when maya was self-contained. It isn't any more: maya's runtime is jaal,
# and jaal needs real C++26 (structured-binding packs) to expand a Cmd/Sub's
# effect rows. At C++23 the fallback didn't produce a slower build, it produced
# a wall of template errors inside jaal's variadics.
#
# So keep the CMake-version workaround (probe the FLAG, not CMake's feature
# list — maya::app does the same, see its MAYA_APP_STD_FLAG) but drop the
# downgrade: if the compiler genuinely can't do C++26, say so here, in one
# line, instead of letting it fail 2000 lines deep in a header.
if(NOT MSVC AND NOT "cxx_std_26" IN_LIST CMAKE_CXX_COMPILE_FEATURES)
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag("-std=c++2c" RB_HAS_CXX2C)
    if(NOT RB_HAS_CXX2C)
        message(FATAL_ERROR
            "rockbottom needs C++26: maya's runtime (jaal) uses structured-binding "
            "packs (P1061), which ${CMAKE_CXX_COMPILER_ID} "
            "${CMAKE_CXX_COMPILER_VERSION} does not accept. "
            "P1061 landed in GCC 16 and Clang 22 — use one of those.")
    endif()
    # CMake won't add the flag from CMAKE_CXX_STANDARD it doesn't know about,
    # so add it directly. Applies to our targets; maya::app carries its own.
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-std=c++2c>)
    message(STATUS "rockbottom: CMake ${CMAKE_VERSION} doesn't advertise "
                   "cxx_std_26 — passing -std=c++2c directly.")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(WARNING
        "rockbottom on macOS is built + tested with Homebrew GCC (like maya's CI). "
        "Apple/LLVM Clang here uses a libc++ that lacks std::move_only_function, "
        "which maya requires. Install it with `brew install gcc` and configure "
        "with `-DCMAKE_CXX_COMPILER=g++-15` (or set CXX).")
endif()

# ── maya (vendored as a git submodule) ───────────────────────────────────────
# We only want the library + maya::app, not maya's own examples/tests/fuzzers.
set(MAYA_BUILD_APP      ON  CACHE BOOL "" FORCE)
set(MAYA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(MAYA_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
set(MAYA_BUILD_FUZZERS  OFF CACHE BOOL "" FORCE)

# PORTABILITY FLOOR (issue #9). maya defaults MAYA_NATIVE_TUNING=ON, which bakes
# `-march=native -mtune=native` into the object files. That is correct for a
# from-source local build, but FATAL for a published binary: the release CI
# runner is a modern Xeon/EPYC with AVX2/AVX-512, so a native-tuned `rb` emits
# instructions that #UD (illegal instruction) on any older CPU — e.g. the
# reporter's Celeron J6413 (Tremont, no AVX). RB_STANDALONE already promises
# "runs on any host of its OS"; static glibc linkage alone doesn't deliver that
# if the ISA is baked to the builder's. So whenever we build the portable
# binary, force maya onto its safe compiler-default baseline (-march=x86-64 /
# armv8-a), which every x86-64 and every arm64 chip executes.
#
# We read the option's default here (RB_STANDALONE is declared further down, but
# its ON default is the release default) — a from-source build that explicitly
# passes -DRB_STANDALONE=OFF opts back into native tuning and full performance.
option(RB_STANDALONE "Statically link so `rb` runs on any host of its OS" ON)
if(RB_STANDALONE)
    set(MAYA_NATIVE_TUNING OFF CACHE BOOL "" FORCE)
    message(STATUS "rockbottom: portable build — maya native tuning disabled "
                   "(-march baseline) so `rb` runs on older CPUs")
endif()

# WINDOWS/MSVC STANDALONE = the STATIC C runtime (/MT). The default /MD makes
# rb.exe import vcruntime140.dll + the UCRT api-sets, i.e. "install the VC++
# redistributable first" — the Windows spelling of the libstdc++ build-host
# leak described below. This must be set BEFORE maya is added: every object
# in one link has to agree on the runtime (LNK2038 otherwise), and maya's
# library is compiled in this same build.
if(MSVC AND RB_STANDALONE)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Windows 10 is the API floor for the whole build (rb's GetIfTable2 /
# ProcessCommandLineInformation / WDDM 2 GPU counters, and the runtime's
# ConPTY). The Windows SDK already defaults to the newest version; MinGW's
# headers default lower and would hide those declarations. Directory-scoped
# and before maya, so every target compiles against the same floor.
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00 NTDDI_VERSION=0x0A000006)
endif()

if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/maya/CMakeLists.txt")
    message(FATAL_ERROR
        "maya submodule missing — run: git submodule update --init --recursive")
endif()
# rb -> maya -> jaal: we link maya::app and include <maya/...> only. maya owns
# its jaal submodule (and fails configure itself if it's missing), so nothing
# here names jaal. Link maya::app, never jaal::jaal.
#
# SYSTEM makes every header under maya (jaal included) a system include, so
# -Werror polices our code only and template errors stay short.
add_subdirectory(third_party/maya SYSTEM)

# ── version ─────────────────────────────────────────────────────────────────
# Generate core/version.hpp from the project() version above, into the build
# tree. Both the app and the tests add ${CMAKE_CURRENT_BINARY_DIR} to their
# include path, so `#include "core/version.hpp"` resolves to the generated file
# and a stale hand-edited copy can never shadow it.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/version.hpp.in"
    "${CMAKE_CURRENT_BINARY_DIR}/core/version.hpp"
    @ONLY)

# ── rockbottom ──────────────────────────────────────────────────────────────
# The sampler is split into an OS-agnostic core (orchestration + verdict) and a
# per-platform backend. Exactly ONE backend compiles, chosen here by the host
# OS; adding an OS means adding a platform/<os>/ directory and a branch below.
# Termux reports CMAKE_SYSTEM_NAME as "Android", but it is Linux underneath
# (procfs, sysfs, the same syscalls) — so the Linux backend serves it directly.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Android")
    set(RB_PLATFORM_DIR src/core/platform/linux)
    file(GLOB RB_PLATFORM_SRC CONFIGURE_DEPENDS ${RB_PLATFORM_DIR}/*.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    set(RB_PLATFORM_DIR src/core/platform/darwin)
    file(GLOB RB_PLATFORM_SRC CONFIGURE_DEPENDS ${RB_PLATFORM_DIR}/*.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    set(RB_PLATFORM_DIR src/core/platform/windows)
    file(GLOB RB_PLATFORM_SRC CONFIGURE_DEPENDS ${RB_PLATFORM_DIR}/*.cpp)
else()
    message(FATAL_ERROR
        "rockbottom has no platform backend for '${CMAKE_SYSTEM_NAME}'. "
        "Supported: Linux, Android (Termux), Darwin (macOS), Windows.")
endif()
message(STATUS "rockbottom platform backend: ${CMAKE_SYSTEM_NAME} (${RB_PLATFORM_DIR})")

# What the chosen backend needs from the OS, carried by one INTERFACE target
# so the app, the core tests and the bench link exactly the same set.
add_library(rb_platform INTERFACE)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    # host/vm statistics, battery state (IOKit power sources), GPU telemetry.
    target_link_libraries(rb_platform INTERFACE
        "-framework CoreFoundation"
        "-framework IOKit")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    # Every one of these is a system DLL present on every Windows 10+ SKU
    # (Server Core included). wlanapi is deliberately absent: it isn't on
    # Server Core, and a missing static import fails before main().
    target_link_libraries(rb_platform INTERFACE
        advapi32    # registry, SIDs, process tokens
        iphlpapi    # GetIfTable2, GetExtended{Tcp,Udp}Table
        netapi32    # NetUserEnum
        wtsapi32    # sessions, per-process owner SIDs
        pdh         # GPU engine / memory performance counters
        dxgi        # GPU adapter identity
        psapi       # GetPerformanceInfo (forwards to kernel32 on Win7+)
        user32      # EnumWindows / WM_CLOSE for SIGTERM
        ws2_32)     # inet_ntop
endif()

# ── warnings ────────────────────────────────────────────────────────────────
# A tool whose entire job is parsing text it did not write (/proc, sysfs,
# nvidia-smi CSV, SMC blobs) and doing uint64 delta arithmetic on the result
# has no business building without warnings. An INTERFACE library carries the
# flag set so every target — app, tests, bench — gets exactly the same rules
# and none of them can drift.
#
# RB_WERROR promotes them to errors. ON in CI (a new sign-compare must fail the
# build, not scroll past in a log), OFF by default so a user building from
# source on a compiler one version newer than ours is never blocked by a
# cosmetic diagnostic.
option(RB_WERROR "Treat compiler warnings as errors (CI uses this)" OFF)

add_library(rb_warnings INTERFACE)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(rb_warnings INTERFACE
        -Wall -Wextra -Wshadow
        # maya's element DSL is built on aggregate initialisation with trailing
        # defaulted members (cached_lines, hash_id, …). Naming every one at every
        # construction site is noise that hides real findings, and the defaults
        # are the point of the design. This is the ONLY -Wextra member we drop.
        -Wno-missing-field-initializers)
    # -Wmaybe-uninitialized is GCC's most notorious false-positive: at -O3 it
    # fires from deep inside maya's std::function / std::variant machinery
    # (Element copy) on GCC 14 but not GCC 16, blaming a header we don't own and
    # can't fix. It is an optimizer heuristic, not a soundness check — the real
    # uninitialized-read detection is ASan/UBSan in CI, which is exact. Drop just
    # this one so a legitimate build isn't held hostage to a compiler-version
    # quirk in a vendored dependency.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_compile_options(rb_warnings INTERFACE -Wno-maybe-uninitialized)
    endif()
    if(RB_WERROR)
        target_compile_options(rb_warnings INTERFACE -Werror)
    endif()
elseif(MSVC)
    # cl (and clang-cl). /W4 is cl's -Wall -Wextra. The disabled ones are
    # the conversion family cl reports on every uint64->double / size_t->int
    # in delta arithmetic that the GCC/Clang legs already police with
    # explicit casts, plus C4100 (unused parameter), which cl also raises for
    # the deliberately-ignored arguments of no-op platform collectors.
    target_compile_options(rb_warnings INTERFACE
        /W4 /wd4100 /wd4244 /wd4267 /wd4389)
    if(RB_WERROR)
        target_compile_options(rb_warnings INTERFACE /WX)
    endif()
endif()

# One binary, `rb`: the terminal interface always, the window where RB_GUI is on
# (further down, which also adds the sampler; without it they are added there).
add_executable(rockbottom
    src/main.cpp
    src/tui/main.cpp
)
# maya::app, not maya: `maya` is the view layer + renderer, `maya::app` adds
# the runtime and is what <maya/host/run.hpp> needs to link. The tests below
# that only build Elements still link plain `maya`.
target_link_libraries(rockbottom PRIVATE maya::app rb_warnings rb_platform)
target_include_directories(rockbottom PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# Windows: `rb --tray`, the notification-area companion (src/tray/). App-only,
# so it rides on the executable rather than on rb_platform: the tests and the
# bench never draw an icon. shell32 = Shell_NotifyIcon, gdi32 = the icon DIB.
if(WIN32)
    target_sources(rockbottom PRIVATE src/tray/win_tray.cpp)
    target_link_libraries(rockbottom PRIVATE shell32 gdi32 user32)
endif()

# macOS: `rb --tray`, the menu-bar extra. The AppKit half is Objective-C with
# blocks and ARC, which GCC can't compile, so that ONE file goes through Apple's
# clang and meets the rest of rb at a plain C header (src/tray/mac_ui.h). It is
# its own library so none of rockbottom's C++/GCC flags reach it.
#
# Linking AppKit costs the TUI nothing measurable: it lives in the dyld shared
# cache (startup within noise, ~0.25 MB more footprint).
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    if(NOT DEFINED CMAKE_OBJC_COMPILER AND NOT DEFINED ENV{OBJC})
        set(CMAKE_OBJC_COMPILER /usr/bin/clang CACHE FILEPATH "Apple clang, for the AppKit half of the tray")
    endif()
    enable_language(OBJC)
    add_library(rb_mac_ui OBJECT src/tray/mac_ui.m src/mac/app.m)
    target_compile_options(rb_mac_ui PRIVATE
        -fobjc-arc -Wall -Wextra -Wno-unused-parameter
        -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET})
    if(RB_WERROR)
        # A newer SDK deprecating something must not break an older checkout.
        target_compile_options(rb_mac_ui PRIVATE -Werror -Wno-error=deprecated-declarations)
    endif()
    target_sources(rockbottom PRIVATE src/tray/mac_tray.cpp src/mac/launch.cpp $<TARGET_OBJECTS:rb_mac_ui>)
    target_link_libraries(rockbottom PRIVATE
        "-framework AppKit" "-framework CoreServices" "-framework CoreGraphics" objc)
    configure_file(src/mac/Info.plist.in "${CMAKE_CURRENT_BINARY_DIR}/rb-Info.plist" @ONLY)
    target_link_options(rockbottom PRIVATE "LINKER:-sectcreate,__TEXT,__info_plist,${CMAKE_CURRENT_BINARY_DIR}/rb-Info.plist")
endif()

# Linux: the desktop's side of it. The tray icon and the .desktop file are the
# terminal version's too, and need no library: the bus is spoken over its socket.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(RB_LINUX_DESKTOP src/linux/dbus.cpp src/linux/launch.cpp)
    target_sources(rockbottom PRIVATE ${RB_LINUX_DESKTOP} src/tray/linux_tray.cpp)
endif()

# ── the window: the same core, drawn by mayag (src/gui/) ──────────
# The window. mayag is header-only and shares maya's runtime tree: one runtime
# in the build. On by default (macOS: Metal, Windows: Direct3D 11, Linux:
# Wayland with Vulkan). On Linux it loads the system's Wayland and Vulkan when it
# runs, which a fully static binary can't do: -DRB_GUI=OFF gives that one, for a
# server, and musl's compilers default to it.
set(_rb_gui_default OFF)
if((WIN32 OR CMAKE_SYSTEM_NAME MATCHES "Darwin|Linux") AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/mayag/CMakeLists.txt")
    set(_rb_gui_default ON)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -dumpmachine OUTPUT_VARIABLE _rb_machine ERROR_QUIET)
        if(_rb_machine MATCHES "musl")
            set(_rb_gui_default OFF)
        endif()
    endif()
endif()
option(RB_GUI "Build the window into rb" ${_rb_gui_default})
if(RB_GUI)
    set(MAYAG_JAAL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/maya/third_party/jaal" CACHE PATH "" FORCE)
    set(MAYAG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(MAYAG_BUILD_TESTS    OFF CACHE BOOL "" FORCE)
    set(MAYAG_INSTALL        OFF CACHE BOOL "" FORCE)
    if(WIN32)
        set(MAYAG_WITH_VULKAN OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory(third_party/mayag SYSTEM EXCLUDE_FROM_ALL)

    # Everything but its main(), so the test of it links the same objects.
    add_library(rb_gui_parts OBJECT EXCLUDE_FROM_ALL
        src/gui/pages.cpp
        src/gui/panel.cpp
        src/gui/subjects.cpp
        src/gui/manage.cpp
        src/gui/everything.cpp
        src/gui/about.cpp
        src/gui/look.cpp
        src/core/sampler.cpp
        src/core/verdict.cpp
        ${RB_PLATFORM_SRC}
    )
    target_link_libraries(rb_gui_parts PUBLIC mayag::mayag rb_warnings rb_platform)
    target_include_directories(rb_gui_parts PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
    # core/ asks <maya/platform/detect.hpp> which OS this is, and look.cpp reads
    # maya's colour schemes, which are constants; nothing of maya links.
    target_include_directories(rb_gui_parts SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/maya/include")
    set_target_properties(rb_gui_parts PROPERTIES CXX_SCAN_FOR_MODULES OFF)
    # These describe what to draw, about once a second; the drawing itself is
    # compiled into main.cpp. -O3 doubled the time to build them for nothing.
    if(NOT MSVC)
        set_source_files_properties(src/gui/pages.cpp src/gui/panel.cpp src/gui/subjects.cpp src/gui/manage.cpp src/gui/everything.cpp src/gui/about.cpp src/gui/look.cpp tests/gui_manage_test.cpp
            PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:-O1>")
    endif()
    if(NOT MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        target_link_options(rb_gui_parts PUBLIC -static-libstdc++ -static-libgcc)
    endif()
    if(WIN32)
        target_compile_definitions(rb_gui_parts PUBLIC _CRT_SECURE_NO_WARNINGS)
        if(MSVC)
            target_compile_options(rb_gui_parts PUBLIC /wd4702)   # raised inside mayag's templates by the optimiser
        endif()
    endif()

    target_compile_definitions(rb_gui_parts PUBLIC RB_HAS_GUI=1)
    target_sources(rockbottom PRIVATE src/gui/main.cpp)
    target_link_libraries(rockbottom PRIVATE rb_gui_parts)

    # Clicks and keys through the real host, without a window.
    add_executable(rb_gui_tests EXCLUDE_FROM_ALL tests/gui_manage_test.cpp)
    target_link_libraries(rb_gui_tests PRIVATE rb_gui_parts)
    set_target_properties(rb_gui_tests PROPERTIES CXX_SCAN_FOR_MODULES OFF)
else()
    target_sources(rockbottom PRIVATE src/core/sampler.cpp src/core/verdict.cpp ${RB_PLATFORM_SRC})
    target_compile_definitions(rockbottom PRIVATE RB_HAS_GUI=0)
endif()

# rockbottom uses zero C++ modules (no `import`, no module units), but CMake >=
# 3.28 turns ON `import std`-style module dependency SCANNING by default for any
# C++20+ target under Ninja. That scan runs each TU through GCC's -fmodules-ts /
# -fdeps-format=p1689r5 preprocessor, and on GCC 15 + the macOS 15/26 SDK that
# path fails to compile <cstring> (`rsize_t`/`memset_s` in _string.h are gated
# behind __STDC_WANT_LIB_EXT1__ the module scanner doesn't set) — a spurious
# build break for a project with no modules at all. Turn scanning off; it is
# pure overhead here and the source of the failure. Same for the other targets.
set_target_properties(rockbottom PROPERTIES CXX_SCAN_FOR_MODULES OFF)

# The binary is `rb` — short, one hand, the way you'll actually type it.
set_target_properties(rockbottom PROPERTIES OUTPUT_NAME rb)

# ── standalone linking ────────────────────────────────────────────
# We promise "standalone binary — no build, no deps". Getting there took three
# separate bugs, all the same shape: the published artifact depended on
# something that existed on the BUILD machine and nowhere else.
#
#   1. macOS/libstdc++. GCC links its OWN libstdc++, so v0.1.0's mac build
#      referenced /opt/homebrew/opt/gcc@14/lib/gcc/14/libstdc++.6.dylib and
#      died in dyld before main() on every machine but the runner's.
#
#   2. Linux/libstdc++. The quieter version of the same bug: the binary ran
#      only where the system libstdc++ was at least as new as the builder's.
#
#   3. Linux/GLIBC SYMBOL VERSIONS — the one that survived the first fix.
#      -static-libstdc++ leaves *glibc itself* dynamic, and the linker stamps
#      in the version tag of whatever glibc it built against. Built on
#      ubuntu-latest (glibc 2.39) the artifact demanded GLIBC_2.29 through
#      2.38, so on a stable enterprise host it aborted with a wall of
#      "version `GLIBC_2.xx' not found (required by rb)" — before main(),
#      with no hint that the download simply wasn't built for that machine.
#      A binary is not portable because it avoided libstdc++; it is portable
#      when it needs NO versioned symbol from the host at all.
#
# So on Linux: link EVERYTHING statically. `rb` reads /proc and issues
# syscalls — the kernel ABI is stable in a way the glibc symbol table is not,
# so a static image is the right shape for this program. On macOS full static
# linking is unsupported (no crt0.o, Apple ships no libc.a), so there we do the
# most that platform allows: static libstdc++/libgcc, with libSystem dynamic.
#
# The published Linux release goes one step further and links musl instead of
# glibc (built in Alpine — see .github/workflows). glibc actively resists
# static linking: `-static` still stamps in versioned GLIBC_2.xx imports and
# GNU ld silently downgrades a missing static lib to the dynamic one, which is
# exactly how (3) shipped. musl is built to link statically, so the release
# ELF has no interpreter, no versioned imports, and no glibc version floor.
# This CMake path is libc-agnostic: it produces a correct static binary under
# either libc, and the musl choice lives entirely in the release workflow.
#
# ONE BEHAVIOURAL CONSEQUENCE, handled in sys_util.hpp: a static libc (glibc
# OR musl) cannot dlopen glibc NSS modules, so getpwuid() sees only
# /etc/passwd and directory (LDAP/AD/SSSD) accounts would render as bare
# numeric uids. user_of() falls back to the system's own `getent` for exactly
# that case — see the comment there before touching either half of this.
#
# Defaults ON so a plain `cmake -B build` yields a binary you can hand to
# someone. Turn it OFF for a distro package, where linking against the system
# libraries is the correct behaviour.
# NOTE: the option() itself is declared earlier (next to the maya block, so the
# portability-floor logic can read it); this is just where we act on it.
#
# WHICH COMPILERS MAY LINK STANDALONE: GCC anywhere, Clang on Linux only.
#
# This used to demand GCC unconditionally. That was right when the floor was
# GCC, but jaal needs C++26 structured binding packs (P1061), which means
# GCC 16+ or Clang 22+ — and alpine:edge, where the musl releases are built,
# ships g++ 15 and clang 22. So the only toolchain on that image that can
# compile us at all is Clang, and refusing it refused the musl release.
#
# Clang 22 was checked against the thing that actually matters: `-static
# -no-pie` emits a classic static ELF ("statically linked", no PT_DYNAMIC, no
# interpreter), which is exactly what assert_standalone.cmake demands, and the
# resulting rb passes --selfcheck and rb_tests.
#
# macOS stays GCC-only, and that is a measured constraint rather than inertia:
# Apple Clang's libc++ has no std::move_only_function, which maya requires, so
# a Clang build there does not compile — see the warning earlier in this file.
#
# WINDOWS: MSVC gets the static CRT from CMAKE_MSVC_RUNTIME_LIBRARY (set
# above, before maya, because it must apply to every object in the link) and
# the system DLLs stay dynamic — they are the OS. A MinGW toolchain (used for
# local cross-checks, not releases) links its C++ runtime and winpthreads
# statically with -static, or rb.exe would need libc++.dll / libstdc++-6.dll.
if(RB_STANDALONE AND CMAKE_SYSTEM_NAME STREQUAL "Windows")
    if(NOT MSVC)
        target_link_options(rockbottom PRIVATE -static)
    endif()
elseif(RB_STANDALONE AND (CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
                      OR (CMAKE_SYSTEM_NAME STREQUAL "Linux"
                          AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")))
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND RB_GUI)
        # With the window, all but glibc is linked in: it opens the graphics
        # driver, which brings the system's glibc along.
        target_link_options(rockbottom PRIVATE -static-libstdc++ -static-libgcc)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # -no-pie is load-bearing, not cosmetic. Modern GCC (Alpine edge's
        # gcc 15, recent Debian/Ubuntu) defaults to -fPIE -pie, so a bare
        # `-static` yields a *static-PIE* ELF: it still carries a PT_DYNAMIC
        # segment for self-relocation, which `file` reports as
        # "dynamically linked" and assert_standalone.cmake rejects. Forcing
        # -no-pie produces a classic, non-relocatable static ELF with no
        # dynamic segment and no interpreter — unambiguously standalone.
        target_link_options(rockbottom PRIVATE -static -no-pie)
    else()
        target_link_options(rockbottom PRIVATE -static-libstdc++ -static-libgcc)
        # Stamp the deployment floor EXPLICITLY.
        #
        # CMAKE_OSX_DEPLOYMENT_TARGET is set to 11.0 at the top of this file,
        # but CMake only translates it into a -mmacosx-version-min flag when it
        # also resolved CMAKE_OSX_SYSROOT — and Homebrew GCC finds the SDK via
        # its own -isysroot autodetection, legitimately leaving that variable
        # empty. The result: no version-min flag on the link line, so the
        # linker stamps the BUILDER's SDK instead (LC_BUILD_VERSION minos 14.0
        # on the macos-14 runner), and dyld then refuses the published binary
        # on macOS 12/13 with "built for newer version of macOS" — before
        # main(), which is exactly the build-host leak the standalone story
        # exists to prevent.
        #
        # assert_standalone.cmake catches it post-link (that is how this was
        # found), but catching it is not fixing it. Passing the flag directly
        # removes the dependency on a variable that a valid toolchain is
        # entitled to leave empty.
        if(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
            target_compile_options(rockbottom PRIVATE
                -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET})
            target_link_options(rockbottom PRIVATE
                -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET})
        endif()
    endif()
elseif(RB_STANDALONE)
    # RB_STANDALONE is ON but the compiler is neither GCC nor Linux Clang, so
    # NONE of the static link flags above were applied and the binary will
    # silently depend on the build host's C++ runtime. That is the precise
    # failure the standalone promise exists to prevent, so refuse to pretend —
    # fail configure with a pointer to the fix rather than emit a non-portable
    # "standalone" build.
    message(FATAL_ERROR
        "RB_STANDALONE=ON needs GCC on this platform (got ${CMAKE_CXX_COMPILER_ID} "
        "on ${CMAKE_SYSTEM_NAME}). maya needs std::move_only_function, which "
        "Apple Clang's libc++ lacks. Install Homebrew gcc / g++-14 and pass "
        "-DCMAKE_CXX_COMPILER=g++-14, or build a system-linked binary with "
        "-DRB_STANDALONE=OFF. (On Linux, Clang 22+ is supported.)")
endif()

# Strip the Release binary. Unstripped, `rb` is ~33MB (94% debug symbols); the
# kernel mmaps the image at exec and pages in a lot of that on a cold start.
# Stripping drops it to ~2MB, cutting page-in / load latency at launch — the
# thing a system monitor is judged on. Single-config generators (Make/Ninja)
# read CMAKE_BUILD_TYPE; multi-config (Xcode/VS) use the per-config genexp.
# MSVC never embeds debug info in a Release .exe (it goes to a .pdb, and only
# with /DEBUG), so there is nothing to strip there.
if(NOT MSVC AND CMAKE_STRIP AND
   (CMAKE_BUILD_TYPE STREQUAL "Release" OR CMAKE_BUILD_TYPE STREQUAL "MinSizeRel"))
    set_target_properties(rockbottom PROPERTIES LINK_FLAGS_RELEASE "-s")
    # Also strip via a post-build step so an already-linked binary gets trimmed
    # even when the linker flag is a no-op on this toolchain.
    add_custom_command(TARGET rockbottom POST_BUILD
        COMMAND "${CMAKE_STRIP}" "$<TARGET_FILE:rockbottom>"
        COMMENT "Stripping rb for a faster cold start"
        VERBATIM)
endif()

# POST-BUILD STANDALONE ASSERTION. The link flags above REQUEST a standalone
# binary; this proves the linker actually produced one, at build time, so a
# local `cmake --build` fails as loudly as CI would.
#
# Why it's needed: GNU ld treats a MISSING static library as a warning, not an
# error, and silently falls back to the dynamic variant. So `-static` can
# "succeed" and still emit a dynamic binary that runs on the build host and
# nowhere older — the exact trap that shipped three broken releases. The check
# runs on every RB_STANDALONE build (script lives in cmake/assert_standalone.*)
# and is a no-op for -DRB_STANDALONE=OFF, where dynamic linkage is intended.
if(RB_STANDALONE)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(_rb_os Linux)
        set(_rb_promise "is fully static (standalone)")
        if(RB_GUI)
            set(_rb_os LinuxWindow)
            set(_rb_promise "needs only glibc (standalone)")
        endif()
        add_custom_command(TARGET rockbottom POST_BUILD
            COMMAND "${CMAKE_COMMAND}"
                    "-DRB_BIN=$<TARGET_FILE:rockbottom>"
                    -DRB_OS=${_rb_os}
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/assert_standalone.cmake"
            COMMENT "Verifying rb ${_rb_promise}"
            VERBATIM)
    elseif(APPLE)
        add_custom_command(TARGET rockbottom POST_BUILD
            COMMAND "${CMAKE_COMMAND}"
                    "-DRB_BIN=$<TARGET_FILE:rockbottom>"
                    -DRB_OS=Darwin
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/assert_standalone.cmake"
            COMMENT "Verifying rb links only OS libraries (standalone)"
            VERBATIM)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
        # The import table is read with the toolchain's own dumper: MSVC's
        # link.exe /dump (dumpbin, without needing dumpbin on PATH), or the
        # MinGW toolchain's objdump.
        if(MSVC)
            set(_rb_dump "${CMAKE_LINKER}")
        else()
            set(_rb_dump "${CMAKE_OBJDUMP}")
        endif()
        add_custom_command(TARGET rockbottom POST_BUILD
            COMMAND "${CMAKE_COMMAND}"
                    "-DRB_BIN=$<TARGET_FILE:rockbottom>"
                    -DRB_OS=Windows
                    "-DRB_DUMP=${_rb_dump}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/assert_standalone.cmake"
            COMMENT "Verifying rb.exe imports only Windows system DLLs (standalone)"
            VERBATIM)
    endif()
endif()

install(TARGETS rockbottom RUNTIME DESTINATION bin)

# ── tests ──────────────────────────────────────────────────
# Headless render assertions for the widgets whose bugs are invisible to a
# compiler — column alignment, cluster labelling. They render the REAL widget
# onto a real canvas and inspect the resulting cells, so a layout regression
# fails the build instead of shipping. Registered with CTest so `ctest` runs
# them; gated on BUILD_TESTING (CMake's standard, default ON) so a distro
# package can configure with -DBUILD_TESTING=OFF and skip building them.
include(CTest)   # defines BUILD_TESTING (default ON) and calls enable_testing()
add_executable(rb_tests EXCLUDE_FROM_ALL tests/core_grid_test.cpp)
target_link_libraries(rb_tests PRIVATE maya rb_warnings)
target_include_directories(rb_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(rb_tests PROPERTIES CXX_SCAN_FOR_MODULES OFF)

# The budgeted home-directory scanner. Header-only, so it needs no platform
# sources — it just walks a real tree and asserts that every budget (deadline,
# file cap, cancellation) actually bounds it. Links maya only for its platform
# detection header (and, under MSVC, the language flags that come with it).
add_executable(rb_scan_tests EXCLUDE_FROM_ALL tests/home_scan_test.cpp)
target_link_libraries(rb_scan_tests PRIVATE maya rb_warnings)
set_target_properties(rb_scan_tests PROPERTIES CXX_SCAN_FOR_MODULES OFF)
# cxx_std_26 fallbacks removed: see the hard-floor block at the top of this
# file. Every target here gets C++26 from CMAKE_CXX_STANDARD (or the
# -std=c++2c added there on an old CMake).

# ── core logic tests ────────────────────────────────────────────────────────
# The PURE layers: units, the filter query language, row ordering, and the
# verdict engine. These are plain functions over PODs, so they need no canvas
# — but they are the highest-consequence code in the tree (the verdict is the
# sentence every user reads first), which is exactly why they get pinned here.
# They link the platform backend because judge() is a Sampler member.
add_executable(rb_core_tests EXCLUDE_FROM_ALL
    tests/core_logic_test.cpp
    src/core/sampler.cpp
    src/core/verdict.cpp
    ${RB_PLATFORM_SRC}
    ${RB_LINUX_DESKTOP}
)
target_link_libraries(rb_core_tests PRIVATE maya rb_warnings rb_platform)
target_include_directories(rb_core_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(rb_core_tests PROPERTIES CXX_SCAN_FOR_MODULES OFF)

if(BUILD_TESTING)
    # Build the test binary as part of the default `all` target when testing is
    # enabled, so a plain `cmake --build . && ctest` works without a separate
    # `make rb_tests` step. (EXCLUDE_FROM_ALL above keeps it out of `all` only
    # when testing is off.)
    set_target_properties(rb_tests PROPERTIES EXCLUDE_FROM_ALL OFF)
    add_test(NAME rb_render_grid COMMAND rb_tests)
    set_tests_properties(rb_render_grid PROPERTIES
        LABELS "unit;render"
        TIMEOUT 120)

    set_target_properties(rb_core_tests PROPERTIES EXCLUDE_FROM_ALL OFF)
    add_test(NAME rb_core_logic COMMAND rb_core_tests)
    set_tests_properties(rb_core_logic PROPERTIES
        LABELS "unit;logic"
        TIMEOUT 120)

    # Scans /etc (small, present everywhere, and readable unprivileged); on
    # Windows the test's own default, %SystemRoot%\System32\drivers.
    set_target_properties(rb_scan_tests PROPERTIES EXCLUDE_FROM_ALL OFF)
    if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
        add_test(NAME rb_home_scan COMMAND rb_scan_tests)
    else()
        add_test(NAME rb_home_scan COMMAND rb_scan_tests /etc)
    endif()
    set_tests_properties(rb_home_scan PROPERTIES
        LABELS "unit;collectors"
        TIMEOUT 120)

    # --selfcheck drives the REAL per-platform collectors headlessly and
    # asserts the collected data is sane. It was previously reachable only
    # through hand-written CI shell steps, which meant `ctest` — what a distro
    # packager actually runs — exercised zero collector code. Registering it
    # here makes the one test that touches /proc, sysctl and libproc part of
    # the standard suite on every machine that builds rockbottom.
    add_test(NAME rb_selfcheck COMMAND rockbottom --selfcheck)
    set_tests_properties(rb_selfcheck PROPERTIES
        LABELS "integration;collectors"
        TIMEOUT 120)

    # The macOS menu-bar panel, drawn from a real sample into PNGs: covers the
    # sampler bridge and every drawing path without a click or a visible window.
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        add_test(NAME rb_tray_render COMMAND rockbottom "--tray-render=${CMAKE_CURRENT_BINARY_DIR}")
        set_tests_properties(rb_tray_render PROPERTIES LABELS "integration;tray" TIMEOUT 60)
    endif()

    # Every page of the window, laid out and drawn from a real sample, on no screen.
    if(RB_GUI)
        set_target_properties(rb_gui_tests PROPERTIES EXCLUDE_FROM_ALL OFF)
        add_test(NAME rb_gui_manage COMMAND rb_gui_tests)
        set_tests_properties(rb_gui_manage PROPERTIES LABELS "unit;gui" TIMEOUT 120)
        add_test(NAME rb_gui_render COMMAND rockbottom --png "${CMAKE_CURRENT_BINARY_DIR}" --samples 4)
        set_tests_properties(rb_gui_render PROPERTIES LABELS "integration;gui" TIMEOUT 120)
    endif()

    # rb -> maya -> jaal: rb never names jaal in code or in the build.
    add_test(NAME rb_layering
             COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR}
                     -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/lint/layering.cmake)
    set_tests_properties(rb_layering PROPERTIES LABELS "lint")
endif()

# ── render bench ────────────────────────────────────────────
# Headless per-frame cost breakdown: builds one synthetic Snapshot and loops
# view()+render_tree at a chosen pty size, timing each phase. This is how we
# localise the super-linear-with-area cost the pty benchmark only detects.
# Not built by default; `make rb_render_bench`.
add_executable(rb_render_bench EXCLUDE_FROM_ALL
    tests/render_bench.cpp
    src/core/sampler.cpp
    src/core/verdict.cpp
    ${RB_PLATFORM_SRC}
)
# Links maya::app, not maya: the bench builds app.hpp's view(), which pulls in
# maya's runtime for the Cmd/Sub rows.
target_link_libraries(rb_render_bench PRIVATE maya::app rb_warnings rb_platform)
target_include_directories(rb_render_bench PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
set_target_properties(rb_render_bench PROPERTIES CXX_SCAN_FOR_MODULES OFF)
