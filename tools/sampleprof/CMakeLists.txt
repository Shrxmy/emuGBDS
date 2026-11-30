cmake_minimum_required(VERSION 3.20)
project(sampleprof LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(sampleprof sampleprof.cpp)
target_link_libraries(sampleprof PRIVATE dbghelp winmm psapi)
target_compile_definitions(sampleprof PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
