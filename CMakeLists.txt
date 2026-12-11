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
	src/blitter.c src/cd.c src/cpu.c src/dsp.c src/gpu.c src/jag.c src/jerry.c src/tom.c)
target_include_directories(arq_jag PUBLIC src)
target_link_libraries(arq_jag PUBLIC arqulators-common arqulators-emit arqulators-m68k m)
target_compile_options(arq_jag PRIVATE -O3 -Wall -Wextra -fno-strict-aliasing)

# The picture on the GPU (src/higpu), on Arqulators' gfx: Vulkan, or GL and GLES. With compute programs it
# samples the 2x picture's recorded pixels. Its shaders are compiled to SPIR-V, and to GLSL for GL, as it
# builds. gfx needs C++ for AMD's Vulkan Memory Allocator, so what links it links as C++.
option(ARQ_JAG_GPU "Build the GPU's picture" ON)
set(ARQ_JAG_LINKER_LANGUAGE C)
if(ARQ_JAG_GPU)
	enable_language(CXX)
	arqulators_gfx()
	add_library(arq_jag_gpu STATIC src/higpu/higpu.c)
	target_include_directories(arq_jag_gpu PUBLIC src/higpu)
	target_link_libraries(arq_jag_gpu PUBLIC arq_jag arqulators-gfx)
	target_compile_options(arq_jag_gpu PRIVATE -O2 -Wall -Wextra)
	target_compile_definitions(arq_jag_gpu PUBLIC ARQ_JAG_GPU)
	arqulators_spirv(arq_jag_gpu src/higpu/shaders/quarters.comp src/higpu/shaders/apply.comp src/higpu/shaders/present.vert
		src/higpu/shaders/present.frag)
	set(ARQ_JAG_LINKER_LANGUAGE CXX)
endif()

# jagrun runs a program without a frontend: frames to image files, sound to a file, a hash of both.
add_executable(jagrun tools/jagrun.c)
target_link_libraries(jagrun PRIVATE arq_jag arqulators-libretro)
if(ARQ_JAG_GPU)
	target_link_libraries(jagrun PRIVATE arq_jag_gpu)
endif()
set_target_properties(jagrun PROPERTIES LINKER_LANGUAGE ${ARQ_JAG_LINKER_LANGUAGE})

# hwtime: the bus probes a console was timed with, run here beside the console's figures.
add_executable(hwtime tools/hwtime.c)
target_link_libraries(hwtime PRIVATE arq_jag)

# The recompiler against the interpreter, on made-up programs.
add_executable(riscfuzz tests/riscfuzz.c)
target_link_libraries(riscfuzz PRIVATE arq_jag)
enable_testing()
add_test(NAME riscfuzz COMMAND riscfuzz 2000)

# The libretro core, with Arqulators' libretro pieces and its disc reader for the CD unit.
add_library(arq_jag_libretro SHARED libretro/libretro.c)
target_link_libraries(arq_jag_libretro PRIVATE arq_jag arqulators-disc arqulators-libretro)
if(ARQ_JAG_GPU)
	target_link_libraries(arq_jag_libretro PRIVATE arq_jag_gpu)
endif()
set_target_properties(arq_jag_libretro PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden LINKER_LANGUAGE ${ARQ_JAG_LINKER_LANGUAGE})
target_link_options(arq_jag_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)

# arq_jag, the standalone app: Arqulators' (arqulators/app) with the core linked in, named by app.cmake.
option(ARQ_JAG_APP "Build arq_jag, the standalone SDL2 app" OFF)
if(ARQ_JAG_APP)
	set(APP_LIBS arq_jag arqulators-disc arqulators-libretro)
	if(ARQ_JAG_GPU)
		list(APPEND APP_LIBS arq_jag_gpu)
	endif()
	arqulators_app(arq_jag-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS ${APP_LIBS} VULKAN_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/deps/vulkan/include)
	set_target_properties(arq_jag-app PROPERTIES LINKER_LANGUAGE ${ARQ_JAG_LINKER_LANGUAGE})
endif()
