cmake_minimum_required(VERSION 3.16)
project(incgraph VERSION 0.4.0 DESCRIPTION "CMake include-graph and header-conflict analyser" LANGUAGES CXX)

option(INCGRAPH_STATIC_RUNTIME "Link the C/C++ runtime statically, so the executable needs nothing installed" ON)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
  set(_top ON)
else()
  set(_top OFF)
endif()
option(INCGRAPH_BUILD_TESTS "Build the unit tests" ${_top})

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---- embed the CMake hook into the executable ---------------------------------------------------
set(_hook "${CMAKE_CURRENT_SOURCE_DIR}/cmake/IncGraphHook.cmake")
set(_gen "${CMAKE_CURRENT_BINARY_DIR}/generated")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_hook}")
file(READ "${_hook}" _text)
# Split into raw-string chunks (MSVC limits a single string literal to ~16 KB).
string(LENGTH "${_text}" _len)
set(_chunks "")
set(_pos 0)
while(_pos LESS _len)
  string(SUBSTRING "${_text}" ${_pos} 8000 _piece)
  string(APPEND _chunks "    R\"incgraph_hook(${_piece})incgraph_hook\"\n")
  math(EXPR _pos "${_pos} + 8000")
endwhile()
file(WRITE "${_gen}/hook.cpp.tmp"
  "// generated from cmake/IncGraphHook.cmake - do not edit\n#include \"hook.hpp\"\n"
  "const char* const INCGRAPH_HOOK_TEXT =\n${_chunks};\n")
configure_file("${_gen}/hook.cpp.tmp" "${_gen}/hook.cpp" COPYONLY)
configure_file(src/version.hpp.in "${_gen}/version.hpp" @ONLY)

# ---- targets -------------------------------------------------------------------------------------
add_library(incgraph_core STATIC
  src/util.cpp src/json.cpp src/genex.cpp src/model.cpp src/resolve.cpp src/analyze.cpp
  src/scope.cpp src/report.cpp src/ci.cpp src/verify.cpp "${_gen}/hook.cpp")
target_include_directories(incgraph_core PUBLIC src "${_gen}")
target_compile_features(incgraph_core PUBLIC cxx_std_17)
set_target_properties(incgraph_core PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
  target_compile_options(incgraph_core PUBLIC /W3 /utf-8 /permissive- /EHsc)
  target_compile_definitions(incgraph_core PUBLIC _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
  target_compile_options(incgraph_core PRIVATE -Wall -Wextra)
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9)
  target_link_libraries(incgraph_core PUBLIC stdc++fs)
endif()

add_executable(incgraph src/main.cpp)
target_link_libraries(incgraph PRIVATE incgraph_core)

# ---- no runtime dependencies ---------------------------------------------------------------------
function(incgraph_static_runtime tgt)
  if(NOT INCGRAPH_STATIC_RUNTIME)
    return()
  endif()
  if(MSVC)
    set_property(TARGET ${tgt} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  elseif(APPLE)
    # libc++ / libSystem ship with every macOS: nothing to do
  elseif(MINGW)
    target_link_options(${tgt} PRIVATE -static)
  elseif(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_LINK_OPTIONS -static)
    check_cxx_source_compiles("#include <string>\nint main(){std::string s(\"x\");return (int)s.size()-1;}" INCGRAPH_CAN_LINK_STATIC)
    unset(CMAKE_REQUIRED_LINK_OPTIONS)
    if(INCGRAPH_CAN_LINK_STATIC)
      target_link_options(${tgt} PRIVATE -static)                     # fully static: runs on any Linux
    else()
      target_link_options(${tgt} PRIVATE -static-libstdc++ -static-libgcc)
    endif()
  endif()
endfunction()
incgraph_static_runtime(incgraph)
if(MSVC)
  set_property(TARGET incgraph_core PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# ---- install: bin/incgraph + share/incgraph/IncGraphHook.cmake -----------------------------------
include(GNUInstallDirs)
install(TARGETS incgraph RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES cmake/IncGraphHook.cmake DESTINATION ${CMAKE_INSTALL_DATADIR}/incgraph)

# ---- tests ---------------------------------------------------------------------------------------
if(INCGRAPH_BUILD_TESTS)
  enable_testing()
  add_executable(incgraph_tests tests/unit_tests.cpp)
  target_link_libraries(incgraph_tests PRIVATE incgraph_core)
  incgraph_static_runtime(incgraph_tests)
  add_test(NAME unit COMMAND incgraph_tests)
endif()
