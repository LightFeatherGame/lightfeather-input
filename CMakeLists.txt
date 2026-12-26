cmake_minimum_required(VERSION 3.16)

project(lightfeather_input VERSION 1.5.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(lightfeather_input STATIC
    include/lightfeather_input.h
    src/lightfeather_input.cpp
    src/lightfeather_input_gamepad.cpp
)

target_include_directories(lightfeather_input PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(WIN32)
    target_link_libraries(lightfeather_input PUBLIC dinput8 dxguid)
endif()

option(LIGHTFEATHER_INPUT_BUILD_TESTS "Build LightFeather Input self-test/benchmark" OFF)
if(LIGHTFEATHER_INPUT_BUILD_TESTS)
    enable_testing()
    add_executable(lightfeather_input_test tests/bench.cpp)
    target_link_libraries(lightfeather_input_test PRIVATE lightfeather_input)
    add_test(NAME lightfeather_input COMMAND lightfeather_input_test)
endif()
