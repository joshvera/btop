# SPDX-License-Identifier: Apache-2.0

include(FetchContent)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG v1.17.0
  FIND_PACKAGE_ARGS NAMES GTest
)
FetchContent_MakeAvailable(googletest)

add_library(libbtop_test)
target_include_directories(libbtop_test PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(libbtop_test libbtop GTest::gtest_main)

set(TEST_SOURCES config.cpp cpu_names.cpp tools.cpp cpu_box_property_test.cpp)
if(APPLE)
  list(APPEND TEST_SOURCES ioreport_test.cpp)
endif()
add_executable(btop_test ${TEST_SOURCES})
target_link_libraries(btop_test libbtop_test)

include(GoogleTest)
gtest_discover_tests(btop_test)

if(APPLE)
  # Replaces system calls for the whole executable, so it is kept apart from the other tests
  add_executable(btop_proc_stall_test proc_stall_test.cpp)
  target_link_libraries(btop_proc_stall_test libbtop_test)
  gtest_discover_tests(btop_proc_stall_test)
endif()
