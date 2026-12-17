include(BuildPlugin)
build_plugin(vocaloidimport VocaloidImport.cpp VocaloidImport.h MOCFILES VocaloidImport.h)
find_package(ZLIB REQUIRED)
target_link_libraries(vocaloidimport ZLIB::ZLIB)
