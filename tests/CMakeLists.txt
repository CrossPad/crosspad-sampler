# Host tests, no board. Two programs:
#  - crosspad_sampler_logic_tests: SamplerPadLogic under crosspad-core's own
#    PadManager, fed a finger's and a take's presses. No LVGL.
#  - crosspad_sampler_tests: every sentence the pad editor's info line can show
#    is measured in the line's font and must fit on it.
#   cmake -S tests -B tests/build && cmake --build tests/build -j && ctest --test-dir tests/build
# crosspad-core is the sibling component of a platform checkout, else
# -DCROSSPAD_CORE_DIR=<path>. LVGL is the platform checkout's managed component
# (the board's version, so the board's Montserrat 10), else -DLVGL_DIR=<path>,
# else it is fetched. Offline: -DFETCHCONTENT_SOURCE_DIR_CATCH2=<dir>
# -DFETCHCONTENT_SOURCE_DIR_ARDUINOJSON=<dir>.

cmake_minimum_required(VERSION 3.14)
project(crosspad-sampler-tests C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CROSSPAD_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../crosspad-core"
    CACHE PATH "crosspad-core source tree (2.66.0 or later: effect pads)")
if(NOT EXISTS "${CROSSPAD_CORE_DIR}/include/crosspad/sampler/PadFx.hpp")
    message(FATAL_ERROR "crosspad-core with effect pads not found at ${CROSSPAD_CORE_DIR}; pass -DCROSSPAD_CORE_DIR=<path>")
endif()
set(LVGL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../managed_components/lvgl__lvgl"
    CACHE PATH "LVGL source tree (the board builds 9.3.0)")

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

# ── the pad logic (test_pad_logic_fx.cpp) ───────────────────────────────────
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

# ── the pad editor's texts, measured (test_pad_editor_info.cpp) ─────────────
if(NOT EXISTS "${LVGL_DIR}/src/lv_init.c")
    FetchContent_Declare(
        lvgl
        GIT_REPOSITORY https://github.com/lvgl/lvgl.git
        GIT_TAG        v9.3.0
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  none          # its sources only: built below with tests/lv_conf.h
    )
    FetchContent_MakeAvailable(lvgl)
    set(LVGL_DIR "${lvgl_SOURCE_DIR}" CACHE PATH "LVGL source tree (the board builds 9.3.0)" FORCE)
endif()
file(GLOB_RECURSE _lvgl_srcs "${LVGL_DIR}/src/*.c")
add_library(sampler_test_lvgl STATIC ${_lvgl_srcs})
target_compile_definitions(sampler_test_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
target_include_directories(sampler_test_lvgl PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${LVGL_DIR} ${LVGL_DIR}/src)
target_compile_options(sampler_test_lvgl PRIVATE -O1 -w)

add_executable(crosspad_sampler_tests test_pad_editor_info.cpp)
target_compile_features(crosspad_sampler_tests PRIVATE cxx_std_20)
target_include_directories(crosspad_sampler_tests PRIVATE ${SAMPLER_DIR}/src/ui)
target_compile_definitions(crosspad_sampler_tests PRIVATE
    PAD_EDITOR_SOURCE="${SAMPLER_DIR}/src/ui/pad_editor.cpp")
target_compile_options(crosspad_sampler_tests PRIVATE -Wall -Wextra -O2)
target_link_libraries(crosspad_sampler_tests PRIVATE sampler_test_lvgl Catch2::Catch2WithMain)
catch_discover_tests(crosspad_sampler_tests)
