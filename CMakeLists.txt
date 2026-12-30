cmake_minimum_required(VERSION 3.20)
project(CRISP VERSION 0.5.0 LANGUAGES CXX)

option(CRISP_BUILD_TESTS "Build CRISP unit tests" ON)
option(CRISP_BUILD_FUZZERS "Build Clang libFuzzer decoder harness" OFF)
find_package(Threads REQUIRED)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(crisp_core
    server/src/protocol.cpp
    server/src/store.cpp
    server/src/value.cpp
    server/src/typed_store.cpp
    server/src/custom_registry.cpp
)
target_include_directories(crisp_core PUBLIC server/include)
target_compile_features(crisp_core PUBLIC cxx_std_20)
if(WIN32)
  # Windows SDK min/max macros otherwise break std::min/std::max in every consumer.
  target_compile_definitions(crisp_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if(MSVC)
  target_compile_options(crisp_core PRIVATE /W4 /permissive-)
else()
  target_compile_options(crisp_core PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()


if(CRISP_BUILD_FUZZERS)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "CRISP_BUILD_FUZZERS requires Clang with libFuzzer support")
  endif()
  # Build an instrumented copy of only the parser sources. This keeps the
  # normal server, SDK and test executables free of fuzzing/sanitizer runtimes.
  add_library(crisp_fuzz_core OBJECT
      server/src/protocol.cpp
      server/src/value.cpp
  )
  target_include_directories(crisp_fuzz_core PUBLIC server/include)
  target_compile_features(crisp_fuzz_core PUBLIC cxx_std_20)
  target_compile_options(crisp_fuzz_core PRIVATE
      -fsanitize=fuzzer-no-link,address,undefined -fno-omit-frame-pointer)

  add_executable(crisp_decoder_fuzz server/fuzz/decoder_fuzz.cpp)
  target_link_libraries(crisp_decoder_fuzz PRIVATE crisp_fuzz_core)
  target_compile_options(crisp_decoder_fuzz PRIVATE
      -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
  target_link_options(crisp_decoder_fuzz PRIVATE
      -fsanitize=fuzzer,address,undefined)
endif()

add_executable(crisp_server
    server/src/main.cpp
    server/src/http_server.cpp
    server/src/config.cpp
    examples/custom_types/custom_types.cpp
)
target_include_directories(crisp_server PRIVATE examples/custom_types)
target_link_libraries(crisp_server PRIVATE crisp_core Threads::Threads)
if(WIN32)
  target_link_libraries(crisp_server PRIVATE ws2_32)
endif()

if(CRISP_BUILD_TESTS)
  enable_testing()
  add_executable(crisp_tests server/tests/test_main.cpp examples/custom_types/custom_types.cpp)
  target_include_directories(crisp_tests PRIVATE examples/custom_types)
  target_link_libraries(crisp_tests PRIVATE crisp_core Threads::Threads)
  add_test(NAME crisp_tests COMMAND crisp_tests)
endif()

add_library(crisp_client server/src/client.cpp)
target_include_directories(crisp_client PUBLIC server/include)
target_link_libraries(crisp_client PUBLIC crisp_core)
if(WIN32)
  target_link_libraries(crisp_client PRIVATE ws2_32)
endif()
if(MSVC)
  target_compile_options(crisp_client PRIVATE /W4 /permissive-)
else()
  target_compile_options(crisp_client PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow)
endif()

add_executable(crisp_cpp_editor examples/cpp_editor/main.cpp)
target_link_libraries(crisp_cpp_editor PRIVATE crisp_client)

add_executable(crisp_typed_editor examples/typed_editor/main.cpp)
target_link_libraries(crisp_typed_editor PRIVATE crisp_client)

add_executable(crisp_custom_object_demo examples/custom_types/client_demo.cpp)
target_include_directories(crisp_custom_object_demo PRIVATE examples/custom_types)
target_link_libraries(crisp_custom_object_demo PRIVATE crisp_client)

if(CRISP_BUILD_TESTS)
  find_package(Python3 COMPONENTS Interpreter QUIET)
  if(Python3_Interpreter_FOUND)
    add_test(NAME crisp_custom_types_integration
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/custom_types_smoke_test.py
              $<TARGET_FILE:crisp_server> $<TARGET_FILE:crisp_custom_object_demo>)
  endif()
  # Browser codec tests require the web workspace's pinned npm dependencies.
  # They run in the dedicated frontend CI job after dependency installation,
  # not in native CTest (which must remain valid without Node/npm installed).
endif()

install(TARGETS crisp_server crisp_core crisp_client crisp_cpp_editor crisp_typed_editor crisp_custom_object_demo
        RUNTIME DESTINATION bin
        ARCHIVE DESTINATION lib)
install(DIRECTORY server/include/crisp DESTINATION include)
install(FILES examples/custom_types/custom_types.hpp DESTINATION include/crisp/examples)
