add_library(util STATIC util.cpp cutil.c)
add_library(Util::util ALIAS util)
target_include_directories(util PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
