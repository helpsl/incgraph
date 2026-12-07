add_executable(tool tool.cpp)
target_link_libraries(tool PRIVATE core)       # no net: util's config.h on its own path
target_precompile_headers(tool REUSE_FROM app)
