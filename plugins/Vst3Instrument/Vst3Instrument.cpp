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

#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QDir>
#include <QDomElement>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <vector>

#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "FileDialog.h"
#include "GuiApplication.h"
#include "InstrumentPlayHandle.h"
#include "InstrumentTrack.h"
#include "Midi.h"
#include "MidiClip.h"
#include "Note.h"
#include "PathUtil.h"
#include "Song.h"
#include "TimePos.h"
#include "Timeline.h"
#include "TrackContainer.h"
#include "Vst3ParamDialog.h"
#include "Vst3RegionClip.h"
#include "Vst3SubPluginFeatures.h"

#if defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace lmms
{

extern "C"
{

Plugin::Descriptor Q_DECL_EXPORT vst3instrument_plugin_descriptor =
{
	LMMS_STRINGIFY( PLUGIN_NAME ),
	"VST3",
	QT_TRANSLATE_NOOP( "PluginBrowser",
			"Host for VST3 instrument plug-ins (native, in-process)" ),
	"LMMS VST3 fork contributors",
	0x0200,
	Plugin::Type::Instrument,
	new PluginPixmapLoader( "logo" ),
	"vst3",
	new Vst3SubPluginFeatures( Plugin::Type::Instrument )
} ;

} // extern "C"

namespace
{

bool onGuiThread()
{
	auto* app = QCoreApplication::instance();
	return app == nullptr || QThread::currentThread() == app->thread();
}

QString describeVst3File(const QString& path)
{
	QString error;
	const QString resolved = Vst3Plugin::resolvePluginPath(path, &error);
	return resolved.isEmpty() ? error : resolved;
}

} // namespace


Vst3Instrument::Vst3Instrument(InstrumentTrack* instrumentTrack,
		const Descriptor::SubPluginFeatures::Key* key) :
	Instrument(instrumentTrack, &vst3instrument_plugin_descriptor, key,
			Flag::IsSingleStreamed | Flag::IsMidiBased)
{
	auto* playHandle = new InstrumentPlayHandle(this, instrumentTrack);
	Engine::audioEngine()->addPlayHandle(playHandle);

	// Selecting a VST3 instrument from the plugin browser passes its file/uid
	// via the sub-plugin key. Drop can load us on LMMS' loader thread, so
	// defer plugin creation to our own (GUI) thread when necessary.
	if (key != nullptr && key->isValid())
	{
		const QString file = key->attributes.value("file");
		const QString uid = key->attributes.value("uid");
		if (!file.isEmpty())
		{
			const QString abs = PathUtil::toAbsolute(file);
			const bool preview = instrumentTrack && instrumentTrack->isPreviewMode();
			if (onGuiThread())
			{
				QString error;
				if (!loadPluginInternal(abs, uid, !preview, &error) && !error.isEmpty())
				{
					qWarning("[VST3] Failed to load instrument from %s: %s",
							qPrintable(abs), qPrintable(error));
				}
			}
			else
			{
				m_pendingFile = abs;
				m_pendingUid = uid;
				QMetaObject::invokeMethod(this, [this]() { performPendingLoad(); },
						Qt::QueuedConnection);
			}
		}
	}
}


Vst3Instrument::~Vst3Instrument()
{
	Engine::audioEngine()->removePlayHandlesOfTypes(instrumentTrack(),
			PlayHandle::Type::NotePlayHandle | PlayHandle::Type::InstrumentPlayHandle);
	closePlugin();
}


void Vst3Instrument::performPendingLoad()
{
	if (m_pendingFile.isEmpty())
	{
		return;
	}
	const QString file = m_pendingFile;
	const QString uid = m_pendingUid;
	m_pendingFile.clear();
	m_pendingUid.clear();
	if (!onGuiThread())
	{
		return;
	}
	const bool preview = instrumentTrack() && instrumentTrack()->isPreviewMode();
	QString error;
	if (!loadPluginInternal(file, uid, !preview, &error) && !error.isEmpty())
	{
		qWarning("[VST3] Failed to load instrument from %s: %s",
				qPrintable(file), qPrintable(error));
	}
	emit dataChanged();
}


Vst3Plugin::Context Vst3Instrument::makeContext() const
{
	Vst3Plugin::Context ctx;
	ctx.sampleRate = getSampleRate();
	auto* song = Engine::getSong();
	if (song == nullptr)
	{
		return ctx;
	}

	ctx.tempo = song->tempoModel().value();
	ctx.isPlaying = song->isPlaying();
	ctx.isExporting = song->isExporting();
	auto& meter = song->getTimeSigModel();
	ctx.timeSigNumerator = meter.getNumerator();
	ctx.timeSigDenominator = meter.getDenominator();

	// LMMS ticks: DefaultTicksPerBar (192) is one 4/4 bar, so a quarter note
	// is always DefaultTicksPerBar / 4 ticks (48) regardless of time signature.
	constexpr double ticksPerQuarter = DefaultTicksPerBar / 4.0;
	const auto& playPos = ctx.isExporting
			? song->getPlayPos(Song::PlayMode::Song)
			: song->getPlayPos();
	const tick_t playTicks = playPos.getTicks();
	const double ppq = playTicks / ticksPerQuarter;

	const auto& timeline = song->getTimeline();
	ctx.loopEnabled = timeline.loopEnabled();
	if (ctx.loopEnabled)
	{
		ctx.loopStartPpq = timeline.loopBegin().getTicks() / ticksPerQuarter;
		ctx.loopEndPpq = timeline.loopEnd().getTicks() / ticksPerQuarter;
	}

	ctx.ppqPosition = ppq;
	if (m_regionMode)
	{
		if (auto* region = regionClip())
		{
			const tick_t regionStart = region->startPosition().getTicks();
			const tick_t regionLen = region->length().getTicks();
			const tick_t virtualTicks = playTicks - regionStart;
			if (virtualTicks < 0 || (regionLen > 0 && virtualTicks >= regionLen))
			{
				// Outside the timing region: stay silent and do not advance
				// the plug-in's own timeline.
				ctx.gatePlayback = true;
				ctx.ppqPosition = 0.0;
				ctx.loopEnabled = false;
			}
			else
			{
				const double regionStartPpq = regionStart / ticksPerQuarter;
				ctx.ppqPosition = virtualTicks / ticksPerQuarter;
				if (ctx.loopEnabled)
				{
					ctx.loopStartPpq -= regionStartPpq;
					ctx.loopEndPpq -= regionStartPpq;
					const double regionLenPpq = regionLen / ticksPerQuarter;
					if (ctx.loopEndPpq <= 0.0 || ctx.loopStartPpq >= regionLenPpq)
					{
						ctx.loopEnabled = false;
					}
				}
			}
		}
	}
	return ctx;
}


void Vst3Instrument::play(SampleFrame* workingBuffer)
{
	auto* song = Engine::getSong();
	const int frames = static_cast<int>(Engine::audioEngine()->framesPerPeriod());
	if (!m_pluginLock.tryLockForRead(song && song->isExporting() ? -1 : 0))
	{
		std::fill_n(workingBuffer, frames, SampleFrame());
		return;
	}
	if (m_plugin)
	{
		const auto ctx = makeContext();
		const bool nowPlaying = ctx.isPlaying || ctx.isExporting;
		if (!nowPlaying && m_wasPlaying)
		{
			m_wasPlaying = false;
			if (m_regionMode)
			{
				requestLiveCommit();
			}
		}
		else if (nowPlaying && !m_wasPlaying)
		{
			m_wasPlaying = true;
			for (auto& p : m_capturePeaks)
			{
				p.store(0.f, std::memory_order_relaxed);
			}
			m_captureBlocks.store(0, std::memory_order_relaxed);
			m_hasLiveCapture.store(false, std::memory_order_relaxed);
		}
		const bool ok = !ctx.gatePlayback &&
				m_plugin->process(nullptr, workingBuffer, frames, ctx);
		if (!ok)
		{
			std::fill_n(workingBuffer, frames, SampleFrame());
		}
		else if (nowPlaying && m_regionMode)
		{
			captureLivePeaks(ctx, workingBuffer, frames);
		}
	}
	else
	{
		std::fill_n(workingBuffer, frames, SampleFrame());
	}
	m_pluginLock.unlock();
}


bool Vst3Instrument::handleMidiEvent(const MidiEvent& event, const TimePos& time, f_cnt_t offset)
{
	Q_UNUSED(time)
	// Never block the audio thread on a GUI-side plugin swap/save.
	if (!m_pluginLock.tryLockForRead(0))
	{
		return true;
	}
	if (m_plugin)
	{
		m_plugin->queueMidiEvent(event, static_cast<int32_t>(std::max<f_cnt_t>(0, offset)));
	}
	m_pluginLock.unlock();
	return true;
}


void Vst3Instrument::onParameterChanged(uint32_t id, float value)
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


void Vst3Instrument::maybeRenameTrack()
{
	if (m_plugin == nullptr || instrumentTrack() == nullptr || instrumentTrack()->isPreviewMode())
	{
		return;
	}
	const QString current = instrumentTrack()->name();
	const bool isDefault = current.isEmpty() ||
			current == QStringLiteral("Default preset") ||
			current == InstrumentTrack::tr("Default preset") ||
			current == displayName() ||
			current == QString::fromUtf8(vst3instrument_plugin_descriptor.displayName);
	if (isDefault)
	{
		instrumentTrack()->setName(m_plugin->name().isEmpty() ? displayName() : m_plugin->name());
	}
}


bool Vst3Instrument::loadPluginInternal(const QString& file, const QString& uid, bool showGui,
		QString* errorOut)
{
	if (!onGuiThread())
	{
		m_pendingFile = file;
		m_pendingUid = uid;
		QMetaObject::invokeMethod(this, [this]() { performPendingLoad(); },
				Qt::QueuedConnection);
		return false;
	}
	if (instrumentTrack() && instrumentTrack()->isPreviewMode() &&
			m_plugin != nullptr &&
			PathUtil::toAbsolute(m_pluginFile).compare(PathUtil::toAbsolute(file), Qt::CaseInsensitive) == 0 &&
			(m_classUID.isEmpty() || uid.isEmpty() || m_classUID.compare(uid, Qt::CaseInsensitive) == 0))
	{
		return true;
	}

	closePlugin();

	QString error;
	const QString resolved = Vst3Plugin::resolvePluginPath(file, &error);
	if (resolved.isEmpty())
	{
		m_loadError = error;
		if (errorOut) { *errorOut = error; }
		qWarning("[VST3] %s", qPrintable(error));
		return false;
	}
	m_pluginFile = PathUtil::toShortestRelative(resolved);
	m_classUID = uid;

	auto* plugin = new Vst3Plugin();
	const bool ok = plugin->load(resolved, uid, true,
			static_cast<double>(getSampleRate()),
			static_cast<int32_t>(Engine::audioEngine()->framesPerPeriod()), error);
	if (!ok)
	{
		qWarning("[VST3] Failed to load instrument from %s: %s",
				qPrintable(resolved), qPrintable(error));
		delete plugin;
		m_loadError = error.isEmpty()
				? QStringLiteral("Could not load VST3 plug-in %1").arg(resolved)
				: error;
		if (errorOut) { *errorOut = m_loadError; }
		return false;
	}

	m_loadError.clear();
	m_classUID = plugin->classUID();
	qWarning("[VST3] Loaded instrument '%s' (%s) from %s",
			qPrintable(plugin->name()), qPrintable(plugin->vendor()), qPrintable(resolved));

	const bool externalTimeline = isExternalTimelinePlugin();
	{
		QWriteLocker locker(&m_pluginLock);
		m_plugin = plugin;
		m_parameters.rebuild(m_plugin, this,
				[this](uint32_t id, float value) { onParameterChanged(id, value); });
		m_plugin->setExternalParameterCallback(this,
				[this](uint32_t id, float value) { m_parameters.setFromPluginValue(id, value); });
		if (showGui && !(instrumentTrack() && instrumentTrack()->isPreviewMode()))
		{
			if (m_plugin->hasEditor())
			{
				m_plugin->showEditor();
			}
		}
	}

	if (showGui && externalTimeline && canUseRegion() &&
			!(instrumentTrack() && instrumentTrack()->isPreviewMode()))
	{
		m_regionMode = true;
	}

	maybeRenameTrack();
	if (showGui && m_regionMode && regionClip() == nullptr && onGuiThread() &&
			instrumentTrack() != nullptr && !instrumentTrack()->isPreviewMode())
	{
		if (auto* clip = ensureRegionClip(); clip != nullptr && !clip->hasPreview())
		{
			QTimer::singleShot(0, this, [this]() {
				if (m_regionMode)
				{
					auto* c = regionClip();
					if (c != nullptr && !c->hasPreview())
					{
						refreshRegionPreview();
					}
				}
			});
		}
	}
	if (errorOut) { errorOut->clear(); }
	return true;
}


void Vst3Instrument::loadFile(const QString& file)
{
	loadFile(file, QString(), true);
}


void Vst3Instrument::loadFile(const QString& file, const QString& uid, bool showGui)
{
	bool waited = false;
	if (gui::getGUI() != nullptr && onGuiThread())
	{
		QApplication::setOverrideCursor(Qt::WaitCursor);
		QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
		waited = true;
	}
	QString error;
	const bool ok = loadPluginInternal(file, uid, showGui, &error);
	if (waited)
	{
		QApplication::restoreOverrideCursor();
	}
	if (!ok && !error.isEmpty())
	{
		collectErrorForUI(tr("The VST3 plug-in %1 could not be loaded: %2").arg(file, error));
	}
	emit dataChanged();
}


void Vst3Instrument::reloadPlugin()
{
	if (m_pluginFile.isEmpty())
	{
		return;
	}
	const QString abs = PathUtil::toAbsolute(m_pluginFile);
	const QString uid = m_classUID;
	// Force a fresh instance and restore the current component state.
	QByteArray state;
	{
		QWriteLocker locker(&m_pluginLock);
		if (m_plugin)
		{
			state = m_plugin->saveState();
		}
	}
	loadFile(abs, uid, true);
	if (!state.isEmpty())
	{
		QWriteLocker locker(&m_pluginLock);
		if (m_plugin)
		{
			m_plugin->loadState(state);
			m_parameters.syncNonAutomatedFromPlugin();
		}
	}
	emit dataChanged();
}


void Vst3Instrument::noteOffAll()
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


bool Vst3Instrument::isExternalTimelinePlugin() const
{
	if (m_plugin == nullptr)
	{
		return false;
	}
	const QString name = m_plugin->name();
	const QString vendor = m_plugin->vendor();
	const QString file = m_plugin->filePath();
	if (name.contains(QStringLiteral("VOCALOID"), Qt::CaseInsensitive) ||
			file.contains(QStringLiteral("VOCALOID VSTi"), Qt::CaseInsensitive))
	{
		return true;
	}
	if (name.contains(QStringLiteral("Synthesizer V"), Qt::CaseInsensitive) ||
			vendor.contains(QStringLiteral("Dreamtonics"), Qt::CaseInsensitive))
	{
		return true;
	}
	if (name.contains(QStringLiteral("OpenUtau"), Qt::CaseInsensitive))
	{
		return true;
	}
	return false;
}


bool Vst3Instrument::canUseRegion() const
{
	auto* track = instrumentTrack();
	return track != nullptr && track->trackContainer() != nullptr &&
			track->trackContainer()->type() == TrackContainer::Type::Song;
}


Vst3RegionClip* Vst3Instrument::regionClip() const
{
	if (!canUseRegion())
	{
		return nullptr;
	}
	auto* track = instrumentTrack();
	Vst3RegionClip* earliest = nullptr;
	for (Clip* clip : track->getClips())
	{
		auto* region = dynamic_cast<Vst3RegionClip*>(clip);
		if (region != nullptr && (earliest == nullptr ||
				region->startPosition() < earliest->startPosition()))
		{
			earliest = region;
		}
	}
	return earliest;
}


Vst3RegionClip* Vst3Instrument::ensureRegionClip()
{
	if (auto* existing = regionClip())
	{
		return existing;
	}
	auto* track = instrumentTrack();
	if (track == nullptr || onGuiThread() == false || !canUseRegion())
	{
		return nullptr;
	}
	auto* clip = new Vst3RegionClip(track);
	clip->movePosition(TimePos(0));
	clip->setAutoResize(false);
	if (auto* song = Engine::getSong())
	{
		const int bars = std::max(8, static_cast<int>(song->length()));
		clip->changeLength(TimePos(TimePos::ticksPerBar() * bars));
	}
	else
	{
		clip->changeLength(TimePos(TimePos::ticksPerBar() * 8));
	}
	clip->setName(m_plugin != nullptr && !m_plugin->name().isEmpty()
			? m_plugin->name() : tr("VST3 Region"));
	return clip;
}


void Vst3Instrument::removeRegionClips()
{
	auto* track = instrumentTrack();
	if (track == nullptr)
	{
		return;
	}
	const auto clips = track->getClips();
	for (Clip* clip : clips)
	{
		if (dynamic_cast<Vst3RegionClip*>(clip) != nullptr)
		{
			delete clip;
		}
	}
}


void Vst3Instrument::setRegionMode(bool on)
{
	if (m_regionMode == on)
	{
		if (on)
		{
			ensureRegionClip();
		}
		emit dataChanged();
		return;
	}
	m_regionMode = on;
	if (on)
	{
		if (auto* clip = ensureRegionClip(); clip != nullptr && !clip->hasPreview())
		{
			QTimer::singleShot(0, this, [this]() {
				if (m_regionMode)
				{
					auto* c = regionClip();
					if (c != nullptr && !c->hasPreview())
					{
						refreshRegionPreview();
					}
				}
			});
		}
	}
	else
	{
		removeRegionClips();
	}
	emit dataChanged();
}


bool Vst3Instrument::openPluginEditor()
{
	{
		QReadLocker locker(&m_pluginLock);
		if (m_plugin == nullptr || !m_plugin->hasEditor())
		{
			return false;
		}
		m_plugin->showEditor();
	}

#if defined(Q_OS_WIN)
	// The real VOCALOID6 Editor (and Synthesizer V Studio) is a separate
	// top-level window owned by the plug-in. Raise it when it exists.
	struct Finder
	{
		DWORD pid;
		QStringList titleNeedles;
		HWND found;
	};
	Finder finder{GetCurrentProcessId(), {}, nullptr};
	if (isExternalTimelinePlugin())
	{
		const QString name = m_plugin ? m_plugin->name() : QString();
		if (name.contains(QStringLiteral("VOCALOID"), Qt::CaseInsensitive))
		{
			finder.titleNeedles << QStringLiteral("VOCALOID6 Editor")
					<< QStringLiteral("VOCALOID7 Editor");
		}
		if (name.contains(QStringLiteral("Synthesizer V"), Qt::CaseInsensitive))
		{
			finder.titleNeedles << QStringLiteral("Synthesizer V Studio");
		}
		if (name.contains(QStringLiteral("OpenUtau"), Qt::CaseInsensitive))
		{
			finder.titleNeedles << QStringLiteral("OpenUtau");
		}
	}
	if (!finder.titleNeedles.isEmpty())
	{
		EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
			auto* f = reinterpret_cast<Finder*>(lp);
			DWORD pid = 0;
			GetWindowThreadProcessId(hwnd, &pid);
			if (pid != f->pid || !IsWindowVisible(hwnd))
			{
				return TRUE;
			}
			wchar_t title[512] = {};
			GetWindowTextW(hwnd, title, 512);
			const QString text = QString::fromWCharArray(title);
			for (const QString& needle : f->titleNeedles)
			{
				if (text.contains(needle, Qt::CaseInsensitive))
				{
					f->found = hwnd;
					return FALSE;
				}
			}
			return TRUE;
		}, reinterpret_cast<LPARAM>(&finder));
	}
	if (finder.found != nullptr)
	{
		ShowWindow(finder.found, SW_RESTORE);
		SetForegroundWindow(finder.found);
	}
