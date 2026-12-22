/*
 * Vst3Instrument.h - instrument for hosting VST3 plug-ins in LMMS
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

#ifndef LMMS_VST3_INSTRUMENT_H
#define LMMS_VST3_INSTRUMENT_H

#include <QDialog>
#include <QPointer>
#include <QReadWriteLock>

#include <array>
#include <atomic>

#include "Instrument.h"
#include "InstrumentView.h"
#include "Vst3Parameters.h"
#include "Vst3Plugin.h"

class QLabel;
class QPushButton;

namespace lmms
{

class Vst3RegionClip;

namespace gui
{
class Vst3InstrumentView;
}

class Vst3Instrument : public Instrument
{
	Q_OBJECT
public:
	Vst3Instrument(InstrumentTrack* instrumentTrack,
			const Descriptor::SubPluginFeatures::Key* key = nullptr);
	~Vst3Instrument() override;

	void play(SampleFrame* workingBuffer) override;
	bool handleMidiEvent(const MidiEvent& event, const TimePos& time, f_cnt_t offset = 0) override;

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& element) override;
	QString nodeName() const override;

	// Plugin::loadFile override (used for drag & drop / .vst3 file association).
	void loadFile(const QString& file) override;
	// Load a .vst3 bundle or module. uid optionally selects a class inside a
	// multi-class bundle (empty = first instrument class).
	void loadFile(const QString& file, const QString& uid, bool showGui = true);
	void closePlugin();
	void reloadPlugin();
	void noteOffAll();

	// VST3 timing region: the plug-in's own timeline is shown as a movable,
	// waveform-bearing clip; its left edge offsets the plug-in transport.
	bool regionMode() const { return m_regionMode; }
	void setRegionMode(bool on);
	Vst3RegionClip* regionClip() const;
	bool openPluginEditor() override;
	void refreshRegionPreview() override;
	void onTrackClipsLoaded() override;
	void onClipDragEnded(Clip* clip) override;

	gui::PluginView* instantiateView(QWidget* parent) override;

	Vst3Plugin* plugin() const { return m_plugin; }
	Vst3ParameterSet& parameterSet() { return m_parameters; }
	// Relative plugin path as stored in projects (use PathUtil::toAbsolute to load).
	const QString& pluginFile() const { return m_pluginFile; }
	QString absolutePluginFile() const;
	const QString& classUID() const { return m_classUID; }
	const QString& loadError() const { return m_loadError; }

private:
	Vst3Plugin::Context makeContext() const;
	void onParameterChanged(uint32_t id, float value);
	bool loadPluginInternal(const QString& file, const QString& uid, bool showGui,
			QString* errorOut = nullptr);
	void performPendingLoad();
	void maybeRenameTrack();
	bool isExternalTimelinePlugin() const;
	bool canUseRegion() const;
	Vst3RegionClip* ensureRegionClip();
	void removeRegionClips();
	void renderRegionPreview(Vst3RegionClip* clip);
	void captureLivePeaks(const Vst3Plugin::Context& ctx, const SampleFrame* buffer, int frames);
	void requestLiveCommit();
	void commitLiveCapture();
	bool m_regionMode = false;

	// Live waveform capture: peaks of the plug-in's real output along the
	// song timeline, bucketed at a fixed tick resolution. Written by the
	// audio thread, read by the GUI thread when copying into the region clip.
	static constexpr int kCaptureBuckets = 4096;
	static constexpr tick_t kCaptureTickStep = 6; // 1/32 note
	std::array<std::atomic<float>, kCaptureBuckets> m_capturePeaks{};
	std::atomic<tick_t> m_capturePlayTicks{0};
	bool m_wasPlaying = false;
	std::atomic<int> m_captureBlocks{0};
	std::atomic<bool> m_captureCommitQueued{false};
	std::atomic<bool> m_hasLiveCapture{false};

	// Read lock: audio/MIDI/parameter threads (non-blocking). Write lock:
	// plugin load/teardown/state on the GUI thread.
	QReadWriteLock m_pluginLock;
	Vst3Plugin* m_plugin = nullptr;
	Vst3ParameterSet m_parameters;
	// Stored relative to a known base when possible (for project files).
	QString m_pluginFile;
	QString m_classUID;
	QString m_loadError;
	QString m_pendingFile;
	QString m_pendingUid;
	QPointer<QDialog> m_paramDialog;

	friend class gui::Vst3InstrumentView;
};

namespace gui
{

class Vst3InstrumentView : public InstrumentView
{
	Q_OBJECT
public:
	Vst3InstrumentView(Instrument* instrument, QWidget* parent);
	~Vst3InstrumentView() override = default;

protected slots:
	void openPluginFile();
	void openPluginFolder();
	void reloadPlugin();
	void toggleGui();
	void toggleRegion();
	void refreshPreview();
	void manageParameters();
	void noteOffAll();
	void refresh();

protected:
	void dragEnterEvent(QDragEnterEvent* event) override;
	void dropEvent(QDropEvent* event) override;
	void modelChanged() override;

private:
	void loadPath(const QString& path);

	Vst3Instrument* m_instrument = nullptr;
	QLabel* m_nameLabel = nullptr;
	QLabel* m_infoLabel = nullptr;
	QLabel* m_fileLabel = nullptr;
	QLabel* m_errorLabel = nullptr;
	QPushButton* m_guiButton = nullptr;
	QPushButton* m_paramsButton = nullptr;
	QPushButton* m_reloadButton = nullptr;
	QPushButton* m_notesOffButton = nullptr;
	QPushButton* m_regionButton = nullptr;
	QPushButton* m_previewButton = nullptr;
};

} // namespace gui
} // namespace lmms

#endif // LMMS_VST3_INSTRUMENT_H
