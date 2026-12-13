cmake_minimum_required(VERSION 3.16)
project(bentrix_c VERSION 0.1.0 LANGUAGES C)

# The Bentrix C client: bentrix_client.{h,c} (the connection), bentrix_tools.{h,c} (a function a catalogue entry),
# bentrix_bench.{h,c} (the workbench object and its records), bentrix_scenario.{h,c} (a scenario, a curriculum and a space built
# from code), bentrix_forecast.{h,c} and bentrix_output.{h,c} (a model's forecast and outputs on the chart), and nothing else (no
# dependency but the C library and the platform's sockets). Add the files you use to any project, or build it here:
#
#   cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure
#
# Options: -DBENTRIX_SANITIZE=ON builds the tests under AddressSanitizer + UBSan (gcc/clang).
option(BENTRIX_SANITIZE "Build the tests under AddressSanitizer and UBSan" OFF)
option(BENTRIX_BUILD_TESTS "Build the tests" ON)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_library(bentrix_client bentrix_client.c bentrix_tools.c bentrix_bench.c bentrix_scenario.c bentrix_forecast.c bentrix_output.c)
add_library(Bentrix::client ALIAS bentrix_client)
target_include_directories(bentrix_client PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}> $<INSTALL_INTERFACE:include>)
if(NOT WIN32)
  target_compile_definitions(bentrix_client PRIVATE _POSIX_C_SOURCE=200809L)
  target_link_libraries(bentrix_client PUBLIC m ${CMAKE_DL_LIBS})
else()
  target_link_libraries(bentrix_client PUBLIC ws2_32)
endif()
if(MSVC)
  target_compile_options(bentrix_client PRIVATE /W4)
else()
  target_compile_options(bentrix_client PRIVATE -Wall -Wextra -Wpedantic)
endif()

# A pkg-config file for build systems that read one.
configure_file(bentrix-client.pc.in bentrix-client.pc @ONLY)
install(TARGETS bentrix_client EXPORT BentrixClientTargets ARCHIVE DESTINATION lib LIBRARY DESTINATION lib INCLUDES DESTINATION include)
install(FILES bentrix_client.h bentrix_tools.h bentrix_bench.h bentrix_scenario.h bentrix_forecast.h bentrix_output.h DESTINATION include)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/bentrix-client.pc DESTINATION lib/pkgconfig)
install(EXPORT BentrixClientTargets NAMESPACE Bentrix:: FILE BentrixClientTargets.cmake DESTINATION lib/cmake/BentrixClient)

if(BENTRIX_BUILD_TESTS)
  enable_testing()
  add_executable(bentrix_client_test tests/client_test.c)
  target_link_libraries(bentrix_client_test PRIVATE bentrix_client)
  if(NOT MSVC)
    target_compile_options(bentrix_client_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  if(BENTRIX_SANITIZE AND NOT MSVC)
    target_compile_options(bentrix_client PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_compile_options(bentrix_client_test PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(bentrix_client_test PRIVATE -fsanitize=address,undefined)
  endif()
  add_test(NAME json COMMAND bentrix_client_test json)
  add_test(NAME arguments COMMAND bentrix_client_test arguments)

  # **The key test** (keytest.c): a key is the bearer and pairs with nothing; and, on POSIX, a key for another computer ("bxr_...") is carried by the engine library's link. Its
  # checks of that second kind were written for linkstub.c (the library's two link doors, answering a fixed door and writing what it is told to BX_STUB_LOG) and the fake key
  # `bxr_000...`; a REAL libbentrix refuses the key. So the stub is built here and the test's own environment names it - BENTRIX_FFI (a file) emptied, BENTRIX_FFI_DIR its folder -
  # which overrides whatever the caller has set, for this test only: what it tests does not change with the machine.
  add_executable(bentrix_client_key_test keytest.c)
  target_link_libraries(bentrix_client_key_test PRIVATE bentrix_client)
  if(NOT MSVC)
    target_compile_options(bentrix_client_key_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  if(BENTRIX_SANITIZE AND NOT MSVC)
    target_compile_options(bentrix_client_key_test PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(bentrix_client_key_test PRIVATE -fsanitize=address,undefined)
  endif()
  add_test(NAME key COMMAND bentrix_client_key_test)
  set(_bentrix_stub_env "BENTRIX_FFI=;BENTRIX_FFI_DIR=")
  if(NOT WIN32)
    add_library(bentrix_linkstub SHARED linkstub.c)
    set_target_properties(bentrix_linkstub PROPERTIES
      OUTPUT_NAME bentrix
      POSITION_INDEPENDENT_CODE ON
      LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/linkstub")
    set(_bentrix_stub_env "BENTRIX_FFI=;BENTRIX_FFI_DIR=${CMAKE_CURRENT_BINARY_DIR}/linkstub;BX_STUB_LOG=${CMAKE_CURRENT_BINARY_DIR}/linkstub/log")
  endif()
  set_tests_properties(key PROPERTIES ENVIRONMENT "${_bentrix_stub_env}")
  # the wire tests run against the stub endpoint of the Python SDK's tests (they need python and pytest)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_FOUND AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../python/tests/stub_server.py)
    add_test(NAME wire COMMAND ${Python3_EXECUTABLE} -m pytest -q -p no:cacheprovider ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_client.py)
  endif()
endif()
