# Parlance native core: streaming speech-to-text with a C ABI (include/parlance.h).
#
#   cmake -S native -B native/build -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build native/build
#   ctest --test-dir native/build --output-on-failure
#   cmake --install native/build --prefix native/dist
#
# See README.md for every option. whisper.cpp is taken from PARLANCE_WHISPER_DIR,
# else third_party/whisper.cpp, else fetched at the pinned commit.

cmake_minimum_required(VERSION 3.16...3.31)

project(parlance VERSION 0.1.0 LANGUAGES C CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(PARLANCE_TOP_LEVEL ON)
else()
    set(PARLANCE_TOP_LEVEL OFF)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ----------------------------------------------------------------------------
# Options
# ----------------------------------------------------------------------------

option(PARLANCE_WHISPER "Build the whisper.cpp backend (OFF = FakeBackend only)" ON)
option(PARLANCE_PARAKEET "Build the Parakeet TDT backend (needs PARLANCE_WHISPER: same ggml)" ON)
option(PARLANCE_BUILD_TESTS "Build native/tests" ${PARLANCE_TOP_LEVEL})
option(PARLANCE_BUILD_CLI "Build tools/parlance-cli" ${PARLANCE_TOP_LEVEL})
option(PARLANCE_MSVC_STATIC_CRT "MSVC: link the static CRT (/MT) instead of /MD" OFF)
option(PARLANCE_VARIANT "Also build the engine as a self-contained shared library, parlance-<x86 baseline>, for the run-time dispatch loader (dispatch/)" OFF)
set(PARLANCE_WHISPER_DIR "" CACHE PATH "whisper.cpp source tree (empty = third_party or fetch)")
set(PARLANCE_SANITIZE "" CACHE STRING "Instrument parlance targets: '' | thread | address (address+undefined)")

set(_parlance_gpu_default "off")
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    set(_parlance_gpu_default "metal")
endif()
set(PARLANCE_GPU "${_parlance_gpu_default}" CACHE STRING "GPU backend compiled in: off | vulkan | cuda | metal")
set_property(CACHE PARLANCE_GPU PROPERTY STRINGS off vulkan cuda metal)
set(PARLANCE_X86_BASELINE "avx2" CACHE STRING "x86-64 SIMD baseline: avx2 (AVX2+FMA+F16C) | avx | sse4")
set_property(CACHE PARLANCE_X86_BASELINE PROPERTY STRINGS avx2 avx sse4)

string(TOLOWER "${PARLANCE_GPU}" PARLANCE_GPU)
string(TOLOWER "${PARLANCE_X86_BASELINE}" PARLANCE_X86_BASELINE)
if(NOT PARLANCE_GPU MATCHES "^(off|vulkan|cuda|metal)$")
    message(FATAL_ERROR "PARLANCE_GPU must be off|vulkan|cuda|metal (got '${PARLANCE_GPU}')")
endif()
if(NOT PARLANCE_X86_BASELINE MATCHES "^(avx2|avx|sse4)$")
    message(FATAL_ERROR "PARLANCE_X86_BASELINE must be avx2|avx|sse4 (got '${PARLANCE_X86_BASELINE}')")
endif()

# The MSVC runtime is chosen once for every target, whisper/ggml included.
# The non-debug CRT is used in every configuration: Rust links msvcrt/libcmt,
# never the debug CRT, so a Debug build of this library stays linkable.
if(MSVC)
    if(PARLANCE_MSVC_STATIC_CRT)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
    else()
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    endif()
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
find_package(Threads REQUIRED)

# Install layout: lib/ and include/ unless the caller says otherwise. Set
# before whisper.cpp includes GNUInstallDirs (which could pick lib64 or a
# multiarch directory).
set(CMAKE_INSTALL_LIBDIR "lib" CACHE STRING "Object code libraries (relative to the prefix)")
set(CMAKE_INSTALL_INCLUDEDIR "include" CACHE STRING "C header files (relative to the prefix)")

# ----------------------------------------------------------------------------
# whisper.cpp / ggml
# ----------------------------------------------------------------------------

set(PARLANCE_WHISPER_COMMIT "96ec4d9823e9d0211944172da35f9f29134af990")
set(PARLANCE_WHISPER_TARGETS "")

if(PARLANCE_WHISPER)
    # Static, no examples/tests/server, no OpenMP runtime (we own the threads),
    # no -march=native (binaries ship to other machines).
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
    foreach(_opt WHISPER_BUILD_EXAMPLES WHISPER_BUILD_TESTS WHISPER_BUILD_SERVER
                 WHISPER_CURL WHISPER_SDL2 WHISPER_COMMON_FFMPEG WHISPER_COREML
                 WHISPER_OPENVINO WHISPER_ALL_WARNINGS
                 GGML_OPENMP GGML_NATIVE GGML_BACKEND_DL GGML_CPU_ALL_VARIANTS
                 GGML_BUILD_TESTS GGML_BUILD_EXAMPLES GGML_CCACHE GGML_ALL_WARNINGS
                 GGML_LTO GGML_RPC GGML_SYCL GGML_HIP GGML_MUSA GGML_OPENCL GGML_WEBGPU
                 GGML_AVX512 GGML_AVX512_VBMI GGML_AVX512_VNNI GGML_AVX512_BF16 GGML_AVX_VNNI
                 GGML_AMX_TILE GGML_AMX_INT8 GGML_AMX_BF16 GGML_BMI2)
        set(${_opt} OFF CACHE BOOL "forced by parlance" FORCE)
    endforeach()

    # x86 SIMD baseline (ignored by ggml on other architectures).
    if(PARLANCE_X86_BASELINE STREQUAL "avx2")
        set(_on GGML_SSE42 GGML_AVX GGML_AVX2 GGML_FMA GGML_F16C)
        set(_off "")
    elseif(PARLANCE_X86_BASELINE STREQUAL "avx")
        set(_on GGML_SSE42 GGML_AVX)
        set(_off GGML_AVX2 GGML_FMA GGML_F16C)
    else()
        set(_on GGML_SSE42)
        set(_off GGML_AVX GGML_AVX2 GGML_FMA GGML_F16C)
    endif()
    foreach(_opt ${_on})
        set(${_opt} ON CACHE BOOL "forced by parlance (PARLANCE_X86_BASELINE)" FORCE)
    endforeach()
    foreach(_opt ${_off})
        set(${_opt} OFF CACHE BOOL "forced by parlance (PARLANCE_X86_BASELINE)" FORCE)
    endforeach()

    # GPU backends are opt-in.
    foreach(_opt GGML_VULKAN GGML_CUDA GGML_METAL)
        set(${_opt} OFF CACHE BOOL "forced by parlance (PARLANCE_GPU)" FORCE)
    endforeach()
    if(PARLANCE_GPU STREQUAL "vulkan")
        set(GGML_VULKAN ON CACHE BOOL "forced by parlance (PARLANCE_GPU)" FORCE)
    elseif(PARLANCE_GPU STREQUAL "cuda")
        set(GGML_CUDA ON CACHE BOOL "forced by parlance (PARLANCE_GPU)" FORCE)
    elseif(PARLANCE_GPU STREQUAL "metal")
        set(GGML_METAL ON CACHE BOOL "forced by parlance (PARLANCE_GPU)" FORCE)
        set(GGML_METAL_EMBED_LIBRARY ON CACHE BOOL "forced by parlance" FORCE)
    endif()

    # Locate the sources.
    if(PARLANCE_WHISPER_DIR)
        set(_whisper_src "${PARLANCE_WHISPER_DIR}")
        set(_whisper_bin "${CMAKE_CURRENT_BINARY_DIR}/whisper.cpp")
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp/CMakeLists.txt")
        set(_whisper_src "${CMAKE_CURRENT_SOURCE_DIR}/third_party/whisper.cpp")
        set(_whisper_bin "${CMAKE_CURRENT_BINARY_DIR}/whisper.cpp")
    else()
        include(FetchContent)
        # SOURCE_SUBDIR points at a directory without a CMakeLists.txt so that
        # MakeAvailable only populates; we add the subdirectory ourselves with
        # EXCLUDE_FROM_ALL (works on CMake 3.18+ without FetchContent_Populate).
        FetchContent_Declare(parlance_whisper
            GIT_REPOSITORY https://github.com/ggml-org/whisper.cpp.git
            GIT_TAG        ${PARLANCE_WHISPER_COMMIT}
            GIT_SHALLOW    FALSE
            SOURCE_SUBDIR  parlance-populate-only)
        FetchContent_MakeAvailable(parlance_whisper)
        set(_whisper_src "${parlance_whisper_SOURCE_DIR}")
        set(_whisper_bin "${parlance_whisper_BINARY_DIR}")
    endif()
    message(STATUS "parlance: whisper.cpp from ${_whisper_src}")

    # whisper.cpp/ggml install their own headers, libraries, cmake packages and
    # parakeet. Our install tree carries exactly what parlance-link.txt names,
    # so their install() rules are suppressed while the subdirectory is read.
    if(NOT COMMAND _parlance_original_install_marker)
        function(_parlance_original_install_marker)
        endfunction()
        function(install)
            if(NOT _PARLANCE_SUPPRESS_INSTALL)
                _install(${ARGV})
            endif()
        endfunction()
    endif()
    set(_PARLANCE_SUPPRESS_INSTALL ON)
    add_subdirectory("${_whisper_src}" "${_whisper_bin}" EXCLUDE_FROM_ALL)
    set(_PARLANCE_SUPPRESS_INSTALL OFF)

    set(PARLANCE_WHISPER_TARGETS whisper)

    # ggml threadpool fix (patches/ggml/0001-fix-threadpool-oversubscription.patch,
    # MIT, from transcribe.cpp): on MSVC ggml_thread_cpu_relax() is a no-op and
    # ggml_barrier() spins without ever yielding, so more compute threads than
    # free cores stall for tens of seconds. The patch is applied at configure
    # time to a copy of ggml-cpu.c in the build tree, which then replaces the
    # original in the ggml-cpu target: third_party/ (or a fresh FetchContent
    # download) is never modified, and configuring fails if it stops applying.
    if(NOT TARGET ggml-cpu)
        message(FATAL_ERROR "parlance: expected a ggml-cpu target to patch (GGML_BACKEND_DL must be OFF)")
    endif()
    set(_pl_patch "${CMAKE_CURRENT_SOURCE_DIR}/patches/ggml/0001-fix-threadpool-oversubscription.patch")
    set(_pl_ggml_cpu_c "${_whisper_src}/ggml/src/ggml-cpu/ggml-cpu.c")
    set(_pl_stage "${CMAKE_CURRENT_BINARY_DIR}/patched-ggml")
    file(REMOVE_RECURSE "${_pl_stage}")
    file(MAKE_DIRECTORY "${_pl_stage}/src/ggml-cpu")
    configure_file("${_pl_ggml_cpu_c}" "${_pl_stage}/src/ggml-cpu/ggml-cpu.c" COPYONLY)
    find_package(Git REQUIRED)
    # GIT_CEILING_DIRECTORIES: git must not find an enclosing repository (it
    # would then resolve the patch's paths against that repository's root and
    # silently skip them).
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${CMAKE_CURRENT_BINARY_DIR}"
                "${GIT_EXECUTABLE}" apply --whitespace=nowarn "${_pl_patch}"
        WORKING_DIRECTORY "${_pl_stage}"
        RESULT_VARIABLE _pl_rc OUTPUT_VARIABLE _pl_out ERROR_VARIABLE _pl_err)
    file(READ "${_pl_stage}/src/ggml-cpu/ggml-cpu.c" _pl_patched)
    string(FIND "${_pl_patched}" "GGML_BARRIER_SPIN_BEFORE_YIELD" _pl_marker)
    if(NOT _pl_rc EQUAL 0 OR _pl_marker EQUAL -1)
        message(FATAL_ERROR "parlance: ${_pl_patch} does not apply to ${_pl_ggml_cpu_c} "
                            "(git apply exit ${_pl_rc}): ${_pl_err}${_pl_out}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_pl_patch}" "${_pl_ggml_cpu_c}")
    get_target_property(_pl_cpu_srcs ggml-cpu SOURCES)
    get_target_property(_pl_cpu_dir ggml-cpu SOURCE_DIR)
    set(_pl_new_srcs "")
    set(_pl_swapped 0)
    foreach(_s IN LISTS _pl_cpu_srcs)
        get_filename_component(_abs "${_s}" ABSOLUTE BASE_DIR "${_pl_cpu_dir}")
        get_filename_component(_abs_ref "${_pl_ggml_cpu_c}" ABSOLUTE)
        if(_abs STREQUAL _abs_ref)
            list(APPEND _pl_new_srcs "${_pl_stage}/src/ggml-cpu/ggml-cpu.c")
            math(EXPR _pl_swapped "${_pl_swapped} + 1")
        else()
            list(APPEND _pl_new_srcs "${_s}")
        endif()
    endforeach()
    if(NOT _pl_swapped EQUAL 1)
        message(FATAL_ERROR "parlance: ggml-cpu.c not found once in the ggml-cpu target's sources")
    endif()
    set_property(TARGET ggml-cpu PROPERTY SOURCES ${_pl_new_srcs})
    # The copy lives outside ggml/src/ggml-cpu: its quoted includes resolve
    # through the target's include directories, which already list that dir.
    target_include_directories(ggml-cpu PRIVATE "${_whisper_src}/ggml/src/ggml-cpu" "${_whisper_src}/ggml/src")
    message(STATUS "parlance: ggml threadpool patch applied (${_pl_stage}/src/ggml-cpu/ggml-cpu.c)")

    # Parakeet TDT: the implementation from the same whisper.cpp tree, vendored
    # into third_party_src/parakeet with small hooks (marked PARLANCE:: a
    # logits filter, a thread count for the per-token graphs, an abortable
    # encoder), so it is built from there instead of the upstream target.
    if(PARLANCE_PARAKEET)
        add_library(parlance_parakeet STATIC
            third_party_src/parakeet/parakeet.cpp
            third_party_src/parakeet/parakeet.h
            third_party_src/parakeet/parakeet-arch.h)
        target_include_directories(parlance_parakeet PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party_src/parakeet)
        target_compile_features(parlance_parakeet PUBLIC cxx_std_11)
        target_link_libraries(parlance_parakeet PUBLIC ggml Threads::Threads)
        target_compile_definitions(parlance_parakeet PRIVATE PARAKEET_VERSION="1.9.6-parlance")
        if(MSVC)
            target_compile_options(parlance_parakeet PRIVATE /utf-8 /W1)
            target_compile_definitions(parlance_parakeet PRIVATE _CRT_SECURE_NO_WARNINGS _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING)
        else()
            target_compile_options(parlance_parakeet PRIVATE -w)
        endif()
    endif()
