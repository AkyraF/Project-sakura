/*
 * UstxExport.cpp - export active UTAU tracks to an OpenUtau .ustx project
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

#include "SingingExport.h"

#include <QByteArray>
#include <QDir>
#include <QDomDocument>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

#include "Clip.h"
#include "Engine.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "Note.h"
#include "PathUtil.h"
#include "Song.h"
#include "Track.h"

namespace lmms::SingingExport
{

namespace
{

constexpr double kUstxTicksPerQuarter = 480.0;
// LMMS always stores 48 ticks per quarter note (192 per 4/4 bar),
// independent of time signature; 480 / 48 = exact 10x conversion.
constexpr double kLmmsTicksPerQuarter = 48.0;
constexpr const char* kUstxVersion = "0.9.1";

struct InstrumentSettings
{
	QString bank;
	QString defaultLyric = QStringLiteral("a");
	QString defaultColor;
	QString externalResampler;
	QString resamplerFlags;
	int engine = 0;
	int phonemizer = 0;
	int portamentoMode = 0;
	QMap<QString, QMap<double, double>> partCurves;
};

bool readInstrumentSettings(InstrumentTrack* track, const QString& expectedType,
			InstrumentSettings& out)
{
	if (track == nullptr || track->instrument() == nullptr)
	{
		return false;
	}
	if (QString::fromUtf8(track->instrument()->descriptor()->name) != expectedType)
	{
		return false;
	}

	QDomDocument doc;
	QDomElement wrapper = doc.createElement(QStringLiteral("instrument"));
	const QDomElement el = track->instrument()->saveState(doc, wrapper);
	if (el.isNull())
	{
		return false;
	}

	out.bank = el.attribute(QStringLiteral("bank"));
	out.defaultLyric = el.attribute(QStringLiteral("defaultlyric"));
	if (out.defaultLyric.trimmed().isEmpty())
	{
		out.defaultLyric = QStringLiteral("a");
	}
	out.defaultColor = el.attribute(QStringLiteral("defaultcolor"));
	out.externalResampler = el.attribute(QStringLiteral("externalresampler"));
	out.resamplerFlags = el.attribute(QStringLiteral("resamplerflags"));
	out.engine = el.attribute(QStringLiteral("engine"), QStringLiteral("0")).toInt();
	out.phonemizer = el.attribute(QStringLiteral("phonemizer"), QStringLiteral("0")).toInt();
	out.portamentoMode = el.attribute(QStringLiteral("portamentomode"), QStringLiteral("0")).toInt();

	for (QDomElement pc = el.firstChildElement(QStringLiteral("partcurve"));
			!pc.isNull(); pc = pc.nextSiblingElement(QStringLiteral("partcurve")))
	{
		const QString abbr = pc.attribute(QStringLiteral("abbr"));
		const QString points = pc.attribute(QStringLiteral("points"));
		if (abbr.isEmpty() || points.isEmpty())
		{
			continue;
		}
		auto& curve = out.partCurves[abbr];
		for (const QString& pair : points.split(QLatin1Char(','), Qt::SkipEmptyParts))
		{
			const int colon = pair.indexOf(QLatin1Char(':'));
			if (colon <= 0)
			{
				continue;
			}
			bool okX = false, okY = false;
			const double x = pair.left(colon).toDouble(&okX);
			const double y = pair.mid(colon + 1).toDouble(&okY);
			if (okX && okY)
			{
				curve[x] = y;
			}
		}
	}
	return true;
}

QString fmtNum(double v, int maxDecimals = 6)
{
	if (!std::isfinite(v))
	{
		return QStringLiteral("0");
	}
	if (std::abs(v - std::round(v)) < 1e-9 && std::abs(v) < 1e15)
	{
		return QString::number(static_cast<qint64>(std::llround(v)));
	}
	QString s = QString::number(v, 'f', maxDecimals);
	while (s.contains(QLatin1Char('.')) && s.endsWith(QLatin1Char('0')))
	{
		s.chop(1);
	}
	if (s.endsWith(QLatin1Char('.')))
	{
		s.chop(1);
	}
	if (s == QStringLiteral("-0"))
	{
		s = QStringLiteral("0");
	}
	return s;
}

QString yamlQuote(const QString& value)
{
	QString out;
	out.reserve(value.size() + 2);
	out += QLatin1Char('"');
	for (const QChar c : value)
	{
		const ushort u = c.unicode();
		switch (u)
		{
			case '\\': out += QStringLiteral("\\\\"); break;
			case '"': out += QStringLiteral("\\\""); break;
			case '\n': out += QStringLiteral("\\n"); break;
			case '\r': out += QStringLiteral("\\r"); break;
			case '\t': out += QStringLiteral("\\t"); break;
			default:
				if (u < 0x20 || u == 0x7f)
				{
					out += QStringLiteral("\\u%1").arg(u, 4, 16, QLatin1Char('0'));
				}
				else
				{
					out += c;
				}
				break;
		}
	}
	out += QLatin1Char('"');
	return out;
}

QString utauPhonemizerClassName(int code)
{
	switch (code)
	{
		case 0: return QStringLiteral("OpenUtau.Plugin.Builtin.JapaneseVCVPhonemizer");
		case 1: return QStringLiteral("OpenUtau.Plugin.Builtin.JapanesePresampPhonemizer");
		case 2: return QStringLiteral("OpenUtau.Plugin.Builtin.JapaneseCVVCPhonemizer");
		case 4: return QStringLiteral("OpenUtau.Plugin.Builtin.EnJaHybridPhonemizer");
		case 10: return QStringLiteral("OpenUtau.Plugin.Builtin.GermanDiphonePhonemizer");
		case 11: return QStringLiteral("OpenUtau.Plugin.Builtin.GermanVCCVPhonemizer");
		case 35: return QStringLiteral("OpenUtau.Plugin.Builtin.ArpasingPhonemizer");
		case 36: return QStringLiteral("OpenUtau.Plugin.Builtin.ArpasingPlusPhonemizer");
		case 39: return QStringLiteral("OpenUtau.Plugin.Builtin.EnglishVCCVPhonemizer");
		case 40: return QStringLiteral("OpenUtau.Plugin.Builtin.EnXSampaPhonemizer");
		case 52: return QStringLiteral("OpenUtau.Plugin.Builtin.FrenchCVVCPhonemizer");
		case 54: return QStringLiteral("OpenUtau.Plugin.Builtin.FrenchVCCVPhonemizer");
		case 55: return QStringLiteral("OpenUtau.Plugin.Builtin.ItalianCVVCPhonemizer");
		case 3:
		default: return QStringLiteral("OpenUtau.Core.DefaultPhonemizer");
	}
}

QStringList colorsFromCharacterYaml(const QString& bankFolder)
{
	QStringList colors;
	QFile yamlFile(QDir(bankFolder).filePath(QStringLiteral("character.yaml")));
	if (yamlFile.open(QIODevice::ReadOnly))
	{
		const QString text = QString::fromUtf8(yamlFile.readAll());
		auto unquote = [](QString v) {
			v = v.trimmed();
			if (v.length() >= 2 && v.startsWith(QLatin1Char('"')) && v.endsWith(QLatin1Char('"')))
			{
				v = v.mid(1, v.length() - 2);
			}
			return v;
		};
		bool inSubbanks = false;
		bool inRanges = false;
		for (const QString& rawLine : text.split(QLatin1Char('\n')))
		{
			const QString line = rawLine.trimmed();
			if (line.startsWith(QStringLiteral("subbanks:")))
			{
				inSubbanks = true;
				continue;
			}
			if (!inSubbanks)
			{
				continue;
			}
			if (line.startsWith(QStringLiteral("- color:")))
			{
				inRanges = false;
				const QString color = unquote(line.mid(8));
				if (!colors.contains(color))
				{
					colors.append(color);
				}
			}
			else if (line == QStringLiteral("tone_ranges:"))
			{
				inRanges = true;
			}
			else if (inRanges && line.startsWith(QLatin1Char('-')))
			{
				continue;
			}
			else if (!line.isEmpty() && !line.startsWith(QLatin1Char('-')) &&
					!line.startsWith(QLatin1Char('#')))
			{
				// A sibling of "subbanks:" ends the list (e.g. portrait:, version:).
				if (line.startsWith(QStringLiteral("portrait")) ||
						line.startsWith(QStringLiteral("image:")) ||
						line.startsWith(QStringLiteral("default_phonemizer")) ||
						line.startsWith(QStringLiteral("version:")) ||
						line.startsWith(QStringLiteral("author:")) ||
						line.startsWith(QStringLiteral("web:")) ||
						line.startsWith(QStringLiteral("name:")))
				{
					break;
				}
			}
		}
	}
	if (colors.isEmpty())
	{
		const QString prefixMap = QDir(bankFolder).filePath(QStringLiteral("prefix.map"));
		if (QFileInfo::exists(prefixMap))
		{
			colors.append(QString());
		}
		QDir prefixDir(QDir(bankFolder).filePath(QStringLiteral("prefix")));
		if (prefixDir.exists())
		{
			for (const QString& map : prefixDir.entryList({QStringLiteral("*.map")}, QDir::Files))
			{
				colors.append(QFileInfo(map).completeBaseName());
			}
		}
	}
	return colors;
}

// Best-effort list matching OpenUtau's sorted voice color options for a bank.
QStringList buildColorList(const InstrumentSettings& info,
			const QStringList& usedColors, const QString& bankFolder)
{
	QStringList colors;
	if (!bankFolder.isEmpty() && QDir(bankFolder).exists())
	{
		colors = colorsFromCharacterYaml(bankFolder);
	}
	if (colors.isEmpty())
	{
		// Without bank data assume the main/no-color subbank is index 0.
		colors.append(QString());
	}
	// Keep any color actually referenced by a note so nothing is lost when the
	// voicebank used a layout we could not parse (or is not present here).
	for (const QString& used : usedColors)
	{
		if (!colors.contains(used))
		{
			colors.append(used);
		}
	}
	colors.removeDuplicates();
	std::sort(colors.begin(), colors.end());
	return colors;
}

struct UstxNoteData
{
	int position = 0;
	int duration = 0;
	int tone = 60;
	QString lyric;
	QString effectiveColor;
	float volume = 100.0f;
	float exprVel = -1.0f;
	float exprVol = -1.0f;
	float exprAtk = -1.0f;
	float exprDec = -1.0f;
	float exprNorm = -1.0f;
	float exprMod = 0.0f;
	float exprModp = 0.0f;
	int exprGen = 0;
	int exprBre = 0;
	int exprLpf = 0;
	int toneShift = 0;
	int alternate = 0;
	bool direct = false;
	float tuningCents = 0.0f;
	bool snapFirst = true;
	QVector<Note::PitchPoint> pitchPoints;
	float vibLength = 0.0f;
	float vibPeriod = 175.0f;
	float vibDepth = 25.0f;
	float vibIn = 10.0f;
	float vibOut = 10.0f;
	float vibShift = 0.0f;
	float vibDrift = 0.0f;
	float vibVolLink = 0.0f;
	Note::PhonemeOverride overrides[3];
};

struct UstxCurveData
{
	QString abbr;
	QVector<int> xs;
	QVector<int> ys;
};

struct UstxPartData
{
	int position = 0;
	int duration = 0;
	QString name;
	std::vector<UstxNoteData> notes;
	std::vector<UstxCurveData> curves;
};

struct UstxTrackData
{
	QString name;
	QString singer;
	QString phonemizer;
	QString resampler;
	QStringList colors;
	double volumeDb = 0.0;
	double pan = 0.0;
	std::vector<UstxPartData> parts;
};

bool overrideIsEmpty(const Note::PhonemeOverride& o)
{
	return o.alias.isEmpty() && o.offsetTicks == 0 && o.preutterDelta == 0 &&
			o.overlapDelta == 0 && o.attackDelta == 0 && o.releaseDelta == 0;
}

QString pitchShapeName(char shape)
{
	switch (shape)
	{
		case 'p': return QStringLiteral("sp");
		case 's': return QStringLiteral("io");
		case 'i': return QStringLiteral("i");
		case 'o': return QStringLiteral("o");
		case 'l':
		default: return QStringLiteral("l");
	}
}

const QStringList& exportablePartCurves()
{
	static const QStringList curves = {
		QStringLiteral("pitd"), QStringLiteral("genc"), QStringLiteral("brec"),
		QStringLiteral("tenc"), QStringLiteral("voic"), QStringLiteral("shfc"),
		QStringLiteral("xsy")
	};
	return curves;
}

QByteArray writeUstx(const Song& song, const std::vector<UstxTrackData>& tracks,
			int bpm, int beatsPerBar, int beatUnit)
{
	QByteArray out;
	out.reserve(256 * 1024);
	auto line = [&out](const QString& text) {
		out += text.toUtf8();
		out += '\n';
	};
	auto addExpr = [](QVector<QPair<QString, double>>& list, const QString& abbr, double value) {
		list.append({abbr, value});
	};

	QString projectName = QFileInfo(song.projectFileName()).completeBaseName();
	if (projectName.isEmpty())
	{
		projectName = tracks.empty() ? QStringLiteral("Untitled") : tracks.front().name;
	}

	line(QStringLiteral("name: ") + yamlQuote(projectName));
	line(QStringLiteral("comment: \"\""));
	line(QStringLiteral("output_dir: Vocal"));
	line(QStringLiteral("cache_dir: UCache"));
	line(QStringLiteral("ustx_version: ") + yamlQuote(QString::fromLatin1(kUstxVersion)));
	line(QStringLiteral("resolution: 480"));
	line(QStringLiteral("bpm: ") + fmtNum(bpm));
	line(QStringLiteral("beat_per_bar: ") + fmtNum(beatsPerBar));
	line(QStringLiteral("beat_unit: ") + fmtNum(beatUnit));
	line(QStringLiteral("time_signatures:"));
	line(QStringLiteral("- bar_position: 0"));
	line(QStringLiteral("  beat_per_bar: ") + fmtNum(beatsPerBar));
	line(QStringLiteral("  beat_unit: ") + fmtNum(beatUnit));
	line(QStringLiteral("tempos:"));
	line(QStringLiteral("- position: 0"));
	line(QStringLiteral("  bpm: ") + fmtNum(bpm));
	line(QStringLiteral("tracks:"));
	for (const auto& track : tracks)
	{
		line(QStringLiteral("- singer: ") + yamlQuote(track.singer));
		line(QStringLiteral("  phonemizer: ") + yamlQuote(track.phonemizer));
		line(QStringLiteral("  renderer_settings:"));
		line(QStringLiteral("    renderer: CLASSIC"));
		line(QStringLiteral("    resampler: ") + yamlQuote(track.resampler));
		line(QStringLiteral("  track_name: ") + yamlQuote(track.name));
		line(QStringLiteral("  track_color: Blue"));
		line(QStringLiteral("  mute: false"));
		line(QStringLiteral("  solo: false"));
		line(QStringLiteral("  volume: ") + fmtNum(track.volumeDb, 2));
		line(QStringLiteral("  pan: ") + fmtNum(track.pan, 2));
		line(QStringLiteral("  track_expressions: []"));
		line(QStringLiteral("  voice_color_names:"));
		for (const QString& color : track.colors)
		{
			line(QStringLiteral("  - ") + yamlQuote(color));
		}
	}
	line(QStringLiteral("voice_parts:"));
	for (size_t ti = 0; ti < tracks.size(); ++ti)
	{
		const auto& track = tracks[ti];
		for (const auto& part : track.parts)
		{
			line(QStringLiteral("- name: ") + yamlQuote(part.name));
			line(QStringLiteral("  comment: \"\""));
			line(QStringLiteral("  track_no: ") + QString::number(static_cast<int>(ti)));
			line(QStringLiteral("  position: ") + QString::number(part.position));
			line(QStringLiteral("  duration: ") + QString::number(part.duration));
			line(QStringLiteral("  notes:"));
			for (const auto& note : part.notes)
			{
				line(QStringLiteral("  - position: ") + QString::number(note.position));
				line(QStringLiteral("    duration: ") + QString::number(note.duration));
				line(QStringLiteral("    tone: ") + QString::number(note.tone));
				line(QStringLiteral("    lyric: ") + yamlQuote(note.lyric));
				line(QStringLiteral("    tuning: ") + fmtNum(note.tuningCents, 4));

				QVector<QPair<QString, double>> exprs;
				const double effVel = note.exprVel >= 0 ? note.exprVel : note.volume;
				if (std::abs(effVel - 100.0) > 1e-6)
				{
					addExpr(exprs, QStringLiteral("vel"), effVel);
				}
				if (note.exprVol >= 0 && std::abs(note.exprVol - 100.0f) > 1e-6f)
				{
					addExpr(exprs, QStringLiteral("vol"), note.exprVol);
				}
				if (note.exprAtk >= 0 && std::abs(note.exprAtk - 100.0f) > 1e-6f)
				{
					addExpr(exprs, QStringLiteral("atk"), note.exprAtk);
				}
				if (note.exprDec >= 0 && std::abs(note.exprDec) > 1e-6f)
				{
					addExpr(exprs, QStringLiteral("dec"), note.exprDec);
				}
				if (note.exprNorm >= 0 && std::abs(note.exprNorm - 86.0f) > 1e-6f)
				{
					addExpr(exprs, QStringLiteral("norm"), note.exprNorm);
				}
				if (std::abs(note.exprMod) > 1e-6f)
				{
					addExpr(exprs, QStringLiteral("mod"), note.exprMod);
				}
				if (std::abs(note.exprModp) > 1e-6f)
				{
					addExpr(exprs, QStringLiteral("mod+"), note.exprModp);
				}
				if (note.exprGen != 0)
				{
					addExpr(exprs, QStringLiteral("gen"), note.exprGen);
				}
				if (note.exprBre != 0)
				{
					addExpr(exprs, QStringLiteral("bre"), note.exprBre);
				}
				if (note.exprLpf != 0)
				{
					addExpr(exprs, QStringLiteral("lpf"), note.exprLpf);
				}
				if (note.toneShift != 0)
				{
					addExpr(exprs, QStringLiteral("shft"), note.toneShift);
				}
				if (note.alternate != 0)
				{
					addExpr(exprs, QStringLiteral("alt"), note.alternate);
				}
				if (note.direct)
				{
					addExpr(exprs, QStringLiteral("dir"), 1);
				}
				if (!note.effectiveColor.isEmpty())
				{
					const int idx = track.colors.indexOf(note.effectiveColor);
					if (idx >= 0)
					{
						addExpr(exprs, QStringLiteral("clr"), idx);
					}
				}

				if (exprs.isEmpty())
				{
					line(QStringLiteral("    phoneme_expressions: []"));
				}
				else
				{
					line(QStringLiteral("    phoneme_expressions:"));
					for (const auto& expr : exprs)
					{
						line(QStringLiteral("    - index: 0"));
						line(QStringLiteral("      abbr: ") + yamlQuote(expr.first));
						line(QStringLiteral("      value: ") + fmtNum(expr.second, 4));
					}
				}

				bool hasOverrides = false;
				for (int oi = 0; oi < 3; ++oi)
				{
					if (!overrideIsEmpty(note.overrides[oi]))
					{
						hasOverrides = true;
						break;
					}
				}
				if (!hasOverrides)
				{
					line(QStringLiteral("    phoneme_overrides: []"));
				}
				else
				{
					line(QStringLiteral("    phoneme_overrides:"));
					for (int oi = 0; oi < 3; ++oi)
					{
						const auto& ovr = note.overrides[oi];
						if (overrideIsEmpty(ovr))
						{
							continue;
						}
						line(QStringLiteral("    - index: ") + QString::number(oi));
						if (!ovr.alias.isEmpty())
						{
							line(QStringLiteral("      phoneme: ") + yamlQuote(ovr.alias));
						}
						if (ovr.offsetTicks != 0)
						{
							line(QStringLiteral("      offset: ") + QString::number(static_cast<int>(std::lround(ovr.offsetTicks))));
						}
						if (ovr.preutterDelta != 0)
						{
							line(QStringLiteral("      preutter_delta: ") + fmtNum(ovr.preutterDelta, 4));
						}
						if (ovr.overlapDelta != 0)
						{
							line(QStringLiteral("      overlap_delta: ") + fmtNum(ovr.overlapDelta, 4));
						}
						if (ovr.attackDelta != 0)
						{
							line(QStringLiteral("      attack_time_delta: ") + fmtNum(ovr.attackDelta, 4));
						}
						if (ovr.releaseDelta != 0)
						{
							line(QStringLiteral("      release_time_delta: ") + fmtNum(ovr.releaseDelta, 4));
						}
					}
				}

				line(QStringLiteral("    pitch:"));
				if (note.pitchPoints.isEmpty())
				{
					line(QStringLiteral("      data: []"));
				}
				else
				{
					line(QStringLiteral("      data:"));
					for (const auto& pt : note.pitchPoints)
					{
						line(QStringLiteral("      - x: ") + fmtNum(pt.xMs, 4));
						line(QStringLiteral("        y: ") + fmtNum(pt.y, 4));
						line(QStringLiteral("        shape: ") + pitchShapeName(pt.shape));
					}
				}
				line(QStringLiteral("      snap_first: ") + (note.snapFirst ? QStringLiteral("true") : QStringLiteral("false")));

				line(QStringLiteral("    vibrato: {length: ") + fmtNum(note.vibLength, 4) +
						QStringLiteral(", period: ") + fmtNum(note.vibPeriod, 4) +
						QStringLiteral(", depth: ") + fmtNum(note.vibDepth, 4) +
						QStringLiteral(", in: ") + fmtNum(note.vibIn, 4) +
						QStringLiteral(", out: ") + fmtNum(note.vibOut, 4) +
						QStringLiteral(", shift: ") + fmtNum(note.vibShift, 4) +
						QStringLiteral(", drift: ") + fmtNum(note.vibDrift, 4) +
						QStringLiteral(", vol_link: ") + fmtNum(note.vibVolLink, 4) +
						QStringLiteral(", variation: 0, pitch_variation: 0, variation_freq: 1, variation_seed: 0}"));
			}
			if (part.curves.empty())
			{
				line(QStringLiteral("  curves: []"));
			}
			else
			{
				line(QStringLiteral("  curves:"));
				for (const auto& curve : part.curves)
				{
					line(QStringLiteral("  - abbr: ") + yamlQuote(curve.abbr));
					QStringList xs, ys;
					for (int v : curve.xs) { xs.append(QString::number(v)); }
					for (int v : curve.ys) { ys.append(QString::number(v)); }
					line(QStringLiteral("    xs: [") + xs.join(QStringLiteral(", ")) + QStringLiteral("]"));
					line(QStringLiteral("    ys: [") + ys.join(QStringLiteral(", ")) + QStringLiteral("]"));
				}
			}
		}
	}
	line(QStringLiteral("wave_parts: []"));
	return out;
}

} // namespace


bool exportUstx(Song& song, const QString& fileName, QString* errorMessage)
{
	std::vector<UstxTrackData> tracks;

	const double tickScale = kUstxTicksPerQuarter / kLmmsTicksPerQuarter;
	auto toUstxTick = [tickScale](int lmmsTick) {
		return static_cast<int>(std::lround(lmmsTick * tickScale));
	};

	for (Track* track : song.tracks())
	{
		if (track == nullptr || track->type() != Track::Type::Instrument || track->isMuted())
		{
			continue;
		}
		auto* instTrack = dynamic_cast<InstrumentTrack*>(track);
		if (instTrack == nullptr)
		{
			continue;
		}
		InstrumentSettings info;
		if (!readInstrumentSettings(instTrack, QStringLiteral("utauinstrument"), info))
		{
			continue;
		}

		UstxTrackData td;
		td.name = track->name().isEmpty() ? QStringLiteral("Track") : track->name();
		td.singer = QFileInfo(info.bank).fileName();
		td.phonemizer = utauPhonemizerClassName(info.phonemizer);
		if (info.engine == 2 && !info.externalResampler.isEmpty())
		{
			const QString resampler = QFileInfo(info.externalResampler).fileName();
			td.resampler = resampler.isEmpty() ? QStringLiteral("worldline") : resampler;
		}
		else
		{
			td.resampler = QStringLiteral("worldline");
		}
		if (instTrack->volumeModel() != nullptr)
		{
			const double pct = instTrack->volumeModel()->value();
			td.volumeDb = pct > 0.0 ? 20.0 * std::log10(pct / 100.0) : -60.0;
			td.volumeDb = std::clamp(td.volumeDb, -60.0, 24.0);
		}
		if (instTrack->panningModel() != nullptr)
		{
			td.pan = std::clamp(instTrack->panningModel()->value() / 100.0, -1.0, 1.0);
		}

		QStringList usedColors;
		std::vector<Clip*> clips = track->getClips();
		std::sort(clips.begin(), clips.end(), [](const Clip* a, const Clip* b) {
			return a->startPosition() < b->startPosition();
		});
		for (Clip* clip : clips)
		{
			auto* midiClip = dynamic_cast<MidiClip*>(clip);
			if (midiClip == nullptr || midiClip->isMuted() || midiClip->notes().empty())
			{
				continue;
			}
			UstxPartData part;
			const int clipStart = midiClip->startPosition().getTicks() +
					midiClip->startTimeOffset().getTicks();
			const int clipLength = std::max(1, midiClip->length().getTicks());
			const int clipEnd = clipStart + clipLength;
			part.position = toUstxTick(clipStart);
			part.duration = std::max(1, toUstxTick(clipLength));
			part.name = midiClip->name().isEmpty() ? td.name : midiClip->name();

			for (Note* n : midiClip->notes())
			{
				if (n == nullptr)
				{
					continue;
				}
				UstxNoteData nd;
				nd.position = toUstxTick(n->pos().getTicks());
				nd.duration = std::max(1, toUstxTick(n->length().getTicks()));
				nd.tone = n->key();
				nd.lyric = n->lyric().trimmed().isEmpty() ? info.defaultLyric : n->lyric().trimmed();
				nd.effectiveColor = n->hasVoiceColor() ? n->voiceColor() : info.defaultColor;
				if (!nd.effectiveColor.isEmpty() && !usedColors.contains(nd.effectiveColor))
				{
					usedColors.append(nd.effectiveColor);
				}
				nd.volume = static_cast<float>(n->getVolume());
				nd.exprVel = n->exprVel();
				nd.exprVol = n->exprVol();
				nd.exprAtk = n->exprAtk();
				nd.exprDec = n->exprDec();
				nd.exprNorm = n->exprNorm();
				nd.exprMod = n->exprMod();
				nd.exprModp = n->exprModp();
				nd.exprGen = n->exprGen();
				nd.exprBre = n->exprBre();
				nd.exprLpf = n->exprLpf();
				nd.toneShift = n->toneShift();
				nd.alternate = n->alternate();
				nd.direct = n->direct();
				nd.tuningCents = n->tuningCents();
				nd.snapFirst = n->pitchSnapFirst();
				nd.pitchPoints = n->pitchPoints();
				nd.vibLength = n->vibLength();
				nd.vibPeriod = n->vibPeriod();
				nd.vibDepth = n->vibDepth();
				nd.vibIn = n->vibIn();
				nd.vibOut = n->vibOut();
				nd.vibShift = n->vibShift();
				nd.vibDrift = n->vibDrift();
				nd.vibVolLink = n->vibVolLink();
				for (int oi = 0; oi < 3; ++oi)
				{
					nd.overrides[oi] = n->phonemeOverride(oi);
				}
				part.notes.push_back(std::move(nd));
			}
			std::sort(part.notes.begin(), part.notes.end(), [](const UstxNoteData& a, const UstxNoteData& b) {
				if (a.position != b.position) { return a.position < b.position; }
				return a.tone < b.tone;
			});

			for (const QString& abbr : exportablePartCurves())
			{
				const auto curveIt = info.partCurves.constFind(abbr);
				if (curveIt == info.partCurves.constEnd())
				{
					continue;
				}
				UstxCurveData cd;
				cd.abbr = abbr;
				for (auto it = curveIt->constBegin(); it != curveIt->constEnd(); ++it)
				{
					const double tick = it.key();
					if (tick < clipStart - 0.5 || tick > clipEnd + 0.5)
					{
						continue;
					}
					cd.xs.append(std::max(0, toUstxTick(static_cast<int>(std::lround(tick)) - clipStart)));
					cd.ys.append(static_cast<int>(std::lround(it.value())));
				}
				if (!cd.xs.isEmpty())
				{
					part.curves.push_back(std::move(cd));
				}
			}

			td.parts.push_back(std::move(part));
		}

		if (td.parts.empty())
		{
			continue;
		}

		const QString bankFolder = info.bank.isEmpty() ? QString()
				: PathUtil::toAbsolute(info.bank);
		td.colors = buildColorList(info, usedColors, bankFolder);
		tracks.push_back(std::move(td));
	}

	if (tracks.empty())
	{
		if (errorMessage != nullptr)
		{
			*errorMessage = QStringLiteral("No active UTAU tracks with notes to export.");
		}
		return false;
	}

	int beatsPerBar = 4;
	int beatUnit = 4;
	auto& meter = song.getTimeSigModel();
	if (meter.numeratorModel().value() > 0) { beatsPerBar = meter.numeratorModel().value(); }
	if (meter.denominatorModel().value() > 0) { beatUnit = meter.denominatorModel().value(); }
	const int bpm = song.getTempo();

	const QByteArray data = writeUstx(song, tracks, bpm, beatsPerBar, beatUnit);
	QFile file(fileName);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorMessage != nullptr)
		{
			*errorMessage = QStringLiteral("Could not open %1 for writing.").arg(fileName);
		}
		return false;
	}
	const qint64 written = file.write(data);
	file.close();
	if (written != data.size())
	{
		if (errorMessage != nullptr)
		{
			*errorMessage = QStringLiteral("Could not write %1.").arg(fileName);
		}
		return false;
	}
	return true;
}

} // namespace lmms::SingingExport
