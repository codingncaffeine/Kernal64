cmake_minimum_required(VERSION 3.20)
project(Kernal64 VERSION 0.0.4 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
# Optimize across source files in release builds: the machine's cycle loop calls into
# every chip, and inlining those calls makes it about a fifth faster.
option(K64_LTO "Optimize across source files in release builds" ON)
include(CheckIPOSupported)
check_ipo_supported(RESULT K64_IPO OUTPUT K64_IPO_ERROR)
if(K64_LTO AND K64_IPO AND CMAKE_BUILD_TYPE STREQUAL "Release")
  set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  set(K64_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
  option(K64_WERROR "Treat warnings as errors" OFF)
  if(K64_WERROR)
    list(APPEND K64_WARNINGS -Werror)
  endif()
endif()

# The emulator itself, shared by the core and the test tools.
add_library(k64core STATIC
  src/core/c64.cpp
  src/core/vic2.cpp
  src/core/cia6526.cpp
  src/core/sid.cpp
  src/core/sid_analog.cpp
  src/core/audio.cpp
  src/core/roms.cpp
  src/core/cartridge.cpp
  src/core/datasette.cpp
  src/drive/via6522.cpp
  src/drive/c1541.cpp
  src/drive/folderdrive.cpp
  src/drive/cmdhd.cpp
  src/drive/scsidisk.cpp
  src/drive/rtc72421.cpp
  src/drive/hdprep.cpp
  src/media/crt.cpp
  src/media/prg.cpp
  src/media/disk.cpp
  src/media/tap.cpp
  src/media/region.cpp
)
target_include_directories(k64core PUBLIC src/core src/media src/drive)
# No fused multiply-add: floating-point state (the audio output network) must come out the
# same on every platform, or save states and netplay checksums differ between them.
target_compile_options(k64core PRIVATE ${K64_WARNINGS} -ffp-contract=off)

# The libretro core.
add_library(kernal64_libretro SHARED src/libretro/libretro.cpp src/libretro/options.cpp src/libretro/osk.cpp)
target_include_directories(kernal64_libretro PRIVATE include)
target_link_libraries(kernal64_libretro PRIVATE k64core)
target_compile_options(kernal64_libretro PRIVATE ${K64_WARNINGS})
target_compile_definitions(kernal64_libretro PRIVATE KERNAL64_VERSION="${PROJECT_VERSION}")
set_target_properties(kernal64_libretro PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_options(kernal64_libretro PRIVATE -Wl,--no-undefined -Wl,--version-script=${CMAKE_SOURCE_DIR}/src/libretro/link.T)
endif()
# Windows (MinGW): the C and C++ runtimes linked in, so the DLL needs nothing beside it.
if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_options(kernal64_libretro PRIVATE -static -static-libgcc -static-libstdc++)
endif()


# A minimal libretro host that loads the built core and checks it through the API.
add_executable(k64host tools/k64host/main.cpp)
target_include_directories(k64host PRIVATE include)
target_compile_options(k64host PRIVATE ${K64_WARNINGS})
target_link_libraries(k64host PRIVATE ${CMAKE_DL_LIBS})
if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  target_link_options(k64host PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Release builds for other systems need only the core and k64host, which checks it there
# (tools/release/build-cores.sh, the release workflow); the other test tools are built on Linux.
option(K64_CORE_ONLY "Build only the libretro core and k64host" OFF)
if(K64_CORE_ONLY)
  return()
endif()

# The per-opcode CPU suite runner.
add_executable(cputest tools/cputest/main.cpp)
target_include_directories(cputest PRIVATE src/core)
target_compile_options(cputest PRIVATE ${K64_WARNINGS})

# Differential test against the transistor-level 6502, built only when the
# fetched simulation is present (tools/fetch.sh perfect6502). Never shipped.
set(K64_P6502 ${CMAKE_SOURCE_DIR}/gitignore/external/perfect6502)
if(EXISTS ${K64_P6502}/perfect6502.c)
  enable_language(C)
  add_library(p6502 STATIC ${K64_P6502}/netlist_sim.c ${K64_P6502}/perfect6502.c tools/cpudiff/lines.c)
  target_include_directories(p6502 PUBLIC ${K64_P6502})
  target_compile_options(p6502 PRIVATE -w)
  add_executable(cpudiff tools/cpudiff/main.cpp)
  target_include_directories(cpudiff PRIVATE src/core)
  target_compile_options(cpudiff PRIVATE ${K64_WARNINGS})
  target_link_libraries(cpudiff PRIVATE p6502)
endif()

# Differential test of the SID against the reference engine: the copy inside the reference
# emulator's tree (tools/oracle/build-vice.sh), which is the one the test programs are
# checked with. Built only when that tree is present. Never shipped.
set(K64_RESID ${CMAKE_SOURCE_DIR}/gitignore/external/vice/src-tree/src/resid)
set(K64_RESID_CONFIG ${CMAKE_SOURCE_DIR}/gitignore/external/vice/build/src/resid)
if(EXISTS ${K64_RESID}/sid.cc AND EXISTS ${K64_RESID_CONFIG}/siddefs.h)
  add_library(resid STATIC ${K64_RESID}/sid.cc ${K64_RESID}/voice.cc ${K64_RESID}/wave.cc ${K64_RESID}/envelope.cc
              ${K64_RESID}/filter8580new.cc ${K64_RESID}/extfilt.cc ${K64_RESID}/pot.cc
              ${K64_RESID}/dac.cc ${K64_RESID}/version.cc)
  target_include_directories(resid SYSTEM PUBLIC ${K64_RESID_CONFIG} ${K64_RESID})
  target_compile_definitions(resid PRIVATE VERSION="1.0")
  target_compile_options(resid PRIVATE -w)
  add_executable(siddiff tools/siddiff/main.cpp)
  target_include_directories(siddiff SYSTEM PRIVATE ${K64_RESID}/..)   # its headers as "resid/sid.h"
  target_link_libraries(siddiff PRIVATE k64core resid)
  target_compile_options(siddiff PRIVATE ${K64_WARNINGS})
endif()

# Checks the audio output path (rate conversion, the board's output network) with numbers.
add_executable(audiotest tools/audiotest/main.cpp)
target_link_libraries(audiotest PRIVATE k64core)
target_compile_options(audiotest PRIVATE ${K64_WARNINGS})

# The SID's paddle converters checked against their rule.
add_executable(sidtest tools/sidtest/main.cpp)
target_link_libraries(sidtest PRIVATE k64core)
target_compile_options(sidtest PRIVATE ${K64_WARNINGS})

# Runs 6502 test program images (functional test, illegal-opcode tests).
add_executable(imgtest tools/imgtest/main.cpp)
target_include_directories(imgtest PRIVATE src/core)
target_compile_options(imgtest PRIVATE ${K64_WARNINGS})

# The NIB conversion on synthetic raw reads.
add_executable(nibtest tools/nibtest/main.cpp)
target_link_libraries(nibtest PRIVATE k64core)
target_compile_options(nibtest PRIVATE ${K64_WARNINGS})

# The report the core logs for a NIB disk image, for a file on its own.
add_executable(nibinfo tools/nibinfo/main.cpp)
target_link_libraries(nibinfo PRIVATE k64core)
target_compile_options(nibinfo PRIVATE ${K64_WARNINGS})

# Compares the PLA logic with a read-out of a real PLA.
add_executable(placheck tools/placheck/main.cpp)
target_include_directories(placheck PRIVATE src/core)
target_compile_options(placheck PRIVATE ${K64_WARNINGS})

# Boots the machine headless and prints the text screen.
add_executable(k64run tools/k64run/main.cpp)
target_link_libraries(k64run PRIVATE k64core)
target_compile_options(k64run PRIVATE ${K64_WARNINGS})

# The VIC-II checked rule by rule against the article.
# The 1541's board with its ROM: self test, idle loop, the answer to ATN.
add_executable(hdtest tools/hdtest/main.cpp)
target_link_libraries(hdtest PRIVATE k64core)
target_compile_options(hdtest PRIVATE ${K64_WARNINGS})

add_executable(drivetest tools/drivetest/main.cpp)
target_link_libraries(drivetest PRIVATE k64core)
target_compile_options(drivetest PRIVATE ${K64_WARNINGS})

# The 6522's rules, from its data sheet.
add_executable(viatest tools/viatest/main.cpp)
target_link_libraries(viatest PRIVATE k64core)
target_compile_options(viatest PRIVATE ${K64_WARNINGS})

add_executable(victest tools/victest/main.cpp)
target_link_libraries(victest PRIVATE k64core)
target_compile_options(victest PRIVATE ${K64_WARNINGS})
