# =============================================================================
# Last modified: 2026-12-12 11:11
# CMakeLists.txt -- Build system for the Facon chess engine
#
# Facon 1.0 -- Oxido
#   - Initial CMake build system. Out-of-source build (build/), Release and
#     Debug configurations, GCC/Clang support, basic flags (-O3/-DNDEBUG
#     release, -O0/-g debug).
#
# Facon 1.2 -- Rojo Vivo
#   - Replaced global -static flag with selective static linking on Windows
#     (only libgcc, libstdc++, winpthread).
#   - Added src/version.rc as a static Windows version resource.
#
# Facon 1.3 -- Yunque
#   - Centralized version management via configure_file. PROJECT_VERSION and
#     FACON_CODENAME in this file are the single source of truth for binary
#     name, startup banner, UCI id name, and Windows version resource. Edit
#     only the two lines marked below to change the version.
#   - Build directories renamed: build -> build-linux for consistency with
#     build-windows.
#   - src/version.rc replaced by src/version.rc.in (template) -- the .rc file
#     is now generated from PROJECT_VERSION at configure time.
#
# Facon 1.4 -- Hoja
#   - Version bumped to 1.4 / "Hoja" for release.
#   - FACON_DEBUG option for diagnostic counters (LMR/NMP attempted/cutoffs,
#     TT cutoffs). Reported via "info string ST:" after each iteration in
#     debug builds. Zero cost in release.
#   - NATIVE option for -march=native (not distributable; opt-in for personal
#     builds).
#   - LTO option (default ON, falls back gracefully if the compiler does not
#     support interprocedural optimization).
#   - dev codename matching with MATCHES "^dev" -- supports any codename
#     starting with "dev" (dev, dev-rc1, dev-NN-*, etc.).
#
# Facon 1.5 -- Espiga
#   - Version bumped to 1.5. Codename "Espiga" for release.
#   - MSVC support removed. The previous MSVC branch was non-functional
#     because bitboard.h uses GCC/Clang builtins (__builtin_popcountll,
#     __builtin_ctzll, __builtin_clzll) directly without wrappers. Keeping
#     dead code gave a false sense of portability. Native Windows builds
#     should use MinGW-w64 (either natively or via cross-compile from
#     Linux). MSVC is now rejected at configure time with FATAL_ERROR.
#   - Added -fomit-frame-pointer to Release builds. Frees %rbp as a
#     general-purpose register in the hot search/eval paths. Measured
#     ~+2.3% NPS over the previous default flag set on Ryzen 7 1700.
#
# Facon 1.6 -- Temple
#   - Version bumped to 1.6. Codename "Temple".
#
# Facon 1.7 -- Filo
#   - Version bumped to 1.7 for the development cycle.
#
# Facon 1.8 -- Cabo
#   - Version bumped to 1.8 for the development cycle.
#   - FACON_SANITIZER cache option selects the Debug-build sanitizers:
#     address (ASan + UBSan; the default, and the previous fixed behavior),
#     thread (ThreadSanitizer, which cannot be combined with ASan) or none.
#   - src/movepick.cpp added to SOURCES: the move pickers, which hand the
#     search its moves one at a time in order of promise.
#   - FACON_DEBUG compiles in the search profile, which replaces the
#     diagnostic counters of 1.4 and their "info string ST:" line; the
#     option's description, its configure message and the build summary
#     (now "Profile") say so. A quick-start entry shows the build.
#   - FACON_DEBUG also compiles in the pruning log and the "precision"
#     command that verifies it; the option's description, the comment
#     above it and its configure message say so.
#   - The comment on FACON_DEBUG says the pruning log keeps the reduction
#     decisions too.
#   - The engine links Threads::Threads: the search runs on a pool of
#     threads (std::thread, std::mutex, std::condition_variable), and before
#     glibc 2.34 the thread functions live in a library of their own
#     (libpthread) that a link without -pthread does not find. On Windows the
#     static winpthread link stays as it was.
#   - src/syzygy.cpp added to SOURCES, the engine's side of the Syzygy
#     tablebases, and with it src/pyrrhic/tbprobe.c, from Pyrrhic, the
#     library that reads them, compiled as C++ (LANGUAGE CXX) with the
#     engine's flags; policy CMP0119 has the compiler told so (-x c++).
#     In the ASan + UBSan builds that file goes without UBSan's alignment
#     check: Pyrrhic reads the tables with unaligned loads.
#   - Codename "Cabo" for the release (FACON_CODENAME): the binary is
#     facon-1.8, and its version string "1.8 - Cabo".
#
# Facon 1.9 -- Vaina
#   - Version bumped to 1.9 for the development cycle.
#   - The Windows version resource takes the executable's name from
#     FACON_OUTPUT_NAME as well (src/version.rc.in), so its OriginalFilename
#     is the name of the file actually built; the comment at its
#     configure_file() says so.
#   - Comment corrections: the ThreadSanitizer entry names the search
#     threads, several of them since the search runs on a pool; Pyrrhic is
#     described by how it is kept -- apart from the engine's own code, under
#     its own license.
#   - src/kpk.cpp added to SOURCES: the king and pawn against king bitbase,
#     which the evaluation reads.
#   - FACON_TUNE option: the tune build, for SPSA tuning of the search's
#     parameters (src/tune.h), which become UCI options there. Its binary
#     and its version string end in "-tune". A quick-start entry shows the
#     build, and the build summary reports the option.
#   - Codename "Vaina" for the release (FACON_CODENAME): the binary is
#     facon-1.9, and its version string "1.9 - Vaina".
#
# QUICK START
# -----------
# Linux (portable binary):
#   mkdir build-linux && cd build-linux
#   cmake .. -DCMAKE_BUILD_TYPE=Release
#   make -j$(nproc)
#
# Linux (optimized for YOUR machine, not distributable):
#   mkdir build-linux && cd build-linux
#   cmake .. -DCMAKE_BUILD_TYPE=Release -DNATIVE=ON
#   make -j$(nproc)
#
# Windows native (MinGW-w64):
#   mkdir build-windows && cd build-windows
#   cmake .. -DCMAKE_BUILD_TYPE=Release
#   cmake --build . --config Release
#
# Windows cross-compile from Linux (MinGW-w64):
#   mkdir build-windows && cd build-windows
#   cmake .. -DCMAKE_TOOLCHAIN_FILE=../cmake/windows-cross.cmake \
#            -DCMAKE_BUILD_TYPE=Release
#   make -j$(nproc)
#
# Debug build with sanitizers (Linux; ASan + UBSan by default):
#   mkdir build-debug && cd build-debug
#   cmake .. -DCMAKE_BUILD_TYPE=Debug                          # ASan + UBSan
#   cmake .. -DCMAKE_BUILD_TYPE=Debug -DFACON_SANITIZER=thread # TSan instead
#   make -j$(nproc)
#
# Search profile (Linux; optimized, with the profile compiled in):
#   mkdir build-profile && cd build-profile
#   cmake .. -DCMAKE_BUILD_TYPE=Release -DFACON_DEBUG=ON
#   make -j$(nproc)
#
# Tune build (Linux; the search's parameters as UCI options, for SPSA):
#   mkdir build-tune && cd build-tune
#   cmake .. -DCMAKE_BUILD_TYPE=Release -DFACON_TUNE=ON
#   make -j$(nproc)
# =============================================================================

