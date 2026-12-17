/*
 * Vst3Instrument.cpp - instrument for hosting VST3 plug-ins in LMMS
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

#include "Vst3Instrument.h"

#include <QDir>
#include <QDomElement>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QVBoxLayout>
#include <QUrl>

#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "FileDialog.h"
#include "GuiApplication.h"
#include "InstrumentPlayHandle.h"
#include "InstrumentTrack.h"
#include "Midi.h"
#include "PathUtil.h"
#include "Song.h"
#include "TextFloat.h"
#include "Vst3ParamDialog.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor Q_DECL_EXPORT vst3instrument_plugin_descriptor =
{
	LMMS_STRINGIFY( PLUGIN_NAME ),
	"VST3 Host",
	QT_TRANSLATE_NOOP( "PluginBrowser",
			"Host for using VST3 instrument plug-ins within LMMS" ),
	"LMMS VST3 fork contributors",
	0x0100,
	Plugin::Type::Instrument,
	new PluginPixmapLoader( "logo" ),
	"vst3",
	nullptr,
} ;

} // extern "C"

namespace
{

// Accept bundle directories, module files inside a bundle, and plain
// directories containing a .vst3 bundle (common dialog mistake).
QString normalizeVst3Path(QString path)
{
	if (path.isEmpty())
		return path;
	QFileInfo info(path);
	if (info.isFile())
		return path;
	if (info.isDir())
	{
		if (path.endsWith(QStringLiteral(".vst3"), Qt::CaseInsensitive))
			return path;
		const QStringList entries = QDir(path).entryList(
				{QStringLiteral("*.vst3")}, QDir::AllEntries | QDir::Hidden, QDir::Name);
		if (!entries.isEmpty())
			return QDir(path).filePath(entries.first());
	}
	return path;
}

QString defaultOpenDirectory(const QString& currentFile)
{
	if (!currentFile.isEmpty())
	{
		const QString abs = PathUtil::toAbsolute(currentFile);
		if (QFileInfo(abs).isDir())
			return abs;
		const QString parent = QFileInfo(abs).absolutePath();
		if (QDir(parent).exists())
			return parent;
	}
	for (const auto& dir : Vst3Plugin::defaultSearchDirectories())
		if (QDir(dir).exists())
			return dir;
	return ConfigManager::inst()->vstDir();
}

} // namespace

Vst3Instrument::Vst3Instrument(InstrumentTrack* instrumentTrack) :
	Instrument(instrumentTrack, &vst3instrument_plugin_descriptor, nullptr,
			Flag::IsSingleStreamed | Flag::IsMidiBased)
{
	auto* playHandle = new InstrumentPlayHandle(this, instrumentTrack);
	Engine::audioEngine()->addPlayHandle(playHandle);
}

Vst3Instrument::~Vst3Instrument()
{
	Engine::audioEngine()->removePlayHandlesOfTypes(instrumentTrack(),
			PlayHandle::Type::NotePlayHandle | PlayHandle::Type::InstrumentPlayHandle);
	closePlugin();
}

Vst3Plugin::Context Vst3Instrument::makeContext() const
{
	Vst3Plugin::Context ctx;
	ctx.sampleRate = getSampleRate();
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

void Vst3Instrument::play(SampleFrame* workingBuffer)
{
	auto* song = Engine::getSong();
	if (!m_pluginMutex.tryLock(song && song->isExporting() ? -1 : 0))
		return;
	if (m_plugin)
		m_plugin->process(nullptr, workingBuffer,
				static_cast<int>(Engine::audioEngine()->framesPerPeriod()), makeContext());
	m_pluginMutex.unlock();
}

bool Vst3Instrument::handleMidiEvent(const MidiEvent& event, const TimePos& time, f_cnt_t offset)
{
	Q_UNUSED(time)
	QMutexLocker locker(&m_pluginMutex);
	if (m_plugin)
		m_plugin->queueMidiEvent(event, static_cast<int32_t>(offset));
	return true;
}

void Vst3Instrument::onParameterChanged(uint32_t id, float value)
{
	QMutexLocker locker(&m_pluginMutex);
	if (m_plugin)
		m_plugin->queueParameter(id, value);
}

void Vst3Instrument::loadFile(const QString& file, const QString& uid)
{
	const QString normalized = normalizeVst3Path(file);
	if (instrumentTrack() && instrumentTrack()->isPreviewMode() &&
			m_pluginFile == PathUtil::toShortestRelative(normalized))
		return;

	closePlugin();
	m_pluginFile = PathUtil::toShortestRelative(normalized);
	m_classUID = uid;

	gui::TextFloat* tf = nullptr;
	if (gui::getGUI() != nullptr)
	{
		tf = gui::TextFloat::displayMessage(
				tr("Loading plugin"),
				tr("Please wait while loading the VST3 plugin..."),
				PLUGIN_NAME::getIconPixmap("logo", 24, 24), 0);
	}

	QMutexLocker locker(&m_pluginMutex);
	auto* plugin = new Vst3Plugin();
	QString error;
	const bool ok = plugin->load(normalized, uid, true,
			getSampleRate(), Engine::audioEngine()->framesPerPeriod(), error);
	if (!ok)
	{
		qWarning("[VST3] Failed to load instrument from %s: %s",
				qPrintable(normalized), qPrintable(error));
		delete plugin;
		delete tf;
		m_pluginFile.clear();
		m_classUID.clear();
		collectErrorForUI(tr("The VST3 plugin %1 could not be loaded%2.")
				.arg(normalized, error.isEmpty() ? QString() : QStringLiteral(": ") + error));
		return;
	}
	m_plugin = plugin;
	m_classUID = plugin->classUID();
	qWarning("[VST3] Loaded instrument '%s' (%s) from %s",
			qPrintable(plugin->name()), qPrintable(plugin->vendor()),
			qPrintable(normalized));

	m_parameters.rebuild(m_plugin, this,
			[this](uint32_t id, float value) { onParameterChanged(id, value); });
	m_plugin->setExternalParameterCallback(
			[this](uint32_t id, float value) { m_parameters.setFromPluginValue(id, value); });

	const bool setName = instrumentTrack() &&
			(instrumentTrack()->name() == InstrumentTrack::tr("Default preset") ||
					instrumentTrack()->name() == displayName());
	delete tf;

	if (!(instrumentTrack() && instrumentTrack()->isPreviewMode()))
		m_plugin->showEditor();
	if (setName)
		instrumentTrack()->setName(m_plugin->name().isEmpty() ? displayName() : m_plugin->name());

	emit dataChanged();
}

void Vst3Instrument::closePlugin()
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

QString Vst3Instrument::nodeName() const
{
	return vst3instrument_plugin_descriptor.name;
}

void Vst3Instrument::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	parent.setAttribute("plugin", m_pluginFile);
	parent.setAttribute("classuid", m_classUID);
	QMutexLocker locker(&m_pluginMutex);
	if (m_plugin)
	{
		parent.setAttribute("guivisible", m_plugin->editorVisible() ? 1 : 0);
		const QByteArray state = m_plugin->saveState();
		if (!state.isEmpty())
			parent.setAttribute("state", QString::fromLatin1(state.toBase64()));
		m_parameters.saveSettings(doc, parent);
	}
}

void Vst3Instrument::loadSettings(const QDomElement& element)
{
	const QString plugin = element.attribute("plugin");
	if (plugin.isEmpty())
		return;
	loadFile(PathUtil::toAbsolute(plugin), element.attribute("classuid"));

	QMutexLocker locker(&m_pluginMutex);
	if (!m_plugin)
		return;
	const QString state = element.attribute("state");
	if (!state.isEmpty())
		m_plugin->loadState(QByteArray::fromBase64(state.toLatin1()));
	m_parameters.loadSettings(element);
	m_parameters.syncNonAutomatedFromPlugin();

	if (instrumentTrack() && instrumentTrack()->isPreviewMode())
		m_plugin->hideEditor();
	else if (element.attribute("guivisible").toInt())
		m_plugin->showEditor();
	else
		m_plugin->hideEditor();
}

gui::PluginView* Vst3Instrument::instantiateView(QWidget* parent)
{
	return new gui::Vst3InstrumentView(this, parent);
}

namespace gui
{

Vst3InstrumentView::Vst3InstrumentView(Instrument* instrument, QWidget* parent) :
	InstrumentView(instrument, parent)
{
	auto* layout = new QVBoxLayout(this);
	layout->setContentsMargins(8, 8, 8, 8);

	m_nameLabel = new QLabel(tr("No VST3 plugin loaded"), this);
	m_nameLabel->setWordWrap(true);
	layout->addWidget(m_nameLabel);

	m_fileLabel = new QLabel(this);
	m_fileLabel->setWordWrap(true);
	layout->addWidget(m_fileLabel);

	auto* buttons = new QHBoxLayout;
	auto* openButton = new QPushButton(tr("Open..."), this);
	openButton->setToolTip(tr("Open a .vst3 bundle (folder)"));
	connect(openButton, &QPushButton::clicked, this, &Vst3InstrumentView::openPlugin);
	m_toggleGuiButton = new QPushButton(tr("Plug-in GUI"), this);
	m_toggleGuiButton->setCheckable(true);
	m_toggleGuiButton->setToolTip(tr("Show or hide the plug-in's own editor window"));
	connect(m_toggleGuiButton, &QPushButton::clicked, this, &Vst3InstrumentView::toggleGui);
	auto* paramsButton = new QPushButton(tr("Parameters..."), this);
	paramsButton->setToolTip(tr("Edit plug-in parameters (automatable)"));
	connect(paramsButton, &QPushButton::clicked, this, &Vst3InstrumentView::manageParameters);
	auto* notesOffButton = new QPushButton(tr("Notes off"), this);
	connect(notesOffButton, &QPushButton::clicked, this, &Vst3InstrumentView::noteOffAll);
	buttons->addWidget(openButton);
	buttons->addWidget(m_toggleGuiButton);
	buttons->addWidget(paramsButton);
	buttons->addWidget(notesOffButton);
	layout->addLayout(buttons);

	setAcceptDrops(true);
	refresh();
}

void Vst3InstrumentView::modelChanged()
{
	m_instrument = castModel<Vst3Instrument>();
	if (m_instrument)
		connect(m_instrument, &Model::dataChanged, this, &Vst3InstrumentView::refresh,
				Qt::UniqueConnection);
	refresh();
}

void Vst3InstrumentView::refresh()
{
	if (!m_instrument)
		return;
	if (m_instrument->plugin())
	{
		auto* p = m_instrument->plugin();
		m_nameLabel->setText(p->name().isEmpty()
				? tr("VST3 plug-in loaded")
				: p->name() + (p->vendor().isEmpty() ? QString() : QStringLiteral(" by ") + p->vendor()));
		m_fileLabel->setText(m_instrument->pluginFile());
		m_toggleGuiButton->setChecked(p->editorVisible());
		m_toggleGuiButton->setEnabled(p->hasEditor());
	}
	else
	{
		m_nameLabel->setText(tr("No VST3 plugin loaded"));
		m_fileLabel->setText(tr("Choose a .vst3 bundle (e.g. in C:\\Program Files\\Common Files\\VST3), "
				"or drag one onto this track."));
		m_toggleGuiButton->setEnabled(false);
	}
}

void Vst3InstrumentView::openPlugin()
{
	if (!m_instrument)
		return;
	QString startDir = defaultOpenDirectory(m_instrument->pluginFile());
	const QString dir = FileDialog::getExistingDirectory(this, tr("Open VST3 plugin"), startDir);
	if (dir.length() == 0)
		return;
	Engine::audioEngine()->requestChangeInModel();
	m_instrument->loadFile(dir);
	Engine::audioEngine()->doneChangeInModel();
	refresh();
}

void Vst3InstrumentView::toggleGui()
{
	if (m_instrument && m_instrument->plugin())
	{
		m_instrument->plugin()->toggleEditor();
		m_toggleGuiButton->setChecked(m_instrument->plugin()->editorVisible());
	}
}

void Vst3InstrumentView::manageParameters()
{
	if (!m_instrument || !m_instrument->plugin())
		return;
	if (m_instrument->m_paramDialog)
	{
		m_instrument->m_paramDialog->raise();
		m_instrument->m_paramDialog->activateWindow();
		return;
	}
	auto* dialog = new Vst3ParamDialog(m_instrument->plugin(), &m_instrument->m_parameters, nullptr);
	m_instrument->m_paramDialog = dialog;
	dialog->show();
}

void Vst3InstrumentView::noteOffAll()
{
	if (m_instrument && m_instrument->plugin())
		m_instrument->plugin()->queueAllNotesOff();
}

void Vst3InstrumentView::dragEnterEvent(QDragEnterEvent* event)
{
	if (event->mimeData()->hasUrls())
	{
		for (const auto& url : event->mimeData()->urls())
		{
			if (url.isLocalFile() &&
					url.toLocalFile().endsWith(QStringLiteral(".vst3"), Qt::CaseInsensitive))
			{
				event->acceptProposedAction();
				return;
			}
		}
	}
	event->ignore();
}

void Vst3InstrumentView::dropEvent(QDropEvent* event)
{
	if (!m_instrument)
	{
		event->ignore();
		return;
	}
	for (const auto& url : event->mimeData()->urls())
	{
		const QString path = url.toLocalFile();
		if (url.isLocalFile() && path.endsWith(QStringLiteral(".vst3"), Qt::CaseInsensitive))
		{
			Engine::audioEngine()->requestChangeInModel();
			m_instrument->loadFile(path);
			Engine::audioEngine()->doneChangeInModel();
			refresh();
			event->acceptProposedAction();
			return;
		}
	}
	event->ignore();
}

} // namespace gui

extern "C"
{

Q_DECL_EXPORT Plugin* lmms_plugin_main(Model* model, void*)
{
	return new Vst3Instrument(static_cast<InstrumentTrack*>(model));
}

} // extern "C"

} // namespace lmms
