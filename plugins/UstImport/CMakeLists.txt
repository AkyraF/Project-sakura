include(BuildPlugin)
find_package(yaml-cpp REQUIRED)
build_plugin(ustimport UstImport.cpp UstImport.h MOCFILES UstImport.h)
target_link_libraries(ustimport yaml-cpp::yaml-cpp)
