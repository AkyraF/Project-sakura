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
// (public.sdk/samples/vst-hosting/editorhost + audiohost; SDK is MIT):
//  * VST3::Hosting::Module loads the bundle and its factory
//  * PlugProvider creates/initializes component+controller and connects them
//  * bus arrangements are negotiated with full bus arrays, then only the
//    main audio input/output buses are activated (LMMS is stereo)
//  * HostProcessData is used non-owning, with one distinct scratch buffer per
//    channel/bus so multi-output instruments never share buffers
//  * the editor is a native Win32 child window (IPlugView attached to an
//    HWND) owned by a top-level Qt widget

#include "Vst3Plugin.h"

#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDataStream>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QImage>
#include <QMap>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QPixmap>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QSet>
#include <QShowEvent>
#include <QStandardPaths>
#include <QStringList>
#include <QThread>
#include <QWidget>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <winreg.h>
#endif

#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/hosting/processdata.h"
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

constexpr int kMaxMidiChannels = 16;
constexpr int32_t kEventListSize = 8192;
constexpr int32_t kMaxQueuedEvents = 2048;
constexpr int32_t kTransferParameters = 8192;
constexpr int32_t kMaxFrameCount = 4096; // == LMMS MAXIMUM_BUFFER_SIZE
constexpr int kMaxScratchChannels = 256;

QString toQString(const std::string& s)
{
	return QString::fromUtf8(s.c_str());
}

std::string toStdString(const QString& s)
{
	return s.toUtf8().constData();
}

bool iidEqual(const TUID a, const TUID b)
{
	return std::memcmp(a, b, sizeof(TUID)) == 0;
}

bool isGuiThread()
{
	auto* app = QCoreApplication::instance();
	return app == nullptr || QThread::currentThread() == app->thread();
}

QString cleanPath(const QString& path)
{
	return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

bool looksLikeVst3(const QString& path)
{
	return path.endsWith(QStringLiteral(".vst3"), Qt::CaseInsensitive);
}

#if defined(Q_OS_WIN)
// ---------------------------------------------------------------------------
// Installed-program lookup. Single-file .vst3 loaders (e.g. synthv-flat.vst3)
// front a separately installed application; its uninstall registry entry
// provides the proper program name and icon for the plug-in's editor window.
// ---------------------------------------------------------------------------
struct InstalledProgram
{
	QString displayName;
	QString installDir;
	QString displayIcon;
};

QString registryValueString(HKEY key, const wchar_t* name)
{
	DWORD type = 0;
	DWORD bytes = 0;
	if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS ||
			bytes == 0 || (type != REG_SZ && type != REG_EXPAND_SZ))
	{
		return {};
	}
	std::wstring buffer(bytes / sizeof(wchar_t) + 1, L'\0');
	if (RegQueryValueExW(key, name, nullptr, &type,
				reinterpret_cast<LPBYTE>(buffer.data()), &bytes) != ERROR_SUCCESS)
	{
		return {};
	}
	return QString::fromWCharArray(buffer.c_str());
}

QString cleanRegistryPath(QString raw)
{
	raw = raw.trimmed();
	if (raw.isEmpty())
	{
		return {};
	}
	if (raw.startsWith(QLatin1Char('"')))
	{
		const int close = raw.indexOf(QLatin1Char('"'), 1);
		raw = close > 0 ? raw.mid(1, close - 1) : raw.mid(1);
	}
	else
	{
		// Strip a trailing ",<icon-index>" and anything after a file extension.
		static const QRegularExpression indexSuffix(QStringLiteral(",\\s*-?\\d+\\s*$"));
		raw.remove(indexSuffix);
		const QString lower = raw.toLower();
		for (const QString& ext : {QStringLiteral(".exe"), QStringLiteral(".dll"), QStringLiteral(".ico")})
		{
			const int pos = lower.indexOf(ext);
			if (pos >= 0)
			{
				raw = raw.left(pos + ext.size());
				break;
			}
		}
	}
	return QDir::cleanPath(QDir::fromNativeSeparators(raw));
}

const QVector<InstalledProgram>& installedPrograms()
{
	static const QVector<InstalledProgram> programs = []() {
		QVector<InstalledProgram> list;
		const HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
		const wchar_t* keys[] = {
			L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
			L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"
		};
		for (const HKEY root : roots)
		{
			for (const wchar_t* keyPath : keys)
			{
				HKEY uninstall = nullptr;
				if (RegOpenKeyExW(root, keyPath, 0, KEY_READ, &uninstall) != ERROR_SUCCESS)
				{
					continue;
				}
				for (DWORD index = 0;; ++index)
				{
					wchar_t name[512];
					DWORD nameLength = 512;
					if (RegEnumKeyExW(uninstall, index, name, &nameLength, nullptr, nullptr, nullptr,
								nullptr) == ERROR_NO_MORE_ITEMS)
					{
						break;
					}
					HKEY key = nullptr;
					if (RegOpenKeyExW(uninstall, name, 0, KEY_READ, &key) != ERROR_SUCCESS)
					{
						continue;
					}
					InstalledProgram program;
					program.displayName = registryValueString(key, L"DisplayName");
					program.installDir = registryValueString(key, L"InstallLocation");
					program.displayIcon = registryValueString(key, L"DisplayIcon");
					RegCloseKey(key);
					if (!program.displayName.isEmpty() &&
							(!program.installDir.isEmpty() || !program.displayIcon.isEmpty()))
					{
						list.push_back(program);
					}
				}
				RegCloseKey(uninstall);
			}
		}
		return list;
	}();
	return programs;
}

QString programLabel(const InstalledProgram& program)
{
	QString name = program.displayName.simplified();
	static const QRegularExpression versionSuffix(
			QStringLiteral("\\s+version\\s+v?\\d[\\w.\\-]*\\s*$"), QRegularExpression::CaseInsensitiveOption);
	name = name.remove(versionSuffix).simplified();
	return name;
}

bool hasIconResource(const QString& file)
{
	if (file.isEmpty() || !QFileInfo::exists(file))
	{
		return false;
	}
	const std::wstring path = file.toStdWString();
	return ExtractIconExW(path.c_str(), -1, nullptr, nullptr, 0) > 0;
}

QString findFileInTree(const QString& dirPath, const QString& nameFilter, int maxDepth)
{
	const QDir dir(dirPath);
	const QFileInfoList entries = dir.entryInfoList({nameFilter}, QDir::Files | QDir::NoDotAndDotDot,
			QDir::Name);
	if (!entries.isEmpty())
	{
		return QDir::cleanPath(entries.first().absoluteFilePath());
	}
	if (maxDepth <= 0)
	{
		return {};
	}
	const QFileInfoList subdirs = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
	for (const QFileInfo& subdir : subdirs)
	{
		if (subdir.isSymLink())
		{
			continue;
		}
		const QString found = findFileInTree(subdir.absoluteFilePath(), nameFilter, maxDepth - 1);
		if (!found.isEmpty())
		{
			return found;
		}
	}
	return {};
}

bool isPathInside(const QString& path, const QString& dir)
{
	const QString child = QDir::cleanPath(QDir(path).canonicalPath());
	const QString parent = QDir::cleanPath(QDir(dir).canonicalPath());
	if (child.isEmpty() || parent.isEmpty())
	{
		return false;
	}
	return child.compare(parent, Qt::CaseInsensitive) != 0 &&
			child.startsWith(parent + QLatin1Char('/'), Qt::CaseInsensitive);
}

