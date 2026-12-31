# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.16)
project(arqJAG C)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(ARQULATORS_TOOLS ON)
add_subdirectory(arqulators)

# The machine: the 68000 (Arqulators' cpu/m68k built with the Jaguar's bus in src/cpu.c, the heavy file
# to compile), Tom with its graphics processor, object processor and blitter, Jerry with its sound
# processor, and the CD unit. The two RISC processors are one include file built twice, with a
# recompiler for 64-bit ARM and x86-64 made from Arqulators' emit/.
add_library(arq_jag STATIC
	src/blitter.c src/cd.c src/cpu.c src/cpufault.c src/dsp.c src/gpu.c src/jag.c src/jerry.c src/savecart.c src/tom.c)
target_include_directories(arq_jag PUBLIC src)
target_link_libraries(arq_jag PUBLIC arqulators-common arqulators-emit arqulators-m68k m)
target_compile_options(arq_jag PRIVATE -O3 -Wall -Wextra -fno-strict-aliasing)

# jagrun runs a program without a frontend: frames to image files, sound to a file, a hash of both.
add_executable(jagrun tools/jagrun.c)
target_link_libraries(jagrun PRIVATE arq_jag arqulators-libretro)

# hwtime: the bus probes a console was timed with, run here beside the console's figures.
add_executable(hwtime tools/hwtime.c)
target_link_libraries(hwtime PRIVATE arq_jag)

# The recompiler against the interpreter, on made-up programs.
add_executable(riscfuzz tests/riscfuzz.c)
target_link_libraries(riscfuzz PRIVATE arq_jag)
enable_testing()
add_test(NAME riscfuzz COMMAND riscfuzz 2000)
add_executable(savecart tests/savecart.c)
target_link_libraries(savecart PRIVATE arq_jag)
add_test(NAME savecart COMMAND savecart)
add_executable(boot tests/boot.c)
target_link_libraries(boot PRIVATE arq_jag)
add_test(NAME boot COMMAND boot)

# The libretro core, with Arqulators' libretro pieces and its disc reader for the CD unit.
add_library(arq_jag_libretro SHARED libretro/libretro.c)
target_link_libraries(arq_jag_libretro PRIVATE arq_jag arqulators-disc arqulators-archive arqulators-libretro)
set_target_properties(arq_jag_libretro PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
if(APPLE)
	# Apple's linker has no version script; it exports by name and refuses undefined names by itself
	target_link_options(arq_jag_libretro PRIVATE -Wl,-exported_symbol,_retro_*)
else()
	target_link_options(arq_jag_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)
endif()

# arq_jag, the standalone app: Arqulators' (arqulators/app) with the core linked in, named by app.cmake.
option(ARQ_JAG_APP "Build arq_jag, the standalone SDL2 app" OFF)
if(ARQ_JAG_APP)
	arqulators_app(arq_jag-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS arq_jag arqulators-disc arqulators-archive arqulators-libretro)
endif()
