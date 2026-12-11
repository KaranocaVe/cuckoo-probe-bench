cmake_minimum_required(VERSION 3.24)
project(cuckoo_probe_bench VERSION 0.1.0 LANGUAGES CXX)

include(CTest)
find_package(Threads REQUIRED)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CUCKOO_NATIVE "Tune release code for the build host" OFF)
option(CUCKOO_SANITIZE "Enable AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(CUCKOO_TIDY "Run clang-tidy during the build" OFF)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$")
  message(FATAL_ERROR "Use GCC or Clang")
endif()
if(CMAKE_OSX_ARCHITECTURES)
  set(cuckoo_arch "${CMAKE_OSX_ARCHITECTURES}")
else()
  set(cuckoo_arch "${CMAKE_SYSTEM_PROCESSOR}")
endif()
if(NOT cuckoo_arch MATCHES "^(arm64|aarch64|x86_64|AMD64)$")
  message(FATAL_ERROR "Choose a single AArch64 or x86-64 target")
endif()

add_library(cuckoo_options INTERFACE)
target_compile_features(cuckoo_options INTERFACE cxx_std_20)
target_compile_options(cuckoo_options INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
if(CUCKOO_NATIVE)
  if(cuckoo_arch MATCHES "^(arm64|aarch64)$")
    target_compile_options(cuckoo_options INTERFACE -mcpu=native)
  else()
    target_compile_options(cuckoo_options INTERFACE -march=native)
  endif()
endif()
if(CUCKOO_SANITIZE)
  target_compile_options(cuckoo_options INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(cuckoo_options INTERFACE -fsanitize=address,undefined)
endif()
if(CUCKOO_TIDY)
  find_program(CUCKOO_CLANG_TIDY clang-tidy REQUIRED)
  set(CMAKE_CXX_CLANG_TIDY "${CUCKOO_CLANG_TIDY}")
endif()

add_library(cuckoo_kernels STATIC src/kernels.cpp)
target_include_directories(cuckoo_kernels PUBLIC src)
target_link_libraries(cuckoo_kernels PUBLIC cuckoo_options)
target_compile_options(cuckoo_kernels PRIVATE
  "$<$<CXX_COMPILER_ID:GNU>:-fno-tree-loop-vectorize;-fno-tree-slp-vectorize>"
  "$<$<CXX_COMPILER_ID:Clang,AppleClang>:-fno-vectorize;-fno-slp-vectorize>")
# Preserve the non-inlined kernel boundary and keep target tuning explicit.
set_target_properties(cuckoo_kernels PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)

add_executable(cuckoo-bench src/main.cpp)
target_link_libraries(cuckoo-bench PRIVATE cuckoo_kernels Threads::Threads)
install(TARGETS cuckoo-bench RUNTIME DESTINATION bin)

# The frozen M5 source has its original entry point and compiler flags.
if(APPLE AND cuckoo_arch MATCHES "^(arm64|aarch64)$" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  add_executable(cuckoo-m5-20261202 EXCLUDE_FROM_ALL results/apple-m5-2026-12-02/original.cpp)
  target_link_libraries(cuckoo-m5-20261202 PRIVATE Threads::Threads)
  target_compile_features(cuckoo-m5-20261202 PRIVATE cxx_std_20)
  target_compile_options(cuckoo-m5-20261202 PRIVATE -O3 -mcpu=native -fno-vectorize -fno-slp-vectorize)
  set_target_properties(cuckoo-m5-20261202 PROPERTIES CXX_CLANG_TIDY "")
endif()

find_program(CUCKOO_CLANG_FORMAT clang-format)
if(CUCKOO_CLANG_FORMAT)
  set(format_sources
    src/kernels.cpp src/kernels.hpp src/main.cpp src/table.hpp src/workload.hpp tests/correctness.cpp)
  add_custom_target(format
    COMMAND "${CUCKOO_CLANG_FORMAT}" -i ${format_sources}
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" VERBATIM)
  add_custom_target(format-check
    COMMAND "${CUCKOO_CLANG_FORMAT}" --dry-run --Werror ${format_sources}
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" VERBATIM)
endif()

if(BUILD_TESTING)
  find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
  add_executable(cuckoo-correctness tests/correctness.cpp)
  target_link_libraries(cuckoo-correctness PRIVATE cuckoo_kernels)
  foreach(case IN ITEMS slots table workloads chain)
    add_test(NAME "correctness.${case}" COMMAND cuckoo-correctness "${case}")
  endforeach()
  add_test(NAME integration.cli
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/cli.py" "$<TARGET_FILE:cuckoo-bench>")
  add_test(NAME integration.summary
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tests/summarize.py")
  set_tests_properties(correctness.slots correctness.table correctness.workloads correctness.chain
    integration.cli integration.summary PROPERTIES TIMEOUT 45)
endif()