#endif
	return true;
}


void Vst3Instrument::onClipDragEnded(Clip* clip)
{
	if (!m_regionMode || clip == nullptr || m_plugin == nullptr)
	{
		return;
	}
	if (dynamic_cast<Vst3RegionClip*>(clip) != nullptr)
	{
		// The region carries its preview with it; only the transport offset
		// changes, so there is nothing to re-render.
		emit dataChanged();
		return;
	}
	// A MIDI clip on the same track moved: notes may now sit at different
	// positions relative to the region, so refresh the preview.
	QTimer::singleShot(0, this, [this]() {
		if (m_regionMode && regionClip() != nullptr)
		{
			refreshRegionPreview();
		}
	});
}


void Vst3Instrument::refreshRegionPreview()
{
	auto* clip = regionClip();
	if (clip == nullptr)
	{
		return;
	}
	if (!onGuiThread())
	{
		QMetaObject::invokeMethod(this, [this]() { refreshRegionPreview(); },
				Qt::QueuedConnection);
		return;
	}
	bool waited = gui::getGUI() != nullptr && onGuiThread();
	if (waited)
	{
		QApplication::setOverrideCursor(Qt::WaitCursor);
		QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
	}
	renderRegionPreview(clip);
	if (waited)
	{
		QApplication::restoreOverrideCursor();
	}
	emit dataChanged();
}