QIcon iconFromProgramFile(const QString& file)
{
	QIcon icon;
	if (file.isEmpty())
	{
		return icon;
	}
	const std::wstring path = file.toStdWString();
	HICON large = nullptr;
	HICON small = nullptr;
	if (ExtractIconExW(path.c_str(), 0, &large, &small, 1) == 0)
	{
		return icon;
	}
	auto append = [&icon](HICON handle) {
		if (handle == nullptr)
		{
			return;
		}
		ICONINFO info {};
		if (GetIconInfo(handle, &info))
		{
			BITMAP color {};
			if (info.hbmColor != nullptr &&
					GetObjectW(info.hbmColor, sizeof(color), &color) == static_cast<int>(sizeof(color)) &&
					color.bmWidth > 0 && color.bmHeight > 0)
			{
				const int w = color.bmWidth;
				const int h = color.bmHeight;
				BITMAPINFO header {};
				header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
				header.bmiHeader.biWidth = w;
				header.bmiHeader.biHeight = -h;
				header.bmiHeader.biPlanes = 1;
				header.bmiHeader.biBitCount = 32;
				header.bmiHeader.biCompression = BI_RGB;
				void* bits = nullptr;
				HDC dc = CreateCompatibleDC(nullptr);
				HBITMAP dib = dc != nullptr
						? CreateDIBSection(dc, &header, DIB_RGB_COLORS, &bits, nullptr, 0)
						: nullptr;
				if (dib != nullptr && bits != nullptr)
				{
					const HGDIOBJ old = SelectObject(dc, dib);
					std::memset(bits, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
					DrawIconEx(dc, 0, 0, handle, w, h, 0, nullptr, DI_NORMAL);
					GdiFlush();
					const QImage image(static_cast<const uchar*>(bits), w, h, w * 4, QImage::Format_ARGB32);
					const QPixmap pixmap = QPixmap::fromImage(image.copy());
					if (!pixmap.isNull())
					{
						icon.addPixmap(pixmap);
					}
					SelectObject(dc, old);
				}
				if (dib != nullptr)
				{
					DeleteObject(dib);
				}
				if (dc != nullptr)
				{
					DeleteDC(dc);
				}
			}
			if (info.hbmColor != nullptr)
			{
				DeleteObject(info.hbmColor);
			}
			if (info.hbmMask != nullptr)
			{
				DeleteObject(info.hbmMask);
			}
		}
		DestroyIcon(handle);
	};
	append(large);
	append(small);
	return icon;
}
#endif

// ---------------------------------------------------------------------------
// Persistent class-scan cache. Enumerating a bundle loads its module (some
// factories take seconds to initialize), so unchanged bundles are cached by
// binary size+mtime both in memory and on disk.
// ---------------------------------------------------------------------------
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
constexpr quint32 kScanCacheMagic = 0x56335343u; // "V3SC"
constexpr quint32 kScanCacheVersion = 2;

QString vst3ScanCachePath()
{
	return QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
			+ QStringLiteral("/lmms/vst3classes.cache");
}

QPair<qint64, qint64> vst3BundleFingerprint(const QString& bundlePath)
{
	QString binary = bundlePath;
	const QFileInfo bundleInfo(bundlePath);
	if (bundleInfo.isDir())
	{
		// Find the actual module binary inside the bundle.
		QDirIterator it(bundlePath, {QStringLiteral("*.vst3")},
				QDir::Files, QDirIterator::Subdirectories);
		if (it.hasNext())
		{
			binary = it.next();
		}
	}
	const QFileInfo info(binary);
	return {info.size(), info.lastModified().toMSecsSinceEpoch()};
}

void loadVst3ScanCacheLocked()
{
	if (s_vst3ScanDiskLoaded)
	{
		return;
	}
	s_vst3ScanDiskLoaded = true;
	QFile f(vst3ScanCachePath());
	if (!f.open(QIODevice::ReadOnly))
	{
		return;
	}
	QDataStream in(&f);
	in.setVersion(QDataStream::Qt_6_0);
	quint32 magic = 0, version = 0, count = 0;
	in >> magic >> version >> count;
	if (magic != kScanCacheMagic || version != kScanCacheVersion || count > 100000)
	{
		return;
	}
	QMap<QString, Vst3ScanEntry> loaded;
	for (quint32 i = 0; i < count; ++i)
	{
		QString path;
		Vst3ScanEntry e;
		quint32 classCount = 0;
		in >> path >> e.size >> e.mtimeMs >> e.ok >> classCount;
		if (in.status() != QDataStream::Ok || classCount > 4096)
		{
			return;
		}
		for (quint32 c = 0; c < classCount; ++c)
		{
			Vst3Plugin::ClassInfo ci;
			in >> ci.uid >> ci.name >> ci.vendor >> ci.version >> ci.category >> ci.subCategories;
			if (in.status() != QDataStream::Ok)
			{
				return;
			}
			e.classes.push_back(ci);
		}
		loaded.insert(path, e);
	}
	s_vst3ScanCache = std::move(loaded);
}

void saveVst3ScanCacheLocked()
{
	const QString path = vst3ScanCachePath();
	QDir().mkpath(QFileInfo(path).absolutePath());
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		return;
	}
	QDataStream out(&f);
	out.setVersion(QDataStream::Qt_6_0);
	out << kScanCacheMagic << kScanCacheVersion << static_cast<quint32>(s_vst3ScanCache.size());
	for (auto it = s_vst3ScanCache.constBegin(); it != s_vst3ScanCache.constEnd(); ++it)
	{
		out << it.key() << it.value().size << it.value().mtimeMs << it.value().ok
			<< static_cast<quint32>(it.value().classes.size());
		for (const auto& ci : it.value().classes)
		{
			out << ci.uid << ci.name << ci.vendor << ci.version << ci.category << ci.subCategories;
		}
	}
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

HostApplication& hostApplication()
{
	static HostApplication app;
	return app;
}

} // namespace


// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------
struct Vst3Plugin::Impl
{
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
				addRef();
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
			{
				impl->onPerformEdit(id, value);
			}
			return kResultTrue;
		}
		tresult PLUGIN_API endEdit(ParamID) override { return kResultTrue; }
		tresult PLUGIN_API restartComponent(int32 flags) override
		{
			if (impl)
			{
				impl->onRestartComponent(flags);
			}
			return kResultTrue;
		}
		tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override
		{
			if (iidEqual(iid, IComponentHandler::iid) || iidEqual(iid, FUnknown::iid))
			{
				addRef();
				*obj = static_cast<IComponentHandler*>(this);
				return kResultTrue;
			}
			*obj = nullptr;
			return kNoInterface;
		}
		uint32 PLUGIN_API addRef() override { return 1000; }
		uint32 PLUGIN_API release() override { return 1000; }
	};

	// ----- host objects ----------------------------------------------------
	VST3::Hosting::Module::Ptr module;
	IPtr<PlugProvider> provider;
	IPtr<IComponent> component;
	IPtr<IEditController> controller;
	bool wantInstrument = false;

	HostProcessData processData;
	ProcessContext processContext {};
	EventList eventList {kEventListSize};
	ParameterChanges parameterChanges {32};
	ParameterChangeTransfer parameterTransfer {kTransferParameters};

	EditorFrame frame;
	ComponentHandler componentHandler;
	IPtr<IPlugView> plugView;
	QWidget* editorWidget = nullptr;
	QString programIconFile;
	bool editorAttached = false;
	bool editorInternalResize = false;

	// ----- audio setup -----------------------------------------------------
	bool processing = false;
	double sampleRate = 0.0;
	int32_t blockSize = 0;
	int64_t transportSamples = 0;
	int mainInputChannels = 0;
	int mainOutputChannels = 0;
	int mainInputChannelOffset = 0;
	int mainOutputChannelOffset = 0;

	// One distinct scratch buffer per channel of every bus (planar).
	std::vector<std::vector<float>> inputScratch;
	std::vector<std::vector<float>> outputScratch;

	// MIDI CC -> parameter mapping for event bus 0 (IMidiMapping).
	std::array<std::array<ParamID, kCountCtrlNumber>, kMaxMidiChannels> midiMapping {};

	// ----- queues ----------------------------------------------------------
	QMutex queueMutex; // guards pendingEvents/pendingParameters
	struct PendingEvent
	{
		Event event;
	};
	std::vector<PendingEvent> pendingEvents;
	struct PendingParameter
	{
		ParamID id;
		ParamValue value;
		int32_t offset;
	};
	std::vector<PendingParameter> pendingParameters;

	// Serializes process() against setup/restart/state changes.
	QMutex setupMutex;
	std::atomic<bool> pendingIoRestart {false};
	std::atomic<bool> pendingParamSync {false};

	QPointer<QObject> callbackContext;
	std::function<void(uint32_t, float)> externalParameterCallback;

	Impl()
	{
		frame.impl = this;
		componentHandler.impl = this;
		processData.inputEvents = &eventList;
		processData.inputParameterChanges = &parameterChanges;
		processData.processContext = &processContext;
		for (auto& ch : midiMapping)
		{
			ch.fill(kNoParamId);
		}
	}

	// ----- parameter callback dispatch ------------------------------------
	void dispatchParameterCallback(uint32_t id, float value)
	{
		auto cb = externalParameterCallback;
		if (!cb)
		{
			return;
		}
		if (callbackContext && QThread::currentThread() != callbackContext->thread())
		{
			QMetaObject::invokeMethod(callbackContext, [cb, id, value]() { cb(id, value); },
					Qt::QueuedConnection);
		}
		else
		{
			cb(id, value);
		}
	}

	void onPerformEdit(ParamID id, ParamValue value)
	{
		dispatchParameterCallback(static_cast<uint32_t>(id), static_cast<float>(value));
	}

	void syncAllParameters()
	{
		if (!controller || !externalParameterCallback)
		{
			return;
		}
		if (!isGuiThread())
		{
			pendingParamSync.store(true);
			return;
		}
		const int32_t count = controller->getParameterCount();
		for (int32_t i = 0; i < count; ++i)
		{
			ParameterInfo info {};
			if (controller->getParameterInfo(i, info) == kResultOk &&
					(info.flags & ParameterInfo::kCanAutomate) &&
					!(info.flags & ParameterInfo::kIsReadOnly))
			{
				dispatchParameterCallback(static_cast<uint32_t>(info.id),
						static_cast<float>(controller->getParamNormalized(info.id)));
			}
		}
	}

	void onRestartComponent(int32 flags)
	{
		if (flags & kParamValuesChanged)
		{
			syncAllParameters();
		}
		if (flags & kIoChanged)
		{
			if (isGuiThread())
			{
				QMutexLocker locker(&setupMutex);
				applyIoRestartLocked();
			}
			else
			{
				pendingIoRestart.store(true);
			}
		}
	}

	// ----- bus / buffer setup ---------------------------------------------
	bool configureBuses(QString& error)
	{
		if (!component)
		{
			error = QStringLiteral("No VST3 component");
			return false;
		}
		FUnknownPtr<IAudioProcessor> processor(component);
		if (!processor)
		{
			error = QStringLiteral("VST3 component has no audio processor");
			return false;
		}

		const int32_t inCount = component->getBusCount(kAudio, kInput);
		const int32_t outCount = component->getBusCount(kAudio, kOutput);
		if (outCount < 1)
		{
			error = QStringLiteral("VST3 plug-in has no audio output bus");
			return false;
		}

		// The host must pass one arrangement per bus. Keep extra buses at
		// their current arrangement; only request stereo for the main buses.
		std::vector<SpeakerArrangement> inArr(static_cast<size_t>(inCount), 0);
		std::vector<SpeakerArrangement> outArr(static_cast<size_t>(outCount), 0);
		for (int32_t i = 0; i < inCount; ++i)
		{
			SpeakerArrangement arr = SpeakerArr::kEmpty;
			if (processor->getBusArrangement(kInput, i, arr) != kResultTrue)
			{
				BusInfo info {};
				if (component->getBusInfo(kAudio, kInput, i, info) == kResultOk && info.channelCount == 1)
				{
					arr = SpeakerArr::kMono;
				}
				else
				{
					arr = SpeakerArr::kStereo;
				}
			}
			inArr[static_cast<size_t>(i)] = arr;
		}
		for (int32_t i = 0; i < outCount; ++i)
		{
			SpeakerArrangement arr = SpeakerArr::kEmpty;
			if (processor->getBusArrangement(kOutput, i, arr) != kResultTrue)
			{
				BusInfo info {};
				if (component->getBusInfo(kAudio, kOutput, i, info) == kResultOk && info.channelCount == 1)
				{
					arr = SpeakerArr::kMono;
				}
				else
				{
					arr = SpeakerArr::kStereo;
				}
			}
			outArr[static_cast<size_t>(i)] = arr;
		}
		if (outCount > 0)
		{
			outArr[0] = SpeakerArr::kStereo;
		}
		if (inCount > 0 && !wantInstrument)
		{
			inArr[0] = SpeakerArr::kStereo;
		}
		// Let the plugin negotiate; it may adapt or reject the arrangement.
		processor->setBusArrangements(
				inCount > 0 ? inArr.data() : nullptr, inCount,
				outArr.data(), outCount);

		// Activate only the main input/output audio buses. LMMS is stereo and
		// has no routing for aux/extra output buses.
		for (int32_t i = 0; i < inCount; ++i)
		{
			component->activateBus(kAudio, kInput, i, i == 0);
		}
		for (int32_t i = 0; i < outCount; ++i)
		{
			component->activateBus(kAudio, kOutput, i, i == 0);
		}

		BusInfo inInfo {};
		BusInfo outInfo {};
		if (component->getBusInfo(kAudio, kOutput, 0, outInfo) != kResultOk || outInfo.channelCount <= 0)
		{
			error = QStringLiteral("VST3 plug-in main output bus has no channels");
			return false;
		}
		mainOutputChannels = outInfo.channelCount;
		mainInputChannels = 0;
		if (inCount > 0 && component->getBusInfo(kAudio, kInput, 0, inInfo) == kResultOk)
		{
			mainInputChannels = inInfo.channelCount;
		}
		return true;
	}

	bool prepareProcessData()
	{
		if (!component)
		{
			return false;
		}
		processData.prepare(*component, 0, kSample32);
		processData.processMode = kRealtime;
		processData.symbolicSampleSize = kSample32;
		processData.inputEvents = &eventList;
		processData.inputParameterChanges = &parameterChanges;
		processData.processContext = &processContext;

		int totalInputs = 0;
		int totalOutputs = 0;
		mainInputChannelOffset = 0;
		mainOutputChannelOffset = 0;

		for (int32_t b = 0; b < processData.numInputs; ++b)
		{
			if (b == 0)
			{
				mainInputChannelOffset = totalInputs;
			}
			totalInputs += std::max(0, processData.inputs[b].numChannels);
		}
		for (int32_t b = 0; b < processData.numOutputs; ++b)
		{
			if (b == 0)
			{
				mainOutputChannelOffset = totalOutputs;
			}
			totalOutputs += std::max(0, processData.outputs[b].numChannels);
		}
		if (processData.numOutputs < 1 || processData.outputs[0].numChannels <= 0)
		{
			return false;
		}

		const int inScratchCount = std::min(totalInputs, kMaxScratchChannels);
		const int outScratchCount = std::min(totalOutputs, kMaxScratchChannels);
		inputScratch.assign(static_cast<size_t>(inScratchCount),
				std::vector<float>(static_cast<size_t>(kMaxFrameCount), 0.f));
		outputScratch.assign(static_cast<size_t>(outScratchCount),
				std::vector<float>(static_cast<size_t>(kMaxFrameCount), 0.f));

		auto assign = [this](BusDirection dir, int offset, int available) {
			int flat = offset;
			const int32_t numBuses = dir == kInput ? processData.numInputs : processData.numOutputs;
			for (int32_t b = 0; b < numBuses; ++b)
			{
				auto& busBuffers = dir == kInput ? processData.inputs[b] : processData.outputs[b];
				for (int32_t c = 0; c < busBuffers.numChannels; ++c, ++flat)
				{
					float* ptr = nullptr;
					if (flat >= 0 && flat < available)
					{
						ptr = (dir == kInput ? inputScratch : outputScratch)[static_cast<size_t>(flat)].data();
					}
					processData.setChannelBuffer(dir, b, c, ptr);
				}
			}
		};
		assign(kInput, 0, inScratchCount);
		assign(kOutput, 0, outScratchCount);
		return true;
	}

	void buildMidiMapping()
	{
		for (auto& ch : midiMapping)
		{
			ch.fill(kNoParamId);
		}
		if (!controller || !component || component->getBusCount(kEvent, kInput) < 1)
		{
			return;
		}
		auto mapping = U::cast<IMidiMapping>(controller);
		if (!mapping)
		{
			return;
		}
		for (int16_t ch = 0; ch < kMaxMidiChannels; ++ch)
		{
			for (int32_t ctrl = 0; ctrl < kCountCtrlNumber; ++ctrl)
			{
				ParamID pid = kNoParamId;
				if (mapping->getMidiControllerAssignment(0, ch, static_cast<CtrlNumber>(ctrl), pid) == kResultTrue)
				{
					midiMapping[static_cast<size_t>(ch)][static_cast<size_t>(ctrl)] = pid;
				}
			}
		}
	}

	bool activate(double rate, int32_t maxBlock)
	{
		if (!component)
		{
			return false;
		}
		FUnknownPtr<IAudioProcessor> processor(component);
		if (!processor)
		{
			return false;
		}
		if (processing)
		{
			processor->setProcessing(false);
			component->setActive(false);
			processing = false;
		}
		const int32_t block = std::max(1, std::min(maxBlock, kMaxFrameCount));
		ProcessSetup setup {kRealtime, kSample32, block, rate};
		const tresult setupRes = processor->setupProcessing(setup);
		if (setupRes != kResultOk && setupRes != kResultTrue)
		{
			return false;
		}
		const tresult activeRes = component->setActive(true);
		if (activeRes != kResultOk && activeRes != kResultTrue)
		{
			return false;
		}
		// Some plug-ins (e.g. VOCALOID VSTi) return kNotImplemented from
		// setProcessing even though process() works; like Steinberg's
		// AudioClient, do not require a specific result here.
		processor->setProcessing(true);
		processing = true;
		sampleRate = rate;
		blockSize = block;
		return true;
	}

	void deactivate()
	{
		if (!component)
		{
			processing = false;
			return;
		}
		FUnknownPtr<IAudioProcessor> processor(component);
		if (processor && processing)
		{
			processor->setProcessing(false);
			component->setActive(false);
		}
		processing = false;
	}

	void applyIoRestartLocked()
	{
		if (!component)
		{
			return;
		}
		const bool wasProcessing = processing;
		const double savedRate = sampleRate;
		const int32_t savedBlock = blockSize;
		if (wasProcessing)
		{
			deactivate();
		}
		QString ignored;
		configureBuses(ignored);
		prepareProcessData();
		if (wasProcessing && savedRate > 0.0 && savedBlock > 0)
		{
			activate(savedRate, savedBlock);
		}
	}

	// ----- editor ----------------------------------------------------------
	class EditorWidget final : public QWidget
	{
	public:
		explicit EditorWidget(Impl* impl) : m_impl(impl)
		{
			setAttribute(Qt::WA_NativeWindow);
			setAttribute(Qt::WA_DeleteOnClose, false);
			setFocusPolicy(Qt::StrongFocus);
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
		Impl* m_impl = nullptr;
	};

	bool ensureEditorView()
	{
		if (plugView)
		{
			return true;
		}
		if (!controller)
		{
			return false;
		}
		IPtr<IPlugView> view = owned(controller->createView(ViewType::kEditor));
		if (!view)
		{
			return false;
		}
#if defined(Q_OS_WIN)
		if (view->isPlatformTypeSupported(kPlatformTypeHWND) != kResultTrue)
		{
			return false;
		}
#else
		return false;
#endif
		plugView = view;
		return true;
	}

#if defined(Q_OS_WIN)
	// Client area of the editor's native host window in physical pixels.
	// VST3 view rectangles are always in physical pixels, while QWidget
	// geometry is in device-independent pixels. Mixing the two leaves
	// plug-in editors that scale themselves (SynthV, JUCE hosts, ...) drawing
	// only into a top-left fraction of the window on HiDPI displays.
	ViewRect editorClientRect() const
	{
		ViewRect rect {0, 0, 0, 0};
		if (!editorWidget)
		{
			return rect;
		}
		RECT rc {};
		HWND hwnd = reinterpret_cast<HWND>(editorWidget->winId());
		if (hwnd != nullptr && GetClientRect(hwnd, &rc))
		{
			rect.right = rc.right - rc.left;
			rect.bottom = rc.bottom - rc.top;
		}
		return rect;
	}
#endif

	void attachEditor()
	{
		if (!plugView || editorAttached || !editorWidget)
		{
			return;
		}
#if defined(Q_OS_WIN)
		plugView->setFrame(&frame);
		editorAttached = plugView->attached(
				reinterpret_cast<void*>(editorWidget->winId()), kPlatformTypeHWND) == kResultTrue;
		if (editorAttached)
		{
			ViewRect rect = editorClientRect();
			if (rect.right > 0 && rect.bottom > 0)
			{
				plugView->onSize(&rect);
			}
		}
#endif
	}

	void detachEditor()
	{
		if (!plugView || !editorAttached)
		{
			return;
		}
		plugView->setFrame(nullptr);
		plugView->removed();
		editorAttached = false;
	}

	tresult resizeEditorView(ViewRect* newSize)
	{
		if (!newSize || !editorWidget || editorInternalResize)
		{
			return kInvalidArgument;
		}
		const int w = newSize->right - newSize->left;
		const int h = newSize->bottom - newSize->top;
		if (w <= 0 || h <= 0)
		{
			return kInvalidArgument;
		}
		// newSize is in physical pixels; QWidget::resize takes
		// device-independent pixels.
		const qreal dpr = editorWidget->devicePixelRatioF() > 0.0
				? editorWidget->devicePixelRatioF() : 1.0;
		const int lw = std::max(1, qRound(w / dpr));
		const int lh = std::max(1, qRound(h / dpr));
		editorInternalResize = true;
		editorWidget->resize(lw, lh);
		editorInternalResize = false;
#if defined(Q_OS_WIN)
		// Qt swallows the resizeEvent caused by the internal resize above, so
		// forward the actual native client size to the plug-in here.
		if (plugView && editorAttached)
		{
			ViewRect rect = editorClientRect();
			if (rect.right > 0 && rect.bottom > 0)
			{
				plugView->onSize(&rect);
			}
		}
#endif
		return kResultTrue;
	}

	void onEditorWidgetResize(int w, int h)
	{
		if (!plugView || !editorAttached || editorInternalResize || w <= 0 || h <= 0)
		{
			return;
		}
#if defined(Q_OS_WIN)
		ViewRect rect = editorClientRect();
		if (rect.right <= 0 || rect.bottom <= 0)
		{
			return;
		}
#else
		ViewRect rect {0, 0, w, h};
#endif
		ViewRect constrained = rect;
		if (plugView->checkSizeConstraint(&constrained) == kResultTrue)
		{
			const int cw = constrained.right - constrained.left;
			const int ch = constrained.bottom - constrained.top;
			const int curW = rect.right - rect.left;
			const int curH = rect.bottom - rect.top;
			if (cw > 0 && ch > 0 && (cw != curW || ch != curH))
			{
				const qreal dpr = editorWidget->devicePixelRatioF() > 0.0
						? editorWidget->devicePixelRatioF() : 1.0;
				editorInternalResize = true;
				editorWidget->resize(std::max(1, qRound(cw / dpr)),
						std::max(1, qRound(ch / dpr)));
				editorInternalResize = false;
#if defined(Q_OS_WIN)
				ViewRect actual = editorClientRect();
				if (actual.right > 0 && actual.bottom > 0)
				{
					plugView->onSize(&actual);
				}
#else
				plugView->onSize(&rect);
#endif
				return;
			}
		}
		plugView->onSize(&rect);
	}

	void destroyEditor()
	{
		detachEditor();
		plugView = nullptr;
		if (editorWidget)
		{
			QWidget* w = editorWidget;
			editorWidget = nullptr;
			w->hide();
			delete w;
		}
	}

	// ----- queues ----------------------------------------------------------
	void queueParameter(ParamID id, ParamValue value, int32_t offset)
	{
		QMutexLocker locker(&queueMutex);
		if (pendingParameters.size() >= 16384)
		{
			return;
		}
		pendingParameters.push_back({id, value, offset});
	}

	void drainQueues(int frames)
	{
		QMutexLocker locker(&queueMutex);
		const int32_t maxOffset = std::max<int32_t>(0, frames - 1);
		for (const auto& p : pendingParameters)
		{
			parameterTransfer.addChange(p.id, p.value, std::clamp(p.offset, 0, maxOffset));
		}
		pendingParameters.clear();
		parameterTransfer.transferChangesTo(parameterChanges);
		for (const auto& pe : pendingEvents)
		{
			Event e = pe.event;
			e.sampleOffset = std::clamp(e.sampleOffset, 0, maxOffset);
			eventList.addEvent(e);
		}
		pendingEvents.clear();
	}

	void clearQueues()
	{
		QMutexLocker locker(&queueMutex);
		pendingEvents.clear();
		pendingParameters.clear();
		eventList.clear();
		parameterChanges.clearQueue();
	}
};

