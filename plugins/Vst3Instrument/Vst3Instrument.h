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
#include <QMutex>
#include <QPointer>

#include "Instrument.h"
#include "InstrumentView.h"
#include "Vst3Parameters.h"
#include "Vst3Plugin.h"

class QLabel;
class QPushButton;

namespace lmms
{

namespace gui
{
class Vst3InstrumentView;
}

class Vst3Instrument : public Instrument
{
	Q_OBJECT
public:
	Vst3Instrument(InstrumentTrack* instrumentTrack);
	~Vst3Instrument() override;

	void play(SampleFrame* workingBuffer) override;
	bool handleMidiEvent(const MidiEvent& event, const TimePos& time, f_cnt_t offset = 0) override;

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& element) override;
	QString nodeName() const override;

	// Load a .vst3 bundle (or module file). uid optionally selects a
	// specific audio-effect class (empty = first instrument class).
	// Called from the GUI thread (file dialog, drag & drop, loadSettings).
	void loadFile(const QString& file, const QString& uid = QString());
	void closePlugin();

	gui::PluginView* instantiateView(QWidget* parent) override;

	Vst3Plugin* plugin() const { return m_plugin; }
	Vst3ParameterSet& parameterSet() { return m_parameters; }
	const QString& pluginFile() const { return m_pluginFile; }

private:
	Vst3Plugin::Context makeContext() const;
	void onParameterChanged(uint32_t id, float value);

	QMutex m_pluginMutex;
	Vst3Plugin* m_plugin = nullptr;
	Vst3ParameterSet m_parameters;
	QString m_pluginFile;
	QString m_classUID;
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
	void openPlugin();
	void toggleGui();
	void manageParameters();
	void noteOffAll();
	void refresh();

protected:
	void dragEnterEvent(QDragEnterEvent* event) override;
	void dropEvent(QDropEvent* event) override;
	void modelChanged() override;

private:
	Vst3Instrument* m_instrument = nullptr;
	QLabel* m_nameLabel = nullptr;
	QLabel* m_fileLabel = nullptr;
	QPushButton* m_toggleGuiButton = nullptr;
};

} // namespace gui
} // namespace lmms

#endif // LMMS_VST3_INSTRUMENT_H