void Vst3Instrument::renderRegionPreview(Vst3RegionClip* clip)
{
	if (clip == nullptr)
	{
		return;
	}
	QWriteLocker locker(&m_pluginLock);
	if (m_plugin == nullptr)
	{
		return;
	}
	auto* song = Engine::getSong();
	if (song == nullptr)
	{
		return;
	}
	auto* track = instrumentTrack();
	if (track == nullptr)
	{
		return;
	}

	const double sampleRate = static_cast<double>(getSampleRate());
	const double tempo = std::max(1.0, static_cast<double>(song->tempoModel().value()));
	constexpr double ticksPerQuarter = DefaultTicksPerBar / 4.0;
	const tick_t clipTicks = std::max<tick_t>(1, clip->length().getTicks());
	const double framesPerTick = sampleRate * 60.0 / (tempo * ticksPerQuarter);
	const qint64 totalFrames = std::max<qint64>(1, static_cast<qint64>(std::llround(clipTicks * framesPerTick)));

	struct PreviewEvent
	{
		double frame;
		bool noteOn;
		int key;
		int velocity;
	};
	QVector<PreviewEvent> events;
	const tick_t regionStart = clip->startPosition().getTicks();
	for (Clip* other : track->getClips())
	{
		if (other == clip || dynamic_cast<Vst3RegionClip*>(other) != nullptr ||
				other->isMuted())
		{
			continue;
		}
		auto* midi = dynamic_cast<MidiClip*>(other);
		if (midi == nullptr)
		{
			continue;
		}
		for (const Note* note : midi->notes())
		{
			const tick_t absStart = midi->startPosition().getTicks() + note->pos();
			const tick_t absEnd = absStart + std::max<tick_t>(1, note->length());
			const tick_t virtualStart = absStart - regionStart;
			const tick_t virtualEnd = absEnd - regionStart;
			if (virtualEnd <= 0 || virtualStart >= clipTicks)
			{
				continue;
			}
			events.push_back({std::max(0.0, virtualStart * framesPerTick), true,
					static_cast<int>(note->key()),
					std::clamp(static_cast<int>(note->getVolume()), 1, 127)});
			events.push_back({std::min(static_cast<double>(totalFrames), virtualEnd * framesPerTick),
					false, static_cast<int>(note->key()), 0});
		}
	}
	std::sort(events.begin(), events.end(), [](const PreviewEvent& a, const PreviewEvent& b) {
		return a.frame < b.frame;
	});

	constexpr int kBuckets = 1024;
	QVector<float> peaks(kBuckets, 0.f);
	const int framesPerBlock = std::clamp(static_cast<int>(Engine::audioEngine()->framesPerPeriod()), 1, 4096);
	std::vector<SampleFrame> block(static_cast<size_t>(framesPerBlock));
	int nextEvent = 0;
	qint64 done = 0;
	while (done < totalFrames)
	{
		const int frames = static_cast<int>(std::min<qint64>(framesPerBlock, totalFrames - done));
		while (nextEvent < events.size() &&
				events[nextEvent].frame < static_cast<double>(done + frames))
		{
			const int offset = std::clamp(
					static_cast<int>(std::llround(events[nextEvent].frame - done)), 0, frames - 1);
			const auto& ev = events[nextEvent];
			if (ev.noteOn)
			{
				m_plugin->queueMidiEvent(MidiEvent(MidiNoteOn, 0,
						static_cast<int16_t>(ev.key), static_cast<int16_t>(ev.velocity)), offset);
			}
			else
			{
				m_plugin->queueMidiEvent(MidiEvent(MidiNoteOff, 0,
						static_cast<int16_t>(ev.key), 0), offset);
			}
			++nextEvent;
		}

		Vst3Plugin::Context ctx;
		ctx.sampleRate = sampleRate;
		ctx.tempo = tempo;
		ctx.timeSigNumerator = song->getTimeSigModel().getNumerator();
		ctx.timeSigDenominator = song->getTimeSigModel().getDenominator();
		ctx.isPlaying = true;
		ctx.isExporting = true;
		ctx.ppqPosition = static_cast<double>(done) / sampleRate * tempo / 60.0;
		ctx.loopEnabled = false;

		std::fill(block.begin(), block.end(), SampleFrame{});
		m_plugin->process(nullptr, block.data(), frames, ctx);

		for (int f = 0; f < frames; ++f)
		{
			const float peak = std::max(std::abs(block[static_cast<size_t>(f)][0]),
					std::abs(block[static_cast<size_t>(f)][1]));
			const int bucket = std::clamp(
					static_cast<int>((done + f) * kBuckets / totalFrames), 0, kBuckets - 1);
			peaks[bucket] = std::max(peaks[bucket], peak);
		}
		done += frames;
	}

	float maxPeak = 0.f;
	for (float p : peaks)
	{
		maxPeak = std::max(maxPeak, p);
	}
	if (maxPeak > 1e-6f)
	{
		for (float& p : peaks)
		{
			p = std::min(1.f, p / maxPeak);
		}
		clip->setRegionPreview(peaks, clipTicks);
	}
	else if (!clip->hasPreview())
	{
		// Nothing came out of the plug-in: keep any waveform that was
		// already captured (e.g. from a loaded plug-in project), or leave
		// the region empty so the next playback can fill it in.
		peaks.fill(0.f);
		clip->setRegionPreview(peaks, clipTicks);
	}
}