// ---------------------------------------------------------------------------
// Static helpers
// ---------------------------------------------------------------------------
Vst3Plugin::Vst3Plugin() : m_impl(std::make_unique<Impl>())
{
}

Vst3Plugin::~Vst3Plugin()
{
	unload();
}

bool Vst3Plugin::isLoaded() const
{
	return m_loaded;
}

bool Vst3Plugin::isAraClass(const ClassInfo& info)
{
	return info.subCategories.contains(QStringLiteral("ARA"));
}

bool Vst3Plugin::isInstrumentClass(const ClassInfo& info)
{
	if (info.category != QStringLiteral("Audio Module Class") || isAraClass(info))
	{
		return false;
	}
	return info.subCategories.contains(QStringLiteral("Instrument"));
}

bool Vst3Plugin::isEffectClass(const ClassInfo& info)
{
	if (info.category != QStringLiteral("Audio Module Class") || isAraClass(info))
	{
		return false;
	}
	return info.subCategories.contains(QStringLiteral("Fx"));
}

QStringList Vst3Plugin::defaultSearchDirectories()
{
	QStringList dirs;
	auto add = [&dirs](const QString& dir) {
		if (dir.isEmpty())
		{
			return;
		}
		const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(dir));
		if (!cleaned.isEmpty() && cleaned != QStringLiteral(".") &&
				!dirs.contains(cleaned, Qt::CaseInsensitive))
		{
			dirs.append(cleaned);
		}
	};
#if defined(Q_OS_WIN)
	add(qEnvironmentVariable("COMMONPROGRAMFILES") + QStringLiteral("/VST3"));
	add(qEnvironmentVariable("ProgramFiles") + QStringLiteral("/Common Files/VST3"));
	add(qEnvironmentVariable("ProgramW6432") + QStringLiteral("/Common Files/VST3"));
	add(qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("/Programs/Common Files/VST3"));
	add(qEnvironmentVariable("APPDATA") + QStringLiteral("/VST3"));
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

