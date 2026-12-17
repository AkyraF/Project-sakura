#pragma once
// Frame pacing helpers for playback UI updates.
//
// QTimer intervals are whole milliseconds, so 1000/60=16ms does not
// match a 60Hz display's 16.67ms frame period (and 1000/144=6ms does
// not match 6.94ms): the update cadence constantly drifts against
// vsync, which reads as judder. FrameDeadline schedules against
// absolute deadlines spaced by the true frame duration, alternating
// 16/17ms (or 6/7ms) so the long-term average cadence is exact.

#include <QGuiApplication>
#include <QScreen>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>

#include "AudioEngine.h"
#include "Engine.h"
#include "Timeline.h"

namespace lmms::gui
{

inline double displayRefreshHz()
{
	if (auto* screen = QGuiApplication::primaryScreen())
	{
		const double hz = screen->refreshRate();
		if (hz >= 40.0 && hz <= 300.0)
		{
			return hz;
		}
	}
	return 60.0;
}

struct FrameDeadline
{
	std::chrono::steady_clock::time_point next{};
	double frameUs = 1e6 / 60.0;
	bool started = false;

	void reset(double refreshHz)
	{
		frameUs = 1e6 / refreshHz;
		next = std::chrono::steady_clock::now()
			+ std::chrono::microseconds(static_cast<long long>(frameUs));
		started = true;
	}

	int initialIntervalMs() const
	{
		return std::max(1, static_cast<int>(std::ceil(frameUs / 1000.0)));
	}

	// Call once per timer fire; returns ms until the next deadline.
	int restartAfterFire()
	{
		const auto now = std::chrono::steady_clock::now();
		next += std::chrono::microseconds(static_cast<long long>(frameUs));
		if (next <= now)
		{
			// Fell behind (e.g. event loop stall): resync instead of
			// bursting catch-up fires.
			next = now + std::chrono::microseconds(static_cast<long long>(frameUs));
		}
		const auto remUs = std::chrono::duration_cast<std::chrono::microseconds>(next - now).count();
		return std::max(1, static_cast<int>((remUs + 999) / 1000));
	}
};

// Exact playhead position in ticks. The timeline's ticks+frameOffset
// only advances at audio-period boundaries (11.6ms at 512 frames),
// so at high zoom a playhead copying it steps visibly. While the
// timeline is actually advancing, extrapolate by wall-clock elapsed
// time at the current tempo and resync to the authoritative timeline
// position on seeks/loops/stalls. Advancement is detected from the
// exact position changing recently, so a static timeline (e.g. a
// clip timeline while the song plays in Song mode) stays put instead
// of sawtoothing around the resync threshold.
inline double extrapolatedTickPosition(const Timeline& timeline, bool playing,
	double& predictedTicks, std::chrono::steady_clock::time_point& lastTime,
	bool& initialized, double& lastExact,
	std::chrono::steady_clock::time_point& lastExactChange, bool& advancing)
{
	const double framesPerTick = Engine::framesPerTick();
	const double exact = timeline.ticks()
		+ (framesPerTick > 0 ? timeline.frameOffset() / framesPerTick : 0.0);
	const auto now = std::chrono::steady_clock::now();

	if (exact != lastExact)
	{
		lastExact = exact;
		lastExactChange = now;
		advancing = true;
	}
	else if (std::chrono::duration_cast<std::chrono::milliseconds>(now - lastExactChange).count() > 50)
	{
		advancing = false;
	}

	if (!playing || !advancing || !initialized)
	{
		predictedTicks = exact;
		lastTime = now;
		initialized = true;
		return exact;
	}

	const double dtSeconds = std::chrono::duration<double>(now - lastTime).count();
	lastTime = now;
	const double sampleRate = Engine::audioEngine()->outputSampleRate();
	if (framesPerTick > 0 && sampleRate > 0 && dtSeconds > 0.0)
	{
		predictedTicks += dtSeconds * sampleRate / framesPerTick;
	}
	// Continuous-clock correction (UtauV/OpenUtau style): slew the
	// prediction toward the authoritative position proportionally
	// instead of snapping, so device-clock drift never produces a
	// visible playhead jump. Hard-resync only on seeks/loops.
	const double errTicks = exact - predictedTicks;
	if (std::fabs(errTicks) > 480.0)
	{
		predictedTicks = exact;
	}
	else
	{
		predictedTicks += errTicks * std::min(1.0, dtSeconds * 8.0);
	}
	return predictedTicks;
}


// Shared prediction state per Timeline: every UI consumer (editors'
// position lines and the ruler marker) must sample the SAME
// extrapolated position, otherwise their independent predictors
// diverge by a few ticks and the arrow visibly leaves the line.
struct ExtrapolationState
{
	double predictedTicks = 0;
	std::chrono::steady_clock::time_point lastTime{};
	bool initialized = false;
	double lastExact = -1;
	std::chrono::steady_clock::time_point lastExactChange{};
	bool advancing = false;
};

inline ExtrapolationState& extrapolationStateFor(const Timeline& tl)
{
	static std::map<const Timeline*, ExtrapolationState> states;
	return states[&tl];
}

inline double extrapolatedTickPosition(const Timeline& timeline, bool playing)
{
	auto& st = extrapolationStateFor(timeline);
	return extrapolatedTickPosition(timeline, playing, st.predictedTicks,
		st.lastTime, st.initialized, st.lastExact, st.lastExactChange, st.advancing);
}

} // namespace lmms::gui