void Vst3Instrument::requestLiveCommit()
{
	if (!m_captureCommitQueued.exchange(true))
	{
		QMetaObject::invokeMethod(this, [this]() {
			m_captureCommitQueued.store(false);
			commitLiveCapture();
		}, Qt::QueuedConnection);
	}
}


void Vst3Instrument::captureLivePeaks(const Vst3Plugin::Context& ctx, const SampleFrame* buffer,
		int frames)
{
	if (frames <= 0 || ctx.sampleRate <= 0.0)
	{
		return;
	}
	auto* song = Engine::getSong();
	if (song == nullptr)
	{
		return;
	}
	const auto& playPos = ctx.isExporting
			? song->getPlayPos(Song::PlayMode::Song)
			: song->getPlayPos();
	const double ticksPerFrame = ctx.tempo * (DefaultTicksPerBar / 4.0) /
			(60.0 * ctx.sampleRate);
	if (ticksPerFrame <= 0.0)
	{
		return;
	}

	double tick = static_cast<double>(playPos.getTicks());
	int bucket = static_cast<int>(tick / kCaptureTickStep);
	float peak = 0.f;
	bool wrote = false;
	for (int f = 0; f < frames; ++f)
	{
		const float s = std::max(std::abs(buffer[f].left()), std::abs(buffer[f].right()));
		if (s > peak)
		{
			peak = s;
		}
		tick += ticksPerFrame;
		const int nextBucket = static_cast<int>(tick / kCaptureTickStep);
		if (nextBucket != bucket || f == frames - 1)
		{
			if (bucket >= 0 && bucket < kCaptureBuckets && peak > 0.f)
			{
				float prev = m_capturePeaks[bucket].load(std::memory_order_relaxed);
				while (peak > prev &&
						!m_capturePeaks[bucket].compare_exchange_weak(prev, peak,
								std::memory_order_relaxed))
				{
				}
				wrote = true;
			}
			bucket = nextBucket;
			peak = 0.f;
		}
	}
	if (wrote)
	{
		m_hasLiveCapture.store(true, std::memory_order_relaxed);
	}
	const int blocks = m_captureBlocks.fetch_add(1, std::memory_order_relaxed) + 1;
	if ((blocks % 96) == 0 && m_hasLiveCapture.load(std::memory_order_relaxed))
	{
		requestLiveCommit();
	}
}