Vst3Plugin::ProgramInfo Vst3Plugin::programInfo(const QString& bundlePath)
{
	ProgramInfo info;
#if defined(Q_OS_WIN)
	const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(bundlePath));
	const QFileInfo bundleInfo(cleaned);
	if (!bundleInfo.exists())
	{
		return info;
	}
	const QString base = bundleInfo.isDir() ? QString() : bundleInfo.completeBaseName();

	// Find the installed program a module belongs to: either the module sits
	// inside the program's install directory, or that directory contains an
	// executable/library named after the module (a loader stub such as
	// synthv-flat.vst3 -> synthv-flat.exe).
	const InstalledProgram* program = nullptr;
	QString namedExe;
	QString namedDll;
	for (const InstalledProgram& candidate : installedPrograms())
	{
		QString dir = candidate.installDir.trimmed();
		dir = dir.isEmpty()
				? QFileInfo(cleanRegistryPath(candidate.displayIcon)).absolutePath()
				: cleanRegistryPath(dir);
		if (dir.isEmpty() || !QDir(dir).exists())
		{
			continue;
		}
		if (bundleInfo.isDir())
		{
			if (isPathInside(cleaned, dir))
			{
				program = &candidate;
				break;
			}
			continue;
		}
		if (!base.isEmpty())
		{
			const QDir programDir(dir);
			const QString exePath = QDir::cleanPath(programDir.absoluteFilePath(base + QStringLiteral(".exe")));
			const QString dllPath = QDir::cleanPath(programDir.absoluteFilePath(base + QStringLiteral(".dll")));
			const bool hasExe = QFileInfo::exists(exePath);
			const bool hasDll = QFileInfo::exists(dllPath);
			if (hasExe || hasDll)
			{
				program = &candidate;
				namedExe = hasExe ? exePath : QString();
				namedDll = hasDll ? dllPath : QString();
				break;
			}
		}
		if (isPathInside(cleaned, dir))
		{
			program = &candidate;
			break;
		}
	}

	if (program != nullptr)
	{
		info.displayName = programLabel(*program);
		const QStringList iconCandidates = {
			namedExe,
			cleanRegistryPath(program->displayIcon),
			namedDll,
		};
		for (const QString& candidate : iconCandidates)
		{
			if (hasIconResource(candidate))
			{
				info.iconFile = candidate;
				break;
			}
		}
	}
	if (info.iconFile.isEmpty())
	{
		if (bundleInfo.isDir())
		{
			// Icons or an executable shipped inside a .vst3 bundle folder.
			info.iconFile = findFileInTree(cleaned, QStringLiteral("*.ico"), 3);
			if (info.iconFile.isEmpty())
			{
				info.iconFile = findFileInTree(cleaned, QStringLiteral("*.exe"), 3);
			}
		}
		else if (hasIconResource(cleaned))
		{
			info.iconFile = cleaned;
		}
	}
#else
	Q_UNUSED(bundlePath);
#endif
	return info;
}

QString Vst3Plugin::resolvePluginPath(const QString& path, QString* error)
{
	auto fail = [error](const QString& msg) {
		if (error != nullptr)
		{
			*error = msg;
		}
		return QString();
	};
	if (path.trimmed().isEmpty())
	{
		return fail(QStringLiteral("No VST3 plug-in path given."));
	}
	const QFileInfo info(QDir::fromNativeSeparators(path));
	if (!info.exists())
	{
		return fail(QStringLiteral("VST3 plug-in path does not exist: %1").arg(path));
	}
	if (looksLikeVst3(info.fileName()))
	{
		// A .vst3 bundle directory or a single-file .vst3 module.
		return QDir::cleanPath(info.absoluteFilePath());
	}
	if (info.isFile())
	{
		return fail(QStringLiteral("Not a VST3 plug-in: %1").arg(path));
	}
	if (info.isDir())
	{
		// A folder containing .vst3 bundles: accept it only if unambiguous.
		const QFileInfoList entries = QDir(info.absoluteFilePath()).entryInfoList(
				{QStringLiteral("*.vst3")},
				QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDir::Name);
		if (entries.size() == 1)
		{
			return QDir::cleanPath(entries.first().absoluteFilePath());
		}
		if (entries.isEmpty())
		{
			return fail(QStringLiteral("No .vst3 plug-in found in %1").arg(path));
		}
		return fail(QStringLiteral("%1 contains several .vst3 plug-ins; select one specific .vst3 bundle or file.")
				.arg(path));
	}
	return fail(QStringLiteral("Invalid VST3 plug-in path: %1").arg(path));
}

QStringList Vst3Plugin::findBundlesIn(const QStringList& dirs)
{
	QStringList result;
	QSet<QString> seen;

	std::function<void(const QDir&, int)> scan = [&](const QDir& dir, int depth) {
		if (depth > 8)
		{
			return;
		}
		const QFileInfoList entries = dir.entryInfoList(
				QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
				QDir::Name | QDir::DirsLast);
		for (const QFileInfo& entry : entries)
		{
			const QString abs = QDir::cleanPath(entry.absoluteFilePath());
			if (looksLikeVst3(entry.fileName()))
			{
				const QString key = abs.toLower();
				if (!seen.contains(key))
				{
					seen.insert(key);
					result.append(abs);
				}
				// Do not descend into a .vst3 bundle: its inner module binary
				// belongs to the same plugin, not a second plugin.
				continue;
			}
			if (entry.isDir() && !entry.isSymLink())
			{
				scan(QDir(abs), depth + 1);
			}
		}
	};

	for (const QString& dir : dirs)
	{
		if (dir.isEmpty())
		{
			continue;
		}
		const QDir d(QDir::cleanPath(QDir::fromNativeSeparators(dir)));
		if (!d.exists())
		{
			continue;
		}
		scan(d, 0);
	}
	result.sort(Qt::CaseInsensitive);
	return result;
}

bool Vst3Plugin::enumerateClasses(const QString& path, QVector<ClassInfo>& out, QString& error)
{
	out.clear();
	QString resolveError;
	const QString resolved = resolvePluginPath(path, &resolveError);
	if (resolved.isEmpty())
	{
		error = resolveError;
		return false;
	}
	const auto fp = vst3BundleFingerprint(resolved);
	{
		QMutexLocker lock(&s_vst3ScanMutex);
		loadVst3ScanCacheLocked();
		const auto it = s_vst3ScanCache.constFind(resolved);
		if (it != s_vst3ScanCache.constEnd() && it.value().size == fp.first &&
				it.value().mtimeMs == fp.second)
		{
			out = it.value().classes;
			if (!it.value().ok)
			{
				error = QStringLiteral("Could not load VST3 module (cached)");
			}
			return it.value().ok;
		}
	}

	std::string err;
	auto module = VST3::Hosting::Module::create(toStdString(resolved), err);
	Vst3ScanEntry entry;
	entry.size = fp.first;
	entry.mtimeMs = fp.second;
	if (!module)
	{
		error = toQString(err);
		if (error.isEmpty())
		{
			error = QStringLiteral("Could not load VST3 module");
		}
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
			{
				info.subCategories.append(toQString(sub));
			}
			entry.classes.push_back(info);
		}
		entry.ok = true;
		out = entry.classes;
	}
	{
		QMutexLocker lock(&s_vst3ScanMutex);
		s_vst3ScanCache[resolved] = entry;
		saveVst3ScanCacheLocked();
	}
	return entry.ok;
}

