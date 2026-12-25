cmake_minimum_required(VERSION 3.16)

project(lightfeather_input VERSION 1.0.0 LANGUAGES CXX)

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