void Vst3Instrument::commitLiveCapture()
{
	if (!m_regionMode)
	{
		return;
	}
	auto* clip = regionClip();
	if (clip == nullptr)
	{
		return;
	}
	const tick_t regionStart = clip->startPosition().getTicks();
	const tick_t regionLen = clip->length().getTicks();
	if (regionLen <= 0 || regionStart < 0)
	{
		return;
	}
	constexpr int kBuckets = 1024;
	QVector<float> peaks(kBuckets, 0.f);
	float maxPeak = 0.f;
	for (int i = 0; i < kBuckets; ++i)
	{
		const double t0 = regionStart + static_cast<double>(i) * regionLen / kBuckets;
		const double t1 = regionStart + static_cast<double>(i + 1) * regionLen / kBuckets;
		int b0 = static_cast<int>(t0 / kCaptureTickStep);
		int b1 = static_cast<int>((t1 - 1e-6) / kCaptureTickStep);
		if (b1 < b0)
		{
			b1 = b0;
		}
		b0 = std::max(0, b0);
		b1 = std::min(kCaptureBuckets - 1, b1);
		float pk = 0.f;
		for (int b = b0; b <= b1; ++b)
		{
			pk = std::max(pk, m_capturePeaks[b].load(std::memory_order_relaxed));
		}
		peaks[i] = pk;
		maxPeak = std::max(maxPeak, pk);
	}
	if (maxPeak <= 1e-6f)
	{
		return;
	}
	for (float& p : peaks)
	{
		p = std::min(1.f, p / maxPeak);
	}
	clip->setRegionPreview(peaks, regionLen);
	emit dataChanged();
}


