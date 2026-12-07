add_executable(app main.cpp nopch.cpp)
target_link_libraries(app PRIVATE net core ext::extlib tinylib)    # net first => net's config.h wins here
target_precompile_headers(app PRIVATE pch.h)
set_source_files_properties(nopch.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