// ---------------------------------------------------------------------------
// load / unload
// ---------------------------------------------------------------------------
bool Vst3Plugin::load(const QString& path, const QString& uid, bool wantInstrument,
		double sampleRate, int32_t blockSize, QString& error)
{
	unload();
	error.clear();

	QString resolveError;
	const QString resolved = resolvePluginPath(path, &resolveError);
	if (resolved.isEmpty())
	{
		error = resolveError;
		return false;
	}

	m_impl->wantInstrument = wantInstrument;
	PluginContextFactory::instance().setPluginContext(&hostApplication());

	std::string err;
	m_impl->module = VST3::Hosting::Module::create(toStdString(resolved), err);
	if (!m_impl->module)
	{
		error = toQString(err);
		if (error.isEmpty())
		{
			error = QStringLiteral("Could not load VST3 module at %1").arg(resolved);
		}
		m_impl->module = nullptr;
		return false;
	}

	const auto factory = m_impl->module->getFactory();
	VST3::Hosting::ClassInfo chosen;
	bool haveChosen = false;
	if (!uid.isEmpty())
	{
		for (const auto& ci : factory.classInfos())
		{
			if (ci.category() == kVstAudioEffectClass &&
					toQString(ci.ID().toString()).compare(uid, Qt::CaseInsensitive) == 0)
			{
				chosen = ci;
				haveChosen = true;
				break;
			}
		}
		if (!haveChosen)
		{
			error = QStringLiteral("VST3 class %1 not found in %2").arg(uid, resolved);
			unload();
			return false;
		}
	}
	else
	{
		for (const auto& ci : factory.classInfos())
		{
			if (ci.category() != kVstAudioEffectClass)
			{
				continue;
			}
			ClassInfo info;
			info.category = toQString(ci.category());
			for (const auto& sub : ci.subCategories())
			{
				info.subCategories.append(toQString(sub));
			}
			const bool matches = wantInstrument ? isInstrumentClass(info) : isEffectClass(info);
			if (matches)
			{
				chosen = ci;
				haveChosen = true;
				break;
			}
		}
		if (!haveChosen)
		{
			error = QStringLiteral("No VST3 %1 class found in %2")
					.arg(wantInstrument ? QStringLiteral("instrument") : QStringLiteral("effect"), resolved);
			unload();
			return false;
		}
	}

	{
		// Reject a class that is clearly the wrong kind for the wrapper (e.g.
		// an Fx-only plug-in loaded as an instrument); such plug-ins can crash
		// when treated as instruments.
		ClassInfo chosenInfo;
		chosenInfo.category = toQString(chosen.category());
		for (const auto& sub : chosen.subCategories())
		{
			chosenInfo.subCategories.append(toQString(sub));
		}
		if (wantInstrument && isEffectClass(chosenInfo) && !isInstrumentClass(chosenInfo))
		{
			error = QStringLiteral("'%1' is an audio effect, not an instrument. Load it as an effect instead.")
					.arg(toQString(chosen.name()));
			unload();
			return false;
		}
		if (!wantInstrument && isInstrumentClass(chosenInfo) && !isEffectClass(chosenInfo))
		{
			error = QStringLiteral("'%1' is an instrument, not an audio effect. Load it as an instrument instead.")
					.arg(toQString(chosen.name()));
			unload();
			return false;
		}
	}

	m_impl->provider = owned(new PlugProvider(factory, chosen, true));
	if (!m_impl->provider || !m_impl->provider->initialize())
	{
		error = QStringLiteral("Failed to initialize VST3 plug-in %1").arg(resolved);
		unload();
		return false;
	}
	m_impl->component = m_impl->provider->getComponentPtr();
	m_impl->controller = m_impl->provider->getControllerPtr();
	if (!m_impl->component)
	{
		error = QStringLiteral("VST3 plug-in %1 did not provide an audio component").arg(resolved);
		unload();
		return false;
	}
	if (m_impl->controller)
	{
		m_impl->controller->setComponentHandler(&m_impl->componentHandler);
	}

	if (!m_impl->configureBuses(error))
	{
		unload();
		return false;
	}
	if (!m_impl->prepareProcessData())
	{
		error = QStringLiteral("Could not prepare audio buffers for %1").arg(resolved);
		unload();
		return false;
	}
	m_impl->buildMidiMapping();

	// Parameters: only controllable/automatable parameters need LMMS models.
	m_parameters.clear();
	if (m_impl->controller)
	{
		const int32_t count = m_impl->controller->getParameterCount();
		for (int32_t i = 0; i < count; ++i)
		{
			ParameterInfo info {};
			if (m_impl->controller->getParameterInfo(i, info) != kResultOk)
			{
				continue;
			}
			Parameter p;
			p.id = static_cast<uint32_t>(info.id);
			p.title = toQString(StringConvert::convert(info.title, 128));
			p.units = toQString(StringConvert::convert(info.units, 128));
			p.defaultValue = static_cast<float>(info.defaultNormalizedValue);
			p.stepCount = info.stepCount;
			p.automatable = (info.flags & ParameterInfo::kCanAutomate) != 0;
			p.readOnly = (info.flags & ParameterInfo::kIsReadOnly) != 0;
			p.isList = (info.flags & ParameterInfo::kIsList) != 0;
			if (p.automatable && !p.readOnly)
			{
				m_parameters.push_back(p);
			}
		}
	}

	if (!m_impl->activate(sampleRate, blockSize))
	{
		error = QStringLiteral("Failed to activate VST3 plug-in %1").arg(resolved);
		unload();
		return false;
	}

	const ProgramInfo program = programInfo(resolved);
	m_filePath = resolved;
	m_classUID = toQString(chosen.ID().toString());
	m_name = toQString(chosen.name());
	if (!program.displayName.isEmpty())
	{
		m_name = program.displayName;
	}
	m_impl->programIconFile = program.iconFile;
	m_vendor = toQString(chosen.vendor());
	m_version = toQString(chosen.version());
	m_category = toQString(chosen.category());
	QStringList subs;
	for (const auto& sub : chosen.subCategories())
	{
		subs.append(toQString(sub));
	}
	m_subCategories = subs.join(QLatin1Char('|'));
	m_loaded = true;
	return true;
}

void Vst3Plugin::unload()
{
	if (m_impl)
	{
		m_impl->destroyEditor();
		m_impl->deactivate();
		m_impl->clearQueues();
		m_impl->externalParameterCallback = {};
		m_impl->callbackContext = nullptr;
		if (m_impl->controller)
		{
			m_impl->controller->setComponentHandler(nullptr);
		}
		m_impl->controller = nullptr;
		m_impl->component = nullptr;
		m_impl->provider = nullptr;
		m_impl->module = nullptr;
		m_impl->processData.unprepare();
		m_impl->inputScratch.clear();
		m_impl->outputScratch.clear();
		m_impl->transportSamples = 0;
		m_impl->processing = false;
		m_impl->sampleRate = 0.0;
		m_impl->blockSize = 0;
		m_impl->mainInputChannels = 0;
		m_impl->mainOutputChannels = 0;
		for (auto& ch : m_impl->midiMapping)
		{
			ch.fill(kNoParamId);
		}
	}
	m_parameters.clear();
	m_filePath.clear();
	m_classUID.clear();
	m_name.clear();
	if (m_impl)
	{
		m_impl->programIconFile.clear();
	}
	m_vendor.clear();
	m_version.clear();
	m_category.clear();
	m_subCategories.clear();
	m_loaded = false;
}

// ---------------------------------------------------------------------------
// Editor
// ---------------------------------------------------------------------------
bool Vst3Plugin::hasEditor()
{
	return m_loaded && m_impl && m_impl->ensureEditorView();
}

void Vst3Plugin::showEditor()
{
	if (!m_loaded || !m_impl || !m_impl->ensureEditorView())
	{
		return;
	}
	auto* app = QCoreApplication::instance();
	if (!app || !qobject_cast<QApplication*>(app))
	{
		return; // headless rendering (QCoreApplication) or no GUI
	}
	if (!m_impl->editorWidget)
	{
		auto* widget = new Impl::EditorWidget(m_impl.get());
		const QString title = m_name.isEmpty()
				? QStringLiteral("VST3 plug-in")
				: m_name + (m_vendor.isEmpty() ? QString() : QStringLiteral(" - ") + m_vendor);
		widget->setWindowTitle(title);
#if defined(Q_OS_WIN)
		const QIcon programIcon = iconFromProgramFile(m_impl->programIconFile);
		if (!programIcon.isNull())
		{
			widget->setWindowIcon(programIcon);
		}
#endif
		int w = 640;
		int h = 480;
		ViewRect rect {};
		if (m_impl->plugView->getSize(&rect) == kResultTrue)
		{
			const int rw = rect.right - rect.left;
			const int rh = rect.bottom - rect.top;
			if (rw > 0 && rh > 0)
			{
				w = std::clamp(rw, 80, 4000);
				h = std::clamp(rh, 60, 3000);
			}
		}
		// getSize() reports physical pixels, while QWidget uses
		// device-independent pixels. Create the native window first so the
		// target screen's device pixel ratio is known.
		(void)widget->winId();
		const qreal dpr = widget->devicePixelRatioF() > 0.0
				? widget->devicePixelRatioF() : 1.0;
		widget->resize(std::max(1, qRound(w / dpr)), std::max(1, qRound(h / dpr)));
		m_impl->editorWidget = widget;
	}
	m_impl->editorWidget->show();
	m_impl->editorWidget->raise();
	m_impl->editorWidget->activateWindow();
}

void Vst3Plugin::hideEditor()
{
	if (m_impl && m_impl->editorWidget)
	{
		m_impl->editorWidget->hide();
	}
}

void Vst3Plugin::toggleEditor()
{
	if (editorVisible())
	{
		hideEditor();
	}
	else
	{
		showEditor();
	}
}

bool Vst3Plugin::editorVisible() const
{
	return m_impl && m_impl->editorWidget && m_impl->editorWidget->isVisible();
}

void Vst3Plugin::destroyEditor()
{
	if (m_impl)
	{
		m_impl->destroyEditor();
	}
}

