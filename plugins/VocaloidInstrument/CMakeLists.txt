# Worldline classic resampler vendored from UtauV's cpp/worldline
# (MIT, OpenUtau) plus its pinned dependencies: WORLD vocoder
# (mmorise/World, BSD-style license in third_party/World/LICENSE),
# ttk592/spline and llohse/libnpy (single headers), with UtauV's
# third_party patches applied. Local LMMS patches: the CLI string-arg
# resampler constructor (audioio/abseil) is removed and the pYIN f0
# estimator falls back to DIO (see worldline/f0/pyin_estimator.h).
add_library(vocaloid_worldline STATIC
	worldline/common/vec_utils.cpp
	worldline/common/timer.cpp
	worldline/f0/dio_estimator.cpp
	worldline/f0/dio_ss_estimator.cpp
	worldline/f0/harvest_estimator.cpp
	worldline/f0/frq_estimator.cpp
	worldline/model/model.cpp
	worldline/model/effects.cpp
	worldline/platinum/platinum.cpp
	worldline/platinum/synthesisplatinum.cpp
	worldline/classic/resampler.cpp
	worldline/classic/timing.cpp
	worldline/classic/frq.cpp
	worldline/phrase_synth.cpp
	third_party/World/src/cheaptrick.cpp
	third_party/World/src/codec.cpp
	third_party/World/src/common.cpp
	third_party/World/src/d4c.cpp
	third_party/World/src/dio.cpp
	third_party/World/src/fft.cpp
	third_party/World/src/harvest.cpp
	third_party/World/src/matlabfunctions.cpp
	third_party/World/src/stonemask.cpp
	third_party/World/src/synthesis.cpp
	third_party/World/src/synthesisrealtime.cpp
)
set_target_properties(vocaloid_worldline PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
	POSITION_INDEPENDENT_CODE ON
)
target_include_directories(vocaloid_worldline PUBLIC
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${CMAKE_CURRENT_SOURCE_DIR}/third_party/World/src"
	"${CMAKE_CURRENT_SOURCE_DIR}/third_party/spline/src"
	"${CMAKE_CURRENT_SOURCE_DIR}/third_party/libnpy/include"
)
if(MSVC)
	target_compile_options(vocaloid_worldline PRIVATE /W0)
endif()

include(BuildPlugin)
build_plugin(vocaloidinstrument
	VocaloidInstrument.cpp
	UtauVoicebank.cpp
	VocaloidInstrument.h
	UtauVoicebank.h
	MOCFILES VocaloidInstrument.h
	EMBEDDED_RESOURCES "*.png;*.svg")
target_link_libraries(vocaloidinstrument vocaloid_worldline)
