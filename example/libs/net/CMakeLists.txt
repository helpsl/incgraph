add_library(net STATIC src/net.cpp src/net2.cpp)
target_include_directories(net
  INTERFACE include
  PRIVATE   src)
set_target_properties(net PROPERTIES UNITY_BUILD ON)
