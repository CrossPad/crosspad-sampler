# Host test, no board and no LVGL: what a failed save leaves of a kit's edits.
#   cmake -S tests/kit_save -B build && cmake --build build && ctest --test-dir build
# crosspad-core is the sibling component of a platform checkout, else
# -DCROSSPAD_CORE_DIR=<path>. Offline: -DFETCHCONTENT_SOURCE_DIR_CATCH2=<dir>
# -DFETCHCONTENT_SOURCE_DIR_ARDUINOJSON=<dir>.

cmake_minimum_required(VERSION 3.16)
project(crosspad-sampler-kit-save-tests CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CROSSPAD_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../crosspad-core"
    CACHE PATH "crosspad-core source tree")

include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.5.0
)
FetchContent_MakeAvailable(Catch2)
add_subdirectory(${CROSSPAD_CORE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/crosspad-core EXCLUDE_FROM_ALL)

include(CTest)
include(Catch)

add_executable(crosspad_sampler_kit_save_tests test_save_edits.cpp)
target_include_directories(crosspad_sampler_kit_save_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../include)
target_link_libraries(crosspad_sampler_kit_save_tests PRIVATE crosspad-core Catch2::Catch2WithMain)
catch_discover_tests(crosspad_sampler_kit_save_tests)