cmake_minimum_required(VERSION 3.16)

# A source whose LANGUAGE property names another language than its extension
# -- Pyrrhic's tbprobe.c, built as C++ (SOURCE FILES below) -- is compiled with
# the compiler's flag for that language (-x c++), not left to the extension:
# clang++ compiles a .c file as C++ only with a warning. Policy CMP0119, from
# CMake 3.20; with an older CMake, g++ still compiles it as C++.
if(POLICY CMP0119)
    cmake_policy(SET CMP0119 NEW)
endif()

# =============================================================================
# VERSION -- CHANGE THESE TWO LINES FOR EACH RELEASE
# =============================================================================
# Set PROJECT_VERSION (in project() below) and FACON_CODENAME to taste.
#
# During development, use a codename starting with "dev". The version string
# and binary name then carry that suffix, keeping dev builds distinguishable:
#     FACON_CODENAME = "dev-..."
#       version string = "<version>-<codename>"   (e.g. used in the UCI id)
#       binary name    = "facon-<version>-<codename>"
#
# For a release, use the plain release codename (anything not starting with
# "dev"). The suffix is dropped from the binary and the version string switches
# to the release format:
#     FACON_CODENAME = "<codename>"
#       version string = "<version> - <codename>"
#       binary name    = "facon-<version>"
#
# The rule below ("^dev") is what selects between the two formats, so no other
# line needs editing when moving between development and release.