void Vst3Instrument::closePlugin()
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


QString Vst3Instrument::nodeName() const
{
	return vst3instrument_plugin_descriptor.name;
}


QString Vst3Instrument::absolutePluginFile() const
{
	return m_pluginFile.isEmpty() ? QString() : PathUtil::toAbsolute(m_pluginFile);
}


void Vst3Instrument::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	parent.setAttribute("plugin", m_pluginFile);
	parent.setAttribute("classuid", m_classUID);
	parent.setAttribute("regionmode", m_regionMode ? 1 : 0);
	QWriteLocker locker(&m_pluginLock);
	if (m_plugin)
	{
		parent.setAttribute("guivisible", m_plugin->editorVisible() ? 1 : 0);
		const QByteArray state = m_plugin->saveState();
		if (!state.isEmpty())
		{
			parent.setAttribute("state", QString::fromLatin1(state.toBase64()));
		}
		m_parameters.saveSettings(doc, parent);
	}
}


void Vst3Instrument::loadSettings(const QDomElement& element)
{
	m_pendingFile.clear();
	m_pendingUid.clear();

	const QString plugin = element.attribute("plugin");
	if (plugin.isEmpty())
	{
		return;
	}
	const QString abs = PathUtil::toAbsolute(plugin);
	const QString uid = element.attribute("classuid");
	QString error;
	const bool ok = loadPluginInternal(abs, uid, false, &error);
	if (!ok)
	{
		if (!error.isEmpty())
		{
			collectErrorForUI(tr("The VST3 plug-in %1 could not be loaded: %2").arg(plugin, error));
		}
		emit dataChanged();
		return;
	}

	// Region mode: explicit in newer projects, auto-detected for plug-ins
	// with their own timeline in older projects.
	const bool hasRegionAttr = element.hasAttribute("regionmode");
	m_regionMode = canUseRegion() && (hasRegionAttr
			? element.attribute("regionmode").toInt() != 0
			: isExternalTimelinePlugin());

	const bool guiVisible = element.attribute("guivisible").toInt() != 0;
	{
		QWriteLocker locker(&m_pluginLock);
		if (m_plugin)
		{
			const QString state = element.attribute("state");
			if (!state.isEmpty())
			{
				m_plugin->loadState(QByteArray::fromBase64(state.toLatin1()));
			}
			m_parameters.loadSettings(element);
			m_parameters.syncNonAutomatedFromPlugin();

			const bool preview = instrumentTrack() && instrumentTrack()->isPreviewMode();
			if (preview)
			{
				m_plugin->hideEditor();
			}
			else if (guiVisible && m_plugin->hasEditor())
			{
				m_plugin->showEditor();
			}
			else
			{
				m_plugin->hideEditor();
			}
		}
	}
	emit dataChanged();
}


