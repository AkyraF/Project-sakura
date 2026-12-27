/*
 * UstImport.cpp - import .ustx/.ust (OpenUtau/UTAU) projects into LMMS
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

#include "UstImport.h"

#include <QDir>
#include <QDirIterator>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include "AutomationClip.h"
#include "ConfigManager.h"
#include <QStandardPaths>
#include <QStringConverter>

#include <algorithm>
#include <cmath>

#include <yaml-cpp/yaml.h>

#include "DetuningHelper.h"
#include "Engine.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "Note.h"
#include "PathUtil.h"
#include "Song.h"
#include "Track.h"
#include "embed.h"
#include "plugin_export.h"

#if defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace lmms
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT ustimport_plugin_descriptor =
{
	LMMS_STRINGIFY( PLUGIN_NAME ),
	"UST/USTX Import",
	QT_TRANSLATE_NOOP( "PluginBrowser",
			"Filter for importing OpenUtau/UTAU projects (.ustx/.ust) into LMMS" ),
	"LMMS VST3 fork contributors",
	0x0100,
	Plugin::Type::ImportFilter,
	nullptr,
	"ustx,ust",
	nullptr,
};

PLUGIN_EXPORT Plugin* lmms_plugin_main(Model*, void* data)
{
	return new UstImport(QString::fromUtf8(static_cast<const char*>(data)));
}

} // extern "C"

namespace
{

// USTX/UST tick resolution (OpenUtau internal resolution).
constexpr double kUstTicksPerQuarter = 480.0;

QString decodeText(const QByteArray& bytes)
{
	QStringDecoder utf8(QStringDecoder::Utf8);
	const QString fromUtf8 = utf8.decode(bytes);
	if (!fromUtf8.contains(QChar(0xFFFD)))
		return fromUtf8;
#if defined(Q_OS_WIN)
	constexpr UINT kCodePage932 = 932;
	const int wlen = MultiByteToWideChar(kCodePage932, 0, bytes.constData(), bytes.size(), nullptr, 0);
	if (wlen > 0)
	{
		QString fromCp932;
		fromCp932.resize(wlen);
		MultiByteToWideChar(kCodePage932, 0, bytes.constData(), bytes.size(),
				reinterpret_cast<LPWSTR>(fromCp932.data()), wlen);
		if (!fromCp932.isEmpty())
			return fromCp932;
	}
#endif
	return fromUtf8;
}

double lmmsTicksPerUstTick()
{
	// LMMS always has 48 ticks per quarter note (192 per 4/4 bar),
	// independent of time signature. OpenUtau/UTAU use 480 per quarter.
	return 48.0 / kUstTicksPerQuarter;
}

int toLmmsTick(double ustTick, double scale)
{
	return (int)std::lround(ustTick * scale);
}

// Convert an absolute source-time range to LMMS ticks by rounding both
// boundaries. Rounding start and duration separately (or truncating) makes
// adjacent fine-grid notes overlap or leave gaps once two source ticks map
// to one LMMS tick.
void ustRangeToLmmsTicks(double ustPos, double ustDur, double scale,
		int& startTick, int& durTicks)
{
	const int start = toLmmsTick(ustPos, scale);
	int end = toLmmsTick(ustPos + std::max(0.0, ustDur), scale);
	if (end <= start)
		end = start + 1;
	startTick = start;
	durTicks = end - start;
}

// Directories that may contain a "Singers" folder, for resolving a
// singer name from a .ustx to a voicebank folder on this machine.
// Portable installs keep Singers/Resamplers next to the exe, a few
// levels above the .ustx file (<exe>/ust/<project>/song.ustx), so walk
// up the ancestor chain looking for the subfolder.
QStringList subfolderRoots(const QString& ustxDir, const QString& subfolder)
{
	QStringList roots;
	auto addRoot = [&roots](const QString& r) {
		if (!r.isEmpty() && !roots.contains(r))
			roots.append(r);
	};
	QDir dir(ustxDir);
	for (int i = 0; i < 5 && !dir.absolutePath().isEmpty(); ++i)
	{
		addRoot(dir.absoluteFilePath(subfolder));
		if (!dir.cdUp())
			break;
	}
	addRoot(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) +
			QStringLiteral("/OpenUtau/") + subfolder);
	addRoot(QDir::homePath() + QStringLiteral("/Documents/OpenUtau/") + subfolder);
	return roots;
}

// Directory configured in Settings -> Paths (UTAU voicebanks/resamplers
// directory); searched before the project-relative locations.
QString configuredUtauDir(const QString& configKey)
{
	if (!ConfigManager::inst())
		return QString();
	return ConfigManager::inst()->value(
			QStringLiteral("paths"), configKey, QString());
}

QStringList singerRoots(const QString& ustxDir)
{
	QStringList roots;
	const QString configured = configuredUtauDir(QStringLiteral("utau_singers_dir"));
	if (!configured.isEmpty() && QDir(configured).exists() && !roots.contains(configured))
		roots.append(configured);
	for (const auto& r : subfolderRoots(ustxDir, QStringLiteral("Singers")))
		if (!roots.contains(r))
			roots.append(r);
	const QString env = qEnvironmentVariable("LMMS_UTAU_SINGERS_ROOT");
	if (!env.isEmpty())
	{
		for (const auto& p : env.split(QLatin1Char(';')))
			if (!roots.contains(p))
				roots.append(p);
	}
	return roots;
}

QStringList resamplerRoots(const QString& ustxDir)
{
	QStringList roots;
	const QString configured = configuredUtauDir(QStringLiteral("utau_resamplers_dir"));
	if (!configured.isEmpty() && QDir(configured).exists() && !roots.contains(configured))
		roots.append(configured);
	for (const auto& r : subfolderRoots(ustxDir, QStringLiteral("Resamplers")))
		if (!roots.contains(r))
			roots.append(r);
	return roots;
}

QString resolveSingerFolder(const QString& singerName, const QString& ustxDir)
{
	if (singerName.isEmpty())
		return QString();
	for (const auto& root : singerRoots(ustxDir))
	{
		QDir rootDir(root);
		if (!rootDir.exists())
			continue;
		for (const auto& sub : rootDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
		{
			const QString path = rootDir.filePath(sub);
			if (sub == singerName)
				return path;
			QFile character(QDir(path).filePath(QStringLiteral("character.txt")));
			if (character.open(QIODevice::ReadOnly))
			{
				const QString text = decodeText(character.readAll());
				for (const auto& line : text.split('\n'))
				{
					const QString trimmed = line.trimmed();
					if (trimmed.startsWith(QStringLiteral("name="), Qt::CaseInsensitive) &&
							trimmed.mid(5).trimmed() == singerName)
						return path;
				}
			}
		}
	}
	// Fallback: banks nested below the library root (e.g. a container
	// folder holding several banks). Match folder or character name.
	for (const auto& root : singerRoots(ustxDir))
	{
		if (!QDir(root).exists())
			continue;
		QDirIterator it(root, {QStringLiteral("character.txt")}, QDir::Files,
				QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			const QString bankDir = QFileInfo(it.next()).absolutePath();
			if (QFileInfo(bankDir).fileName() == singerName)
				return bankDir;
			QFile character(QDir(bankDir).filePath(QStringLiteral("character.txt")));
			if (character.open(QIODevice::ReadOnly))
			{
				const QString text = decodeText(character.readAll());
				for (const auto& line : text.split('\n'))
				{
					const QString trimmed = line.trimmed();
					if (trimmed.startsWith(QStringLiteral("name="), Qt::CaseInsensitive) &&
							trimmed.mid(5).trimmed() == singerName)
						return bankDir;
				}
			}
		}
	}
	return QString();
}

QString resolveResamplerExe(const QString& resamplerName, const QString& ustxDir)
{
	if (resamplerName.isEmpty() ||
			resamplerName.contains(QStringLiteral("worldline"), Qt::CaseInsensitive))
		return QString();
	const QStringList roots = resamplerRoots(ustxDir);
	for (const auto& root : roots)
	{
		const QString path = QDir(root).filePath(resamplerName);
		if (QFileInfo::exists(path))
			return path;
	}
	// Resamplers often live in per-resampler subfolders: match the bare
	// file name recursively.
	const QString wanted = QFileInfo(resamplerName).fileName();
	for (const auto& root : roots)
	{
		if (!QDir(root).exists())
			continue;
		QDirIterator it(root, {QStringLiteral("*.exe")}, QDir::Files,
				QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			const QString path = it.next();
			if (QFileInfo(path).fileName().compare(wanted, Qt::CaseInsensitive) == 0)
				return path;
		}
	}
	return QString();
}

// Create an InstrumentTrack with a configured UTAU instrument.
// singerName/resamplerName may be empty (bank/resampler left unset);
// explicitBank, when set, is used as the voicebank folder directly.
InstrumentTrack* createUtauTrack(TrackContainer* tc, const QString& trackName,
		const QString& singerName, const QString& resamplerName, const QString& ustxDir,
		const QString& phonemizerName = QString(),
		const QString& explicitBank = QString(),
		bool muted = false, double volumeDb = 0, double pan = 0)
{
	auto* track = dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, tc));
	if (!track)
		return nullptr;
	Instrument* instrument = track->loadInstrument(QStringLiteral("utauinstrument"));
	if (!instrument)
		return nullptr;
	if (!trackName.isEmpty())
		track->setName(trackName);
	if (muted)
		track->setMuted(true);
	if (volumeDb != 0 && track->volumeModel())
	{
		const double pct = std::clamp(100.0 * std::pow(10.0, volumeDb / 20.0), 0.0, 200.0);
		track->volumeModel()->setValue((float)pct);
	}
	if (pan != 0 && track->panningModel())
		track->panningModel()->setValue((float)std::clamp(pan * 100.0, -100.0, 100.0));

	const QString bank = !explicitBank.isEmpty() ? explicitBank
			: resolveSingerFolder(singerName, ustxDir);
	if (!bank.isEmpty())
	{
		bool bankOk = false;
		QMetaObject::invokeMethod(instrument, "loadBank", Qt::DirectConnection,
				Q_RETURN_ARG(bool, bankOk), Q_ARG(QString, bank));
		if (!bankOk)
			qWarning("[UST-IMPORT] voicebank load failed: %s", qPrintable(bank));
	}
	else if (!singerName.isEmpty())
		qWarning("[UST-IMPORT] singer voicebank not found: %s (pick it in the instrument view)",
				qPrintable(singerName));

	const bool wantsWorldline = resamplerName.isEmpty() ||
			resamplerName.contains(QStringLiteral("worldline"), Qt::CaseInsensitive);
	if (wantsWorldline)
	{
		QMetaObject::invokeMethod(instrument, "setEngineModeSlot", Qt::DirectConnection,
				Q_ARG(int, 0));
	}
	else
	{
		const QString exe = resolveResamplerExe(resamplerName, ustxDir);
		if (!exe.isEmpty())
		{
			QMetaObject::invokeMethod(instrument, "setEngineModeSlot", Qt::DirectConnection,
					Q_ARG(int, 2));
			QMetaObject::invokeMethod(instrument, "setExternalResamplerSlot", Qt::DirectConnection,
					Q_ARG(QString, exe));
		}
		else
		{
			qWarning("[UST-IMPORT] resampler %s not found, using built-in Worldline",
					qPrintable(resamplerName));
			QMetaObject::invokeMethod(instrument, "setEngineModeSlot", Qt::DirectConnection,
					Q_ARG(int, 0));
		}
	}
	// Prefer the instrument's UtauV registry lookup (matches USTX
	// type names like OpenUtau.Plugin.Builtin.JapanesePresampPhonemizer
	// as well as display names/tags); substring fallback otherwise.
	bool byNameApplied = false;
	const bool byName = !phonemizerName.isEmpty() &&
			QMetaObject::invokeMethod(instrument, "setPhonemizerByNameSlot",
					Qt::DirectConnection, Q_RETURN_ARG(bool, byNameApplied),
					Q_ARG(QString, phonemizerName)) && byNameApplied;
	if (!byName)
	{
		int phonemizerMode = 0;
		if (phonemizerName.contains(QStringLiteral("Hybrid"), Qt::CaseInsensitive))
			phonemizerMode = 4;
		else if (phonemizerName.contains(QStringLiteral("Presamp"), Qt::CaseInsensitive))
			phonemizerMode = 1;
		else if (phonemizerName.contains(QStringLiteral("CVVC"), Qt::CaseInsensitive))
			phonemizerMode = 2;
		else if (!phonemizerName.isEmpty() &&
				!phonemizerName.contains(QStringLiteral("VCV"), Qt::CaseInsensitive))
			phonemizerMode = 3;
		QMetaObject::invokeMethod(instrument, "setPhonemizerSlot", Qt::DirectConnection,
				Q_ARG(int, phonemizerMode));
	}
	QMetaObject::invokeMethod(instrument, "setDefaultLyricSlot", Qt::DirectConnection,
			Q_ARG(QString, QStringLiteral("a")));
	return track;
}

std::string yamlString(const YAML::Node& node, const char* key, const std::string& fallback = "")
{
	if (node && node[key] && node[key].IsScalar())
	{
		try { return node[key].as<std::string>(); } catch (...) { return fallback; }
	}
	return fallback;
}

double yamlDouble(const YAML::Node& node, const char* key, double fallback = 0.0)
{
	if (node && node[key] && node[key].IsScalar())
	{
		try { return node[key].as<double>(); } catch (...) { return fallback; }
	}
	return fallback;
}

int yamlInt(const YAML::Node& node, const char* key, int fallback = 0)
{
	if (node && node[key] && node[key].IsScalar())
	{
		try { return node[key].as<int>(); } catch (...) { return fallback; }
	}
	return fallback;
}

// --- OpenUtau pitch curves ----------------------------------------------
// Pitch points are stored verbatim on the note (x in ms rel. note,
// y in 0.1-semitone units) and evaluated by the engine at render
// time - never baked into LMMS detuning automation.

struct PitchCurvePoint
{
	double xMs = 0;
	double yCents = 0; // relative to the note's adjusted tone
	char shape = 'l'; // l/i/o = OU shapes; io/sp/s -> sine-in-out
};

// Minimal USTX part-curve sampler (linear, default outside range).
struct SimpleCurve
{
	QVector<double> xs, ys;
	double def = 0;
	bool present = false;
	double sample(double x) const
	{
		if (xs.isEmpty())
			return def;
		if (x < xs.first() || x > xs.last())
			return def;
		for (int i = 0; i + 1 < xs.size(); ++i)
		{
			if (x >= xs[i] && x <= xs[i + 1])
			{
				if (xs[i + 1] <= xs[i])
					return ys[i + 1];
				return ys[i] + (ys[i + 1] - ys[i]) * (x - xs[i]) / (xs[i + 1] - xs[i]);
			}
		}
		return ys.last();
	}
	bool anyNonDefaultIn(double x0, double x1) const
	{
		if (!present)
			return false;
		if (sample(x0) != def || sample(x1) != def)
			return true;
		for (int i = 0; i < xs.size(); ++i)
			if (xs[i] >= x0 && xs[i] <= x1 && ys[i] != def)
				return true;
		return false;
	}
};


} // namespace

UstImport::UstImport(const QString& file) :
	ImportFilter(file, &ustimport_plugin_descriptor)
{
}

bool UstImport::tryImport(TrackContainer* tc)
{
	if (!openFile())
		return false;
	const QString path = file().fileName();
	if (path.endsWith(QStringLiteral(".ustx"), Qt::CaseInsensitive))
		return importUstx(tc, path);
	if (path.endsWith(QStringLiteral(".ust"), Qt::CaseInsensitive))
		return importUst(tc, path);
	return false;
}

bool UstImport::importUstx(TrackContainer* tc, const QString& path)
{
	YAML::Node root;
	try
	{
		root = YAML::LoadFile(path.toStdString());
	}
	catch (const std::exception& e)
	{
		qWarning("[UST-IMPORT] failed to parse %s: %s", qPrintable(path), e.what());
		return false;
	}
	if (!root || !root["tracks"] || !root["tracks"].IsSequence())
	{
		qWarning("[UST-IMPORT] %s: no tracks found", qPrintable(path));
		return false;
	}

	// Tempo: the ustx `tempos` segment list is authoritative (the root
	// `bpm` field is obsolete since ustx 0.6 and often stale). LMMS's
	// song tempo is a single value, so multi-segment tempo maps use
	// the first tempo for the song tempo — note positions stay
	// tick-accurate, absolute timing after a tempo change drifts.
	struct TempoSeg { double pos = 0; double bpm = 120; };
	QVector<TempoSeg> tempos;
	if (root["tempos"] && root["tempos"].IsSequence())
	{
		for (const auto& t : root["tempos"])
		{
			const double b = yamlDouble(t, "bpm", 0);
			if (b > 0)
				tempos.push_back({yamlDouble(t, "position"), b});
		}
	}
	std::sort(tempos.begin(), tempos.end(),
			[](const TempoSeg& a, const TempoSeg& b) { return a.pos < b.pos; });
	if (tempos.isEmpty())
		tempos.push_back({0, yamlDouble(root, "bpm", 120.0)});
	if (tempos.size() > 1)
		qWarning("[UST-IMPORT] tempo map with %d segments: writing tempo automation",
				(int)tempos.size());
	auto tempoAt = [&tempos](double ustTick) {
		double b = tempos.first().bpm;
		for (const auto& s : tempos)
			if (ustTick >= s.pos)
				b = s.bpm;
		return b;
	};
	auto msPerTickAt = [&tempoAt](double ustTick) {
		return 60000.0 / tempoAt(ustTick) / kUstTicksPerQuarter;
	};

	const double bpm = tempos.first().bpm;
	qWarning("[UST-IMPORT] tempo %.1f bpm (%d segment(s) in tempos list)", bpm, (int)tempos.size());
	const int beatsPerBar = yamlInt(root, "beat_per_bar", 4);
	const int beatUnit = yamlInt(root, "beat_unit", 4);
	if (auto* song = Engine::getSong())
	{
		song->tempoModel().setValue((int)std::lround(bpm));
		auto& meter = song->getTimeSigModel();
		meter.numeratorModel().setValue(beatsPerBar);
		meter.denominatorModel().setValue(beatUnit);
	}
	const double scale = lmmsTicksPerUstTick();
	const QString ustxDir = QFileInfo(path).absolutePath();

	if (tempos.size() > 1)
	{
		if (auto* song = Engine::getSong())
		{
			auto* tempoClip = AutomationClip::globalAutomationClip(&song->tempoModel());
			tempoClip->clear();
			for (const auto& seg : tempos)
			{
				tempoClip->putValue(TimePos(toLmmsTick(seg.pos, scale)),
						static_cast<float>(seg.bpm), false);
			}
		}
	}

	QVector<InstrumentTrack*> tracks;
	// Per-track voice-color names: USTX stores clr expressions as an
	// index into this list (OpenUtau builds it from the singer's
	// subbank colors sorted ascending). Fall back to the loaded bank's
	// sorted colors when the list is absent.
	QVector<QStringList> trackColors;
	QVector<QMap<QString, double>> trackExprsList;
	int soloTrackIndex = -1;
	for (const auto& trackNode : root["tracks"])
	{
		const QString singer = QString::fromUtf8(yamlString(trackNode, "singer").c_str());
		const QString resampler = QString::fromUtf8(
				yamlString(trackNode["renderer_settings"], "resampler").c_str());
		const QString name = QString::fromUtf8(yamlString(trackNode, "track_name").c_str());
		const QString phonemizer = QString::fromUtf8(yamlString(trackNode, "phonemizer").c_str());
		bool trackMuted = false;
		if (trackNode["mute"] && trackNode["mute"].IsScalar())
		{
			try { trackMuted = trackNode["mute"].as<bool>(); } catch (...) {}
		}
		if (trackNode["solo"] && trackNode["solo"].IsScalar())
		{
			try { if (trackNode["solo"].as<bool>()) soloTrackIndex = (int)tracks.size(); } catch (...) {}
		}
		auto* track = createUtauTrack(tc, name.isEmpty() ? singer : name,
				singer, resampler, ustxDir, phonemizer, QString(), trackMuted,
				yamlDouble(trackNode, "volume"), yamlDouble(trackNode, "pan"));
		tracks.push_back(track);

		QStringList colors;
		if (trackNode["voice_color_names"] && trackNode["voice_color_names"].IsSequence())
		{
			for (const auto& c : trackNode["voice_color_names"])
			{
				try { colors.append(QString::fromUtf8(c.as<std::string>().c_str())); }
				catch (...) { colors.append(QString()); }
			}
		}
		if (colors.isEmpty() && track && track->instrument())
		{
			colors = track->instrument()->supportedVoiceColors();
			colors.sort();
		}
		trackColors.push_back(colors);

		// Track-level clr expression = track default voice color.
		if (track && track->instrument() && !colors.isEmpty() &&
				trackNode["track_expressions"] && trackNode["track_expressions"].IsSequence())
		{
			for (const auto& expr : trackNode["track_expressions"])
			{
				if (yamlString(expr, "abbr") == "clr")
				{
					const int idx = yamlInt(expr, "value", 0);
					if (idx >= 0 && idx < colors.size())
					{
						QMetaObject::invokeMethod(track->instrument(),
								"setDefaultVoiceColorSlot", Qt::DirectConnection,
								Q_ARG(QString, colors[idx]));
					}
					break;
				}
			}
		}

		// Track-level expression defaults (phoneme > track resolution).
		QMap<QString, double> trackExprs;
		if (trackNode["track_expressions"] && trackNode["track_expressions"].IsSequence())
		{
			for (const auto& expr : trackNode["track_expressions"])
			{
				const std::string ab = yamlString(expr, "abbr");
				if (!ab.empty())
					trackExprs.insert(QString::fromUtf8(ab.c_str()), yamlDouble(expr, "value"));
			}
		}
		trackExprsList.push_back(trackExprs);
	}

	if (soloTrackIndex >= 0 && soloTrackIndex < tracks.size() && tracks[soloTrackIndex])
	{
		qWarning("[UST-IMPORT] solo track %d: applying LMMS solo", soloTrackIndex);
		tracks[soloTrackIndex]->toggleSolo();
	}

	int noteCount = 0;
	int coloredCount = 0;
	int exprCount = 0;

	auto applyExpression = [](Note& note, const QString& abbr, double value) {
		auto clampd = [](double v, double lo, double hi) { return std::clamp(v, lo, hi); };
		if (abbr == QStringLiteral("vel"))
			note.setExprVel((float)clampd(value, 0, 200));
		else if (abbr == QStringLiteral("vol"))
			note.setExprVol((float)clampd(value, 0, 200));
		else if (abbr == QStringLiteral("atk"))
			note.setExprAtk((float)clampd(value, 0, 200));
		else if (abbr == QStringLiteral("dec"))
			note.setExprDec((float)clampd(value, 0, 100));
		else if (abbr == QStringLiteral("norm"))
			note.setExprNorm((float)clampd(value, 0, 100));
		else if (abbr == QStringLiteral("mod"))
			note.setExprMod((float)clampd(value, 0, 100));
		else if (abbr == QStringLiteral("mod+"))
			note.setExprModp((float)clampd(value, 0, 100));
		else if (abbr == QStringLiteral("gen"))
			note.setExprGen((int)std::lround(clampd(value, -100, 100)));
		else if (abbr == QStringLiteral("bre"))
			note.setExprBre((int)std::lround(clampd(value, 0, 100)));
		else if (abbr == QStringLiteral("lpf"))
			note.setExprLpf((int)std::lround(clampd(value, 0, 100)));
		else if (abbr == QStringLiteral("shft"))
			note.setToneShift((int)std::lround(clampd(value, -36, 36)));
		else if (abbr == QStringLiteral("alt"))
			note.setAlternate((int)std::lround(clampd(value, 0, 16)));
		else if (abbr == QStringLiteral("dir"))
			note.setDirect(value != 0);
		// clr handled via voice_color_names; eng/xsyc not modeled.
	};

	if (root["voice_parts"] && root["voice_parts"].IsSequence())
	{
		for (const auto& part : root["voice_parts"])
		{
			const int trackNo = yamlInt(part, "track_no", -1);
			if (trackNo < 0 || trackNo >= tracks.size() || !tracks[trackNo])
				continue;
			const double partPosUst = yamlDouble(part, "position");
			const int partPos = toLmmsTick(partPosUst, scale);
			auto* clip = dynamic_cast<MidiClip*>(tracks[trackNo]->createClip(TimePos(partPos)));
			if (!clip || !part["notes"] || !part["notes"].IsSequence())
				continue;

			// Part expression curves (pitd baked into detuning below;
			// dyn folded into per-note VOL at the note midpoint).
			SimpleCurve pitdCurve, dynCurve;
			if (part["curves"] && part["curves"].IsSequence())
			{
				for (const auto& curveNode : part["curves"])
				{
					const std::string ab = yamlString(curveNode, "abbr");
					SimpleCurve curve;
					curve.present = true;
					for (const auto& xNode : curveNode["xs"])
					{
						try { curve.xs.append(xNode.as<double>()); } catch (...) {}
					}
					for (const auto& yNode : curveNode["ys"])
					{
						try { curve.ys.append(yNode.as<double>()); } catch (...) {}
					}
					if (curve.xs.size() != curve.ys.size())
						continue;
					if (ab == "pitd")
					{
						pitdCurve = curve;
						// Stored as a part curve (engine-evaluated), not baked.
						if (auto* instrument = tracks[trackNo]->instrument())
						{
							const int total = curve.xs.size();
							const int stride = std::max(1, total / 12000);
							QStringList pts;
							for (int i = 0; i < total; i += stride)
							{
								const int tick = toLmmsTick(partPosUst + curve.xs[i], scale);
								pts.append(QStringLiteral("%1:%2")
												.arg(tick)
												.arg(curve.ys[i], 0, 'g', 6));
							}
							QMetaObject::invokeMethod(instrument, "setPartCurveSlot",
									Qt::DirectConnection,
									Q_ARG(QString, QStringLiteral("pitd")),
									Q_ARG(QString, pts.join(QLatin1Char(','))));
						}
					}
					else if (ab == "dyn")
					{
						// NOTE: outside the curve's x-range UCurve.Sample
						// returns the descriptor default (0), NOT the min.
						// The min->0-gain conversion applies only to actual
						// data points equal to -240 (handled at fold time).
						dynCurve = curve;
					}
					else if (ab == "genc" || ab == "brec" || ab == "tenc" || ab == "voic")
					{
						if (auto* instrument = tracks[trackNo]->instrument())
						{
							const int total = curve.xs.size();
							const int stride = std::max(1, total / 2000);
							QStringList pts;
							for (int i = 0; i < total; i += stride)
							{
								const int tick = toLmmsTick(partPosUst + curve.xs[i], scale);
								pts.append(QStringLiteral("%1:%2")
												.arg(tick)
												.arg(curve.ys[i], 0, 'g', 6));
							}
							QMetaObject::invokeMethod(instrument, "setPartCurveSlot",
									Qt::DirectConnection,
									Q_ARG(QString, QString::fromUtf8(ab.c_str())),
									Q_ARG(QString, pts.join(QLatin1Char(','))));
						}
					}
				}
			}

			double prevAdjTone = 0;
			double prevEndUst = 0;
			bool hasPrev = false;

			for (const auto& noteNode : part["notes"])
			{
				const double ustPos = yamlDouble(noteNode, "position");
				const double ustDur = yamlDouble(noteNode, "duration", 480);
				int pos = 0;
				int dur = 0;
				{
					const int absStart = toLmmsTick(partPosUst + ustPos, scale);
					int absEnd = toLmmsTick(partPosUst + ustPos + std::max(0.0, ustDur), scale);
					if (absEnd <= absStart)
						absEnd = absStart + 1;
					pos = absStart - partPos;
					dur = absEnd - absStart;
				}
				const int tone = yamlInt(noteNode, "tone", 60);
				const double tuningCents = yamlDouble(noteNode, "tuning");
				Note note(TimePos(dur), TimePos(pos), tone, 100, 0);
				QString lyric = QString::fromUtf8(yamlString(noteNode, "lyric").c_str());
				if (lyric == QStringLiteral("..."))
					lyric = QStringLiteral("+"); // legacy extender spelling
				if (!lyric.isEmpty())
					note.setLyric(lyric);

				// Expressions: track defaults, overridden by the main
				// phoneme's (index 0) phoneme_expressions.
				QMap<QString, double> effExprs;
				if (trackNo < trackExprsList.size())
					effExprs = trackExprsList[trackNo];
				if (noteNode["phoneme_expressions"] &&
						noteNode["phoneme_expressions"].IsSequence())
				{
					for (const auto& expr : noteNode["phoneme_expressions"])
					{
						if (yamlInt(expr, "index", 0) == 0)
						{
							const std::string ab = yamlString(expr, "abbr");
							if (!ab.empty())
								effExprs.insert(QString::fromUtf8(ab.c_str()), yamlDouble(expr, "value"));
						}
					}
				}
				bool appliedAny = false;
				for (auto it = effExprs.constBegin(); it != effExprs.constEnd(); ++it)
				{
					if (it.key() == QStringLiteral("clr"))
						continue;
					applyExpression(note, it.key(), it.value());
					appliedAny = true;
				}
				if (appliedAny)
					++exprCount;

				// Voice color: phoneme_expressions clr (index 0 = main
				// phoneme) is an index into the track's color list.
				if (noteNode["phoneme_expressions"] &&
						noteNode["phoneme_expressions"].IsSequence() &&
						trackNo < trackColors.size())
				{
					int bestIndex = -1;
					int clrValue = -1;
					for (const auto& expr : noteNode["phoneme_expressions"])
					{
						if (yamlString(expr, "abbr") == "clr")
						{
							const int idx = yamlInt(expr, "index", 0);
							if (bestIndex < 0 || idx < bestIndex)
							{
								bestIndex = idx;
								clrValue = yamlInt(expr, "value", -1);
							}
						}
					}
					const QStringList& colors = trackColors[trackNo];
					if (clrValue >= 0 && clrValue < colors.size())
					{
						note.setVoiceColor(colors[clrValue]);
						++coloredCount;
					}
				}

				// Phoneme overrides per index (0 main, 1 trailing VC, 2 preC).
				if (noteNode["phoneme_overrides"] &&
						noteNode["phoneme_overrides"].IsSequence())
				{
					for (const auto& ovr : noteNode["phoneme_overrides"])
					{
						const int oi = std::clamp(yamlInt(ovr, "index", 0), 0, 2);
						auto& target = note.phonemeOverride(oi);
						const std::string alias = yamlString(ovr, "phoneme");
						if (!alias.empty())
							target.alias = QString::fromUtf8(alias.c_str());
						if (ovr["offset"] && ovr["offset"].IsScalar())
							target.offsetTicks = (float)yamlDouble(ovr, "offset");
						if (ovr["preutter_delta"] && ovr["preutter_delta"].IsScalar())
							target.preutterDelta = (float)yamlDouble(ovr, "preutter_delta");
						if (ovr["overlap_delta"] && ovr["overlap_delta"].IsScalar())
							target.overlapDelta = (float)yamlDouble(ovr, "overlap_delta");
						if (ovr["attack_time_delta"] && ovr["attack_time_delta"].IsScalar())
							target.attackDelta = (float)yamlDouble(ovr, "attack_time_delta");
						if (ovr["release_time_delta"] && ovr["release_time_delta"].IsScalar())
							target.releaseDelta = (float)yamlDouble(ovr, "release_time_delta");
					}
				}

				// dyn curve -> per-note VOL factor at the note midpoint.
				if (dynCurve.present)
				{
					const double dynVal = dynCurve.sample(ustPos + ustDur / 2);
					const double lin = dynVal <= -240 ? 0.0 : std::pow(10.0, (dynVal * 0.1) / 20.0);
					const double vol = note.exprVol() >= 0 ? note.exprVol() : 100.0;
					note.setExprVol((float)std::clamp(vol * lin, 0.0, 400.0));
				}

				// Pitch: points (x ms rel. note) + vibrato + tuning,
				// stored on the note (see below); PITD stays a part curve.
				QVector<PitchCurvePoint> pitchPoints;
				bool snapFirst = true;
				if (noteNode["pitch"] && noteNode["pitch"]["data"] &&
						noteNode["pitch"]["data"].IsSequence())
				{
					if (noteNode["pitch"]["snap_first"] &&
							noteNode["pitch"]["snap_first"].IsScalar())
					{
						try { snapFirst = noteNode["pitch"]["snap_first"].as<bool>(); } catch (...) {}
					}
					for (const auto& pt : noteNode["pitch"]["data"])
					{
						PitchCurvePoint p;
						p.xMs = yamlDouble(pt, "x");
						p.yCents = yamlDouble(pt, "y") * 10.0;
						const std::string shapeStr = yamlString(pt, "shape");
						p.shape = shapeStr == "sp" ? 'p'
								: (shapeStr.empty() || shapeStr == "io") ? 's'
								: shapeStr[0];
						pitchPoints.push_back(p);
					}
				}
				// Vibrato is stored on the note (engine-applied, like OU),
				// not baked into detuning.
				if (noteNode["vibrato"] && noteNode["vibrato"].IsMap())
				{
					const auto& vNode = noteNode["vibrato"];
					auto cl = [](double v, double lo, double hi) { return (float)std::clamp(v, lo, hi); };
					const float vibIn = cl(yamlDouble(vNode, "in", 10), 0, 100);
					const float vibOut = std::min(cl(yamlDouble(vNode, "out", 10), 0, 100), 100 - vibIn);
					note.setVibLength(cl(yamlDouble(vNode, "length", 0), 0, 100));
					note.setVibPeriod(cl(yamlDouble(vNode, "period", 175), 5, 500));
					note.setVibDepth(cl(yamlDouble(vNode, "depth", 25), 5, 200));
					note.setVibIn(vibIn);
					note.setVibOut(vibOut);
					note.setVibShift(cl(yamlDouble(vNode, "shift", 0), 0, 100));
					note.setVibDrift(cl(yamlDouble(vNode, "drift", 0), -100, 100));
					note.setVibVolLink(cl(yamlDouble(vNode, "vol_link", 0), -100, 100));
				}
				// Pitch points + tuning are stored on the note and
				// evaluated by the engine (editable in the pitch lane).
				note.setTuningCents((float)tuningCents);
				if (!pitchPoints.isEmpty())
				{
					QVector<Note::PitchPoint> pts;
					pts.reserve(pitchPoints.size());
					for (const auto& p : pitchPoints)
						pts.push_back({(float)p.xMs, (float)(p.yCents / 10.0), p.shape});
					note.setPitchPoints(pts);
					note.setPitchSnapFirst(snapFirst);
				}
				const double currAdjTone = tone + tuningCents / 100.0;
				prevAdjTone = currAdjTone;
				prevEndUst = ustPos + ustDur;
				hasPrev = true;

				clip->addNote(note, false);
				++noteCount;
			}
		}
	}

	qWarning("[UST-IMPORT] %s: %d track(s), %d note(s) imported (%d with voice color, %d with expressions)",
			qPrintable(path), (int)tracks.size(), noteCount, coloredCount, exprCount);
	return noteCount > 0 || !tracks.isEmpty();
}

bool UstImport::importUst(TrackContainer* tc, const QString& path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly))
		return false;
	const QString text = decodeText(file.readAll());

	double tempo = 120.0;
	QString voiceDir;
	QString projectName;
	QString tool2;
	int tempoSegments = 0;
	struct RawNote
	{
		int pos = 0, dur = 480, tone = 60;
		int velocity = -1, intensity = -1, modulation = -1;
		double noteTempo = 0;
		QString lyric, flags, pbs, pbw, pby, pbm, vbr;
	};
	QVector<RawNote> rawNotes;
	int cursor = 0;
	int currentIndex = -1;

	for (const auto& rawLine : text.split('\n'))
	{
		const QString line = rawLine.trimmed();
		if (line.startsWith('[') && line.endsWith(']'))
		{
			if (line.compare(QStringLiteral("[#SETTING]"), Qt::CaseInsensitive) == 0)
			{
				currentIndex = -1;
				continue;
			}
			bool ok = false;
			const int index = line.mid(2, line.length() - 3).toInt(&ok);
			if (ok && index >= 0)
			{
				if (!rawNotes.isEmpty())
					cursor += rawNotes.last().dur;
				rawNotes.push_back(RawNote{});
				rawNotes.last().pos = cursor;
				currentIndex = rawNotes.size() - 1;
			}
			else
			{
				currentIndex = -1;
			}
			continue;
		}
		const int eq = line.indexOf('=');
		if (eq < 0)
			continue;
		const QString param = line.left(eq).trimmed();
		const QString value = line.mid(eq + 1).trimmed();
		if (param.compare(QStringLiteral("Tempo"), Qt::CaseInsensitive) == 0)
		{
			bool ok = false;
			const double t = value.toDouble(&ok);
			if (ok && t > 0)
			{
				if (currentIndex >= 0)
				{
					rawNotes[currentIndex].noteTempo = t;
					++tempoSegments;
				}
				else
					tempo = t;
			}
		}
		else if (param.compare(QStringLiteral("VoiceDir"), Qt::CaseInsensitive) == 0)
		{
			voiceDir = value;
		}
		else if (param.compare(QStringLiteral("ProjectName"), Qt::CaseInsensitive) == 0)
		{
			projectName = value;
		}
		else if (param.compare(QStringLiteral("Tool2"), Qt::CaseInsensitive) == 0)
		{
			tool2 = value.toLower();
		}
		else if (currentIndex >= 0)
		{
			RawNote& current = rawNotes[currentIndex];
			if (param.compare(QStringLiteral("Length"), Qt::CaseInsensitive) == 0)
				current.dur = value.toInt();
			else if (param.compare(QStringLiteral("NoteNum"), Qt::CaseInsensitive) == 0)
				current.tone = value.toInt();
			else if (param.compare(QStringLiteral("Lyric"), Qt::CaseInsensitive) == 0)
				current.lyric = value;
			else if (param.compare(QStringLiteral("Velocity"), Qt::CaseInsensitive) == 0)
				current.velocity = value.toInt();
			else if (param.compare(QStringLiteral("Intensity"), Qt::CaseInsensitive) == 0)
				current.intensity = value.toInt();
			else if (param.compare(QStringLiteral("Modulation"), Qt::CaseInsensitive) == 0)
				current.modulation = value.toInt();
			else if (param.compare(QStringLiteral("Flags"), Qt::CaseInsensitive) == 0)
				current.flags = value;
			else if (param.compare(QStringLiteral("PBS"), Qt::CaseInsensitive) == 0)
				current.pbs = value;
			else if (param.compare(QStringLiteral("PBW"), Qt::CaseInsensitive) == 0)
				current.pbw = value;
			else if (param.compare(QStringLiteral("PBY"), Qt::CaseInsensitive) == 0)
				current.pby = value;
			else if (param.compare(QStringLiteral("PBM"), Qt::CaseInsensitive) == 0)
				current.pbm = value;
			else if (param.compare(QStringLiteral("VBR"), Qt::CaseInsensitive) == 0)
				current.vbr = value;
		}
	}

	// Resolve the voicebank: VoiceDir may be an absolute path, a folder
	// name under a Singers root, or missing entirely.
	QString bankFolder;
	if (!voiceDir.isEmpty())
	{
		const QString candidate = QDir(voiceDir).isAbsolute()
				? voiceDir
				: QDir(QFileInfo(path).absolutePath()).filePath(voiceDir);
		bankFolder = QDir(candidate).exists() ? candidate
				: resolveSingerFolder(QFileInfo(voiceDir).fileName(), QFileInfo(path).absolutePath());
	}

	if (auto* song = Engine::getSong())
		song->tempoModel().setValue((int)std::lround(tempo));
	const double scale = lmmsTicksPerUstTick();
	const QString ustxDir = QFileInfo(path).absolutePath();
	auto* track = createUtauTrack(tc, projectName,
			bankFolder.isEmpty() ? QString() : QFileInfo(bankFolder).fileName(),
			QString(), ustxDir, QString(), bankFolder);
	if (!track)
		return false;
	auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos(0)));
	if (!clip)
		return false;
	if (tempoSegments > 0)
	{
		qWarning("[UST-IMPORT] %d per-note tempo change(s): writing tempo automation", tempoSegments);
		if (auto* song = Engine::getSong())
		{
			auto* tempoClip = AutomationClip::globalAutomationClip(&song->tempoModel());
			tempoClip->clear();
			tempoClip->putValue(TimePos(0), static_cast<float>(tempo), false);
			for (const auto& rn : rawNotes)
			{
				if (rn.noteTempo > 0)
					tempoClip->putValue(TimePos(toLmmsTick(rn.pos, scale)),
							static_cast<float>(rn.noteTempo), false);
			}
		}
	}

	int noteCount = 0;
	double prevAdjTone = 0;
	int prevEndUst = -1;
	bool hasPrev = false;
	const double msPerTick = 60000.0 / tempo / kUstTicksPerQuarter;
	for (const auto& rn : rawNotes)
	{
		QString lyric = rn.lyric.trimmed();
		if (lyric.compare(QStringLiteral("R"), Qt::CaseInsensitive) == 0 || lyric == QLatin1Char('?'))
			continue;
		if (lyric == QStringLiteral("..."))
			lyric = QStringLiteral("+");
		else if (lyric.startsWith(QLatin1Char('!')))
			lyric = QLatin1Char('[') + lyric.mid(1) + QLatin1Char(']'); // !hint form

		const int vol = rn.velocity >= 0 ? std::clamp(rn.velocity, 0, 200) : 100;
		int notePos = 0;
		int noteDur = 0;
		ustRangeToLmmsTicks(rn.pos, rn.dur, scale, notePos, noteDur);
		Note note(TimePos(noteDur),
				TimePos(notePos), rn.tone, vol, 0);
		if (!lyric.isEmpty())
			note.setLyric(lyric);
		if (rn.velocity >= 0)
			note.setExprVel((float)vol);
		if (rn.intensity >= 0)
			note.setExprVol((float)std::clamp(rn.intensity, 0, 200));
		if (rn.modulation >= 0)
			note.setExprMod((float)std::clamp(rn.modulation, 0, 100));

		// Flags=g/B/H/P/t... (tuning unit depends on Tool2, OU Ust.cs)
		double tuningCents = 0;
		{
			static const QRegularExpression flagRe(QStringLiteral("([A-Za-z]+)(-?\\d+)"));
			auto it = flagRe.globalMatch(rn.flags);
			const bool classicTool2 = tool2.startsWith(QStringLiteral("resampler")) ||
					tool2.startsWith(QStringLiteral("doppeltler")) ||
					tool2.startsWith(QStringLiteral("f2resamp")) ||
					tool2.startsWith(QStringLiteral("moresampler"));
			while (it.hasNext())
			{
				const auto m = it.next();
				const QString key = m.captured(1);
				const int val = m.captured(2).toInt();
				if (key == QStringLiteral("t"))
					tuningCents = classicTool2 ? val : val * 10.0;
				else if (key == QStringLiteral("g"))
					note.setExprGen(std::clamp(val, -100, 100));
				else if (key == QStringLiteral("B"))
					note.setExprBre(std::clamp(val, 0, 100));
				else if (key == QStringLiteral("H"))
					note.setExprLpf(std::clamp(val, 0, 100));
				else if (key == QStringLiteral("P"))
					note.setExprNorm((float)std::clamp(val, 0, 100));
			}
		}

		// Pitch bend PBS/PBW/PBY/PBM -> OU pitch points (x ms, y 0.1 st)
		QVector<PitchCurvePoint> pitchPoints;
		if (!rn.pbs.isEmpty() || !rn.pbw.isEmpty())
		{
			auto parseFloats = [](const QString& s) {
				QVector<double> out;
				for (const auto& part : s.split(QLatin1Char(',')))
				{
					bool ok = false;
					const double v = part.trimmed().toDouble(&ok);
					out.push_back(ok ? v : 0);
				}
				return out;
			};
			double startX = 0, startY = 0;
			if (!rn.pbs.isEmpty())
			{
				QString pbs = rn.pbs;
				if (!pbs.contains(QLatin1Char(';')))
					pbs.replace(QLatin1Char(','), QLatin1Char(';'));
				const QStringList parts = pbs.split(QLatin1Char(';'));
				if (parts.size() >= 1)
					startX = parts[0].trimmed().toDouble();
				if (parts.size() >= 2)
					startY = parts[1].trimmed().toDouble();
			}
			pitchPoints.push_back({startX, startY * 10.0, 's'});
			const QVector<double> widths = rn.pbw.isEmpty() ? QVector<double>{} : parseFloats(rn.pbw);
			const QVector<double> ys = rn.pby.isEmpty() ? QVector<double>{} : parseFloats(rn.pby);
			double x = startX;
			for (int wi = 0; wi < widths.size(); ++wi)
			{
				x += widths[wi];
				const double y = wi < ys.size() ? ys[wi] * 10.0 : 0;
				pitchPoints.push_back({x, y, 's'});
			}
			if (!rn.pbm.isEmpty())
			{
				const QStringList shapes = rn.pbm.split(QLatin1Char(','));
				for (int si = 0; si < shapes.size() && si < pitchPoints.size(); ++si)
				{
					const QString s = shapes[si].trimmed();
					pitchPoints[si].shape = s == QStringLiteral("r") ? 'o'
							: s == QStringLiteral("s") ? 'l'
							: s == QStringLiteral("j") ? 'i' : 's';
				}
			}
			if (pitchPoints.size() <= 1)
				pitchPoints.clear(); // OU keeps pitch only with >1 points
		}

		if (!rn.vbr.isEmpty())
		{
			const QStringList args = rn.vbr.split(QLatin1Char(','));
			auto argF = [&args](int idx, float def) {
				return idx < args.size() ? (float)args[idx].trimmed().toDouble() : def;
			};
			auto cl = [](float v, float lo, float hi) { return std::clamp(v, lo, hi); };
			const float vibIn = cl(argF(3, 10), 0, 100);
			const float vibOut = std::min(cl(argF(4, 10), 0, 100), 100 - vibIn);
			note.setVibLength(cl(argF(0, 0), 0, 100));
			note.setVibPeriod(cl(argF(1, 175), 5, 500));
			note.setVibDepth(cl(argF(2, 25), 5, 200));
			note.setVibIn(vibIn);
			note.setVibOut(vibOut);
			note.setVibShift(cl(argF(5, 0), 0, 100));
			note.setVibDrift(cl(argF(6, 0), -100, 100));
		}

		note.setTuningCents((float)tuningCents);
		if (!pitchPoints.isEmpty())
		{
			QVector<Note::PitchPoint> pts;
			pts.reserve(pitchPoints.size());
			for (const auto& p : pitchPoints)
				pts.push_back({(float)p.xMs, (float)(p.yCents / 10.0), p.shape});
			note.setPitchPoints(pts);
			// OU disables snapFirst after a gap in classic UST import.
			note.setPitchSnapFirst(hasPrev && prevEndUst == rn.pos);
		}
		const double currAdjTone = rn.tone + tuningCents / 100.0;
		prevAdjTone = currAdjTone;
		prevEndUst = rn.pos + rn.dur;
		hasPrev = true;

		clip->addNote(note, false);
		++noteCount;
	}
	qWarning("[UST-IMPORT] %s: %d note(s) imported", qPrintable(path), noteCount);
	return noteCount > 0;
}

} // namespace lmms