project(facon VERSION 1.9 LANGUAGES CXX)
set(FACON_CODENAME "Vaina")

# =============================================================================
# VERSION STRING CONSTRUCTION
# =============================================================================

if(FACON_CODENAME MATCHES "^dev")
    set(FACON_VERSION_STRING "${PROJECT_VERSION}-${FACON_CODENAME}")
    set(FACON_OUTPUT_NAME    "facon-${PROJECT_VERSION}-${FACON_CODENAME}")
else()
    set(FACON_VERSION_STRING "${PROJECT_VERSION} - ${FACON_CODENAME}")
    set(FACON_OUTPUT_NAME    "facon-${PROJECT_VERSION}")
endif()

# The tune build (FACON_TUNE, among the options below, given on the command
# line as -DFACON_TUNE=ON) ends both in "-tune": it plays with the search's
# parameters its options set, for SPSA tuning only, and must not be taken
# for the engine. Read here, before the option is declared, because
# version.h is generated just below.
if(FACON_TUNE)
    string(APPEND FACON_VERSION_STRING "-tune")
    string(APPEND FACON_OUTPUT_NAME    "-tune")
endif()

message(STATUS "Version string : ${FACON_VERSION_STRING}")
message(STATUS "Output name    : ${FACON_OUTPUT_NAME}")

# Generate version.h from version.h.in -- included by main.cpp and uci.cpp.
# Never edit the generated version.h directly; edit CMakeLists.txt instead.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/src/version.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/version.h"
    @ONLY
)

# =============================================================================
# OPTIONS
# =============================================================================

option(NATIVE      "Optimize for the current CPU (-march=native). Not distributable." OFF)
option(LTO         "Enable Link Time Optimization. May slow down compilation."        ON)
option(FACON_DEBUG "Compile in the search profile and the pruning log."                OFF)
option(FACON_TUNE  "Make the search's parameters UCI options, for SPSA." OFF)

# FACON_DEBUG compiles in the search profile (SearchProfile, search.h):
# counters of what the search does, printed by "bench" after its results and
# by the "profile" command; and the pruning log (PruneLog, search.h): a
# sample of the search's pruning and reduction decisions, which the
# "precision" command searches again. Both commands exist only in such a
# build. The search visits the same tree with it -- the bench signature does
# not change -- but the compiler arranges the search differently around the
# counters, so the binary is not the release one: it stays OFF for every
# build that plays or is measured for speed.
if(FACON_DEBUG)
    add_compile_definitions(FACON_DEBUG)
    message(STATUS "FACON_DEBUG: enabled (search profile, pruning log)")
endif()

# FACON_TUNE builds the binary an SPSA tuner plays: the search's parameters
# (src/tune.h) are variables there, each one a UCI option, and the "spsa"
# command prints them as the list the tuner starts from. With its options
# at their defaults it searches the same tree as the normal build, a little
# slower (the parameters are read from memory): it stays OFF for every build
# that plays or is measured, the tune aside.
if(FACON_TUNE)
    add_compile_definitions(FACON_TUNE)
    message(STATUS "FACON_TUNE: enabled (search parameters as UCI options)")
endif()

