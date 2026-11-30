# Run-time SIMD dispatch build: one install tree that runs on every x86-64 CPU
# and uses the best instruction set each one has.
#
#   cmake -S native/dispatch -B native/build-dispatch -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build native/build-dispatch
#   ctest --test-dir native/build-dispatch --output-on-failure
#   cmake --install native/build-dispatch --prefix native/dist-dispatch
#
# It builds the engine (the parent directory) once per SIMD baseline as a
# self-contained shared library, vocaret-avx2 and vocaret-sse4, and the
# loader (vocaret_dispatch.c) as the static library `vocaret` a host links.
# The loader implements the whole C API, picks a library from the CPU on the
# first call and forwards to it. The install tree:
#
#   include/vocaret.h
#   lib/vocaret.lib | libvocaret.a      the loader (plain C, tiny)
#   lib/vocaret-link.txt                 what a host links (as in the static tree)
#   bin/vocaret-avx2.dll vocaret-sse4.dll      (Unix: lib/libvocaret-*.so|dylib)
#   bin/vocaret-cli
#   share/licenses/vocaret/
#
# A host ships the engine libraries next to its executable (or sets
# VOCARET_LIBRARY_DIR). The static tree of the parent directory remains the
# simpler choice when the CPUs are known.

cmake_minimum_required(VERSION 3.16...3.31)