void Vst3Instrument::onTrackClipsLoaded()
{
	// Called once the track's clips (including any saved vst3region) have
	// been restored from XML.  Create/upgrade the region and build its
	// waveform preview if the project did not carry one.
	if (!m_regionMode || !onGuiThread() || instrumentTrack() == nullptr ||
			instrumentTrack()->isPreviewMode())
	{
		return;
	}
	auto* clip = regionClip();
	bool created = false;
	if (clip == nullptr)
	{
		clip = ensureRegionClip();
		created = clip != nullptr;
	}
	if (created)
	{
		emit dataChanged();
	}
	if (clip != nullptr && !clip->hasPreview())
	{
		// Deferred so the project finishes loading before the plug-in is
		// rendered for the preview.
		QTimer::singleShot(0, this, [this]() {
			if (!m_regionMode)
			{
				return;
			}
			auto* c = regionClip();
			if (c != nullptr && !c->hasPreview())
			{
				refreshRegionPreview();
			}
		});
	}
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
	layout->setSpacing(4);

	m_nameLabel = new QLabel(tr("No VST3 plug-in loaded"), this);
	QFont bold = m_nameLabel->font();
	bold.setBold(true);
	m_nameLabel->setFont(bold);
	m_nameLabel->setWordWrap(true);
	layout->addWidget(m_nameLabel);

	m_infoLabel = new QLabel(this);
	m_infoLabel->setWordWrap(true);
	layout->addWidget(m_infoLabel);

	m_fileLabel = new QLabel(this);
	m_fileLabel->setWordWrap(true);
	m_fileLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
	layout->addWidget(m_fileLabel);

	m_errorLabel = new QLabel(this);
	m_errorLabel->setWordWrap(true);
	m_errorLabel->setStyleSheet(QStringLiteral("color: #ff7b7b;"));
	m_errorLabel->hide();
	layout->addWidget(m_errorLabel);

	auto* buttons = new QGridLayout;
	buttons->setContentsMargins(0, 4, 0, 0);
	buttons->setHorizontalSpacing(4);
	buttons->setVerticalSpacing(4);

	auto* openFileButton = new QPushButton(tr("Open file..."), this);
	openFileButton->setToolTip(tr("Load a single-file .vst3 plug-in"));
	connect(openFileButton, &QPushButton::clicked, this, &Vst3InstrumentView::openPluginFile);

	auto* openFolderButton = new QPushButton(tr("Open bundle..."), this);
	openFolderButton->setToolTip(tr("Load a .vst3 bundle (folder)"));
	connect(openFolderButton, &QPushButton::clicked, this, &Vst3InstrumentView::openPluginFolder);

	m_guiButton = new QPushButton(tr("Plug-in GUI"), this);
	m_guiButton->setCheckable(true);
	m_guiButton->setToolTip(tr("Show or hide the plug-in's own editor window"));
	connect(m_guiButton, &QPushButton::clicked, this, &Vst3InstrumentView::toggleGui);

	m_paramsButton = new QPushButton(tr("Parameters..."), this);
	m_paramsButton->setToolTip(tr("Edit automatable plug-in parameters"));
	connect(m_paramsButton, &QPushButton::clicked, this, &Vst3InstrumentView::manageParameters);

	m_reloadButton = new QPushButton(tr("Reload"), this);
	m_reloadButton->setToolTip(tr("Reload the current plug-in and restore its state"));
	connect(m_reloadButton, &QPushButton::clicked, this, &Vst3InstrumentView::reloadPlugin);

	m_notesOffButton = new QPushButton(tr("Notes off"), this);
	m_notesOffButton->setToolTip(tr("Send All Notes Off to the plug-in"));
	connect(m_notesOffButton, &QPushButton::clicked, this, &Vst3InstrumentView::noteOffAll);

	m_regionButton = new QPushButton(tr("Timing region"), this);
	m_regionButton->setCheckable(true);
	m_regionButton->setToolTip(tr("Use a movable waveform region on the track as the plug-in's timeline "
			"(for plug-ins with their own sequencer, e.g. VOCALOID or Synthesizer V). "
			"Dragging the region shifts the plug-in performance against LMMS tracks."));
	connect(m_regionButton, &QPushButton::clicked, this, &Vst3InstrumentView::toggleRegion);

	m_previewButton = new QPushButton(tr("Refresh preview"), this);
	m_previewButton->setToolTip(tr("Re-render the waveform preview of the timing region from the plug-in output"));
	connect(m_previewButton, &QPushButton::clicked, this, &Vst3InstrumentView::refreshPreview);

	buttons->addWidget(openFileButton, 0, 0);
	buttons->addWidget(openFolderButton, 0, 1);
	buttons->addWidget(m_guiButton, 1, 0);
	buttons->addWidget(m_paramsButton, 1, 1);
	buttons->addWidget(m_reloadButton, 2, 0);
	buttons->addWidget(m_notesOffButton, 2, 1);
	buttons->addWidget(m_regionButton, 3, 0);
	buttons->addWidget(m_previewButton, 3, 1);
	layout->addLayout(buttons);
	layout->addStretch();

	setAcceptDrops(true);
	refresh();
}


void Vst3InstrumentView::modelChanged()
{
	m_instrument = castModel<Vst3Instrument>();
	if (m_instrument)
	{
		connect(m_instrument, &Model::dataChanged, this, &Vst3InstrumentView::refresh,
				Qt::UniqueConnection);
	}
	refresh();
}


