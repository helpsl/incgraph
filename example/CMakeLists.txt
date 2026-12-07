cmake_minimum_required(VERSION 3.25)
project(incgraph_example C CXX)

include(FetchContent)
FetchContent_Declare(extlib URL ${CMAKE_CURRENT_SOURCE_DIR}/third_party_src/extlib SYSTEM)
FetchContent_MakeAvailable(extlib)
add_subdirectory(third_party/tinylib)

add_subdirectory(libs/util)
add_subdirectory(libs/net)
add_subdirectory(libs/compat)
add_subdirectory(libs/core)
add_subdirectory(app)
add_subdirectory(tool)
