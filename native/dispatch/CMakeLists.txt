# Run-time SIMD dispatch build: one install tree that runs on every x86-64 CPU
# and uses the best instruction set each one has.
#
#   cmake -S native/dispatch -B native/build-dispatch -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build native/build-dispatch
#   ctest --test-dir native/build-dispatch --output-on-failure
#   cmake --install native/build-dispatch --prefix native/dist-dispatch
#
# It builds the engine (the parent directory) once per SIMD baseline as a
# self-contained shared library, parlance-avx2 and parlance-sse4, and the
# loader (parlance_dispatch.c) as the static library `parlance` a host links.
# The loader implements the whole C API, picks a library from the CPU on the
# first call and forwards to it. The install tree:
#
#   include/parlance.h
#   lib/parlance.lib | libparlance.a      the loader (plain C, tiny)
#   lib/parlance-link.txt                 what a host links (as in the static tree)
#   bin/parlance-avx2.dll parlance-sse4.dll      (Unix: lib/libparlance-*.so|dylib)
#   bin/parlance-cli
#   share/licenses/parlance/
#
# A host ships the engine libraries next to its executable (or sets
# PARLANCE_LIBRARY_DIR). The static tree of the parent directory remains the
# simpler choice when the CPUs are known.

cmake_minimum_required(VERSION 3.16...3.31)

get_filename_component(PARLANCE_NATIVE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

# One version for the loader and the engine.
file(STRINGS "${PARLANCE_NATIVE_DIR}/CMakeLists.txt" _pd_project_line REGEX "^project\\(parlance VERSION ")
string(REGEX REPLACE "^project\\(parlance VERSION ([0-9.]+).*" "\\1" _pd_version "${_pd_project_line}")
project(parlance_dispatch VERSION ${_pd_version} LANGUAGES C CXX)

if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64|x64|X64)$")
    message(FATAL_ERROR "Run-time dispatch is for x86-64 (this is '${CMAKE_SYSTEM_PROCESSOR}'): "
                        "other architectures have one instruction set, build the parent directory instead.")
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
if(CMAKE_CONFIGURATION_TYPES)
    message(FATAL_ERROR "Use a single-configuration generator (Ninja or Makefiles) for the dispatch build.")
endif()

set(PARLANCE_DISPATCH_BASELINES "avx2;sse4" CACHE STRING "SIMD baselines to build, best first (the loader tries avx2, then sse4)")
set(PARLANCE_WHISPER_DIR "" CACHE PATH "whisper.cpp source tree (empty = ../third_party or fetch once)")
option(PARLANCE_WHISPER "Build the whisper.cpp backend (OFF = FakeBackend only: quick, for testing the loader)" ON)
option(PARLANCE_MSVC_STATIC_CRT "MSVC: link the static CRT (/MT) instead of /MD" OFF)
option(PARLANCE_BUILD_CLI "Build parlance-cli against the loader" ON)
option(PARLANCE_BUILD_TESTS "Build and register the dispatch test" ON)

# ----------------------------------------------------------------------------
# The API list must cover the header.
# ----------------------------------------------------------------------------
file(READ "${PARLANCE_NATIVE_DIR}/include/parlance.h" _pd_header)
string(REGEX MATCHALL "\nPARLANCE_API " _pd_decls "${_pd_header}")
list(LENGTH _pd_decls _pd_n_header)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/parlance_api_list.h" _pd_list)
string(REGEX MATCHALL "\n    [XV]\\(" _pd_entries "${_pd_list}")
list(LENGTH _pd_entries _pd_n_list)
if(NOT _pd_n_header EQUAL _pd_n_list)
    message(FATAL_ERROR "parlance.h declares ${_pd_n_header} API functions but dispatch/parlance_api_list.h lists "
                        "${_pd_n_list}. Append the missing ones to the list (append only).")
endif()