# Sanitizers for Debug builds (Release builds are never instrumented).
#   address -- AddressSanitizer + UndefinedBehaviorSanitizer: memory errors
#              and undefined behavior. The default.
#   thread  -- ThreadSanitizer: data races between the UCI thread and the
#              search threads, and among the search threads themselves.
#              Cannot be combined with ASan.
#   none    -- plain Debug build.
set(FACON_SANITIZER "address" CACHE STRING
    "Sanitizers for Debug builds: address (ASan + UBSan), thread (TSan), none")
set_property(CACHE FACON_SANITIZER PROPERTY STRINGS address thread none)
if(FACON_SANITIZER STREQUAL "address")
    set(FACON_SANITIZE_FLAGS "-fsanitize=address,undefined")
elseif(FACON_SANITIZER STREQUAL "thread")
    set(FACON_SANITIZE_FLAGS "-fsanitize=thread")
elseif(FACON_SANITIZER STREQUAL "none")
    set(FACON_SANITIZE_FLAGS "")
else()
    message(FATAL_ERROR
        "FACON_SANITIZER must be address, thread or none "
        "(got '${FACON_SANITIZER}').")
endif()

# =============================================================================
# C++ STANDARD
# =============================================================================

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# =============================================================================
# DEFAULT BUILD TYPE
# =============================================================================

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
    message(STATUS "No build type specified -- defaulting to Release")
endif()

# =============================================================================
# SOURCE FILES
# =============================================================================

set(SOURCES
    src/main.cpp
    src/bitboard.cpp
    src/board.cpp
    src/movegen.cpp
    src/movepick.cpp
    src/eval.cpp
    src/kpk.cpp
    src/tt.cpp
    src/timeman.cpp
    src/search.cpp
    src/uci.cpp
    src/syzygy.cpp
    src/pyrrhic/tbprobe.c
)

# Pyrrhic (src/pyrrhic/), which reads the Syzygy tablebases, is a library by
# another author, kept apart from the engine's own code, under its own
# license (src/pyrrhic/LICENSE). It is C that also compiles as C++, and is
# built as C++, with the engine's compiler and flags: the project needs no C
# compiler, and the macros the library asks its host for can call the
# engine's inline functions (src/pyrrhic/tbconfig.h). tbprobe.c is the
# library's only file to compile; it includes the other (tbchess.c) itself.
set_source_files_properties(src/pyrrhic/tbprobe.c PROPERTIES LANGUAGE CXX)

# Pyrrhic reads the tables' data with unaligned loads (its read_le_u32() and
# read_le_u16(), and casts of its own): x86-64 executes them, but C and C++
# call them undefined, and UBSan's alignment check reports them. Off for that
# file only, in the ASan + UBSan builds; Facon's own code keeps the check.
if(FACON_SANITIZER STREQUAL "address")
    set_source_files_properties(src/pyrrhic/tbprobe.c PROPERTIES
        COMPILE_OPTIONS "$<$<CONFIG:Debug>:-fno-sanitize=alignment>")
endif()

add_executable(facon ${SOURCES})
set_target_properties(facon PROPERTIES OUTPUT_NAME "${FACON_OUTPUT_NAME}")

