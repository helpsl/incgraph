include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)   # directory-scoped
add_library(core STATIC src/core.cpp src/legacy.cpp include/core/api.h)
target_include_directories(core PUBLIC include)
target_link_libraries(core PUBLIC Util::util PRIVATE compat)
# legacy.cpp alone also sees net's headers (and they come FIRST)
set_source_files_properties(src/legacy.cpp PROPERTIES
  INCLUDE_DIRECTORIES ${PROJECT_SOURCE_DIR}/libs/net/include)