void Vst3Plugin::refreshEditorParameters()
{
	if (!m_loaded || !m_impl || !m_impl->controller)
	{
		return;
	}
	m_impl->syncAllParameters();
}

// ---------------------------------------------------------------------------
// Parameters
// ---------------------------------------------------------------------------
float Vst3Plugin::getParameterValue(uint32_t id) const
{
	if (!m_loaded || !m_impl || !m_impl->controller)
	{
		return 0.f;
	}
	return static_cast<float>(m_impl->controller->getParamNormalized(static_cast<ParamID>(id)));
}

QString Vst3Plugin::getParameterDisplay(uint32_t id, float value) const
{
	if (!m_loaded || !m_impl || !m_impl->controller)
	{
		return QString::number(value, 'f', 2);
	}
	String128 text {};
	if (m_impl->controller->getParamStringByValue(static_cast<ParamID>(id),
			static_cast<ParamValue>(value), text) == kResultTrue)
	{
		return toQString(StringConvert::convert(text, 128));
	}
	return QString::number(value, 'f', 2);
}

QString Vst3Plugin::getParameterDisplay(uint32_t id) const
{
	if (!m_loaded || !m_impl || !m_impl->controller)
	{
		return {};
	}
	String128 text {};
	if (m_impl->controller->getParamStringByValue(static_cast<ParamID>(id),
			m_impl->controller->getParamNormalized(static_cast<ParamID>(id)), text) == kResultTrue)
	{
		return toQString(StringConvert::convert(text, 128));
	}
	return {};
}

void Vst3Plugin::queueParameter(uint32_t id, float value, int32_t sampleOffset)
{
	if (!m_impl)
	{
		return;
	}
	value = std::clamp(value, 0.f, 1.f);
	if (m_impl->controller && isGuiThread())
	{
		m_impl->controller->setParamNormalized(static_cast<ParamID>(id),
				static_cast<ParamValue>(value));
	}
	m_impl->queueParameter(static_cast<ParamID>(id), static_cast<ParamValue>(value), sampleOffset);
}

void Vst3Plugin::setExternalParameterCallback(QObject* context,
		std::function<void(uint32_t, float)> callback)
{
	if (!m_impl)
	{
		return;
	}
	m_impl->callbackContext = context;
	m_impl->externalParameterCallback = std::move(callback);
}