endif()

# ----------------------------------------------------------------------------
# libparlance
# ----------------------------------------------------------------------------

set(PARLANCE_SOURCES
    src/c_api.cpp
    src/common.cpp
    src/events.cpp
    src/log.cpp
    src/engine.cpp
    src/session.cpp
    src/ingest.cpp
    src/decode.cpp
    src/level.cpp
    src/resampler.cpp
    src/vad.cpp
    src/text.cpp
    src/stabilizer.cpp
    src/hallucinations.cpp
    src/languages.cpp
    src/backend_fake.cpp
    src/backend_whisper.cpp
    src/backend_parakeet.cpp
    src/langguess.cpp
    src/vocabfix.cpp
    src/cleanup.cpp
    src/sysinfo.cpp
)

add_library(parlance STATIC ${PARLANCE_SOURCES})
target_include_directories(parlance
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_features(parlance PRIVATE cxx_std_17)
set_target_properties(parlance PROPERTIES CXX_EXTENSIONS OFF)
target_compile_definitions(parlance PRIVATE
    PARLANCE_BUILD
    PARLANCE_VERSION_STRING="${PROJECT_VERSION}"
    PARLANCE_GPU_NAME="${PARLANCE_GPU}"
    PARLANCE_X86_BASELINE_NAME="${PARLANCE_X86_BASELINE}"
    PARLANCE_WHISPER_COMMIT_STR="${PARLANCE_WHISPER_COMMIT}")
target_link_libraries(parlance PUBLIC Threads::Threads)
if(PARLANCE_WHISPER)
    target_compile_definitions(parlance PRIVATE PARLANCE_HAVE_WHISPER=1)
    target_link_libraries(parlance PRIVATE whisper)
else()
    target_compile_definitions(parlance PRIVATE PARLANCE_HAVE_WHISPER=0)
endif()
# Built-in Silero VAD (assets/ggml-silero-v6.2.0.bin, MIT): compiled in as a
# byte array so vad_mode AUTO needs no model file. Needs whisper.cpp's VAD.
if(PARLANCE_WHISPER)
    set(_pl_silero_asset "${CMAKE_CURRENT_SOURCE_DIR}/assets/ggml-silero-v6.2.0.bin")
    set(_pl_silero_cpp "${CMAKE_CURRENT_BINARY_DIR}/embedded_silero.cpp")
    add_custom_command(
        OUTPUT "${_pl_silero_cpp}"
        COMMAND "${CMAKE_COMMAND}" "-DIN=${_pl_silero_asset}" "-DOUT=${_pl_silero_cpp}" -DSYMBOL=parlance_silero_v620
                "-DSHA256=2aa269b785eeb53a82983a20501ddf7c1d9c48e33ab63a41391ac6c9f7fb6987"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake"
        DEPENDS "${_pl_silero_asset}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedFile.cmake"
        COMMENT "Embedding Silero VAD v6.2.0"
        VERBATIM)
    target_sources(parlance PRIVATE "${_pl_silero_cpp}")
    target_compile_definitions(parlance PRIVATE PARLANCE_HAVE_EMBEDDED_SILERO=1)
endif()

if(PARLANCE_WHISPER AND PARLANCE_PARAKEET)
    target_compile_definitions(parlance PRIVATE PARLANCE_HAVE_PARAKEET=1)
    # The vendored parakeet.h must win over the upstream one that the whisper
    # target's include directories also expose.
    target_include_directories(parlance BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party_src/parakeet)
    target_link_libraries(parlance PRIVATE parlance_parakeet)
else()
    target_compile_definitions(parlance PRIVATE PARLANCE_HAVE_PARAKEET=0)
endif()

if(MSVC)
    target_compile_options(parlance PRIVATE /W4 /permissive- /utf-8 /EHsc
        /wd4100 /wd4127 /wd4324)
    target_compile_definitions(parlance PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
    target_compile_options(parlance PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# Sanitizers apply to our own targets only (whisper/ggml stay uninstrumented).
set(PARLANCE_SAN_FLAGS "")         # compile + link
set(PARLANCE_SAN_COMPILE_ONLY "")  # compile only
if(PARLANCE_SANITIZE STREQUAL "thread")
    set(PARLANCE_SAN_FLAGS -fsanitize=thread -fno-omit-frame-pointer -g)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        # See cmake/tsan_compat.h (GCC 11 libtsan lacks pthread_cond_clockwait).
        set(PARLANCE_SAN_COMPILE_ONLY "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/cmake/tsan_compat.h\"")
    endif()
elseif(PARLANCE_SANITIZE STREQUAL "address")
    set(PARLANCE_SAN_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g)
elseif(PARLANCE_SANITIZE)
    message(FATAL_ERROR "PARLANCE_SANITIZE must be '', thread or address")
endif()
if(PARLANCE_SAN_FLAGS)
    if(MSVC)
        message(FATAL_ERROR "PARLANCE_SANITIZE is supported with gcc/clang only")
    endif()
    target_compile_options(parlance PRIVATE ${PARLANCE_SAN_FLAGS} ${PARLANCE_SAN_COMPILE_ONLY})
    target_link_options(parlance INTERFACE ${PARLANCE_SAN_FLAGS})
endif()

# Helper for our executables.
function(parlance_executable_defaults tgt)
    target_compile_features(${tgt} PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(${tgt} PRIVATE /W4 /permissive- /utf-8 /EHsc /wd4100 /wd4127)
        target_compile_definitions(${tgt} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
    else()
        target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wno-unused-parameter)
    endif()
    if(PARLANCE_SAN_FLAGS)
        target_compile_options(${tgt} PRIVATE ${PARLANCE_SAN_FLAGS} ${PARLANCE_SAN_COMPILE_ONLY})
    endif()
endfunction()

# ----------------------------------------------------------------------------
# Engine library for run-time SIMD dispatch (dispatch/CMakeLists.txt drives it)
# ----------------------------------------------------------------------------

if(PARLANCE_VARIANT)
    # The whole engine in one shared library that exports a single function,
    # parlance_variant_get: a table of the C API. The loader (dispatch/
    # parlance_dispatch.c) loads the variant this CPU can run. Everything
    # else stays private, so two variants (and their copies of ggml and of
    # the C++ standard library templates, compiled with different instruction
    # sets) never share a symbol.
    add_library(parlance_variant SHARED dispatch/variant_entry.c)
    target_include_directories(parlance_variant PRIVATE dispatch include)
    target_compile_definitions(parlance_variant PRIVATE PARLANCE_X86_BASELINE_NAME="${PARLANCE_X86_BASELINE}")
    target_link_libraries(parlance_variant PRIVATE parlance)
    set_target_properties(parlance_variant PROPERTIES
        OUTPUT_NAME "parlance-${PARLANCE_X86_BASELINE}"
        C_VISIBILITY_PRESET hidden
        LINKER_LANGUAGE CXX)
    if(APPLE)
        target_link_options(parlance_variant PRIVATE "LINKER:-exported_symbol,_parlance_variant_get")
    elseif(UNIX)
        target_link_options(parlance_variant PRIVATE "LINKER:--exclude-libs,ALL")
    endif()
    install(TARGETS parlance_variant RUNTIME DESTINATION bin LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()

# ----------------------------------------------------------------------------
# Link manifest + install
# ----------------------------------------------------------------------------

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ParlanceLinkManifest.cmake)
parlance_generate_link_manifest(parlance "${CMAKE_CURRENT_BINARY_DIR}/parlance-link.txt"
                                PARLANCE_STATIC_LINK_TARGETS)

install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/include/parlance.h" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
foreach(_t IN LISTS PARLANCE_STATIC_LINK_TARGETS)
    install(FILES "$<TARGET_FILE:${_t}>" DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endforeach()
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/parlance-link.txt" DESTINATION "${CMAKE_INSTALL_LIBDIR}")

# Licence texts travel with the binaries: the archives contain whisper.cpp/ggml,
# the vendored Parakeet runtime and the Silero VAD model (all MIT). The files
# live at the repository root (absent when native/ is consumed on its own).
foreach(_f LICENSE NOTICE THIRD_PARTY_NOTICES.md)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../${_f}")
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/../${_f}" DESTINATION "share/licenses/parlance")
    endif()
endforeach()

# ----------------------------------------------------------------------------
# Tools and tests
# ----------------------------------------------------------------------------

if(PARLANCE_BUILD_CLI)
    add_executable(parlance-cli tools/parlance-cli/main.cpp tools/parlance-cli/wav.cpp)
    target_link_libraries(parlance-cli PRIVATE parlance)
    if(WIN32)
        target_link_libraries(parlance-cli PRIVATE shell32) # CommandLineToArgvW
    endif()
    target_include_directories(parlance-cli PRIVATE tools/parlance-cli src)
    parlance_executable_defaults(parlance-cli)
    install(TARGETS parlance-cli RUNTIME DESTINATION bin)
endif()

if(PARLANCE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(PARLANCE_WHISPER AND PARLANCE_PARAKEET)
    set(_parlance_pk_on ON)
else()
    set(_parlance_pk_on OFF)
endif()
message(STATUS "parlance: whisper=${PARLANCE_WHISPER} parakeet=${_parlance_pk_on} gpu=${PARLANCE_GPU} x86=${PARLANCE_X86_BASELINE} "
               "static_crt=${PARLANCE_MSVC_STATIC_CRT} sanitize='${PARLANCE_SANITIZE}'")
