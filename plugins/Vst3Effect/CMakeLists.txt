if(NOT (WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8))
	return()
endif()
if(NOT TARGET vst3base)
	return()
endif()

INCLUDE(BuildPlugin)
LINK_DIRECTORIES("${CMAKE_CURRENT_BINARY_DIR}/..")
IF(LMMS_BUILD_LINUX)
	LINK_LIBRARIES(-Wl,--enable-new-dtags)
	SET(CMAKE_BUILD_WITH_INSTALL_RPATH TRUE)
	SET(CMAKE_INSTALL_RPATH "$ORIGIN")
ELSE()
	SET(CMAKE_INSTALL_RPATH "${CMAKE_INSTALL_PREFIX}/${PLUGIN_DIR}")
ENDIF()

BUILD_PLUGIN(vst3effect
	Vst3Effect.cpp
	Vst3EffectControls.cpp
	Vst3SubPluginFeatures.cpp
	Vst3Effect.h
	Vst3EffectControls.h
	Vst3SubPluginFeatures.h
	MOCFILES Vst3EffectControls.h
	EMBEDDED_RESOURCES *.png *.svg)
TARGET_LINK_LIBRARIES(vst3effect vst3base)