# ----------------------------------------------------------------------------
# whisper.cpp: once for all variants.
# ----------------------------------------------------------------------------
set(_pd_whisper_dir "${PARLANCE_WHISPER_DIR}")
if(PARLANCE_WHISPER AND NOT _pd_whisper_dir AND
   NOT EXISTS "${PARLANCE_NATIVE_DIR}/third_party/whisper.cpp/CMakeLists.txt")
    file(STRINGS "${PARLANCE_NATIVE_DIR}/CMakeLists.txt" _pd_commit_line REGEX "^set\\(PARLANCE_WHISPER_COMMIT ")
    string(REGEX REPLACE ".*\"([0-9a-f]+)\".*" "\\1" _pd_whisper_commit "${_pd_commit_line}")
    include(FetchContent)
    FetchContent_Declare(parlance_whisper
        GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
        GIT_TAG        ${_pd_whisper_commit}
        GIT_SHALLOW    FALSE
        SOURCE_SUBDIR  parlance-populate-only)
    FetchContent_MakeAvailable(parlance_whisper)
    set(_pd_whisper_dir "${parlance_whisper_SOURCE_DIR}")
endif()
message(STATUS "parlance dispatch: version ${PROJECT_VERSION}, baselines ${PARLANCE_DISPATCH_BASELINES}, "
               "whisper=${PARLANCE_WHISPER}")

# ----------------------------------------------------------------------------
# The engine, once per baseline.
# ----------------------------------------------------------------------------
include(ExternalProject)
if(WIN32)
    set(_pd_prefix "parlance-")
    set(_pd_suffix ".dll")
elseif(APPLE)
    set(_pd_prefix "libparlance-")
    set(_pd_suffix ".dylib")
else()
    set(_pd_prefix "libparlance-")
    set(_pd_suffix ".so")
endif()

set(_pd_variant_files "")
set(_pd_variant_targets "")
foreach(_b IN LISTS PARLANCE_DISPATCH_BASELINES)
    set(_bin "${CMAKE_CURRENT_BINARY_DIR}/variant-${_b}")
    set(_file "${_bin}/${_pd_prefix}${_b}${_pd_suffix}")
    ExternalProject_Add(parlance_variant_${_b}
        SOURCE_DIR "${PARLANCE_NATIVE_DIR}"
        BINARY_DIR "${_bin}"
        CMAKE_ARGS
            -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
            -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
            -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DPARLANCE_X86_BASELINE=${_b}
            -DPARLANCE_VARIANT=ON
            -DPARLANCE_GPU=off
            -DPARLANCE_WHISPER=${PARLANCE_WHISPER}
            -DPARLANCE_WHISPER_DIR=${_pd_whisper_dir}
            -DPARLANCE_MSVC_STATIC_CRT=${PARLANCE_MSVC_STATIC_CRT}
            -DPARLANCE_BUILD_TESTS=OFF
            -DPARLANCE_BUILD_CLI=OFF
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --target parlance_variant
        INSTALL_COMMAND ""
        BUILD_ALWAYS ON
        BUILD_BYPRODUCTS "${_file}"
        USES_TERMINAL_BUILD ON)
    list(APPEND _pd_variant_files "${_file}")
    list(APPEND _pd_variant_targets parlance_variant_${_b})
endforeach()

# Next to the executables of this build tree, where the loader looks first.
add_custom_target(parlance_variants ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_pd_variant_files} "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS ${_pd_variant_targets}
    COMMENT "Copying the engine libraries next to the executables")

