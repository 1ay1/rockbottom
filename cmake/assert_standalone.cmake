# assert_standalone.cmake — run at build time (cmake -P) to PROVE the freshly
# linked `rb` is actually standalone, not merely requested to be.
#
# The link flags in the top-level CMakeLists ASK for a standalone binary, but
# both toolchains can quietly hand back a dependent one:
#   * GNU ld downgrades a missing static library to a WARNING and falls back to
#     the dynamic variant, so `-static` can emit a dynamic ELF.
#   * Homebrew GCC on macOS can still leave a /opt/homebrew libgcc_s / libstdc++
#     dylib in the load commands despite -static-libgcc/-static-libstdc++.
# Either one ships a binary that runs on the build host and dies on the user's.
# This script turns that into a hard build failure.
#
# Invoked as:  cmake -DRB_BIN=<path> -DRB_OS=<Linux|Darwin|Windows> [-DRB_DUMP=<tool>] -P assert_standalone.cmake

if(NOT DEFINED RB_BIN OR NOT EXISTS "${RB_BIN}")
    message(FATAL_ERROR "assert_standalone: RB_BIN not set or missing (${RB_BIN})")
endif()

# ── Linux with the window: glibc is the system's, everything else is in it ──
if(RB_OS STREQUAL "LinuxWindow")
    find_program(_readelf readelf)
    if(_readelf)
        execute_process(COMMAND "${_readelf}" -d "${RB_BIN}" OUTPUT_VARIABLE _dyn)
        string(REGEX MATCHALL "Shared library: \\[[^]]+\\]" _libs "${_dyn}")
        set(_others "")
        foreach(_l IN LISTS _libs)
            string(REGEX REPLACE "Shared library: \\[([^]]+)\\]" "\\1" _l "${_l}")
            if(NOT _l MATCHES "^(libc|libm|libdl|libpthread|librt|ld-linux[^.]*)\\.so")
                string(APPEND _others " ${_l}")
            endif()
        endforeach()
        if(_others)
            message(FATAL_ERROR "rb needs more than glibc from the system:${_others}")
        endif()
        message(STATUS "standalone OK: rb needs only glibc")
    endif()
    return()
endif()