get_filename_component(VOCARET_NATIVE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

# One version for the loader and the engine.
file(STRINGS "${VOCARET_NATIVE_DIR}/CMakeLists.txt" _pd_project_line REGEX "^project\\(vocaret VERSION ")
string(REGEX REPLACE "^project\\(vocaret VERSION ([0-9.]+).*" "\\1" _pd_version "${_pd_project_line}")
project(vocaret_dispatch VERSION ${_pd_version} LANGUAGES C CXX)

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

set(VOCARET_DISPATCH_BASELINES "avx2;sse4" CACHE STRING "SIMD baselines to build, best first (the loader tries avx2, then sse4)")
set(VOCARET_WHISPER_DIR "" CACHE PATH "whisper.cpp source tree (empty = ../third_party or fetch once)")
option(VOCARET_WHISPER "Build the whisper.cpp backend (OFF = FakeBackend only: quick, for testing the loader)" ON)
option(VOCARET_MSVC_STATIC_CRT "MSVC: link the static CRT (/MT) instead of /MD" OFF)
option(VOCARET_BUILD_CLI "Build vocaret-cli against the loader" ON)
option(VOCARET_BUILD_TESTS "Build and register the dispatch test" ON)

# ----------------------------------------------------------------------------
# The API list must cover the header.
# ----------------------------------------------------------------------------
file(READ "${VOCARET_NATIVE_DIR}/include/vocaret.h" _pd_header)
string(REGEX MATCHALL "\nVOCARET_API " _pd_decls "${_pd_header}")
list(LENGTH _pd_decls _pd_n_header)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/vocaret_api_list.h" _pd_list)
string(REGEX MATCHALL "\n    [XV]\\(" _pd_entries "${_pd_list}")
list(LENGTH _pd_entries _pd_n_list)
if(NOT _pd_n_header EQUAL _pd_n_list)
    message(FATAL_ERROR "vocaret.h declares ${_pd_n_header} API functions but dispatch/vocaret_api_list.h lists "
                        "${_pd_n_list}. Append the missing ones to the list (append only).")
endif()

# ----------------------------------------------------------------------------
# whisper.cpp: once for all variants.
# ----------------------------------------------------------------------------
set(_pd_whisper_dir "${VOCARET_WHISPER_DIR}")
if(VOCARET_WHISPER AND NOT _pd_whisper_dir AND
   NOT EXISTS "${VOCARET_NATIVE_DIR}/third_party/whisper.cpp/CMakeLists.txt")
    file(STRINGS "${VOCARET_NATIVE_DIR}/CMakeLists.txt" _pd_commit_line REGEX "^set\\(VOCARET_WHISPER_COMMIT ")
    string(REGEX REPLACE ".*\"([0-9a-f]+)\".*" "\\1" _pd_whisper_commit "${_pd_commit_line}")
    include(FetchContent)
    FetchContent_Declare(vocaret_whisper
        GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
        GIT_TAG        ${_pd_whisper_commit}
        GIT_SHALLOW    FALSE
        SOURCE_SUBDIR  vocaret-populate-only)
    FetchContent_MakeAvailable(vocaret_whisper)
    set(_pd_whisper_dir "${vocaret_whisper_SOURCE_DIR}")
endif()
message(STATUS "vocaret dispatch: version ${PROJECT_VERSION}, baselines ${VOCARET_DISPATCH_BASELINES}, "
               "whisper=${VOCARET_WHISPER}")

# ----------------------------------------------------------------------------
# The engine, once per baseline.
# ----------------------------------------------------------------------------
include(ExternalProject)
if(WIN32)
    set(_pd_prefix "vocaret-")
    set(_pd_suffix ".dll")
elseif(APPLE)
    set(_pd_prefix "libvocaret-")
    set(_pd_suffix ".dylib")
else()
    set(_pd_prefix "libvocaret-")
    set(_pd_suffix ".so")
endif()

set(_pd_variant_files "")
set(_pd_variant_targets "")
foreach(_b IN LISTS VOCARET_DISPATCH_BASELINES)
    set(_bin "${CMAKE_CURRENT_BINARY_DIR}/variant-${_b}")
    set(_file "${_bin}/${_pd_prefix}${_b}${_pd_suffix}")
    ExternalProject_Add(vocaret_variant_${_b}
        SOURCE_DIR "${VOCARET_NATIVE_DIR}"
        BINARY_DIR "${_bin}"
        CMAKE_ARGS
            -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
            -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
            -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DVOCARET_X86_BASELINE=${_b}
            -DVOCARET_VARIANT=ON
            -DVOCARET_GPU=off
            -DVOCARET_WHISPER=${VOCARET_WHISPER}
            -DVOCARET_WHISPER_DIR=${_pd_whisper_dir}
            -DVOCARET_MSVC_STATIC_CRT=${VOCARET_MSVC_STATIC_CRT}
            -DVOCARET_BUILD_TESTS=OFF
            -DVOCARET_BUILD_CLI=OFF
        BUILD_COMMAND "${CMAKE_COMMAND}" --build <BINARY_DIR> --target vocaret_variant
        INSTALL_COMMAND ""
        BUILD_ALWAYS ON
        BUILD_BYPRODUCTS "${_file}"
        USES_TERMINAL_BUILD ON)
    list(APPEND _pd_variant_files "${_file}")
    list(APPEND _pd_variant_targets vocaret_variant_${_b})
endforeach()

# Next to the executables of this build tree, where the loader looks first.
add_custom_target(vocaret_variants ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_pd_variant_files} "${CMAKE_CURRENT_BINARY_DIR}"
    DEPENDS ${_pd_variant_targets}
    COMMENT "Copying the engine libraries next to the executables")