# ----------------------------------------------------------------------------
# The loader: the `parlance` a host links.
# ----------------------------------------------------------------------------
find_package(Threads REQUIRED)
if(MSVC)
    if(PARLANCE_MSVC_STATIC_CRT)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
    else()
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    endif()
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(parlance STATIC parlance_dispatch.c)
target_include_directories(parlance PUBLIC "${PARLANCE_NATIVE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(parlance PRIVATE PD_VERSION="${PROJECT_VERSION}")
target_link_libraries(parlance PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(MSVC)
    target_compile_options(parlance PRIVATE /W4 /utf-8 /wd4054 /wd4152)
    target_compile_definitions(parlance PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(parlance PRIVATE -Wall -Wextra)
endif()
add_dependencies(parlance parlance_variants)

# Link manifest, same format as the static tree's (lib/parlance-link.txt).
include("${PARLANCE_NATIVE_DIR}/cmake/ParlanceLinkManifest.cmake")
_parlance_detect_cxx_runtime(_pd_cxx)
set(_pd_manifest "cxx:${_pd_cxx}\n")
if(MSVC)
    if(PARLANCE_MSVC_STATIC_CRT)
        string(APPEND _pd_manifest "crt:mt\n")
    else()
        string(APPEND _pd_manifest "crt:md\n")
    endif()
else()
    string(APPEND _pd_manifest "crt:none\n")
endif()
string(APPEND _pd_manifest "static:parlance\n")
if(UNIX AND NOT APPLE)
    string(APPEND _pd_manifest "system:pthread\n")
    if(CMAKE_DL_LIBS)
        string(APPEND _pd_manifest "system:${CMAKE_DL_LIBS}\n")
    endif()
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/parlance-link.txt" "${_pd_manifest}")

# ----------------------------------------------------------------------------
# CLI and test
# ----------------------------------------------------------------------------
if(PARLANCE_BUILD_CLI)
    add_executable(parlance-cli "${PARLANCE_NATIVE_DIR}/tools/parlance-cli/main.cpp"
                                "${PARLANCE_NATIVE_DIR}/tools/parlance-cli/wav.cpp")
    target_link_libraries(parlance-cli PRIVATE parlance)
    if(WIN32)
        target_link_libraries(parlance-cli PRIVATE shell32)
    endif()
    target_include_directories(parlance-cli PRIVATE "${PARLANCE_NATIVE_DIR}/tools/parlance-cli")
    # `langid` uses the engine's internal debug hook, which the loader does not forward.
    target_compile_definitions(parlance-cli PRIVATE PARLANCE_CLI_NO_DEBUG)
    target_compile_features(parlance-cli PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(parlance-cli PRIVATE /W4 /permissive- /utf-8 /EHsc /wd4100 /wd4127)
        target_compile_definitions(parlance-cli PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_compile_options(parlance-cli PRIVATE -Wall -Wextra -Wno-unused-parameter)
    endif()
    install(TARGETS parlance-cli RUNTIME DESTINATION bin)
endif()

if(PARLANCE_BUILD_TESTS)
    enable_testing()
    add_executable(test_dispatch test_dispatch.c)
    target_link_libraries(test_dispatch PRIVATE parlance)
    if(UNIX)
        target_link_libraries(test_dispatch PRIVATE m)
    endif()
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/empty")
    # The CPU's own choice, each baseline forced, and no library at all.
    add_test(NAME dispatch_auto COMMAND test_dispatch)
    foreach(_b IN LISTS PARLANCE_DISPATCH_BASELINES)
        add_test(NAME dispatch_${_b} COMMAND test_dispatch ${_b})
        set_tests_properties(dispatch_${_b} PROPERTIES ENVIRONMENT "PARLANCE_DISPATCH_BASELINE=${_b}")
    endforeach()
    add_test(NAME dispatch_missing COMMAND test_dispatch missing)
    set_tests_properties(dispatch_missing PROPERTIES
        ENVIRONMENT "PARLANCE_DISPATCH_BASELINE=nosuch;PARLANCE_LIBRARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/empty")
endif()

# ----------------------------------------------------------------------------
# Install
# ----------------------------------------------------------------------------
install(FILES "${PARLANCE_NATIVE_DIR}/include/parlance.h" DESTINATION include)
install(TARGETS parlance ARCHIVE DESTINATION lib)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/parlance-link.txt" DESTINATION lib)
if(WIN32)
    install(FILES ${_pd_variant_files} DESTINATION bin)
else()
    install(PROGRAMS ${_pd_variant_files} DESTINATION lib)
endif()
foreach(_f LICENSE NOTICE THIRD_PARTY_NOTICES.md)
    if(EXISTS "${PARLANCE_NATIVE_DIR}/../${_f}")
        install(FILES "${PARLANCE_NATIVE_DIR}/../${_f}" DESTINATION "share/licenses/parlance")
    endif()
endforeach()