void Vst3InstrumentView::refresh()
{
	if (!m_instrument)
	{
		return;
	}
	Vst3Plugin* p = m_instrument->plugin();
	if (p != nullptr)
	{
		m_nameLabel->setText(p->name().isEmpty() ? tr("VST3 plug-in loaded") : p->name());
		QStringList info;
		if (!p->vendor().isEmpty()) { info << p->vendor(); }
		if (!p->version().isEmpty()) { info << p->version(); }
		if (!p->subCategories().isEmpty())
		{
			QString subs = p->subCategories();
			info << subs.replace('|', QStringLiteral(", "));
		}
		m_infoLabel->setText(info.join(QStringLiteral("  ·  ")));
		m_fileLabel->setText(m_instrument->absolutePluginFile());
		m_fileLabel->setToolTip(m_instrument->absolutePluginFile());
		m_errorLabel->hide();

		const bool hasEditor = p->hasEditor();
		m_guiButton->setEnabled(hasEditor);
		m_guiButton->setChecked(hasEditor && p->editorVisible());
		m_paramsButton->setEnabled(true);
		m_reloadButton->setEnabled(true);
		m_notesOffButton->setEnabled(true);
		m_regionButton->setEnabled(m_instrument->canUseRegion());
		m_regionButton->setChecked(m_instrument->regionMode());
		m_previewButton->setEnabled(m_instrument->regionClip() != nullptr);
	}
	else
	{
		m_nameLabel->setText(tr("No VST3 plug-in loaded"));
		m_infoLabel->clear();
		const QString error = m_instrument->loadError();
		if (!error.isEmpty())
		{
			m_errorLabel->setText(error);
			m_errorLabel->show();
		}
		else
		{
			m_errorLabel->hide();
		}
		const bool havePath = !m_instrument->pluginFile().isEmpty();
		m_fileLabel->setText(havePath
				? m_instrument->absolutePluginFile()
				: tr("Pick a VST3 instrument from the Plugin Browser, or load a .vst3 file/bundle here."));
		m_fileLabel->setToolTip(QString());
		m_guiButton->setEnabled(false);
		m_guiButton->setChecked(false);
		m_paramsButton->setEnabled(false);
		m_reloadButton->setEnabled(havePath);
		m_notesOffButton->setEnabled(false);
		m_regionButton->setEnabled(false);
		m_regionButton->setChecked(false);
		m_previewButton->setEnabled(false);
	}
}


void Vst3InstrumentView::loadPath(const QString& path)
{
	if (!m_instrument || path.isEmpty())
	{
		return;
	}
	Engine::audioEngine()->requestChangeInModel();
	m_instrument->loadFile(path);
	Engine::audioEngine()->doneChangeInModel();
	refresh();
}


void Vst3InstrumentView::openPluginFile()
{
	if (!m_instrument)
	{
		return;
	}
	QString startDir;
	if (!m_instrument->pluginFile().isEmpty())
	{
		startDir = QFileInfo(m_instrument->absolutePluginFile()).absolutePath();
	}
	if (startDir.isEmpty() || !QDir(startDir).exists())
	{
		const QStringList dirs = Vst3Plugin::defaultSearchDirectories();
		for (const QString& d : dirs)
		{
			if (QDir(d).exists()) { startDir = d; break; }
		}
	}
	if (startDir.isEmpty())
	{
		startDir = ConfigManager::inst()->vstDir();
	}
	const QString file = FileDialog::getOpenFileName(this, tr("Open VST3 plug-in"), startDir,
			tr("VST3 plug-ins (*.vst3);;All files (*)"));
	if (!file.isEmpty())
	{
		loadPath(file);
	}
}


void Vst3InstrumentView::openPluginFolder()
{
	if (!m_instrument)
	{
		return;
	}
	QString startDir;
	if (!m_instrument->pluginFile().isEmpty())
	{
		const QFileInfo info(m_instrument->absolutePluginFile());
		startDir = info.isDir() ? info.absoluteFilePath() : info.absolutePath();
	}
	if (startDir.isEmpty() || !QDir(startDir).exists())
	{
		const QStringList dirs = Vst3Plugin::defaultSearchDirectories();
		for (const QString& d : dirs)
		{
			if (QDir(d).exists()) { startDir = d; break; }
		}
	}
	if (startDir.isEmpty())
	{
		startDir = ConfigManager::inst()->vstDir();
	}
	const QString dir = FileDialog::getExistingDirectory(this, tr("Open VST3 bundle"), startDir);
	if (!dir.isEmpty())
	{
		loadPath(dir);
	}
}


void Vst3InstrumentView::reloadPlugin()
{
	if (!m_instrument)
	{
		return;
	}
	Engine::audioEngine()->requestChangeInModel();
	m_instrument->reloadPlugin();
	Engine::audioEngine()->doneChangeInModel();
	refresh();
}


void Vst3InstrumentView::toggleGui()
{
	if (m_instrument && m_instrument->plugin())
	{
		m_instrument->plugin()->toggleEditor();
		m_guiButton->setChecked(m_instrument->plugin()->editorVisible());
	}
}


void Vst3InstrumentView::toggleRegion()
{
	if (!m_instrument)
	{
		return;
	}
	Engine::audioEngine()->requestChangeInModel();
	m_instrument->setRegionMode(m_regionButton->isChecked());
	Engine::audioEngine()->doneChangeInModel();
	refresh();
}


void Vst3InstrumentView::refreshPreview()
{
	if (!m_instrument)
	{
		return;
	}
	m_instrument->refreshRegionPreview();
	refresh();
}


void Vst3InstrumentView::manageParameters()
{
	if (!m_instrument || !m_instrument->plugin())
	{
		return;
	}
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
	if (m_instrument)
	{
		m_instrument->noteOffAll();
	}
}


void Vst3InstrumentView::dragEnterEvent(QDragEnterEvent* event)
{
	if (event->mimeData()->hasUrls())
	{
		for (const auto& url : event->mimeData()->urls())
		{
			if (!url.isLocalFile())
			{
				continue;
			}
			QString error;
			if (!Vst3Plugin::resolvePluginPath(url.toLocalFile(), &error).isEmpty())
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
		if (!url.isLocalFile())
		{
			continue;
		}
		QString error;
		if (!Vst3Plugin::resolvePluginPath(url.toLocalFile(), &error).isEmpty())
		{
			loadPath(url.toLocalFile());
			event->acceptProposedAction();
			return;
		}
	}
	event->ignore();
}

} // namespace gui
} // namespace lmms

extern "C"
{

Q_DECL_EXPORT lmms::Plugin* lmms_plugin_main(lmms::Model* model, void* data)
{
	return new lmms::Vst3Instrument(static_cast<lmms::InstrumentTrack*>(model),
			static_cast<const lmms::Plugin::Descriptor::SubPluginFeatures::Key*>(data));
}

} // extern "C"
