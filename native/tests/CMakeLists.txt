# Plain C++ test executables registered with CTest (no framework).
#   fake-backend tests: always run, no model files needed
#   whisper/parakeet:   real models; skip (exit code 77 -> SKIPPED) when models are missing

set(VOCARET_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "repo root (for models/ and samples)")
get_filename_component(VOCARET_REPO_ROOT "${VOCARET_REPO_ROOT}" ABSOLUTE)

set(VOCARET_FAKE_TESTS
    test_api
    test_dsp
    test_lifecycle
    test_backpressure
    test_flush
    test_partials
    test_notify
    test_stress
    test_engine
    test_cleanup
    test_fuzz
)

foreach(t IN LISTS VOCARET_FAKE_TESTS)
    add_executable(${t} ${t}.cpp)
    target_link_libraries(${t} PRIVATE vocaret)
    target_include_directories(${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../src)
    vocaret_executable_defaults(${t})
    add_test(NAME ${t} COMMAND ${t})
    set_tests_properties(${t} PROPERTIES TIMEOUT 300 LABELS fake)
endforeach()

if(VOCARET_WHISPER)
    add_executable(test_whisper test_whisper.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../tools/vocaret-cli/wav.cpp)
    target_link_libraries(test_whisper PRIVATE vocaret whisper)
    target_include_directories(test_whisper PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../src
                                                    ${CMAKE_CURRENT_SOURCE_DIR}/../tools/vocaret-cli)
    vocaret_executable_defaults(test_whisper)
    target_compile_definitions(test_whisper PRIVATE "VOCARET_REPO_ROOT=\"${VOCARET_REPO_ROOT}\"")
    add_test(NAME test_whisper COMMAND test_whisper)
    set_tests_properties(test_whisper PROPERTIES TIMEOUT 1200 LABELS whisper SKIP_RETURN_CODE 77)
endif()

if(VOCARET_WHISPER AND VOCARET_PARAKEET)
    add_executable(test_parakeet test_parakeet.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../tools/vocaret-cli/wav.cpp)
    target_link_libraries(test_parakeet PRIVATE vocaret)
    target_include_directories(test_parakeet PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/../src
                                                     ${CMAKE_CURRENT_SOURCE_DIR}/../tools/vocaret-cli)
    vocaret_executable_defaults(test_parakeet)
    target_compile_definitions(test_parakeet PRIVATE "VOCARET_REPO_ROOT=\"${VOCARET_REPO_ROOT}\"")
    add_test(NAME test_parakeet COMMAND test_parakeet)
    set_tests_properties(test_parakeet PROPERTIES TIMEOUT 1200 LABELS parakeet SKIP_RETURN_CODE 77)
endif()
