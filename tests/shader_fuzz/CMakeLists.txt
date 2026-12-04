# The shader translation fuzzer (tests/test_shader_fuzz.py builds it): shader_fuzz (libFuzzer, ASan, UBSan) when the
# compiler takes -fsanitize=fuzzer, and shader_fuzz_replay always (ASan and UBSan where the compiler has them): the same
# entry with a main that runs files, folders and random mutations of them.
cmake_minimum_required(VERSION 3.20)
project(shader_fuzz LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT DEFINED REPO_ROOT OR NOT DEFINED SPIRV_HEADERS_ROOT)
    message(FATAL_ERROR "REPO_ROOT and SPIRV_HEADERS_ROOT are required")
endif()
option(SHADER_FUZZ_SANITIZE "ASan and UBSan in the replay build" ON)

file(GLOB_RECURSE RECOMPILER_SOURCES CONFIGURE_DEPENDS
    "${REPO_ROOT}/gpu/vk/eden/shader_recompiler/backend/spirv/*.cpp"
    "${REPO_ROOT}/gpu/vk/eden/shader_recompiler/frontend/ir/*.cpp"
    "${REPO_ROOT}/gpu/vk/eden/shader_recompiler/frontend/maxwell/*.cpp"
    "${REPO_ROOT}/gpu/vk/eden/shader_recompiler/ir_opt/*.cpp"
    "${REPO_ROOT}/gpu/vk/sirit/src/*.cpp")

include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "-fsanitize=fuzzer")
check_cxx_source_compiles("
#include <cstdint>
#include <cstddef>
extern \"C\" int LLVMFuzzerTestOneInput(const uint8_t*, size_t) { return 0; }" HAVE_LIBFUZZER)
unset(CMAKE_REQUIRED_FLAGS)
set(CMAKE_REQUIRED_FLAGS "-fsanitize=address,undefined")
check_cxx_source_compiles("int main() { return 0; }" HAVE_ASAN_UBSAN)
unset(CMAKE_REQUIRED_FLAGS)

set(SAN_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)

# The recompiler once, instrumented for coverage when libFuzzer is there (the replay build links the same objects)
add_library(recompiler OBJECT ${RECOMPILER_SOURCES})
target_include_directories(recompiler PUBLIC
    "${REPO_ROOT}/gpu/vk/compat"
    "${REPO_ROOT}/gpu/compat"
    "${REPO_ROOT}/gpu/vk/eden"
    "${REPO_ROOT}/gpu/third_party/suyu"
    "${REPO_ROOT}/gpu/vk/sirit/include"
    "${REPO_ROOT}/gpu/vk/sirit/src"
    "${SPIRV_HEADERS_ROOT}/include")
target_compile_definitions(recompiler PUBLIC NDEBUG MKWVK_INCLUDES=2 VK_NO_PROTOTYPES)
target_compile_options(recompiler PRIVATE -w -O1 -g)
if(HAVE_LIBFUZZER)
    target_compile_options(recompiler PRIVATE -fsanitize=fuzzer-no-link ${SAN_FLAGS})
elseif(HAVE_ASAN_UBSAN AND SHADER_FUZZ_SANITIZE)
    target_compile_options(recompiler PRIVATE ${SAN_FLAGS})
endif()

add_executable(shader_fuzz_replay "${CMAKE_CURRENT_SOURCE_DIR}/shader_fuzz.cpp" $<TARGET_OBJECTS:recompiler>)
target_link_libraries(shader_fuzz_replay PRIVATE recompiler)
target_compile_definitions(shader_fuzz_replay PRIVATE SHADER_FUZZ_REPLAY)
target_compile_options(shader_fuzz_replay PRIVATE -w -O1 -g)
if(HAVE_LIBFUZZER)
    # (the objects carry the coverage hooks: -fsanitize=fuzzer-no-link links their runtime without libFuzzer's main)
    target_compile_options(shader_fuzz_replay PRIVATE -fsanitize=fuzzer-no-link ${SAN_FLAGS})
    target_link_options(shader_fuzz_replay PRIVATE -fsanitize=fuzzer-no-link ${SAN_FLAGS})
elseif(HAVE_ASAN_UBSAN AND SHADER_FUZZ_SANITIZE)
    target_compile_options(shader_fuzz_replay PRIVATE ${SAN_FLAGS})
    target_link_options(shader_fuzz_replay PRIVATE ${SAN_FLAGS})
endif()

if(HAVE_LIBFUZZER)
    add_executable(shader_fuzz "${CMAKE_CURRENT_SOURCE_DIR}/shader_fuzz.cpp" $<TARGET_OBJECTS:recompiler>)
    target_link_libraries(shader_fuzz PRIVATE recompiler)
    target_compile_options(shader_fuzz PRIVATE -w -O1 -g -fsanitize=fuzzer ${SAN_FLAGS})
    target_link_options(shader_fuzz PRIVATE -fsanitize=fuzzer ${SAN_FLAGS})
endif()

# (spirv-val in process: SPIRV-Tools' library, where it is installed. Each module emitted is validated for Vulkan 1.3; an
# invalid one is counted and kept (SHADER_FUZZ_INVALID_DIR), and is a finding under SHADER_FUZZ_STRICT=1)
find_path(SPIRV_TOOLS_INCLUDE spirv-tools/libspirv.hpp)
find_library(SPIRV_TOOLS_LIB NAMES SPIRV-Tools-shared SPIRV-Tools)
if(SPIRV_TOOLS_INCLUDE AND SPIRV_TOOLS_LIB)
    message(STATUS "shader_fuzz: spirv-val in process (${SPIRV_TOOLS_LIB})")
    foreach(t shader_fuzz shader_fuzz_replay)
        if(TARGET ${t})
            target_compile_definitions(${t} PRIVATE SHADER_FUZZ_SPIRV_VAL)
            target_include_directories(${t} PRIVATE "${SPIRV_TOOLS_INCLUDE}")
            target_link_libraries(${t} PRIVATE "${SPIRV_TOOLS_LIB}")
        endif()
    endforeach()
endif()