# ----------------------------------------------------------------------------
# The loader: the `vocaret` a host links.
# ----------------------------------------------------------------------------
find_package(Threads REQUIRED)
if(MSVC)
    if(VOCARET_MSVC_STATIC_CRT)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
    else()
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    endif()
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_library(vocaret STATIC vocaret_dispatch.c)
target_include_directories(vocaret PUBLIC "${VOCARET_NATIVE_DIR}/include" PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(vocaret PRIVATE PD_VERSION="${PROJECT_VERSION}")
target_link_libraries(vocaret PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(MSVC)
    target_compile_options(vocaret PRIVATE /W4 /utf-8 /wd4054 /wd4152)
    target_compile_definitions(vocaret PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(vocaret PRIVATE -Wall -Wextra)
endif()
add_dependencies(vocaret vocaret_variants)

# Link manifest, same format as the static tree's (lib/vocaret-link.txt).
include("${VOCARET_NATIVE_DIR}/cmake/VocaretLinkManifest.cmake")
_vocaret_detect_cxx_runtime(_pd_cxx)
set(_pd_manifest "cxx:${_pd_cxx}\n")
if(MSVC)
    if(VOCARET_MSVC_STATIC_CRT)
        string(APPEND _pd_manifest "crt:mt\n")
    else()
        string(APPEND _pd_manifest "crt:md\n")
    endif()
else()
    string(APPEND _pd_manifest "crt:none\n")
endif()
string(APPEND _pd_manifest "static:vocaret\n")
if(UNIX AND NOT APPLE)
    string(APPEND _pd_manifest "system:pthread\n")
    if(CMAKE_DL_LIBS)
        string(APPEND _pd_manifest "system:${CMAKE_DL_LIBS}\n")
    endif()
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/vocaret-link.txt" "${_pd_manifest}")

# ----------------------------------------------------------------------------
# CLI and test
# ----------------------------------------------------------------------------
if(VOCARET_BUILD_CLI)
    add_executable(vocaret-cli "${VOCARET_NATIVE_DIR}/tools/vocaret-cli/main.cpp"
                                "${VOCARET_NATIVE_DIR}/tools/vocaret-cli/wav.cpp")
    target_link_libraries(vocaret-cli PRIVATE vocaret)
    if(WIN32)
        target_link_libraries(vocaret-cli PRIVATE shell32)
    endif()
    target_include_directories(vocaret-cli PRIVATE "${VOCARET_NATIVE_DIR}/tools/vocaret-cli")
    # `langid` and `cleanup` use the engine's internals, which the loader does not forward.
    target_compile_definitions(vocaret-cli PRIVATE VOCARET_CLI_NO_DEBUG)
    target_compile_features(vocaret-cli PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(vocaret-cli PRIVATE /W4 /permissive- /utf-8 /EHsc /wd4100 /wd4127)
        target_compile_definitions(vocaret-cli PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_compile_options(vocaret-cli PRIVATE -Wall -Wextra -Wno-unused-parameter)
    endif()
    install(TARGETS vocaret-cli RUNTIME DESTINATION bin)
endif()

if(VOCARET_BUILD_TESTS)
    enable_testing()
    add_executable(test_dispatch test_dispatch.c)
    target_link_libraries(test_dispatch PRIVATE vocaret)
    if(UNIX)
        target_link_libraries(test_dispatch PRIVATE m)
    endif()
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/empty")
    # The CPU's own choice, each baseline forced, and no library at all.
    add_test(NAME dispatch_auto COMMAND test_dispatch)
    foreach(_b IN LISTS VOCARET_DISPATCH_BASELINES)
        add_test(NAME dispatch_${_b} COMMAND test_dispatch ${_b})
        set_tests_properties(dispatch_${_b} PROPERTIES ENVIRONMENT "VOCARET_DISPATCH_BASELINE=${_b}")
    endforeach()
    add_test(NAME dispatch_missing COMMAND test_dispatch missing)
    set_tests_properties(dispatch_missing PROPERTIES
        ENVIRONMENT "VOCARET_DISPATCH_BASELINE=nosuch;VOCARET_LIBRARY_DIR=${CMAKE_CURRENT_BINARY_DIR}/empty")
endif()

# ----------------------------------------------------------------------------
# Install
# ----------------------------------------------------------------------------
install(FILES "${VOCARET_NATIVE_DIR}/include/vocaret.h" DESTINATION include)
install(TARGETS vocaret ARCHIVE DESTINATION lib)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/vocaret-link.txt" DESTINATION lib)
if(WIN32)
    install(FILES ${_pd_variant_files} DESTINATION bin)
else()
    install(PROGRAMS ${_pd_variant_files} DESTINATION lib)
endif()
foreach(_f LICENSE NOTICE THIRD_PARTY_NOTICES.md)
    if(EXISTS "${VOCARET_NATIVE_DIR}/../${_f}")
        install(FILES "${VOCARET_NATIVE_DIR}/../${_f}" DESTINATION "share/licenses/vocaret")
    endif()
endforeach()
