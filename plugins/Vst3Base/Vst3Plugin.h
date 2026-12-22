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

class QObject;
class QWidget;

namespace lmms
{

// In-process host for a single VST3 audio-component class (instrument or
// effect), adapted from Steinberg's VST 3.8 SDK hosting examples.
//
// Threading contract:
//  * load()/unload()/editor/state/parameter-list calls happen on the GUI
//    thread.
//  * process() runs on LMMS's audio thread.
//  * queueParameter()/queueMidiEvent() are safe to call from any thread.
//  * the wrapper mutex serializes GUI-thread teardown against the audio
//    thread; process()/queueMidiEvent() are never blocked on a healthy
//    playback path.
class Vst3Plugin
{
public:
	struct ClassInfo
	{
		QString uid; // UID string form, e.g. "{6C07F34F-...}"
		QString name;
		QString vendor;
		QString version;
		QString category;
		QStringList subCategories; // split on '|', e.g. {"Instrument","Synth"}
	};

	struct Parameter
	{
		uint32_t id = 0;
		QString title;
		QString units;
		float defaultValue = 0.f;
		int32_t stepCount = 0;
		bool automatable = false;
		bool readOnly = false;
		bool isList = false;
	};

	// Transport/processing context supplied by LMMS for every block.
	struct Context
	{
		double sampleRate = 44100.0;
		double tempo = 120.0; // BPM
		int timeSigNumerator = 4;
		int timeSigDenominator = 4;
		bool isPlaying = false;
		bool isExporting = false;
		double ppqPosition = 0.0; // quarter notes
		bool loopEnabled = false;
		double loopStartPpq = 0.0; // quarter notes
		double loopEndPpq = 0.0;   // quarter notes
		// Set by the instrument wrapper when the play position is outside a
		// timing region: the wrapper outputs silence and skips process().
		bool gatePlayback = false;
	};

	Vst3Plugin();
	~Vst3Plugin();

	Vst3Plugin(const Vst3Plugin&) = delete;
	Vst3Plugin& operator=(const Vst3Plugin&) = delete;

	// Load a .vst3 bundle or single-file module. If uid is non-empty that
	// specific class is instantiated; otherwise the first matching class is
	// used (instrument classes when wantInstrument, Fx classes otherwise;
	// ARA classes are skipped). The path is resolved with resolvePluginPath()
	// first so directories can be passed as well.
	bool load(const QString& path, const QString& uid, bool wantInstrument,
			double sampleRate, int32_t blockSize, QString& error);
	void unload();
	bool isLoaded() const;

	const QString& filePath() const { return m_filePath; }
	const QString& classUID() const { return m_classUID; }
	const QString& name() const { return m_name; }
	const QString& vendor() const { return m_vendor; }
	const QString& version() const { return m_version; }
	const QString& category() const { return m_category; }
	const QString& subCategories() const { return m_subCategories; }

	// Editor (GUI thread only)
	bool hasEditor();
	void showEditor();
	void hideEditor();
	void toggleEditor();
	bool editorVisible() const;
	void destroyEditor();

	// Parameters (from the edit controller)
	const QVector<Parameter>& parameters() const { return m_parameters; }
	float getParameterValue(uint32_t id) const; // normalized [0,1]
	// Human-readable value for a normalized parameter value.
	QString getParameterDisplay(uint32_t id, float value) const;
	QString getParameterDisplay(uint32_t id) const;
	void queueParameter(uint32_t id, float value, int32_t sampleOffset = 0);
	// Called (on context's thread via queued invocation when needed) when the
	// plug-in editor changes a parameter.
	void setExternalParameterCallback(QObject* context,
			std::function<void(uint32_t, float)> callback);
	// Ask the plug-in editor to refresh its controls from the current
	// controller parameter values.
	void refreshEditorParameters();

	// MIDI (safe to call from any thread; converted per VST3 rules:
	// notes/poly-pressure become events, pitch-bend/channel-pressure/CC
	// become mapped parameters when the plug-in declares an IMidiMapping,
	// otherwise legacy MIDI CC events)
	void queueMidiEvent(const MidiEvent& event, int32_t sampleOffset);
	void queueAllNotesOff();
	void sendResetAllControllers();

	// Audio processing. inputs may be nullptr (instruments: no audio input).
	// outputs receives the plug-in output de-interleaved to stereo. The
	// output buffer is always fully written (silence when no output/silent).
	bool process(const SampleFrame* inputs, SampleFrame* outputs, int frames,
			const Context& context);
	bool isProcessing() const;

	// Component/controller state (IBStream), GUI thread only.
	QByteArray saveState() const;
	bool loadState(const QByteArray& data);

	// Static helpers --------------------------------------------------
	static bool enumerateClasses(const QString& path, QVector<ClassInfo>& out, QString& error);
	static bool isInstrumentClass(const ClassInfo& info);
	static bool isEffectClass(const ClassInfo& info);
	static bool isAraClass(const ClassInfo& info);
	// Friendly name and icon of the installed program a VST3 module belongs to
	// (e.g. a small loader .vst3 fronting a standalone synthesizer). Fields
	// stay empty when no associated installed program is found.
	struct ProgramInfo
	{
		QString displayName;
		QString iconFile;
	};
	static ProgramInfo programInfo(const QString& bundlePath);
	// Standard VST3 search directories for this platform.
	static QStringList defaultSearchDirectories();
	// Recursively find top-level *.vst3 bundles/files below dirs. Does not
	// descend into a .vst3 bundle (its inner binary is not a second plugin).
	static QStringList findBundlesIn(const QStringList& dirs);
	// Resolve a user-supplied .vst3 file, bundle directory, or a folder
	// containing exactly one .vst3 bundle. Returns a cleaned absolute path or
	// an empty string with error set.
	static QString resolvePluginPath(const QString& path, QString* error = nullptr);

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;

	QString m_filePath;
	QString m_classUID;
	QString m_name;
	QString m_vendor;
	QString m_version;
	QString m_category;
	QString m_subCategories;
	bool m_loaded = false;
	QVector<Parameter> m_parameters;
};

} // namespace lmms

#endif // LMMS_VST3_PLUGIN_H
