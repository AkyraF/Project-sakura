/*
 * Vst3Effect.h - class for handling VST3 effect plug-ins in LMMS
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

#ifndef LMMS_VST3_EFFECT_H
#define LMMS_VST3_EFFECT_H

#include <QDialog>
#include <QPointer>
#include <QReadWriteLock>

#include "Effect.h"
#include "Vst3EffectControls.h"
#include "Vst3Parameters.h"
#include "Vst3Plugin.h"

namespace lmms
{

class Vst3Effect : public Effect
{
public:
	Vst3Effect(Model* parent, const Descriptor::SubPluginFeatures::Key* key);
	~Vst3Effect() override;

	ProcessStatus processImpl(SampleFrame* buf, const f_cnt_t frames) override;

	EffectControls* controls() override { return &m_controls; }

	Vst3Plugin* plugin() const { return m_plugin; }
	Vst3ParameterSet& parameterSet() { return m_parameters; }
	QPointer<QDialog>& paramDialog() { return m_paramDialog; }
	const QString& pluginFile() const { return m_pluginFile; }
	const QString& classUID() const { return m_classUID; }
	const QString& loadError() const { return m_loadError; }

	Vst3Plugin::Context makeContext() const;
	void onParameterChanged(uint32_t id, float value);
	void toggleEditor();
	void noteOffAll();
	void reloadPlugin();

private:
	bool openPlugin(const QString& file, const QString& uid);
	void closePlugin();

	// Read lock: audio/MIDI/parameter threads (non-blocking). Write lock:
	// plugin load/reload/state on the GUI thread.
	QReadWriteLock m_pluginLock;
	Vst3Plugin* m_plugin = nullptr;
	Vst3ParameterSet m_parameters;
	QString m_pluginFile;
	QString m_classUID;
	QString m_loadError;
	QPointer<QDialog> m_paramDialog;
	Vst3EffectControls m_controls;

	friend class Vst3EffectControls;
	friend class gui::Vst3EffectControlDialog;
};

} // namespace lmms

#endif // LMMS_VST3_EFFECT_H
