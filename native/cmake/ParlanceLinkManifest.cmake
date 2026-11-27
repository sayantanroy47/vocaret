# Generates lib/parlance-link.txt from the real link interface of a target.
#
# Format (one directive per line, in link order):
#   cxx:<libstdc++|libc++|msvc>      first line: C++ runtime the archives were compiled against
#   crt:<md|mt|none>                 second line: MSVC C runtime (/MD, /MT), none elsewhere
#   static:<name>                    static archive in lib/, without prefix/extension
#   search:<absolute dir>            add to the library search path (precedes the libs that need it)
#   system:<name>                    system library (-l<name> / <name>.lib)
#   framework:<name>                 Apple framework
#
# The walk follows LINK_LIBRARIES / INTERFACE_LINK_LIBRARIES recursively, so
# whatever whisper.cpp/ggml add for the selected options (Threads, m, dl,
# Accelerate, Metal, Vulkan, CUDA ...) ends up in the file without anybody
# maintaining a list by hand.

include(CheckCXXSourceCompiles)

function(_parlance_detect_cxx_runtime out_var)
    if(MSVC)
        set(${out_var} "msvc" PARENT_SCOPE)
        return()
    endif()
    check_cxx_source_compiles("
        #include <cstddef>
        #if !defined(_LIBCPP_VERSION)
        #error not libc++
        #endif
        int main() { return 0; }" PARLANCE_CXX_IS_LIBCXX)
    if(PARLANCE_CXX_IS_LIBCXX)
        set(${out_var} "libc++" PARENT_SCOPE)
    else()
        set(${out_var} "libstdc++" PARENT_SCOPE)
    endif()
endfunction()

# Normalises one link item into a directive ("" = ignore, "@target" = recurse).
function(_parlance_classify_item item out_var)
    set(i "${item}")
    # Directory-scoped target references look like "name::@(dir-id)".
    string(REGEX REPLACE "::@\\([^)]*\\)$" "" i "${i}")
    if(i STREQUAL "" OR i STREQUAL "::@" OR i MATCHES "^::@")
        set(${out_var} "" PARENT_SCOPE)
        return()
    endif()
    # Unwrap $<LINK_ONLY:x>.
    if(i MATCHES "^\\$<LINK_ONLY:(.+)>$")
        set(i "${CMAKE_MATCH_1}")
    endif()
    if(i MATCHES "^\\$<")
        # Configuration/language dependent generator expressions are not
        # expected in whisper/ggml link interfaces; flag them loudly.
        message(WARNING "parlance-link.txt: skipping generator expression link item '${i}'")
        set(${out_var} "" PARENT_SCOPE)
        return()
    endif()
    if(TARGET "${i}")
        set(${out_var} "@${i}" PARENT_SCOPE)
        return()
    endif()
    if(i MATCHES "^-framework[ ]+(.+)$")
        set(${out_var} "framework:${CMAKE_MATCH_1}" PARENT_SCOPE)
        return()
    endif()
    if(i MATCHES "([^/\\\\]+)\\.framework/?$")
        set(${out_var} "framework:${CMAKE_MATCH_1}" PARENT_SCOPE)
        return()
    endif()
    if(i STREQUAL "-pthread" OR i STREQUAL "-lpthread" OR i STREQUAL "pthread")
        set(${out_var} "system:pthread" PARENT_SCOPE)
        return()
    endif()
    if(i MATCHES "^-l(.+)$")
        set(${out_var} "system:${CMAKE_MATCH_1}" PARENT_SCOPE)
        return()
    endif()
    if(i MATCHES "^-")
        message(WARNING "parlance-link.txt: skipping linker flag '${i}'")
        set(${out_var} "" PARENT_SCOPE)
        return()
    endif()
    # A path or bare library name. An absolute path (Vulkan SDK, CUDA,
    # Homebrew ...) also needs its directory on the search path.
    get_filename_component(_name "${i}" NAME)
    string(REGEX REPLACE "\\.(lib|a|so|dylib|tbd)(\\.[0-9.]+)?$" "" _name "${_name}")
    if(NOT MSVC)
        string(REGEX REPLACE "^lib" "" _name "${_name}")
    endif()
    if(IS_ABSOLUTE "${i}")
        get_filename_component(_dir "${i}" DIRECTORY)
        set(${out_var} "search:${_dir};system:${_name}" PARENT_SCOPE)
    else()
        set(${out_var} "system:${_name}" PARENT_SCOPE)
    endif()
endfunction()

# IMPORTED_LOCATION for the active configuration, then the generic one.
function(_parlance_imported_location tgt out_var)
    set(_loc "")
    if(CMAKE_BUILD_TYPE)
        string(TOUPPER "${CMAKE_BUILD_TYPE}" _cfg)
        get_target_property(_loc "${tgt}" IMPORTED_LOCATION_${_cfg})
    endif()
    if(NOT _loc)
        get_target_property(_loc "${tgt}" IMPORTED_LOCATION)
    endif()
    if(NOT _loc)
        foreach(_c RELEASE RELWITHDEBINFO MINSIZEREL DEBUG NOCONFIG)
            get_target_property(_loc "${tgt}" IMPORTED_LOCATION_${_c})
            if(_loc)
                break()
            endif()
        endforeach()
    endif()
    set(${out_var} "${_loc}" PARENT_SCOPE)
endfunction()

# Depth-first walk. Appends to the caller's _pl_order (static targets in
# post-order) and _pl_system (directives in first-seen order).
function(_parlance_visit tgt)
    get_property(_seen GLOBAL PROPERTY _PARLANCE_VISITED)
    if("${tgt}" IN_LIST _seen)
        return()
    endif()
    set_property(GLOBAL APPEND PROPERTY _PARLANCE_VISITED "${tgt}")

    # Resolve ALIAS targets to the real one.
    get_target_property(_aliased "${tgt}" ALIASED_TARGET)
    if(_aliased)
        _parlance_visit("${_aliased}")
        return()
    endif()

    get_target_property(_type "${tgt}" TYPE)
    get_target_property(_imported "${tgt}" IMPORTED)
    set(_items "")
    if(NOT _type STREQUAL "INTERFACE_LIBRARY" AND NOT _imported)
        get_target_property(_ll "${tgt}" LINK_LIBRARIES)
        if(_ll)
            list(APPEND _items ${_ll})
        endif()
    endif()
    get_target_property(_ill "${tgt}" INTERFACE_LINK_LIBRARIES)
    if(_ill)
        list(APPEND _items ${_ill})
    endif()

    foreach(_it IN LISTS _items)
        _parlance_classify_item("${_it}" _d)
        if(_d MATCHES "^@(.+)$")
            _parlance_visit("${CMAKE_MATCH_1}")
        elseif(_d)
            set_property(GLOBAL APPEND PROPERTY _PARLANCE_SYSTEM ${_d})
        endif()
    endforeach()

    if(_type STREQUAL "STATIC_LIBRARY")
        if(_imported)
            _parlance_imported_location("${tgt}" _loc)
            if(_loc)
                _parlance_classify_item("${_loc}" _d)
                set_property(GLOBAL APPEND PROPERTY _PARLANCE_SYSTEM ${_d})
            endif()
        else()
            set_property(GLOBAL APPEND PROPERTY _PARLANCE_ORDER "${tgt}")
        endif()
    elseif(_type STREQUAL "SHARED_LIBRARY" OR _type STREQUAL "UNKNOWN_LIBRARY")
        if(_imported)
            get_target_property(_loc "${tgt}" IMPORTED_IMPLIB)
            if(NOT _loc)
                _parlance_imported_location("${tgt}" _loc)
            endif()
            if(_loc)
                _parlance_classify_item("${_loc}" _d)
                set_property(GLOBAL APPEND PROPERTY _PARLANCE_SYSTEM ${_d})
            endif()
        else()
            message(FATAL_ERROR "parlance-link.txt: '${tgt}' is a shared library; the install tree must be fully static")
        endif()
    elseif(_type STREQUAL "OBJECT_LIBRARY")
        # Objects are folded into the consuming static archive.
    endif()
endfunction()

# parlance_generate_link_manifest(<target> <output-file> <out-var-static-targets>)
function(parlance_generate_link_manifest root output out_targets)
    set_property(GLOBAL PROPERTY _PARLANCE_VISITED "")
    set_property(GLOBAL PROPERTY _PARLANCE_ORDER "")
    set_property(GLOBAL PROPERTY _PARLANCE_SYSTEM "")
    _parlance_visit("${root}")
    get_property(_order GLOBAL PROPERTY _PARLANCE_ORDER)
    get_property(_system GLOBAL PROPERTY _PARLANCE_SYSTEM)

    # Post-order lists dependencies first; static linking wants dependents first.
    list(REVERSE _order)
    list(REMOVE_DUPLICATES _order)
    if(_system)
        list(REMOVE_DUPLICATES _system)
    endif()

    # glibc keeps libm/libdl/libpthread separate on older systems; ggml asks
    # for them through its link interface, Threads::Threads may resolve to
    # nothing on glibc >= 2.34. Keep pthread explicit for non-Apple Unix.
    if(UNIX AND NOT APPLE AND NOT "system:pthread" IN_LIST _system)
        list(APPEND _system "system:pthread")
    endif()
    # ggml-cpu reads the CPU name from the registry (RegOpenKeyExA & co.) but
    # its target does not declare advapi32; CMake/MSVC consumers get it from
    # the default library list, other linkers (rustc) do not. Verified by
    # linking tools/link-check with CMAKE_C_STANDARD_LIBRARIES="".
    if(WIN32 AND NOT "system:advapi32" IN_LIST _system)
        list(APPEND _system "system:advapi32")
    endif()

    _parlance_detect_cxx_runtime(_cxx)
    # Second line: the MSVC C runtime every archive was compiled with.
    if(MSVC)
        if(PARLANCE_MSVC_STATIC_CRT)
            set(_crt "mt")
        else()
            set(_crt "md")
        endif()
    else()
        set(_crt "none")
    endif()
    set(_content "cxx:${_cxx}\ncrt:${_crt}\n")
    foreach(_t IN LISTS _order)
        string(APPEND _content "static:$<TARGET_FILE_BASE_NAME:${_t}>\n")
    endforeach()
    foreach(_s IN LISTS _system)
        string(APPEND _content "${_s}\n")
    endforeach()
    file(GENERATE OUTPUT "${output}" CONTENT "${_content}")

    string(REPLACE ";" ", " _pretty "${_order}")
    message(STATUS "parlance: static link order: ${_pretty}")
    string(REPLACE ";" ", " _pretty "${_system}")
    message(STATUS "parlance: system link items: ${_pretty}")
    set(${out_targets} "${_order}" PARENT_SCOPE)
endfunction()
