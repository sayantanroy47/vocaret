# cmake -DIN=<file> -DOUT=<file.cpp> -DSYMBOL=<name> -DSHA256=<hex> -P EmbedFile.cmake
# Writes a C++ source defining `extern const unsigned char SYMBOL[]` and
# `extern const unsigned long long SYMBOL_size` with the file's bytes.
file(SHA256 "${IN}" _sha)
if(NOT _sha STREQUAL "${SHA256}")
    message(FATAL_ERROR "EmbedFile: ${IN} has SHA-256 ${_sha}, expected ${SHA256}")
endif()
file(READ "${IN}" _hex HEX)
string(LENGTH "${_hex}" _len)
math(EXPR _n "${_len} / 2")
# 16 bytes per line. One capture group per expression: older CMake (3.22 on
# Ubuntu 22.04) cannot compile a pattern with 17 groups, so the line break is
# inserted on the hex text first.
string(REPEAT "[0-9a-f]" 32 _line)
string(REGEX REPLACE "(${_line})" "\\1\n" _hex "${_hex}")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
file(WRITE "${OUT}.tmp"
"// Generated from ${IN} by cmake/EmbedFile.cmake. Do not edit.\n"
"extern const unsigned char ${SYMBOL}[];\nextern const unsigned long long ${SYMBOL}_size;\n"
"const unsigned char ${SYMBOL}[] = {\n${_bytes}\n};\nconst unsigned long long ${SYMBOL}_size = ${_n}ull;\n")
file(RENAME "${OUT}.tmp" "${OUT}")
