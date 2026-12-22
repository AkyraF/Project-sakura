/*
 * Instrument.h - declaration of class Instrument, which provides a
 *                standard interface for all instrument plugins
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#ifndef LMMS_INSTRUMENT_H
#define LMMS_INSTRUMENT_H

#include <QMap>
#include <QPixmap>
#include <QString>
#include <QVector>

#include "Flags.h"
#include "lmms_export.h"
#include "LmmsTypes.h"
#include "Plugin.h"
#include "TimePos.h"

#include <cmath>


namespace lmms
{

// forward-declarations
class Clip;
class InstrumentTrack;
class MidiEvent;
class Note;
class NotePlayHandle;
class Track;
class SampleFrame;


class LMMS_EXPORT Instrument : public Plugin
{
public:
	enum class Flag
	{
		NoFlags = 0x00,
		IsSingleStreamed = 0x01,	/*! Instrument provides a single audio stream for all notes */
		IsMidiBased = 0x02,			/*! Instrument is controlled by MIDI events rather than NotePlayHandles */
		IsNotBendable = 0x04,		/*! Instrument can't react to pitch bend changes */
	};

	using Flags = lmms::Flags<Flag>;

	Instrument(InstrumentTrack * _instrument_track,
			const Descriptor * _descriptor,
			const Descriptor::SubPluginFeatures::Key * key = nullptr,
			Flags flags = Flag::NoFlags);
	~Instrument() override = default;

	// --------------------------------------------------------------------
	// functions that can/should be re-implemented:
	// --------------------------------------------------------------------

	virtual bool hasNoteInput() const { return true; }

	// if the plugin doesn't play each note, it can create an instrument-
	// play-handle and re-implement this method, so that it mixes its
	// output buffer only once per audio engine period
	virtual void play( SampleFrame* _working_buffer );

	// to be implemented by actual plugin
	virtual void playNote( NotePlayHandle * /* _note_to_play */,
					SampleFrame* /* _working_buf */ )
	{
	}

	// needed for deleting plugin-specific-data of a note - plugin has to
	// cast void-ptr so that the plugin-data is deleted properly
	// (call of dtor if it's a class etc.)
	virtual void deleteNotePluginData( NotePlayHandle * _note_to_play );

	// Get number of sample-frames that should be used when playing beat
	// (note with unspecified length)
	// Per default this function returns 0. In this case, channel is using
	// the length of the longest envelope (if one active).
	virtual f_cnt_t beatLen( NotePlayHandle * _n ) const;


	// This method can be overridden by instruments that need a certain
	// release time even if no envelope is active. It returns the time
	// in milliseconds that these instruments would like to have for
	// their release stage.
	virtual float desiredReleaseTimeMs() const
	{
		return 0.f;
	}

	// Converts the desired release time in milliseconds to the corresponding
	// number of frames depending on the sample rate.
	f_cnt_t desiredReleaseFrames() const
	{
		const sample_rate_t sampleRate = getSampleRate();

		return static_cast<f_cnt_t>(std::ceil(desiredReleaseTimeMs() * sampleRate / 1000.f));
	}

	sample_rate_t getSampleRate() const;

	bool isSingleStreamed() const
	{
		return m_flags.testFlag(Instrument::Flag::IsSingleStreamed);
	}

	bool isMidiBased() const
	{
		return m_flags.testFlag(Instrument::Flag::IsMidiBased);
	}

	bool isBendable() const
	{
		return !m_flags.testFlag(Instrument::Flag::IsNotBendable);
	}

	// sub-classes can re-implement this for receiving all incoming
	// MIDI-events
	inline virtual bool handleMidiEvent( const MidiEvent&, const TimePos& = TimePos(), f_cnt_t offset = 0 )
	{
		return true;
	}

	// Optional voice-color support (e.g. UTAU voice colors): names of
	// colors this instrument can render per note, and the track-wide
	// default color for notes without an explicit color. Empty list =
	// no voice-color support (editors hide color controls).
	virtual QStringList supportedVoiceColors() const { return {}; }
	virtual QString defaultVoiceColor() const { return {}; }
	virtual void setDefaultVoiceColor(const QString&) {}

	// Optional human-readable rendering status for editors (empty =
	// no status to show). E.g. UTAU phrase render progress.
	virtual QString renderStatusText() const { return {}; }

	// Optional character portrait for track headers/menus (e.g. UTAU
	// voicebank portrait). Empty pixmap = none.
	virtual QPixmap instrumentPortrait() const { return {}; }
	virtual double instrumentPortraitOpacity() const { return 1.0; }
	// Tall character portrait for piano-roll overlays (e.g. UTAU
	// `portrait:` artwork). Empty = fall back to instrumentPortrait().
	virtual QPixmap instrumentPortraitTall() const { return {}; }
	virtual int instrumentPortraitHeight() const { return 0; } // 0 = auto (cap 800)

	// Chosen phoneme alias per note (e.g. UTAU oto names) for piano-roll
	// phoneme labels. Empty by default.

	// PITD part-curve deviation in cents at an absolute tick (0 default).
	virtual double pitchDeviationAt(double /*absTick*/) const { return 0; }

	// Per-phoneme timing for piano-roll phoneme lanes: alias, absolute
	// start tick, and 5 envelope points (tick offsets rel. start, gain %).
	struct PhonemeInfo
	{
		QString alias;
		double startTick = 0;
		double envelopeTicks[5] = {};
		double envelopeY[5] = {};
		const Note* note = nullptr;
		int overrideIndex = 0; // 0 main, 1 trailing VC, 2 preC
		double autoPreutterMs = 0;
		double autoOverlapMs = 0;
		double preutterMs = 0;
		double fadeInMs = 5;
		double fadeOutMs = 35;
		bool error = false;
		QString errorText;
		QString wavPath;
	};
	virtual const QVector<PhonemeInfo>& phonemeTimeline() const
	{
		static const QVector<PhonemeInfo> empty;
		return empty;
	}
	virtual QString bankFolderPath() const { return {}; }

	// Direct bank-slice preview for editor clicks/holds (e.g. UTAU
	// piano-roll keys and held notes), bypassing song/phrase playback:
	// plays the voicebank slice for this pitch/lyric/color immediately.
	// Empty lyric/color = instrument defaults. No-op by default.
	virtual void previewVoicebankNote(int /*midiKey*/, const QString& /*lyric*/,
			const QString& /*voiceColor*/, int /*velocity*/,
			bool /*sustainLoop*/ = false, int /*toneShift*/ = 0)
	{
	}
	virtual void stopVoicebankPreview() {}

	// Pitch-glide an already-sounding direct preview voice (note
	// drags/glissando) instead of rebaking per pitch step.
	// Returns false when no voice is sounding (bake normally).
	virtual bool glideVoicebankPreview(int /*midiKey*/) { return false; }

	// A clip on this instrument's track was dragged to a new position
	// in the song editor (delta in ticks). Instruments whose data is
	// stored at absolute song ticks (e.g. UTAU part curves) can shift
	// it along with the clip here.
	virtual void onClipMoved(Clip* /*clip*/, int /*deltaTicks*/) {}

	// A clip drag on this instrument's track just ended in the song
	// editor: rebuild/re-render immediately for the new position.
	virtual void onClipDragEnded(Clip* /*clip*/) {}

	// Optional plug-in editor and VST3 timing-region support.
	// Raises the instrument's own editor window; false if it has none.
	virtual bool openPluginEditor() { return false; }
	// Re-render the cached waveform preview of this track's VST3 region.
	virtual void refreshRegionPreview() {}
	// Called by the owning InstrumentTrack once all of its clips have been
	// restored from XML, so the instrument can set up per-track extras.
	virtual void onTrackClipsLoaded() {}

	// Stored part-expression curve points (absolute LMMS tick -> value)
	// and point editing (e.g. PITD lane in the piano roll).
	virtual const QMap<double, double>& partCurvePoints(const QString& /*abbr*/) const
	{
		static const QMap<double, double> empty;
		return empty;
	}
	virtual void setPartCurvePoint(const QString& /*abbr*/, double /*tick*/, double /*value*/) {}
	virtual void setPartCurvePoints(const QString& abbr, const QMap<double, double>& pts)
	{
		for (auto it = pts.constBegin(); it != pts.constEnd(); ++it)
			setPartCurvePoint(abbr, it.key(), it.value());
	}

	QString fullDisplayName() const override;

	// --------------------------------------------------------------------
	// provided functions:
	// --------------------------------------------------------------------

	//! instantiate instrument-plugin with given name or return NULL
	//! on failure
	static Instrument * instantiate(const QString & _plugin_name,
		InstrumentTrack * _instrument_track,
		const Plugin::Descriptor::SubPluginFeatures::Key* key,
		bool keyFromDnd = false);

	virtual bool isFromTrack( const Track * _track ) const;

	inline InstrumentTrack * instrumentTrack() const
	{
		return m_instrumentTrack;
	}


protected:
	// fade in to prevent clicks
	void applyFadeIn(SampleFrame* buf, NotePlayHandle * n);

	// instruments may use this to apply a soft fade out at the end of
	// notes - method does this only if really less or equal
	// desiredReleaseFrames() frames are left
	void applyRelease( SampleFrame* buf, const NotePlayHandle * _n );

	float computeReleaseTimeMsByFrameCount(f_cnt_t frames) const;


private:
	InstrumentTrack * m_instrumentTrack;
	Flags m_flags;
};


LMMS_DECLARE_OPERATORS_FOR_FLAGS(Instrument::Flag)


} // namespace lmms

#endif // LMMS_INSTRUMENT_H