# ── Linux: must be a static ELF with no interpreter and no versioned glibc ──
if(RB_OS STREQUAL "Linux")
    set(_fail "")

    # 1. `file` must call it statically linked. Portable and toolchain-agnostic.
    find_program(_file file)
    if(_file)
        execute_process(COMMAND "${_file}" "${RB_BIN}"
                        OUTPUT_VARIABLE _f OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(NOT _f MATCHES "statically linked")
            string(APPEND _fail
                "  - not statically linked (-static silently fell back to dynamic?)\n"
                "    file said: ${_f}\n")
        endif()
    endif()

    # 2. A dynamic INTERP program header is the definitive tell: a truly static
    #    binary has none. `readelf -l` is in binutils on every builder.
    find_program(_readelf readelf)
    if(_readelf)
        execute_process(COMMAND "${_readelf}" -l "${RB_BIN}"
                        OUTPUT_VARIABLE _ph OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(_ph MATCHES "INTERP" OR _ph MATCHES "Requesting program interpreter")
            string(APPEND _fail
                "  - has a dynamic-loader INTERP segment (it is not static)\n")
        endif()
    endif()

    # 3. No versioned glibc symbol imports. This is the one that shipped: a
    #    binary can be 'mostly static' yet still demand GLIBC_2.34 from the host
    #    and abort before main() on an older enterprise distro.
    find_program(_objdump objdump)
    if(_objdump)
        execute_process(COMMAND "${_objdump}" -T "${RB_BIN}"
                        OUTPUT_VARIABLE _dt ERROR_QUIET
                        OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REGEX MATCHALL "GLIBC_[0-9.]+" _globs "${_dt}")
        if(_globs)
            list(REMOVE_DUPLICATES _globs)
            list(JOIN _globs " " _globs_j)
            string(APPEND _fail
                "  - imports versioned glibc symbols: ${_globs_j}\n")
        endif()
    endif()

    if(_fail)
        message(FATAL_ERROR
            "rb is NOT standalone on Linux — it will fail on hosts unlike this builder:\n"
            "${_fail}"
            "Fixes: ensure a static glibc/libstdc++ is installed for -static "
            "(e.g. `glibc-static libstdc++-static` on RHEL, or build the "
            "musl/dockcross image), or set -DRB_STANDALONE=OFF for a "
            "system-linked distro package.")
    endif()
    message(STATUS "standalone OK: rb is fully static, no versioned glibc imports")
    return()
endif()

# ── macOS: only OS-provided dylibs, and a low deployment floor ──────────────
if(RB_OS STREQUAL "Darwin")
    set(_fail "")

    # 1. Every linked dylib must live under /usr/lib or /System/Library — the
    #    two directories Apple guarantees on every Mac. Anything under
    #    /opt/homebrew, /usr/local, or a @rpath is a build-host leak that dyld
    #    cannot satisfy on the user's machine.
    find_program(_otool otool)
    if(_otool)
        execute_process(COMMAND "${_otool}" -L "${RB_BIN}"
                        OUTPUT_VARIABLE _L OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REPLACE "\n" ";" _lines "${_L}")
        foreach(_ln IN LISTS _lines)
            string(STRIP "${_ln}" _ln)
            # Skip the header line (the binary's own path) and blank lines.
            if(_ln STREQUAL "" OR _ln MATCHES "${RB_BIN}:")
                continue()
            endif()
            # First token up to the first space/paren is the dylib path.
            string(REGEX MATCH "^[^ (]+" _dylib "${_ln}")
            if(_dylib AND NOT _dylib MATCHES "^/usr/lib/" AND NOT _dylib MATCHES "^/System/Library/")
                string(APPEND _fail "  - links a non-OS library: ${_dylib}\n")
            endif()
        endforeach()
    endif()

    # 2. Deployment floor: the LC_BUILD_VERSION / minos must be <= our target,
    #    so the binary launches on older Macs instead of dyld rejecting it.
    if(_otool)
        execute_process(COMMAND "${_otool}" -l "${RB_BIN}"
                        OUTPUT_VARIABLE _lc OUTPUT_STRIP_TRAILING_WHITESPACE)
        string(REGEX MATCH "minos ([0-9]+\\.[0-9]+)" _m "${_lc}")
        if(CMAKE_MATCH_1)
            if(CMAKE_MATCH_1 VERSION_GREATER "11.0")
                string(APPEND _fail
                    "  - minimum macOS is ${CMAKE_MATCH_1}, above the 11.0 floor "
                    "(set CMAKE_OSX_DEPLOYMENT_TARGET)\n")
            endif()
        endif()
    endif()

    if(_fail)
        message(FATAL_ERROR
            "rb is NOT standalone on macOS — it will fail in dyld on other Macs:\n"
            "${_fail}"
            "Fixes: link with Homebrew GCC + -static-libstdc++ -static-libgcc "
            "(RB_STANDALONE=ON does this), and set CMAKE_OSX_DEPLOYMENT_TARGET.")
    endif()
    message(STATUS "standalone OK: rb links only OS libraries, deploys to macOS 11.0+")
    return()
endif()

# ── Windows: import only DLLs that ship with Windows itself ──────────────────────
# The Windows leak is a C/C++ RUNTIME DLL: /MD links vcruntime140.dll,
# msvcp140.dll and the api-ms-win-crt-* UCRT sets ("install the VC++
# redistributable"); a MinGW toolchain links libc++.dll / libstdc++-6.dll /
# libwinpthread-1.dll. Two checks:
#   1. none of those runtimes appears in the import table, by name;
#   2. every imported DLL exists in this machine's System32 — i.e. it is part
#      of the OS, not something that happened to sit next to the compiler.
# RB_DUMP is link.exe (run as `link /dump /dependents`) or an objdump.
if(RB_OS STREQUAL "Windows")
    if(NOT RB_DUMP OR NOT EXISTS "${RB_DUMP}")
        message(WARNING "assert_standalone: no import dumper (RB_DUMP='${RB_DUMP}'), skipping check")
        return()
    endif()
    get_filename_component(_dname "${RB_DUMP}" NAME_WE)
    string(TOLOWER "${_dname}" _dname)
    if(_dname STREQUAL "link" OR _dname STREQUAL "dumpbin")
        if(_dname STREQUAL "link")
            set(_args /dump /dependents)
        else()
            set(_args /dependents)
        endif()
    else()
        set(_args -p)
    endif()
    execute_process(COMMAND "${RB_DUMP}" ${_args} "${RB_BIN}"
                    OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "assert_standalone: '${RB_DUMP}' failed (${_rc}): ${_err}")
    endif()
    string(REGEX MATCHALL "[A-Za-z0-9_.+-]+\\.[dD][lL][lL]" _dlls "${_out}")
    list(TRANSFORM _dlls TOLOWER)
    list(REMOVE_DUPLICATES _dlls)
    if(NOT _dlls)
        message(FATAL_ERROR "assert_standalone: found no DLL imports in rb.exe — the dumper output was not understood:\n${_out}")
    endif()

    set(_fail "")
    set(_sys "$ENV{SystemRoot}/System32")
    # The UCRT (api-ms-win-crt-*) is part of Windows 10+, rb's floor. A MinGW
    # UCRT toolchain links it by design. An MSVC /MT build statically links
    # its CRT, so for MSVC an api-ms-win-crt import means /MD slipped in.
    if(_dname STREQUAL "link" OR _dname STREQUAL "dumpbin")
        set(_crt_re "^(vcruntime|msvcp|ucrtbase|concrt|vccorlib|api-ms-win-crt-)")
    else()
        set(_crt_re "^(vcruntime|msvcp|ucrtbased|concrt|vccorlib|libstdc\\+\\+|libgcc|libwinpthread|libc\\+\\+|libunwind)")
    endif()
    foreach(_d IN LISTS _dlls)
        if(_d MATCHES "${_crt_re}")
            string(APPEND _fail "  - imports a C/C++ runtime DLL: ${_d}\n")
        elseif(NOT _d MATCHES "^api-ms-win-" AND NOT EXISTS "${_sys}/${_d}")
            string(APPEND _fail "  - imports a DLL that is not part of Windows: ${_d}\n")
        endif()
    endforeach()
    if(_fail)
        message(FATAL_ERROR
            "rb.exe is NOT standalone — it will fail to start on a clean Windows:\n"
            "${_fail}"
            "Fixes: build with RB_STANDALONE=ON (MSVC: static CRT via "
            "CMAKE_MSVC_RUNTIME_LIBRARY; MinGW: -static).")
    endif()
    list(JOIN _dlls " " _dj)
    message(STATUS "standalone OK: rb.exe imports only Windows DLLs: ${_dj}")
    return()
endif()

message(WARNING "assert_standalone: unknown RB_OS='${RB_OS}', skipping check")
