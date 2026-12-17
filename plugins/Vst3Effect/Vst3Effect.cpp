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

#include "AudioEngine.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "Midi.h"
#include "Song.h"
#include "TextFloat.h"
#include "Vst3SubPluginFeatures.h"

#include "embed.h"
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
			"plug-in for using arbitrary VST3 effects inside LMMS." ),
	"LMMS VST3 fork contributors",
	0x0100,
	Plugin::Type::Effect,
	new PluginPixmapLoader("logo"),
	nullptr,
	new Vst3SubPluginFeatures( Plugin::Type::Effect )
} ;

} // extern "C"

Vst3Effect::Vst3Effect( Model * _parent,
			const Descriptor::SubPluginFeatures::Key * _key ) :
	Effect( &vst3effect_plugin_descriptor, _parent, _key ),
	m_key( *_key ),
	m_controls( this )
{
	bool loaded = false;
	const QString file = m_key.attributes.value("file");
	if( !file.isEmpty() )
	{
		loaded = openPlugin(file, m_key.attributes.value("uid"));
	}

	setDisplayName( m_key.name.isEmpty()
		? QFileInfo(file).baseName()
		: m_key.name );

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
	QMutexLocker locker(&m_pluginMutex);
	if (m_plugin)
		m_plugin->queueParameter(id, value);
}



Effect::ProcessStatus Vst3Effect::processImpl(SampleFrame* buf, const f_cnt_t frames)
{
	static thread_local auto tempBuf = std::array<SampleFrame, MAXIMUM_BUFFER_SIZE>();

	if (m_plugin == nullptr)
		return ProcessStatus::ContinueIfNotQuiet;

	std::memcpy(tempBuf.data(), buf, sizeof(SampleFrame) * frames);
	if (m_pluginMutex.tryLock(Engine::getSong()->isExporting() ? -1 : 0))
	{
		m_plugin->process(tempBuf.data(), tempBuf.data(), frames, makeContext());
		m_pluginMutex.unlock();
	}

	const float w = wetLevel();
	const float d = dryLevel();
	for (f_cnt_t f = 0; f < frames; ++f)
	{
		buf[f][0] = w * tempBuf[f][0] + d * buf[f][0];
		buf[f][1] = w * tempBuf[f][1] + d * buf[f][1];
	}

	return ProcessStatus::ContinueIfNotQuiet;
}



bool Vst3Effect::openPlugin(const QString& file, const QString& uid)
{
	gui::TextFloat* tf = nullptr;
	if( gui::getGUI() != nullptr )
	{
		tf = gui::TextFloat::displayMessage(
			tr( "Loading plugin" ),
			tr( "Please wait while loading VST3 plugin..." ),
				PLUGIN_NAME::getIconPixmap( "logo", 24, 24 ), 0 );
	}

	QMutexLocker ml( &m_pluginMutex ); Q_UNUSED( ml );
	auto* plugin = new Vst3Plugin();
	QString error;
	const double sampleRate = Engine::audioEngine()->outputSampleRate();
	const int32_t blockSize = Engine::audioEngine()->framesPerPeriod();
	if( !plugin->load(file, uid, false, sampleRate, blockSize, error) )
	{
		qWarning("[VST3] Failed to load effect from %s: %s",
				qPrintable(file), qPrintable(error));
		delete plugin;
		delete tf;
		collectErrorForUI(tr("The VST3 plugin %1 could not be loaded%2.")
				.arg(file, error.isEmpty() ? QString() : QStringLiteral(": ") + error));
		return false;
	}

	m_plugin = plugin;
	m_pluginFile = file;
	qWarning("[VST3] Loaded effect '%s' (%s) from %s",
			qPrintable(plugin->name()), qPrintable(plugin->vendor()),
			qPrintable(file));
	m_parameters.rebuild(m_plugin, this,
			[this](uint32_t id, float value) { onParameterChanged(id, value); });
	m_plugin->setExternalParameterCallback(
			[this](uint32_t id, float value) { m_parameters.setFromPluginValue(id, value); });

	delete tf;
	return true;
}



void Vst3Effect::closePlugin()
{
	delete m_paramDialog;
	QMutexLocker locker(&m_pluginMutex);
	m_parameters.clear();
	if (m_plugin)
	{
		m_plugin->setExternalParameterCallback({});
		delete m_plugin;
		m_plugin = nullptr;
	}
}



extern "C"
{

// necessary for getting instance out of shared lib
PLUGIN_EXPORT Plugin * lmms_plugin_main( Model * _parent, void * _data )
{
	return new Vst3Effect( _parent,
		static_cast<const Plugin::Descriptor::SubPluginFeatures::Key *>(
								_data ) );
}

}


} // namespace lmms
