/*
 * Vst3Plugin.h - in-process VST3 hosting core for LMMS
 *
 * Copyright (c) 2026 LMMS VST3 fork contributors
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

#ifndef LMMS_VST3_PLUGIN_H
#define LMMS_VST3_PLUGIN_H

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>

#include "MidiEvent.h"
#include "SampleFrame.h"

class QWidget;

namespace lmms
{

// In-process host for a single VST3 audio-effect class (instrument or
// effect). Adapted from Steinberg's VST 3.8 hosting examples
// (audiohost/editorhost, MIT-licensed SDK): Module/PlugProvider loading,
// bus-arrangement negotiation, sample-accurate events and parameter
// changes, component state save/restore and a native (Win32) editor view.
//
// Threading: load()/unload()/editor/state calls happen on the GUI thread.
// process() runs on LMMS's audio thread. queueParameter()/queueMidiEvent()
// are safe to call from either; all other methods are GUI-thread only
// (process() serializes re-setup against GUI-thread restarts internally).
class Vst3Plugin
{
public:
	struct ClassInfo
	{
		QString uid; // UID string form, e.g. "{6C07F34F-...}" or hex
		QString name;
		QString vendor;
		QString version;
		QString category; // e.g. "Audio Module Class"
		QStringList subCategories; // split on '|', e.g. {"Instrument","Synth"}
	};

	struct Parameter
	{
		uint32_t id = 0;
		QString title;
		QString units;
		float defaultValue = 0.f;
		bool automatable = false;
		bool readOnly = false;
	};

	// Transport/processing context supplied by LMMS for every block.
	struct Context
	{
		double sampleRate = 44100.0;
		double tempo = 120.0; // BPM
		int timeSigNumerator = 4;
		int timeSigDenominator = 4;
		bool isPlaying = false;
		double ppqPosition = 0.0; // quarter notes
	};

	Vst3Plugin();
	~Vst3Plugin();

	Vst3Plugin(const Vst3Plugin&) = delete;
	Vst3Plugin& operator=(const Vst3Plugin&) = delete;

	// Load a .vst3 bundle (or module file). If uid is non-empty, that
	// specific audio-effect class is instantiated; otherwise the first
	// matching class is used (instrument classes when wantInstrument,
	// Fx classes otherwise; ARA classes are skipped for instruments).
	bool load(const QString& path, const QString& uid, bool wantInstrument,
			double sampleRate, int32_t blockSize, QString& error);
	void unload();
	bool isLoaded() const;

	const QString& filePath() const { return m_filePath; }
	const QString& classUID() const { return m_classUID; }
	const QString& name() const { return m_name; }
	const QString& vendor() const { return m_vendor; }
	const QString& version() const { return m_version; }

	// Editor (GUI thread only)
	bool hasEditor() const;
	void showEditor();
	void hideEditor();
	void toggleEditor();
	bool editorVisible() const;
	void destroyEditor();

	// Parameters (from the edit controller)
	const QVector<Parameter>& parameters() const { return m_parameters; }
	float getParameterValue(uint32_t id) const; // normalized [0,1]
	void queueParameter(uint32_t id, float value, int32_t sampleOffset = 0);
	// Called (GUI thread) when the plug-in editor changes a parameter.
	void setExternalParameterCallback(std::function<void(uint32_t, float)> callback);

	// MIDI (safe to call from audio thread; converted per VST3 rules:
	// notes/poly-pressure become events, pitch-bend/channel-pressure/CC
	// become mapped parameters when the plug-in declares an IMidiMapping,
	// otherwise legacy MIDI CC events)
	void queueMidiEvent(const MidiEvent& event, int32_t sampleOffset);
	void queueAllNotesOff();

	// Audio processing. inputs may be nullptr (instruments: silence).
	// outputs receives the plug-in output de-interleaved to stereo.
	bool process(const SampleFrame* inputs, SampleFrame* outputs, int frames,
			const Context& context);

	// Component state (IBStream), GUI thread only.
	QByteArray saveState() const;
	bool loadState(const QByteArray& data);

	// Static helpers --------------------------------------------------
	// Enumerate audio-effect/component classes of a bundle without
	// instantiating any of them (loads the module only).
	static bool enumerateClasses(const QString& path, QVector<ClassInfo>& out, QString& error);
	static bool isInstrumentClass(const ClassInfo& info);
	static bool isEffectClass(const ClassInfo& info);
	// Standard VST3 search directories for this platform.
	static QStringList defaultSearchDirectories();
	// Recursively find *.vst3 bundles/files below dirs (absolute paths).
	static QStringList findBundlesIn(const QStringList& dirs);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;

	QString m_filePath;
	QString m_classUID;
	QString m_name;
	QString m_vendor;
	QString m_version;
	bool m_loaded = false;
	QVector<Parameter> m_parameters;
};

} // namespace lmms

#endif // LMMS_VST3_PLUGIN_H
