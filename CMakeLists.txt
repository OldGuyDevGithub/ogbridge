# Copyright (c) 2026 OldGuyDevelopment

cmake_minimum_required(VERSION 3.16)

# ESP-IDF toolchain must be loaded BEFORE project() so CMake uses the
# cross-compiler (xtensa/riscv) instead of the host Windows compiler.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

project(zigbridge)
