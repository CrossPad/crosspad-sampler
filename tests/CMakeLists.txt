# Host test of the pad logic, no board and no LVGL: SamplerPadLogic under
# crosspad-core's own PadManager, fed a finger's and a take's presses.
#   cmake -S tests -B tests/build && cmake --build tests/build -j && ctest --test-dir tests/build
# crosspad-core is the sibling component of a platform checkout, else
# -DCROSSPAD_CORE_DIR=<path>. Offline: -DFETCHCONTENT_SOURCE_DIR_CATCH2=<dir>
# -DFETCHCONTENT_SOURCE_DIR_ARDUINOJSON=<dir>.

cmake_minimum_required(VERSION 3.14)
project(crosspad-sampler-tests CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CROSSPAD_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../crosspad-core"
    CACHE PATH "crosspad-core source tree (2.66.0 or later: effect pads)")
if(NOT EXISTS "${CROSSPAD_CORE_DIR}/include/crosspad/sampler/PadFx.hpp")
    message(FATAL_ERROR "crosspad-core with effect pads not found at ${CROSSPAD_CORE_DIR}; pass -DCROSSPAD_CORE_DIR=<path>")
endif()

include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG        v3.5.0
)
FetchContent_MakeAvailable(Catch2)

# CrosspadSettings needs it; the same version crosspad-core's own tests take.
FetchContent_Declare(
    ArduinoJson
    GIT_REPOSITORY https://github.com/bblanchon/ArduinoJson.git
    GIT_TAG        v7.3.0
)
FetchContent_MakeAvailable(ArduinoJson)

add_subdirectory(${CROSSPAD_CORE_DIR} ${CMAKE_CURRENT_BINARY_DIR}/crosspad-core)

include(CTest)
include(Catch)

set(SAMPLER_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
add_executable(crosspad_sampler_logic_tests
    test_pad_logic_fx.cpp
    ${SAMPLER_DIR}/src/SamplerPadLogic.cpp
    ${SAMPLER_DIR}/src/SamplerPlatformCallbacks.cpp
    ${SAMPLER_DIR}/src/logic/pad_color_manager.cpp
)
target_include_directories(crosspad_sampler_logic_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/stubs       # lvgl.h
    ${SAMPLER_DIR}/include
)
target_compile_definitions(crosspad_sampler_logic_tests PRIVATE PLATFORM_PC=1 USE_LVGL=1)
target_compile_options(crosspad_sampler_logic_tests PRIVATE -Wall -Wextra -O1)
target_link_libraries(crosspad_sampler_logic_tests PRIVATE crosspad-core Catch2::Catch2WithMain)
catch_discover_tests(crosspad_sampler_logic_tests)
