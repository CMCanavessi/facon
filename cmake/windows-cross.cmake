# =============================================================================
# Last modified: 2026-11-12 13:50
# cmake/windows-cross.cmake -- MinGW-w64 cross-compilation toolchain
#
# Configures CMake to cross-compile for Windows x64 from Linux.
#
# Usage:
#   cmake .. -DCMAKE_TOOLCHAIN_FILE=../cmake/windows-cross.cmake \
#            -DCMAKE_BUILD_TYPE=Release
#
# Requirements:
#   sudo apt install mingw-w64
#
# Facon 1.0 -- Oxido
#   - Initial implementation: the target system (Windows, x86_64), the
#     MinGW-w64 C, C++ and resource compilers, and the search paths that keep
#     host programs apart from the target's headers and libraries.
#
# Facon 1.9 -- Vaina
#   - CMAKE_C_COMPILER is no longer set. The project declares C++ as its only
#     language (project(... LANGUAGES CXX) in CMakeLists.txt; the one C source
#     of the build is compiled as C++), so CMake never read the variable.
#   - Header: timestamp line added, the non-ASCII dash of the title replaced
#     with ASCII, and the per-version sections added.
# =============================================================================

set(CMAKE_SYSTEM_NAME      Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

# MinGW-w64 compiler toolchain: the C++ compiler, and the resource compiler
# that turns the generated version.rc into the executable's version resource.
set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
set(CMAKE_RC_COMPILER  x86_64-w64-mingw32-windres)

# Root path for the target environment (headers and libraries)
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32)

# Never search for programs in the target environment (use host tools)
# Always search for headers and libraries in the target environment
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
