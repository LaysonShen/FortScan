cmake_minimum_required(VERSION 3.10)

project(FortScan CXX)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(forscan src/forscan.cpp)

if(MSVC)
  target_compile_definitions(forscan PRIVATE
    _WIN32_WINNT=0x0601
    WINVER=0x0601
    UNICODE
    _UNICODE)
  target_compile_options(forscan PRIVATE /W4)
  set_property(TARGET forscan PROPERTY
    VS_GLOBAL_WindowsTargetPlatformVersion "8.1")
endif()

