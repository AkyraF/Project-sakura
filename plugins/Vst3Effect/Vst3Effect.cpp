/*
 * Vst3Effect.cpp - class for handling VST3 effect plug-ins in LMMS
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

#include "Vst3Effect.h"

#include <QFileInfo>

#include <algorithm>
#include <array>
#include <cstring>

#include "AudioEngine.h"
#include "embed.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "LmmsCommonMacros.h"
#include "Midi.h"
#include "PathUtil.h"
#include "Song.h"
#include "Vst3SubPluginFeatures.h"
#include "plugin_export.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT vst3effect_plugin_descriptor =
{
	LMMS_STRINGIFY( PLUGIN_NAME ),
	"VST3",
	QT_TRANSLATE_NOOP( "PluginBrowser",
			"Host for VST3 effect plug-ins (native, in-process)" ),
	"LMMS VST3 fork contributors",
	0x0200,
	Plugin::Type::Effect,
	new PluginPixmapLoader( "logo" ),
	nullptr,
	new Vst3SubPluginFeatures( Plugin::Type::Effect )
} ;

} // extern "C"


Vst3Effect::Vst3Effect(Model* parent, const Descriptor::SubPluginFeatures::Key* key) :
	Effect(&vst3effect_plugin_descriptor, parent, key),
	m_controls(this)
{
	const QString file = key != nullptr ? key->attributes.value("file") : QString();
	const QString uid = key != nullptr ? key->attributes.value("uid") : QString();
	bool loaded = false;
	if (!file.isEmpty())
	{
		loaded = openPlugin(PathUtil::toAbsolute(file), uid);
	}
	const QString fallbackName = file.isEmpty()
			? tr("VST3 effect")
			: (key != nullptr && !key->name.isEmpty() ? key->name : QFileInfo(file).completeBaseName());
	setDisplayName(m_plugin != nullptr && !m_plugin->name().isEmpty() ? m_plugin->name() : fallbackName);
	setDontRun(!loaded);
}


Vst3Effect::~Vst3Effect()
{
	closePlugin();
}


Vst3Plugin::Context Vst3Effect::makeContext() const
{
	Vst3Plugin::Context ctx;
	ctx.sampleRate = Engine::audioEngine()->outputSampleRate();
	if (auto* song = Engine::getSong())
	{
		ctx.tempo = song->tempoModel().value();
		ctx.isPlaying = song->isPlaying();
		ctx.isExporting = song->isExporting();
		auto& meter = song->getTimeSigModel();
		const tick_t ticksPerBeat = song->getPlayPos().ticksPerBeat(meter);
		ctx.ppqPosition = ticksPerBeat > 0
				? song->getPlayPos().getTicks() / static_cast<double>(ticksPerBeat)
				: 0.0;
		ctx.timeSigNumerator = meter.getNumerator();
		ctx.timeSigDenominator = meter.getDenominator();
	}
	return ctx;
}


void Vst3Effect::onParameterChanged(uint32_t id, float value)
{
	if (!m_pluginLock.tryLockForRead(0))
	{
		return;
	}
	if (m_plugin)
	{
		m_plugin->queueParameter(id, value);
	}
	m_pluginLock.unlock();
}


void Vst3Effect::toggleEditor()
{
	QReadLocker locker(&m_pluginLock);
	if (m_plugin)
	{
		if (m_plugin->editorVisible())
		{
			m_plugin->hideEditor();
		}
		else if (m_plugin->hasEditor())
		{
			m_plugin->showEditor();
		}
	}
}


void Vst3Effect::noteOffAll()
{
	if (!m_pluginLock.tryLockForRead(0))
	{
		return;
	}
	if (m_plugin)
	{
		m_plugin->queueAllNotesOff();
	}
	m_pluginLock.unlock();
}


void Vst3Effect::reloadPlugin()
{
	if (m_pluginFile.isEmpty())
	{
		return;
	}
	QByteArray state;
	{
		QWriteLocker locker(&m_pluginLock);
		if (m_plugin)
		{
			state = m_plugin->saveState();
		}
	}
	const QString file = m_pluginFile;
	const QString uid = m_classUID;
	if (!openPlugin(file, uid))
	{
		return;
	}
	if (!state.isEmpty())
	{
		QWriteLocker locker(&m_pluginLock);
		if (m_plugin)
		{
			m_plugin->loadState(state);
			m_parameters.syncNonAutomatedFromPlugin();
		}
	}
}


Effect::ProcessStatus Vst3Effect::processImpl(SampleFrame* buf, const f_cnt_t frames)
{
	if (frames <= 0 || buf == nullptr)
	{
		return ProcessStatus::ContinueIfNotQuiet;
	}
	static thread_local std::array<SampleFrame, MAXIMUM_BUFFER_SIZE> tempBuf;
	const int count = std::min<int>(frames, MAXIMUM_BUFFER_SIZE);

	if (!m_pluginLock.tryLockForRead(0))
	{
		return ProcessStatus::ContinueIfNotQuiet; // bypass for this block
	}
	if (m_plugin == nullptr)
	{
		m_pluginLock.unlock();
		return ProcessStatus::ContinueIfNotQuiet;
	}

	std::memcpy(tempBuf.data(), buf, sizeof(SampleFrame) * count);
	const bool ok = m_plugin->process(tempBuf.data(), tempBuf.data(), count, makeContext());
	m_pluginLock.unlock();

	if (!ok)
	{
		// Processing failed: leave the dry signal untouched.
		return ProcessStatus::ContinueIfNotQuiet;
	}
	const float w = wetLevel();
	const float d = dryLevel();
	for (int f = 0; f < count; ++f)
	{
		const float inL = buf[f][0];
		const float inR = buf[f][1];
		buf[f][0] = w * tempBuf[static_cast<size_t>(f)][0] + d * inL;
		buf[f][1] = w * tempBuf[static_cast<size_t>(f)][1] + d * inR;
	}
	return ProcessStatus::ContinueIfNotQuiet;
}


bool Vst3Effect::openPlugin(const QString& file, const QString& uid)
{
	closePlugin();

	QString error;
	const QString resolved = Vst3Plugin::resolvePluginPath(file, &error);
	if (resolved.isEmpty())
	{
		m_loadError = error;
		qWarning("[VST3] %s", qPrintable(error));
		collectErrorForUI(tr("The VST3 effect %1 could not be loaded: %2").arg(file, error));
		return false;
	}

	auto* plugin = new Vst3Plugin();
	const double sampleRate = Engine::audioEngine()->outputSampleRate();
	const int32_t blockSize = static_cast<int32_t>(Engine::audioEngine()->framesPerPeriod());
	if (!plugin->load(resolved, uid, false, sampleRate, blockSize, error))
	{
		qWarning("[VST3] Failed to load effect from %s: %s",
				qPrintable(resolved), qPrintable(error));
		delete plugin;
		m_pluginFile = PathUtil::toShortestRelative(resolved);
		m_classUID = uid;
		m_loadError = error;
		collectErrorForUI(tr("The VST3 effect %1 could not be loaded: %2")
				.arg(resolved, error.isEmpty() ? tr("unknown error") : error));
		return false;
	}

	m_pluginFile = PathUtil::toShortestRelative(resolved);
	m_classUID = plugin->classUID();
	m_loadError.clear();
	qWarning("[VST3] Loaded effect '%s' (%s) from %s",
			qPrintable(plugin->name()), qPrintable(plugin->vendor()), qPrintable(resolved));

	{
		QWriteLocker locker(&m_pluginLock);
		m_plugin = plugin;
		m_parameters.rebuild(m_plugin, this,
				[this](uint32_t id, float value) { onParameterChanged(id, value); });
		m_plugin->setExternalParameterCallback(this,
				[this](uint32_t id, float value) { m_parameters.setFromPluginValue(id, value); });
	}
	setDontRun(false);
	return true;
}


void Vst3Effect::closePlugin()
{
	delete m_paramDialog;
	m_paramDialog = nullptr;
	QWriteLocker locker(&m_pluginLock);
	m_parameters.clear();
	if (m_plugin)
	{
		m_plugin->setExternalParameterCallback(nullptr, {});
		delete m_plugin;
		m_plugin = nullptr;
	}
}

} // namespace lmms

extern "C"
{

PLUGIN_EXPORT lmms::Plugin* lmms_plugin_main(lmms::Model* parent, void* data)
{
	return new lmms::Vst3Effect(parent,
			static_cast<const lmms::Plugin::Descriptor::SubPluginFeatures::Key*>(data));
}

} // extern "C"
