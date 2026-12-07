cmake_minimum_required(VERSION 3.12)

# Standalone host build for the pico-json-reader regression tests.
#
# Deliberately does NOT use the Pico SDK: the library is portable C, so
# the tests can run on the host (and under sanitizers). Build and run:
#
#   cmake -S test -B build/test && cmake --build build/test
#   ./build/test/pico-json-reader-tests        (or: ctest --test-dir build/test)
#
# Sanitizer variant (the --wrap counting shim conflicts with ASan's
# allocator, so ASAN builds disable it):
#
#   cmake -S test -B build/test-asan -DJSON_TESTS_ASAN=ON
#   cmake --build build/test-asan && ./build/test-asan/pico-json-reader-tests

project(pico-json-reader-tests C)

set(CMAKE_C_STANDARD 11)

option(JSON_TESTS_MALLOC_COUNT
  "Count malloc/calloc/realloc/free via -Wl,--wrap (needs GNU ld or lld)" ON)
option(JSON_TESTS_ASAN
  "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

if(JSON_TESTS_ASAN)
  set(JSON_TESTS_MALLOC_COUNT OFF)
endif()

add_executable(pico-json-reader-tests
  test_main.c
  ${CMAKE_CURRENT_LIST_DIR}/../src/pico-json-reader.c
)

target_include_directories(pico-json-reader-tests PRIVATE
  ${CMAKE_CURRENT_LIST_DIR}/../src/include
  ${CMAKE_CURRENT_LIST_DIR}/../jsmn
)

# The library uses strndup (POSIX 2008) and, pre-fix, strnstr (GNU);
# gcc >= 14 makes implicit declarations an error, so enable GNU
# extensions for the host build.
target_compile_definitions(pico-json-reader-tests PRIVATE
  _GNU_SOURCE
  # The regression tests parse documents larger than the library's
  # default 4096-byte cap; this also exercises the documented override
  # mechanism (see the README, "Input size limits").
  MAX_JSON_INPUT_LENGTH=65536
)

target_compile_options(pico-json-reader-tests PRIVATE -Wall -Wextra)

if(JSON_TESTS_MALLOC_COUNT)
  target_compile_definitions(pico-json-reader-tests PRIVATE JSON_TESTS_MALLOC_COUNT)
  target_link_options(pico-json-reader-tests PRIVATE
    -Wl,--wrap=malloc
    -Wl,--wrap=calloc
    -Wl,--wrap=realloc
    -Wl,--wrap=free
  )
endif()

if(JSON_TESTS_ASAN)
  target_compile_options(pico-json-reader-tests PRIVATE
    -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1
  )
  target_link_options(pico-json-reader-tests PRIVATE
    -fsanitize=address,undefined
  )
endif()

enable_testing()
add_test(NAME pico-json-reader-tests COMMAND pico-json-reader-tests)