# Make the generated version.h visible to all source files.
target_include_directories(facon PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

# The search's threads: Threads::Threads adds what the system needs for
# std::thread and its mutexes and condition variables -- on Linux, -pthread.
find_package(Threads REQUIRED)
target_link_libraries(facon PRIVATE Threads::Threads)

# =============================================================================
# COMPILER FLAGS
# =============================================================================
# Facon supports only GCC and Clang (including MinGW-w64 for Windows builds).
# MSVC is not supported: the source uses GCC/Clang builtins like
# __builtin_popcountll, __builtin_ctzll, and __builtin_clzll directly,
# without MSVC wrappers. Native Windows builds should use MinGW-w64
# (either natively or via cross-compile from Linux).

if(MSVC OR CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(FATAL_ERROR
        "Facon does not support MSVC. Use GCC or Clang on Linux, "
        "or MinGW-w64 on Windows (or cross-compile from Linux with "
        "the toolchain file in cmake/windows-cross.cmake)."
    )
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")

    # --- Warnings ---
    target_compile_options(facon PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )

    # --- Release flags ---
    target_compile_options(facon PRIVATE
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-DNDEBUG>
        $<$<CONFIG:Release>:-fno-exceptions>      # We don't use exceptions
        $<$<CONFIG:Release>:-funroll-loops>       # Helps with bitboard iteration loops
        $<$<CONFIG:Release>:-fomit-frame-pointer> # Frees %rbp as a general-purpose
                                                  # register in hot code paths.
                                                  # Measured ~+2.3% NPS at 1.5.
    )

    # --- Debug flags ---
    target_compile_options(facon PRIVATE
        $<$<CONFIG:Debug>:-O0>
        $<$<CONFIG:Debug>:-g>
    )
    # Sanitizers selected by FACON_SANITIZER (see OPTIONS above).
    if(FACON_SANITIZE_FLAGS)
        target_compile_options(facon PRIVATE
            $<$<CONFIG:Debug>:${FACON_SANITIZE_FLAGS}>
        )
        target_link_options(facon PRIVATE
            $<$<CONFIG:Debug>:${FACON_SANITIZE_FLAGS}>
        )
        if(CMAKE_BUILD_TYPE STREQUAL "Debug")
            message(STATUS "Sanitizers     : ${FACON_SANITIZE_FLAGS}")
        endif()
    endif()

    # --- CPU target ---
    # POPCNT is a hard requirement: we use popcount() in every bitboard loop.
    # Without it the compiler emulates it in software -- significant slowdown.
    # -mpopcnt is supported by all x86-64 CPUs made after ~2008.
    if(NATIVE)
        message(STATUS "CPU target: native (not distributable)")
        target_compile_options(facon PRIVATE -march=native)
    else()
        message(STATUS "CPU target: x86-64 + POPCNT (distributable)")
        target_compile_options(facon PRIVATE -mpopcnt)
    endif()

    # --- Link Time Optimization ---
    if(LTO AND CMAKE_BUILD_TYPE STREQUAL "Release")
        include(CheckIPOSupported)
        check_ipo_supported(RESULT ipo_supported OUTPUT ipo_error)
        if(ipo_supported)
            set_property(TARGET facon PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
            message(STATUS "LTO: enabled")
        else()
            message(STATUS "LTO: not supported by this compiler (${ipo_error})")
        endif()
    endif()

endif()

# =============================================================================
# WINDOWS-SPECIFIC SETTINGS
# =============================================================================

if(WIN32)
    target_compile_definitions(facon PRIVATE
        WIN32_LEAN_AND_MEAN       # Exclude rarely-used Windows headers
        NOMINMAX                  # Prevent Windows.h from defining min/max macros
    )

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_link_options(facon PRIVATE
            -static-libgcc
            -static-libstdc++
            -Wl,-Bstatic,-lwinpthread,-Bdynamic
        )
    endif()

    # Generate version.rc from version.rc.in and add to the build.
    # The generated file contains the correct version numbers from
    # PROJECT_VERSION, and the executable's name from FACON_OUTPUT_NAME.
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/src/version.rc.in"
        "${CMAKE_CURRENT_BINARY_DIR}/version.rc"
        @ONLY
    )
    target_sources(facon PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/version.rc")
endif()

# =============================================================================
# BUILD SUMMARY
# =============================================================================

message(STATUS "-------------------------------------------")
message(STATUS "Facon ${FACON_VERSION_STRING}")
message(STATUS "Build type : ${CMAKE_BUILD_TYPE}")
message(STATUS "Compiler   : ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "Platform   : ${CMAKE_SYSTEM_NAME}")
message(STATUS "Native CPU : ${NATIVE}")
message(STATUS "LTO        : ${LTO}")
message(STATUS "Profile    : ${FACON_DEBUG}")
message(STATUS "Tune       : ${FACON_TUNE}")
message(STATUS "-------------------------------------------")