// ---------------------------------------------------------------------------
// MIDI
// ---------------------------------------------------------------------------
void Vst3Plugin::queueMidiEvent(const MidiEvent& event, int32_t sampleOffset)
{
	if (!m_loaded || !m_impl || !m_impl->component)
	{
		return;
	}
	if (m_impl->component->getBusCount(kEvent, kInput) < 1)
	{
		return;
	}

	const int32_t offset = std::max<int32_t>(0, sampleOffset);
	const int16_t channel = static_cast<int16_t>(
			std::clamp(static_cast<int>(event.channel()), 0, 15));

	auto queueParam = [this, channel, offset](int32_t ctrl, float value) {
		const ParamID pid = m_impl->midiMapping[static_cast<size_t>(channel)][static_cast<size_t>(ctrl)];
		if (pid != kNoParamId)
		{
			m_impl->queueParameter(pid, static_cast<ParamValue>(value), offset);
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
		if (m_impl->pendingEvents.size() < kMaxQueuedEvents)
		{
			m_impl->pendingEvents.push_back({e});
		}
	};

	auto queueEvent = [this, offset](const Event& eIn) {
		Event e = eIn;
		e.busIndex = 0;
		e.sampleOffset = offset;
		e.flags = 0;
		QMutexLocker locker(&m_impl->queueMutex);
		if (m_impl->pendingEvents.size() < kMaxQueuedEvents)
		{
			m_impl->pendingEvents.push_back({e});
		}
	};

	switch (event.type())
	{
	case MidiNoteOn:
	{
		const uint8_t velocity = event.velocity();
		Event e {};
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
	case MidiNoteOff:
	{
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
	case MidiKeyPressure:
	{
		Event e {};
		e.type = Event::kPolyPressureEvent;
		e.polyPressure.channel = channel;
		e.polyPressure.pitch = static_cast<int16_t>(event.key());
		e.polyPressure.pressure = event.controllerValue() / 127.f;
		e.polyPressure.noteId = -1;
		queueEvent(e);
		break;
	}
	case MidiPitchBend:
	{
		const int value = std::clamp<int>(event.pitchBend(), MidiMinPitchBend, MidiMaxPitchBend);
		const float normalized = value / 16383.f;
		if (!queueParam(kPitchBend, normalized))
		{
			queueLegacy(static_cast<uint8_t>(kPitchBend),
					static_cast<uint8_t>(value & 0x7F),
					static_cast<uint8_t>((value >> 7) & 0x7F));
		}
		break;
	}
	case MidiChannelPressure:
	{
		const uint8_t value = std::min<uint8_t>(event.channelPressure(), 127);
		if (!queueParam(kAfterTouch, value / 127.f))
		{
			queueLegacy(static_cast<uint8_t>(kAfterTouch), value, 0);
		}
		break;
	}
	case MidiControlChange:
	{
		const uint8_t cc = std::min<uint8_t>(event.controllerNumber(), 127);
		const uint8_t value = std::min<uint8_t>(event.controllerValue(), 127);
		if (!queueParam(cc, value / 127.f))
		{
			queueLegacy(cc, value, 0);
		}
		break;
	}
	case MidiProgramChange:
	{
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
		queueMidiEvent(MidiEvent(MidiControlChange, static_cast<int8_t>(ch),
				MidiControllerAllSoundOff, 0), 0);
		queueMidiEvent(MidiEvent(MidiControlChange, static_cast<int8_t>(ch),
				MidiControllerAllNotesOff, 0), 0);
	}
}

void Vst3Plugin::sendResetAllControllers()
{
	for (int16_t ch = 0; ch < kMaxMidiChannels; ++ch)
	{
		queueMidiEvent(MidiEvent(MidiControlChange, static_cast<int8_t>(ch),
				MidiControllerResetAllControllers, 0), 0);
	}
}

// ---------------------------------------------------------------------------
// Audio processing
// ---------------------------------------------------------------------------
bool Vst3Plugin::isProcessing() const
{
	return m_loaded && m_impl && m_impl->processing;
}

bool Vst3Plugin::process(const SampleFrame* inputs, SampleFrame* outputs, int frames,
		const Context& context)
{
	if (!outputs || frames <= 0)
	{
		return false;
	}
	const int callerFrames = frames;
	if (frames > kMaxFrameCount)
	{
		frames = kMaxFrameCount;
	}
	// Some callers (effects) pass the same buffer as input and output.
	// Preserve the input before the output is cleared/processed.
	thread_local std::array<SampleFrame, kMaxFrameCount> aliasInput;
	const SampleFrame* inputPtr = inputs;
	if (inputs != nullptr && inputs == outputs)
	{
		std::copy_n(inputs, frames, aliasInput.begin());
		inputPtr = aliasInput.data();
	}
	for (int f = 0; f < callerFrames; ++f)
	{
		outputs[f][0] = 0.f;
		outputs[f][1] = 0.f;
	}
	if (!m_loaded || !m_impl || !m_impl->component)
	{
		return false;
	}

	QMutexLocker setupLocker(&m_impl->setupMutex);
	if (m_impl->pendingIoRestart.exchange(false))
	{
		m_impl->applyIoRestartLocked();
	}
	if (!m_impl->processing || m_impl->sampleRate != context.sampleRate ||
			frames > m_impl->blockSize)
	{
		const int32_t neededBlock = std::max(frames, m_impl->blockSize);
		if (!m_impl->activate(context.sampleRate, neededBlock))
		{
			return false;
		}
	}

	FUnknownPtr<IAudioProcessor> processor(m_impl->component);
	if (!processor)
	{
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
	ctx.projectTimeSamples = context.tempo > 0.0
			? static_cast<TSamples>(std::llround(
					context.ppqPosition * 60.0 / context.tempo * context.sampleRate))
			: static_cast<TSamples>(context.ppqPosition);
	ctx.projectTimeMusic = context.ppqPosition;
	const double beatsPerBar =
			context.timeSigNumerator * (4.0 / std::max(1, context.timeSigDenominator));
	const double barPos = beatsPerBar > 0
			? std::floor(context.ppqPosition / beatsPerBar) * beatsPerBar
			: 0.0;
	ctx.barPositionMusic = barPos;
	ctx.cycleStartMusic = context.loopStartPpq;
	ctx.cycleEndMusic = context.loopEndPpq;
	uint32 ctxFlags = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid |
			ProcessContext::kProjectTimeMusicValid | ProcessContext::kBarPositionValid |
			ProcessContext::kContTimeValid;
	if (context.loopEnabled && context.loopEndPpq > context.loopStartPpq)
	{
		ctxFlags |= ProcessContext::kCycleValid | ProcessContext::kCycleActive;
	}
	// Some sequencer plug-ins only render their own timeline while the
	// transport is running; export is also playback for them.
	if (context.isPlaying || context.isExporting)
	{
		ctxFlags |= ProcessContext::kPlaying;
	}
	ctx.state = ctxFlags;

	m_impl->drainQueues(frames);

	auto& pd = m_impl->processData;
	pd.numSamples = frames;
	pd.processMode = context.isExporting ? kOffline : kRealtime;

	const int inCount = static_cast<int>(m_impl->inputScratch.size());
	for (int c = 0; c < inCount; ++c)
	{
		std::fill_n(m_impl->inputScratch[static_cast<size_t>(c)].begin(), frames, 0.f);
	}
	if (inputPtr && m_impl->mainInputChannels > 0)
	{
		const int base = m_impl->mainInputChannelOffset;
		if (m_impl->mainInputChannels == 1 && base < inCount)
		{
			auto& dst = m_impl->inputScratch[static_cast<size_t>(base)];
			for (int f = 0; f < frames; ++f)
			{
				dst[static_cast<size_t>(f)] = 0.5f * (inputPtr[f][0] + inputPtr[f][1]);
			}
		}
		else
		{
			if (base < inCount)
			{
				auto& dstL = m_impl->inputScratch[static_cast<size_t>(base)];
				for (int f = 0; f < frames; ++f)
				{
					dstL[static_cast<size_t>(f)] = inputPtr[f][0];
				}
			}
			if (base + 1 < inCount)
			{
				auto& dstR = m_impl->inputScratch[static_cast<size_t>(base + 1)];
				for (int f = 0; f < frames; ++f)
				{
					dstR[static_cast<size_t>(f)] = inputPtr[f][1];
				}
			}
		}
	}

	// Media inputs are silent for bus 0 when there is no audio input (normal
	// for instruments) or for inactive extra buses.
	for (int32_t b = 0; b < pd.numInputs; ++b)
	{
		const int32_t chs = pd.inputs[b].numChannels;
		const bool silent = (b > 0) || (inputPtr == nullptr) || (m_impl->mainInputChannels <= 0);
		pd.inputs[b].silenceFlags = !silent ? 0
				: (chs >= 64 ? ~0ULL : ((1ULL << chs) - 1ULL));
	}

	const int outCount = static_cast<int>(m_impl->outputScratch.size());
	for (int c = 0; c < outCount; ++c)
	{
		std::fill_n(m_impl->outputScratch[static_cast<size_t>(c)].begin(), frames, 0.f);
	}
	for (int32_t b = 0; b < pd.numOutputs; ++b)
	{
		pd.outputs[b].silenceFlags = 0;
	}

	const tresult result = processor->process(pd);
	m_impl->transportSamples += frames;

	if (result != kResultOk)
	{
		m_impl->eventList.clear();
		m_impl->parameterChanges.clearQueue();
		return false;
	}

	const int32_t mainOutChannels = pd.numOutputs > 0 ? pd.outputs[0].numChannels : 0;
	const uint64 silenceFlags = pd.numOutputs > 0 ? pd.outputs[0].silenceFlags : ~0ULL;
	const int baseOut = m_impl->mainOutputChannelOffset;
	const bool hasLeft = mainOutChannels >= 1 && baseOut < outCount;
	const bool hasRight = mainOutChannels >= 2 && baseOut + 1 < outCount;
	const bool silentLeft = (mainOutChannels <= 0) || ((silenceFlags & 1ULL) != 0);
	const bool silentRight = (mainOutChannels <= 1) || ((silenceFlags & 2ULL) != 0);

	if (hasLeft && !silentLeft)
	{
		const auto& srcL = m_impl->outputScratch[static_cast<size_t>(baseOut)];
		if (hasRight && !silentRight)
		{
			const auto& srcR = m_impl->outputScratch[static_cast<size_t>(baseOut + 1)];
			for (int f = 0; f < frames; ++f)
			{
				outputs[f][0] = srcL[static_cast<size_t>(f)];
				outputs[f][1] = srcR[static_cast<size_t>(f)];
			}
		}
		else
		{
			// Mono output (or silent right channel): duplicate left.
			for (int f = 0; f < frames; ++f)
			{
				const float v = srcL[static_cast<size_t>(f)];
				outputs[f][0] = v;
				outputs[f][1] = v;
			}
		}
	}
	else if (hasRight && !silentRight && mainOutChannels == 1)
	{
		// cannot happen (hasRight false for mono)
	}

	m_impl->eventList.clear();
	m_impl->parameterChanges.clearQueue();
	return true;
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
QByteArray Vst3Plugin::saveState() const
{
	if (!m_loaded || !m_impl || !m_impl->component)
	{
		return {};
	}

	auto extractState = [](auto* iface) -> QByteArray {
		if (!iface)
		{
			return {};
		}
		ResizableMemoryIBStream stream;
		if (iface->getState(&stream) != kResultOk)
		{
			return {};
		}
		auto data = stream.take();
		if (data.empty())
		{
			return {};
		}
		return QByteArray(reinterpret_cast<const char*>(data.data()),
				static_cast<int>(data.size()));
	};

	const QByteArray componentState = extractState(m_impl->component.get());
	const QByteArray controllerState = extractState(m_impl->controller.get());
	if (componentState.isEmpty() && controllerState.isEmpty())
	{
		return {};
	}

	// "V3S2": component state + optional controller state, each length-prefixed.
	QByteArray out;
	out.reserve(12 + componentState.size() + controllerState.size());
	auto appendU32 = [&out](quint32 v) {
		out.append(static_cast<char>((v >> 24) & 0xFF));
		out.append(static_cast<char>((v >> 16) & 0xFF));
		out.append(static_cast<char>((v >> 8) & 0xFF));
		out.append(static_cast<char>(v & 0xFF));
	};
	out.append("V3S2", 4);
	appendU32(static_cast<quint32>(componentState.size()));
	appendU32(static_cast<quint32>(controllerState.size()));
	out.append(componentState);
	out.append(controllerState);
	return out;
}

bool Vst3Plugin::loadState(const QByteArray& data)
{
	if (!m_loaded || !m_impl || !m_impl->component || data.isEmpty())
	{
		return false;
	}

	QByteArray componentState;
	QByteArray controllerState;
	auto readU32 = [](const QByteArray& b, int pos, quint32& value) {
		if (pos < 0 || pos + 4 > b.size())
		{
			return false;
		}
		const auto* p = reinterpret_cast<const unsigned char*>(b.constData() + pos);
		value = (static_cast<quint32>(p[0]) << 24) | (static_cast<quint32>(p[1]) << 16) |
				(static_cast<quint32>(p[2]) << 8) | static_cast<quint32>(p[3]);
		return true;
	};

	if (data.size() >= 12 && data.startsWith("V3S2"))
	{
		quint32 compSize = 0;
		quint32 ctrlSize = 0;
		if (!readU32(data, 4, compSize) || !readU32(data, 8, ctrlSize))
		{
			return false;
		}
		const quint64 total = 12ULL + compSize + ctrlSize;
		if (total != static_cast<quint64>(data.size()))
		{
			return false;
		}
		componentState = data.mid(12, static_cast<int>(compSize));
		controllerState = data.mid(12 + static_cast<int>(compSize), static_cast<int>(ctrlSize));
	}
	else
	{
		// Legacy raw component state.
		componentState = data;
	}

	QMutexLocker setupLocker(&m_impl->setupMutex);
	const bool wasProcessing = m_impl->processing;
	const double savedRate = m_impl->sampleRate;
	const int32_t savedBlock = m_impl->blockSize;
	if (wasProcessing)
	{
		m_impl->deactivate();
	}

	auto applyState = [](auto* iface, const QByteArray& state) -> bool {
		if (!iface || state.isEmpty())
		{
			return true;
		}
		ResizableMemoryIBStream stream;
		int32 written = 0;
		stream.write(const_cast<char*>(state.constData()),
				static_cast<int32>(state.size()), &written);
		stream.rewind();
		return iface->setState(&stream) == kResultOk;
	};
	bool ok = true;
	if (!componentState.isEmpty())
	{
		ok = applyState(m_impl->component.get(), componentState);
	}
	if (!controllerState.isEmpty())
	{
		// Some single-component plugins return the same state for both;
		// applying controller state is best-effort and does not fail load.
		applyState(m_impl->controller.get(), controllerState);
	}

	if (wasProcessing && savedRate > 0.0 && savedBlock > 0)
	{
		m_impl->activate(savedRate, savedBlock);
	}
	return ok;
}

} // namespace lmms
