/*
 * Vst3Plugin.cpp - in-process VST3 hosting core for LMMS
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

// VST3 hosting adapted from Steinberg's VST 3.8 SDK hosting examples
// (public.sdk/samples/vst-hosting/audiohost + editorhost; the SDK is
// MIT-licensed since 3.8):
//  * VST3::Hosting::Module loads the bundle and its factory
//  * Steinberg::Vst::PlugProvider creates/initializes component+controller
//  * bus arrangements are negotiated before processing (prefer a stereo
//    main output, matching stereo input for effects)
//  * HostProcessData is used non-owning (prepare with 0 samples): owning
//    buffers are delete[]d by its destructor, so LMMS buffers must never
//    be handed to an owning HostProcessData
//  * the editor is a native Win32 child window (IPlugView attached to an
//    HWND) owned by a top-level Qt widget

#include "Vst3Plugin.h"

#include <QApplication>
#include <QDir>
#include <QDataStream>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QPair>
#include <QStandardPaths>
#include <QMutex>
#include <QMutexLocker>
#include <QWidget>
#include <QResizeEvent>
#include <QShowEvent>
#include <QCloseEvent>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/utility/memoryibstream.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/vstspeaker.h"

namespace lmms
{

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace
{
using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr int kMaxMidiChannels = 16;
constexpr int32_t kEventListSize = 4096;
constexpr int32_t kMaxFrameCount = 4096; // == LMMS MAXIMUM_BUFFER_SIZE

QString toQString(const std::string& s)
{
	return QString::fromUtf8(s.c_str());
}

std::string toStdString(const QString& s)
{
	return s.toUtf8().constData();
}

// Persistent VST3 class-scan cache: enumerating a bundle loads its
// module, and a few bundles take seconds of CPU in factory init.
// Scanning those at every startup (sequentially, on the GUI thread)
// pins a core for many seconds - so results are cached by bundle
// fingerprint (binary size+mtime) in memory and on disk, like every
// major DAW's plugin scan cache. Unchanged bundles never load.
struct Vst3ScanEntry
{
	qint64 size = -1;
	qint64 mtimeMs = -1;
	bool ok = false;
	QVector<Vst3Plugin::ClassInfo> classes;
};
QMutex s_vst3ScanMutex;
QMap<QString, Vst3ScanEntry> s_vst3ScanCache;
bool s_vst3ScanDiskLoaded = false;

QString vst3ScanCachePath()
{
	return QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
			+ QStringLiteral("/lmms/vst3classes.cache");
}

QPair<qint64, qint64> vst3BundleFingerprint(const QString& bundlePath)
{
	QString binary = bundlePath;
	if (QFileInfo(bundlePath).isDir())
	{
		QDirIterator it(bundlePath, {QStringLiteral("*.vst3")},
				QDir::Files, QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			binary = it.next();
			break;
		}
	}
	const QFileInfo info(binary);
	return {info.size(), info.lastModified().toMSecsSinceEpoch()};
}

void loadVst3ScanCacheLocked() // caller holds s_vst3ScanMutex
{
	if (s_vst3ScanDiskLoaded)
		return;
	s_vst3ScanDiskLoaded = true;
	QFile f(vst3ScanCachePath());
	if (!f.open(QIODevice::ReadOnly))
		return;
	QDataStream in(&f);
	quint32 magic = 0, version = 0, count = 0;
	in >> magic >> version >> count;
	if (magic != 0x56335343u || version != 1 || count > 100000)
		return;
	for (quint32 i = 0; i < count; ++i)
	{
		QString path;
		Vst3ScanEntry e;
		quint32 classCount = 0;
		in >> path >> e.size >> e.mtimeMs >> e.ok >> classCount;
		if (in.status() != QDataStream::Ok || classCount > 1000)
			return;
		for (quint32 c = 0; c < classCount; ++c)
		{
			Vst3Plugin::ClassInfo ci;
			in >> ci.uid >> ci.name >> ci.vendor >> ci.version >> ci.category >> ci.subCategories;
			if (in.status() != QDataStream::Ok)
				return;
			e.classes.push_back(ci);
		}
		s_vst3ScanCache[path] = e;
	}
}

void saveVst3ScanCacheLocked() // caller holds s_vst3ScanMutex
{
	const QString path = vst3ScanCachePath();
	QDir().mkpath(QFileInfo(path).absolutePath());
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
		return;
	QDataStream out(&f);
	out << (quint32)0x56335343u << (quint32)1 << (quint32)s_vst3ScanCache.size();
	for (auto it = s_vst3ScanCache.constBegin(); it != s_vst3ScanCache.constEnd(); ++it)
	{
		out << it.key() << it.value().size << it.value().mtimeMs << it.value().ok
			<< (quint32)it.value().classes.size();
		for (const auto& ci : it.value().classes)
			out << ci.uid << ci.name << ci.vendor << ci.version << ci.category << ci.subCategories;
	}
}

bool iidEqual(const TUID a, const TUID b)
{
	return std::memcmp(a, b, sizeof(TUID)) == 0;
}

int channelCountOf(SpeakerArrangement arr)
{
	int count = 0;
	uint64_t v = arr;
	while (v)
	{
		count += static_cast<int>(v & 1ULL);
		v >>= 1;
	}
	return count;
}

// One shared host-application object per plug-in DLL. PlugProvider reads
// it through PluginContextFactory (Steinberg's hosting examples do the
// same with gStandardPluginContext).
HostApplication& hostApplication()
{
	static HostApplication app;
	return app;
}

} // namespace

struct Vst3Plugin::Impl
{
	// ----- frame handlers -------------------------------------------------
	struct EditorFrame final : public IPlugFrame
	{
		Impl* impl = nullptr;
		tresult PLUGIN_API resizeView(IPlugView*, ViewRect* newSize) override
		{
			return impl ? impl->resizeEditorView(newSize) : kInvalidArgument;
		}
		tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
		{
			if (iidEqual(iid, IPlugFrame::iid) || iidEqual(iid, FUnknown::iid))
			{
				*obj = static_cast<IPlugFrame*>(this);
				return kResultTrue;
			}
			*obj = nullptr;
			return kNoInterface;
		}
		uint32 PLUGIN_API addRef() override { return 1000; }
		uint32 PLUGIN_API release() override { return 1000; }
	};

	struct ComponentHandler final : public IComponentHandler
	{
		Impl* impl = nullptr;
		tresult PLUGIN_API beginEdit(ParamID) override { return kResultTrue; }
		tresult PLUGIN_API performEdit(ParamID id, ParamValue value) override
		{
			if (impl)
				impl->onPerformEdit(id, value);
			return kResultTrue;
		}
		tresult PLUGIN_API endEdit(ParamID) override { return kResultTrue; }
		tresult PLUGIN_API restartComponent(int32 flags) override
		{
			if (impl)
				impl->onRestartComponent(flags);
			return kResultTrue;
		}
		tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
		{
			if (iidEqual(iid, IComponentHandler::iid) || iidEqual(iid, FUnknown::iid))
			{
				*obj = static_cast<IComponentHandler*>(this);
				return kResultTrue;
			}
			*obj = nullptr;
			return kNoInterface;
		}
		uint32 PLUGIN_API addRef() override { return 1000; }
		uint32 PLUGIN_API release() override { return 1000; }
	};

	// ----- members ---------------------------------------------------------
	VST3::Hosting::Module::Ptr module;
	IPtr<PlugProvider> provider;
	IComponent* component = nullptr;
	IEditController* controller = nullptr;

	HostProcessData processData;
	ProcessContext processContext {};
	EventList eventList {kEventListSize};
	ParameterChanges parameterChanges;
	ParameterChangeTransfer parameterTransferrer;

	EditorFrame frame;
	ComponentHandler componentHandler;
	IPtr<IPlugView> plugView;
	QWidget* editorWidget = nullptr;
	bool editorAttached = false;
	bool editorInternalResize = false;

	bool processing = false;
	double sampleRate = 0.0;
	int32_t blockSize = 0;
	int64_t transportSamples = 0;

	// MIDI CC -> parameter mapping for event bus 0 (IMidiMapping)
	std::array<std::array<ParamID, kCountCtrlNumber>, kMaxMidiChannels> midiMapping {};

	QMutex queueMutex; // guards pendingEvents/pendingParameters
	QMutex setupMutex; // serializes process() against re-setup/restart
	struct PendingEvent { Event event; };
	std::vector<PendingEvent> pendingEvents;
	struct PendingParameter { ParamID id; ParamValue value; int32_t offset; };
	std::vector<PendingParameter> pendingParameters;

	std::function<void(uint32_t, float)> externalParameterCallback;

	// Planar scratch buffers (LMMS is stereo; extra channels get silence)
	std::array<std::array<float, kMaxFrameCount>, 2> inScratch {};
	std::array<std::array<float, kMaxFrameCount>, 2> outScratch {};
	std::array<float, kMaxFrameCount> silenceScratch {};

	Impl()
	{
		frame.impl = this;
		componentHandler.impl = this;
		parameterTransferrer.setMaxParameters(8192);
		processData.inputEvents = &eventList;
		processData.inputParameterChanges = &parameterChanges;
		processData.processContext = &processContext;
		for (auto& ch : midiMapping)
			ch.fill(kNoParamId);
		silenceScratch.fill(0.f);
	}

	// ----- setup -----------------------------------------------------------
	bool negotiateBuses()
	{
		FUnknownPtr<IAudioProcessor> processor(component);
		if (!processor)
			return false;

		auto arrangementsOf = [&processor](BusDirection dir) {
			std::vector<SpeakerArrangement> result;
			for (int32_t i = 0; i < 64; ++i)
			{
				SpeakerArrangement arr = 0;
				if (processor->getBusArrangement(dir, i, arr) != kResultTrue)
					break;
				result.push_back(arr);
			}
			return result;
		};

		const auto outputs = arrangementsOf(kOutput);
		auto inputs = arrangementsOf(kInput);

		// Prefer a stereo main output, else any 2-channel, else mono.
		SpeakerArrangement chosenOut = 0;
		int bestOutScore = -1;
		for (auto arr : outputs)
		{
			const int ch = channelCountOf(arr);
			int score = -1;
			if (arr == SpeakerArr::kStereo)
				score = 100;
			else if (ch == 2)
				score = 50;
			else if (ch == 1)
				score = 10;
			else if (ch > 2)
				score = 20 - ch;
			if (score > bestOutScore)
			{
				bestOutScore = score;
				chosenOut = arr;
			}
		}
		if (bestOutScore < 0)
			return true; // no arrangements reported: keep defaults

		const int outChannels = channelCountOf(chosenOut);

		// Prefer an input arrangement matching the chosen output width.
		SpeakerArrangement chosenIn = inputs.empty() ? 0 : inputs[0];
		int bestInScore = -1;
		for (auto arr : inputs)
		{
			const int ch = channelCountOf(arr);
			int score = -1;
			if (ch == outChannels)
				score = 100;
			else if (arr == SpeakerArr::kStereo)
				score = 50;
			else if (ch == 1)
				score = 10;
			else if (ch == 0)
				score = 5;
			else if (ch > 0)
				score = 20 - ch;
			if (score > bestInScore)
			{
				bestInScore = score;
				chosenIn = arr;
			}
		}

		SpeakerArrangement inArr = inputs.empty() ? 0 : chosenIn;
		SpeakerArrangement outArr = chosenOut;
		processor->setBusArrangements(inputs.empty() ? nullptr : &inArr,
				inputs.empty() ? 0 : 1, &outArr, 1);
		return true;
	}

	void prepareProcessData()
	{
		processData.prepare(*component, 0, kSample32); // non-owning (see header note)
	}

	bool activate(double rate, int32_t block)
	{
		FUnknownPtr<IAudioProcessor> processor(component);
		if (!processor)
			return false;
		if (processing)
		{
			processor->setProcessing(false);
			component->setActive(false);
			processing = false;
		}
		ProcessSetup setup {kRealtime, kSample32, block, rate};
		if (processor->setupProcessing(setup) != kResultOk)
			return false;
		if (component->setActive(true) != kResultOk)
			return false;
		if (processor->setProcessing(true) != kResultOk)
			return false;
		processing = true;
		sampleRate = rate;
		blockSize = block;
		return true;
	}

	void deactivate()
	{
		FUnknownPtr<IAudioProcessor> processor(component);
		if (processor && processing)
		{
			processor->setProcessing(false);
			component->setActive(false);
		}
		processing = false;
	}

	void buildMidiMapping()
	{
		for (auto& ch : midiMapping)
			ch.fill(kNoParamId);
		if (!controller)
			return;
		auto mapping = U::cast<IMidiMapping>(controller);
		if (!mapping)
			return;
		if (component->getBusCount(kEvent, kInput) < 1)
			return;
		for (int16_t ch = 0; ch < kMaxMidiChannels; ++ch)
			for (int32_t ctrl = 0; ctrl < kCountCtrlNumber; ++ctrl)
			{
				ParamID pid = kNoParamId;
				if (mapping->getMidiControllerAssignment(0, ch, static_cast<CtrlNumber>(ctrl), pid) == kResultTrue)
					midiMapping[ch][ctrl] = pid;
			}
	}

	void onPerformEdit(ParamID id, ParamValue value)
	{
		queueParameter(id, static_cast<float>(value));
		if (externalParameterCallback)
			externalParameterCallback(static_cast<uint32_t>(id), static_cast<float>(value));
	}

	void onRestartComponent(int32 flags)
	{
		QMutexLocker locker(&setupMutex);
		if (flags & kIoChanged)
		{
			const bool wasProcessing = processing;
			deactivate();
			negotiateBuses();
			prepareProcessData();
			if (wasProcessing && sampleRate > 0 && blockSize > 0)
				activate(sampleRate, blockSize);
		}
		else if (flags & kParamValuesChanged)
		{
			// Parameter values changed inside the plug-in (e.g. preset
			// change from its editor). Refresh models via callback with
			// current controller values for all known parameters.
			if (controller && externalParameterCallback)
			{
				const int32_t count = controller->getParameterCount();
				for (int32_t i = 0; i < count; ++i)
				{
					ParameterInfo info {};
					if (controller->getParameterInfo(i, info) == kResultOk)
						externalParameterCallback(static_cast<uint32_t>(info.id),
								static_cast<float>(controller->getParamNormalized(info.id)));
				}
			}
		}
	}

	// ----- editor ------------------------------------------------------------
	class EditorWidget final : public QWidget
	{
	public:
		explicit EditorWidget(Impl* impl) : m_impl(impl)
		{
			setAttribute(Qt::WA_NativeWindow);
			setAttribute(Qt::WA_DeleteOnClose, false);
		}
	protected:
		void showEvent(QShowEvent* event) override
		{
			QWidget::showEvent(event);
			m_impl->attachEditor();
		}
		void resizeEvent(QResizeEvent* event) override
		{
			QWidget::resizeEvent(event);
			m_impl->onEditorWidgetResize(width(), height());
		}
		void closeEvent(QCloseEvent* event) override
		{
			hide();
			event->ignore();
		}
	private:
		Impl* m_impl;
	};

	void attachEditor()
	{
		if (!plugView || editorAttached || !editorWidget)
			return;
#if defined(Q_OS_WIN)
		if (plugView->isPlatformTypeSupported(kPlatformTypeHWND) != kResultTrue)
			return;
		plugView->setFrame(&frame);
		editorAttached =
			plugView->attached(reinterpret_cast<void*>(editorWidget->winId()), kPlatformTypeHWND) == kResultTrue;
#endif
	}

	void detachEditor()
	{
		if (!plugView || !editorAttached)
			return;
		plugView->setFrame(nullptr);
		plugView->removed();
		editorAttached = false;
	}

	tresult resizeEditorView(ViewRect* newSize)
	{
		if (!newSize || !editorWidget || editorInternalResize)
			return kInvalidArgument;
		const int w = newSize->right - newSize->left;
		const int h = newSize->bottom - newSize->top;
		if (w <= 0 || h <= 0)
			return kInvalidArgument;
		editorInternalResize = true;
		editorWidget->resize(w, h);
		editorInternalResize = false;
		return kResultTrue;
	}

	void onEditorWidgetResize(int w, int h)
	{
		if (!plugView || !editorAttached || editorInternalResize || w <= 0 || h <= 0)
			return;
		ViewRect rect {0, 0, w, h};
		ViewRect constrained = rect;
		if (plugView->checkSizeConstraint(&constrained) == kResultTrue)
		{
			const int cw = constrained.right - constrained.left;
			const int ch = constrained.bottom - constrained.top;
			if (cw != w || ch != h)
			{
				editorInternalResize = true;
				editorWidget->resize(cw, ch);
				editorInternalResize = false;
				return;
			}
		}
		plugView->onSize(&rect);
	}

	void createEditor(const QString& title)
	{
		if (plugView || !controller)
			return;
		IPtr<IPlugView> view = owned(controller->createView(ViewType::kEditor));
		if (!view)
			return;
		plugView = view;
		ViewRect rect {};
		int w = 320, h = 180;
		if (view->getSize(&rect) == kResultTrue)
		{
			w = rect.right - rect.left;
			h = rect.bottom - rect.top;
		}
		auto* widget = new EditorWidget(this);
		widget->setWindowTitle(title);
		widget->resize(w > 0 ? w : 320, h > 0 ? h : 180);
		editorWidget = widget;
	}

	void destroyEditor()
	{
		detachEditor();
		plugView = nullptr;
		delete editorWidget;
		editorWidget = nullptr;
	}

	// ----- queues ------------------------------------------------------------
	void queueParameter(ParamID id, float value, int32_t offset = 0)
	{
		QMutexLocker locker(&queueMutex);
		pendingParameters.push_back({id, static_cast<ParamValue>(value), offset});
	}

	void drainQueues()
	{
		QMutexLocker locker(&queueMutex);
		for (const auto& p : pendingParameters)
			parameterTransferrer.addChange(p.id, p.value, p.offset);
		pendingParameters.clear();
		parameterTransferrer.transferChangesTo(parameterChanges);
		for (const auto& pe : pendingEvents)
		{
			Event e = pe.event;
			eventList.addEvent(e);
		}
		pendingEvents.clear();
	}
};

// ---------------------------------------------------------------------------
Vst3Plugin::Vst3Plugin() : m_impl(std::make_unique<Impl>()) {}
Vst3Plugin::~Vst3Plugin()
{
	// Tear the editor view down while the plug-in is still attached to
	// its component (destroyEditor calls removed() first).
	unload();
}

bool Vst3Plugin::isLoaded() const { return m_loaded; }

bool Vst3Plugin::isInstrumentClass(const ClassInfo& info)
{
	if (info.category != QStringLiteral("Audio Module Class"))
		return false;
	bool instrument = false;
	for (const auto& sub : info.subCategories)
	{
		if (sub == QStringLiteral("ARA"))
			return false; // ARA wrappers need a mediated host; prefer plain instruments
		if (sub == QStringLiteral("Instrument"))
			instrument = true;
	}
	return instrument;
}

bool Vst3Plugin::isEffectClass(const ClassInfo& info)
{
	if (info.category != QStringLiteral("Audio Module Class"))
		return false;
	for (const auto& sub : info.subCategories)
		if (sub == QStringLiteral("Fx"))
			return true;
	return false;
}

bool Vst3Plugin::enumerateClasses(const QString& path, QVector<ClassInfo>& out, QString& error)
{
	out.clear();
	const auto fp = vst3BundleFingerprint(path);
	{
		QMutexLocker lock(&s_vst3ScanMutex);
		loadVst3ScanCacheLocked();
		const auto it = s_vst3ScanCache.constFind(path);
		if (it != s_vst3ScanCache.constEnd() && it.value().size == fp.first &&
				it.value().mtimeMs == fp.second)
		{
			out = it.value().classes;
			if (!it.value().ok)
				error = QStringLiteral("Could not load VST3 module (cached)");
			return it.value().ok;
		}
	}
	std::string err;
	auto module = VST3::Hosting::Module::create(toStdString(path), err);
	Vst3ScanEntry entry;
	entry.size = fp.first;
	entry.mtimeMs = fp.second;
	if (!module)
	{
		error = toQString(err);
		if (error.isEmpty())
			error = QStringLiteral("Could not load VST3 module");
		entry.ok = false;
	}
	else
	{
		for (const auto& ci : module->getFactory().classInfos())
		{
			ClassInfo info;
			info.uid = toQString(ci.ID().toString());
			info.name = toQString(ci.name());
			info.vendor = toQString(ci.vendor());
			info.version = toQString(ci.version());
			info.category = toQString(ci.category());
			for (const auto& sub : ci.subCategories())
				info.subCategories.append(toQString(sub));
			entry.classes.push_back(info);
		}
		entry.ok = true;
		out = entry.classes;
	}
	{
		QMutexLocker lock(&s_vst3ScanMutex);
		s_vst3ScanCache[path] = entry;
		saveVst3ScanCacheLocked();
	}
	return entry.ok;
}

QStringList Vst3Plugin::defaultSearchDirectories()
{
	QStringList dirs;
	auto add = [&dirs](const QString& dir) {
		if (!dir.isEmpty() && !dirs.contains(dir))
			dirs.append(dir);
	};
#if defined(Q_OS_WIN)
	add(qEnvironmentVariable("COMMONPROGRAMFILES") + QStringLiteral("/VST3"));
	add(qEnvironmentVariable("ProgramFiles") + QStringLiteral("/Common Files/VST3"));
	add(qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("/Programs/Common Files/VST3"));
	add(qEnvironmentVariable("APPDATA") + QStringLiteral("/Steinberg/VST3"));
	add(qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("/Steinberg/VST3"));
#elif defined(Q_OS_MACOS)
	add(QStringLiteral("/Library/Audio/Plug-Ins/VST3"));
	add(qEnvironmentVariable("HOME") + QStringLiteral("/Library/Audio/Plug-Ins/VST3"));
#else
	add(QStringLiteral("/usr/lib/vst3"));
	add(QStringLiteral("/usr/local/lib/vst3"));
	add(qEnvironmentVariable("HOME") + QStringLiteral("/.vst3"));
#endif
	return dirs;
}

QStringList Vst3Plugin::findBundlesIn(const QStringList& dirs)
{
	QStringList result;
	for (const auto& dir : dirs)
	{
		if (dir.isEmpty() || !QDir(dir).exists())
			continue;
		QDirIterator it(dir, {QStringLiteral("*.vst3")},
				QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
				QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			const QString path = it.next();
			if (!result.contains(path))
				result.append(path);
		}
	}
	result.sort(Qt::CaseInsensitive);
	return result;
}

bool Vst3Plugin::load(const QString& path, const QString& uid, bool wantInstrument,
		double sampleRate, int32_t blockSize, QString& error)
{
	unload();

	PluginContextFactory::instance().setPluginContext(&hostApplication());

	std::string err;
	m_impl->module = VST3::Hosting::Module::create(toStdString(path), err);
	if (!m_impl->module)
	{
		error = toQString(err);
		if (error.isEmpty())
			error = QStringLiteral("Could not load VST3 module at %1").arg(path);
		m_impl->module = nullptr;
		return false;
	}

	const auto factory = m_impl->module->getFactory();
	const VST3::Hosting::ClassInfo* chosen = nullptr;
	VST3::Hosting::ClassInfo storage;
	bool haveStorage = false;

	if (!uid.isEmpty())
	{
		for (const auto& ci : factory.classInfos())
		{
			if (toQString(ci.ID().toString()).compare(uid, Qt::CaseInsensitive) == 0 &&
					ci.category() == kVstAudioEffectClass)
			{
				storage = ci;
				haveStorage = true;
				break;
			}
		}
		if (!haveStorage)
		{
			error = QStringLiteral("VST3 class %1 not found in %2").arg(uid, path);
			m_impl->module = nullptr;
			return false;
		}
	}
	else
	{
		// First matching class; for instruments prefer a non-ARA class.
		ClassInfo firstAra;
		bool haveAra = false;
		for (const auto& ci : factory.classInfos())
		{
			if (ci.category() != kVstAudioEffectClass)
				continue;
			ClassInfo info;
			info.category = toQString(ci.category());
			for (const auto& sub : ci.subCategories())
				info.subCategories.append(toQString(sub));
			const bool matches = wantInstrument ? isInstrumentClass(info) : isEffectClass(info);
			if (!matches)
				continue;
			const bool isAra = info.subCategories.contains(QStringLiteral("ARA"));
			if (isAra && !haveAra)
			{
				firstAra = info;
				storage = ci;
				haveStorage = true;
				haveAra = true;
				continue;
			}
			if (!isAra)
			{
				storage = ci;
				haveStorage = true;
				break;
			}
		}
		if (!haveStorage)
		{
			error = QStringLiteral("No %1 class found in %2")
					.arg(wantInstrument ? QStringLiteral("instrument") : QStringLiteral("effect"), path);
			m_impl->module = nullptr;
			return false;
		}
		Q_UNUSED(firstAra)
	}
	chosen = &storage;

	m_impl->provider = owned(new PlugProvider(factory, *chosen, true));
	if (!m_impl->provider || !m_impl->provider->initialize())
	{
		error = QStringLiteral("Failed to initialize VST3 plug-in %1").arg(path);
		m_impl->provider = nullptr;
		m_impl->module = nullptr;
		return false;
	}

	m_impl->component = m_impl->provider->getComponentPtr();
	m_impl->controller = m_impl->provider->getControllerPtr();
	if (!m_impl->component)
	{
		error = QStringLiteral("VST3 plug-in %1 did not provide an audio component").arg(path);
		unload();
		return false;
	}
	if (m_impl->controller)
		m_impl->controller->setComponentHandler(&m_impl->componentHandler);

	m_filePath = path;
	m_classUID = toQString(chosen->ID().toString());
	m_name = toQString(chosen->name());
	m_vendor = toQString(chosen->vendor());
	m_version = toQString(chosen->version());

	m_impl->negotiateBuses();
	m_impl->prepareProcessData();
	m_impl->buildMidiMapping();

	// Parameters from the controller (automatable ones become LMMS models
	// in the wrapper; keep the full list here for completeness).
	m_parameters.clear();
	if (m_impl->controller)
	{
		const int32_t count = m_impl->controller->getParameterCount();
		for (int32_t i = 0; i < count; ++i)
		{
			ParameterInfo info {};
			if (m_impl->controller->getParameterInfo(i, info) != kResultOk)
				continue;
			Parameter p;
			p.id = static_cast<uint32_t>(info.id);
			p.title = toQString(StringConvert::convert(info.title, 128));
			p.units = toQString(StringConvert::convert(info.units, 128));
			p.defaultValue = static_cast<float>(info.defaultNormalizedValue);
			p.automatable = (info.flags & ParameterInfo::kCanAutomate) != 0;
			p.readOnly = (info.flags & ParameterInfo::kIsReadOnly) != 0;
			m_parameters.push_back(p);
		}
	}

	if (!m_impl->activate(sampleRate, blockSize))
	{
		error = QStringLiteral("Failed to activate VST3 plug-in %1").arg(path);
		unload();
		return false;
	}

	m_loaded = true;
	return true;
}

void Vst3Plugin::unload()
{
	if (m_impl)
	{
		m_impl->destroyEditor();
		m_impl->deactivate();
		{
			QMutexLocker locker(&m_impl->queueMutex);
			m_impl->pendingEvents.clear();
			m_impl->pendingParameters.clear();
		}
		m_impl->provider = nullptr;
		m_impl->component = nullptr;
		m_impl->controller = nullptr;
		m_impl->module = nullptr;
		m_impl->transportSamples = 0;
	}
	m_parameters.clear();
	m_filePath.clear();
	m_classUID.clear();
	m_name.clear();
	m_vendor.clear();
	m_version.clear();
	m_loaded = false;
}

bool Vst3Plugin::hasEditor() const
{
	return m_loaded && m_impl && m_impl->controller != nullptr;
}

void Vst3Plugin::showEditor()
{
	if (!hasEditor())
		return;
	// Headless rendering runs with a QCoreApplication: creating a QWidget
	// editor would abort. The plug-in still processes audio normally.
	if (auto* app = QCoreApplication::instance())
	{
		if (!qobject_cast<QApplication*>(app))
			return;
	}
	else
		return;
	if (!m_impl->editorWidget)
		m_impl->createEditor(m_name.isEmpty() ? QStringLiteral("VST3 plug-in") : m_name);
	if (m_impl->editorWidget)
	{
		m_impl->editorWidget->show();
		m_impl->editorWidget->raise();
	}
}

void Vst3Plugin::hideEditor()
{
	if (m_impl && m_impl->editorWidget)
		m_impl->editorWidget->hide();
}

void Vst3Plugin::toggleEditor()
{
	if (editorVisible())
		hideEditor();
	else
		showEditor();
}

bool Vst3Plugin::editorVisible() const
{
	return m_impl && m_impl->editorWidget && m_impl->editorWidget->isVisible();
}

void Vst3Plugin::destroyEditor()
{
	if (m_impl)
		m_impl->destroyEditor();
}

float Vst3Plugin::getParameterValue(uint32_t id) const
{
	if (!m_loaded || !m_impl || !m_impl->controller)
		return 0.f;
	return static_cast<float>(m_impl->controller->getParamNormalized(static_cast<ParamID>(id)));
}

void Vst3Plugin::queueParameter(uint32_t id, float value, int32_t sampleOffset)
{
	if (m_impl)
		m_impl->queueParameter(static_cast<ParamID>(id), value, sampleOffset);
}

void Vst3Plugin::setExternalParameterCallback(std::function<void(uint32_t, float)> callback)
{
	if (m_impl)
		m_impl->externalParameterCallback = std::move(callback);
}

void Vst3Plugin::queueMidiEvent(const MidiEvent& event, int32_t sampleOffset)
{
	if (!m_loaded || !m_impl || !m_impl->component)
		return;
	if (m_impl->component->getBusCount(kEvent, kInput) < 1)
		return;

	const int32_t offset = std::max<int32_t>(0, sampleOffset);
	const int16_t channel =
			static_cast<int16_t>(qBound(0, static_cast<int>(event.channel()), 15));

	auto queueParam = [this, channel, offset](int32_t ctrl, float value) {
		const ParamID pid = m_impl->midiMapping[channel][ctrl];
		if (pid != kNoParamId)
		{
			m_impl->queueParameter(pid, value, offset);
			return true;
		}
		return false;
	};

	auto queueLegacy = [this, channel, offset](uint8_t ctrl, uint8_t value, uint8_t value2) {
		Event e {};
		e.type = Event::kLegacyMIDICCOutEvent;
		e.busIndex = 0;
		e.sampleOffset = offset;
		e.midiCCOut.controlNumber = ctrl;
		e.midiCCOut.channel = static_cast<int8_t>(channel);
		e.midiCCOut.value = static_cast<int8_t>(value);
		e.midiCCOut.value2 = static_cast<int8_t>(value2);
		QMutexLocker locker(&m_impl->queueMutex);
		m_impl->pendingEvents.push_back({e});
	};

	auto queueEvent = [this, offset](const Event& eIn) {
		Event e = eIn;
		e.busIndex = 0;
		e.sampleOffset = offset;
		e.flags = 0;
		QMutexLocker locker(&m_impl->queueMutex);
		m_impl->pendingEvents.push_back({e});
	};

	switch (event.type())
	{
	case MidiNoteOn: {
		const uint8_t velocity = event.velocity();
		Event e {};
		e.flags = 0;
		if (velocity == 0)
		{
			e.type = Event::kNoteOffEvent;
			e.noteOff.channel = channel;
			e.noteOff.pitch = static_cast<int16_t>(event.key());
			e.noteOff.velocity = 0.f;
			e.noteOff.noteId = -1;
			e.noteOff.tuning = 0.f;
		}
		else
		{
			e.type = Event::kNoteOnEvent;
			e.noteOn.channel = channel;
			e.noteOn.pitch = static_cast<int16_t>(event.key());
			e.noteOn.tuning = 0.f;
			e.noteOn.velocity = velocity / 127.f;
			e.noteOn.length = 0;
			e.noteOn.noteId = -1;
		}
		queueEvent(e);
		break;
	}
	case MidiNoteOff: {
		Event e {};
		e.type = Event::kNoteOffEvent;
		e.noteOff.channel = channel;
		e.noteOff.pitch = static_cast<int16_t>(event.key());
		e.noteOff.velocity = event.velocity() / 127.f;
		e.noteOff.noteId = -1;
		e.noteOff.tuning = 0.f;
		queueEvent(e);
		break;
	}
	case MidiKeyPressure: {
		Event e {};
		e.type = Event::kPolyPressureEvent;
		e.polyPressure.channel = channel;
		e.polyPressure.pitch = static_cast<int16_t>(event.key());
		e.polyPressure.pressure = event.controllerValue() / 127.f;
		e.polyPressure.noteId = -1;
		queueEvent(e);
		break;
	}
	case MidiPitchBend: {
		const int value = qBound<int>(MidiMinPitchBend, event.pitchBend(), MidiMaxPitchBend);
		if (!queueParam(kPitchBend, value / 16383.f))
			queueLegacy(static_cast<uint8_t>(kPitchBend),
					static_cast<uint8_t>(value & 0x7F),
					static_cast<uint8_t>((value >> 7) & 0x7F));
		break;
	}
	case MidiChannelPressure: {
		const uint8_t value = event.channelPressure();
		if (!queueParam(kAfterTouch, value / 127.f))
			queueLegacy(static_cast<uint8_t>(kAfterTouch), value, 0);
		break;
	}
	case MidiControlChange: {
		const uint8_t cc = event.controllerNumber();
		const uint8_t value = event.controllerValue();
		if (!queueParam(cc, value / 127.f))
			queueLegacy(cc, value, 0);
		break;
	}
	case MidiProgramChange: {
		queueLegacy(static_cast<uint8_t>(kCtrlProgramChange),
				static_cast<uint8_t>(event.program()), 0);
		break;
	}
	default:
		break;
	}
}

void Vst3Plugin::queueAllNotesOff()
{
	for (int16_t ch = 0; ch < kMaxMidiChannels; ++ch)
	{
		MidiEvent off(MidiNoteOff, static_cast<int8_t>(ch), 0, 0);
		for (int16_t key = 0; key < 128; ++key)
		{
			off.setKey(key);
			queueMidiEvent(off, 0);
		}
	}
}

bool Vst3Plugin::process(const SampleFrame* inputs, SampleFrame* outputs, int frames,
		const Context& context)
{
	if (!m_loaded || !m_impl || !m_impl->component || !outputs || frames <= 0)
		return false;
	if (frames > kMaxFrameCount)
		frames = kMaxFrameCount;

	QMutexLocker setupLocker(&m_impl->setupMutex);

	FUnknownPtr<IAudioProcessor> processor(m_impl->component);
	if (!processor)
		return false;

	if (!m_impl->processing || m_impl->sampleRate != context.sampleRate ||
			m_impl->blockSize != frames)
	{
		if (!m_impl->activate(context.sampleRate, frames))
			return false;
	}

	// Transport context
	auto& ctx = m_impl->processContext;
	ctx = {};
	ctx.sampleRate = context.sampleRate;
	ctx.tempo = context.tempo;
	ctx.timeSigNumerator = context.timeSigNumerator;
	ctx.timeSigDenominator = context.timeSigDenominator;
	ctx.continousTimeSamples = m_impl->transportSamples;
	// Absolute project position in samples: derived from the musical
	// position so it jumps back on transport restart/loop like the
	// playhead does. (Feeding the monotonic counter here breaks hosts
	// that derive their timeline position from projectTimeSamples -
	// e.g. OpenUtau Bridge never sees an LMMS restart.)
	ctx.projectTimeSamples = context.tempo > 0.0
			? static_cast<TSamples>(std::llround(
					context.ppqPosition * 60.0 / context.tempo * context.sampleRate))
			: static_cast<TSamples>(context.ppqPosition);
	ctx.projectTimeMusic = context.ppqPosition;
	const double beatsPerBar =
		context.timeSigNumerator * (4.0 / std::max(1, context.timeSigDenominator));
	ctx.barPositionMusic = beatsPerBar > 0
			? std::floor(context.ppqPosition / beatsPerBar) * beatsPerBar
			: 0.0;
	ctx.state = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid |
			ProcessContext::kProjectTimeMusicValid | ProcessContext::kBarPositionValid |
			ProcessContext::kContTimeValid |
			(context.isPlaying ? ProcessContext::kPlaying : 0u);

	m_impl->drainQueues();

	auto& pd = m_impl->processData;
	pd.numSamples = frames;

	// Inputs -> planar scratch (silence when absent)
	for (int i = 0; i < 2; ++i)
		std::fill(m_impl->inScratch[i].begin(), m_impl->inScratch[i].begin() + frames, 0.f);
	if (inputs)
	{
		for (int f = 0; f < frames; ++f)
		{
			m_impl->inScratch[0][f] = inputs[f][0];
			m_impl->inScratch[1][f] = inputs[f][1];
		}
	}

	auto assignBuffers = [this, frames](BusDirection dir,
			std::array<std::array<float, kMaxFrameCount>, 2>* scratch, bool silent) {
		auto& data = m_impl->processData;
		const int32_t numBuses = dir == kInput ? data.numInputs : data.numOutputs;
		int flatChannel = 0;
		for (int32_t bus = 0; bus < numBuses; ++bus)
		{
			auto& busBuffers = dir == kInput ? data.inputs[bus] : data.outputs[bus];
			uint64 silence = 0;
			for (int32_t ch = 0; ch < busBuffers.numChannels; ++ch)
			{
				float* buffer = nullptr;
				if (flatChannel < 2)
					buffer = (*scratch)[flatChannel].data();
				else
					buffer = m_impl->silenceScratch.data();
				if (silent)
					silence |= (1ULL << ch);
				data.setChannelBuffer(dir, bus, ch, buffer);
				++flatChannel;
			}
			busBuffers.silenceFlags = silent ? silence : 0;
		}
	};

	assignBuffers(kInput, &m_impl->inScratch, inputs == nullptr);
	for (int i = 0; i < 2; ++i)
		std::fill(m_impl->outScratch[i].begin(), m_impl->outScratch[i].begin() + frames, 0.f);
	assignBuffers(kOutput, &m_impl->outScratch, false);

	const tresult result = processor->process(pd);
	m_impl->transportSamples += frames;

	if (result != kResultOk)
	{
		m_impl->eventList.clear();
		m_impl->parameterChanges.clearQueue();
		return false;
	}

	// Outputs: respect plug-in silence flags; mono outputs are duplicated.
	const bool hasOutput = pd.numOutputs > 0 && pd.outputs[0].numChannels > 0;
	const bool outSilent0 = hasOutput && (pd.outputs[0].silenceFlags & 1ULL);
	const bool outSilent1 = hasOutput && pd.outputs[0].numChannels > 1 &&
			(pd.outputs[0].silenceFlags & 2ULL);
	const bool mono = hasOutput && pd.outputs[0].numChannels == 1;
	for (int f = 0; f < frames; ++f)
	{
		float left = 0.f, right = 0.f;
		if (hasOutput && !outSilent0)
			left = m_impl->outScratch[0][f];
		if (mono)
			right = left;
		else if (hasOutput && !outSilent1 && pd.outputs[0].numChannels > 1)
			right = m_impl->outScratch[1][f];
		outputs[f][0] = left;
		outputs[f][1] = right;
	}

	m_impl->eventList.clear();
	m_impl->parameterChanges.clearQueue();
	return true;
}

QByteArray Vst3Plugin::saveState() const
{
	if (!m_loaded || !m_impl || !m_impl->component)
		return {};
	ResizableMemoryIBStream stream;
	if (m_impl->component->getState(&stream) != kResultOk)
		return {};
	auto data = stream.take();
	if (data.empty())
		return {};
	return QByteArray(reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()));
}

bool Vst3Plugin::loadState(const QByteArray& data)
{
	if (!m_loaded || !m_impl || !m_impl->component || data.isEmpty())
		return false;
	QMutexLocker setupLocker(&m_impl->setupMutex);
	ResizableMemoryIBStream stream;
	int32 written = 0;
	stream.write(const_cast<char*>(data.constData()), data.size(), &written);
	stream.rewind();

	FUnknownPtr<IAudioProcessor> processor(m_impl->component);
	const bool wasProcessing = m_impl->processing;
	if (wasProcessing && processor)
		processor->setProcessing(false);
	const tresult result = m_impl->component->setState(&stream);
	if (wasProcessing && processor)
		processor->setProcessing(true);
	return result == kResultOk;
}

} // namespace lmms
