# Vst3Base - shared in-process VST3 hosting core (Windows x86_64 only for now)
if(NOT (WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8))
	message(STATUS "Vst3Base: VST3 host plug-ins require Windows x86_64 - skipping")
	return()
endif()

set(LMMS_VST3_SDK_PATH "${CMAKE_SOURCE_DIR}/vst3sdk" CACHE PATH "Path to the Steinberg VST3 SDK (3.8 or newer, MIT licensed)")
if(NOT EXISTS "${LMMS_VST3_SDK_PATH}/pluginterfaces/vst/ivstaudioprocessor.h")
	message(WARNING "Vst3Base: VST3 SDK not found at '${LMMS_VST3_SDK_PATH}' - skipping VST3 plug-ins. "
		"Clone it with: git clone --recurse-submodules https://github.com/steinbergmedia/vst3sdk.git vst3sdk")
	return()
endif()

set(VST3_SDK_SOURCES
	base/source/baseiids.cpp
	base/source/fbuffer.cpp
	base/source/fdebug.cpp
	base/source/fdynlib.cpp
	base/source/fobject.cpp
	base/source/fstreamer.cpp
	base/source/fstring.cpp
	base/source/timer.cpp
	base/source/updatehandler.cpp
	base/thread/source/fcondition.cpp
	base/thread/source/flock.cpp
	pluginterfaces/base/conststringtable.cpp
	pluginterfaces/base/coreiids.cpp
	pluginterfaces/base/funknown.cpp
	pluginterfaces/base/ustring.cpp
	public.sdk/source/common/commoniids.cpp
	public.sdk/source/common/commonstringconvert.cpp
	public.sdk/source/common/openurl.cpp
	public.sdk/source/common/systemclipboard_win32.cpp
	public.sdk/source/common/threadchecker_win32.cpp
	public.sdk/source/common/readfile.cpp
	public.sdk/source/vst/vstpresetfile.cpp
	public.sdk/source/vst/hosting/connectionproxy.cpp
	public.sdk/source/vst/hosting/eventlist.cpp
	public.sdk/source/vst/hosting/hostclasses.cpp
	public.sdk/source/vst/hosting/module.cpp
	public.sdk/source/vst/hosting/module_win32.cpp
	public.sdk/source/vst/hosting/parameterchanges.cpp
	public.sdk/source/vst/hosting/pluginterfacesupport.cpp
	public.sdk/source/vst/hosting/plugprovider.cpp
	public.sdk/source/vst/hosting/processdata.cpp
	public.sdk/source/vst/utility/stringconvert.cpp
	public.sdk/source/vst/utility/systemtime.cpp
	public.sdk/source/vst/vstinitiids.cpp
)
set(VST3_SDK_FILES "")
foreach(f ${VST3_SDK_SOURCES})
	list(APPEND VST3_SDK_FILES "${LMMS_VST3_SDK_PATH}/${f}")
endforeach()

add_library(vst3sdk_hosting STATIC ${VST3_SDK_FILES})
set_target_properties(vst3sdk_hosting PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
	POSITION_INDEPENDENT_CODE ON
)
target_include_directories(vst3sdk_hosting PUBLIC "${LMMS_VST3_SDK_PATH}")
target_compile_features(vst3sdk_hosting PUBLIC cxx_std_17)
target_compile_definitions(vst3sdk_hosting PRIVATE
	"$<$<CONFIG:Debug>:DEVELOPMENT=1>"
	"$<$<CONFIG:Release>:RELEASE=1>"
	"$<$<CONFIG:RelWithDebInfo>:RELEASE=1>"
)
target_link_libraries(vst3sdk_hosting PUBLIC user32 ole32 shell32)
if(MSVC)
	set_source_files_properties(${VST3_SDK_FILES} PROPERTIES COMPILE_OPTIONS "/W0")
	target_compile_options(vst3sdk_hosting PRIVATE /WX-)
endif()

cmake_language(CALL QT${QT_VERSION_MAJOR}_WRAP_CPP VST3BASE_MOC Vst3ParamDialog.h Vst3SubPluginFeatures.h)

add_library(vst3base STATIC
	Vst3Plugin.cpp
	Vst3ParamDialog.cpp
	Vst3SubPluginFeatures.cpp
	${VST3BASE_MOC}
)
target_include_directories(vst3base PUBLIC
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${CMAKE_SOURCE_DIR}/include"
	"${CMAKE_BINARY_DIR}/src"
	"${CMAKE_BINARY_DIR}"
)
target_link_libraries(vst3base PUBLIC vst3sdk_hosting lmms Qt${QT_VERSION_MAJOR}::Widgets Qt${QT_VERSION_MAJOR}::Xml)
