/*
 * VocaloidExport.cpp - export active VOCALOID4 tracks to a .vsqx project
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
#include <QStringList>
#include <QXmlStreamWriter>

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

constexpr int kVsqxTicksPerQuarter = 480;
// LMMS always stores 48 ticks per quarter note (192 per 4/4 bar),
// independent of time signature; 480 / 48 = exact 10x conversion.
constexpr double kLmmsTicksPerQuarter = 48.0;
constexpr int kVsqxPreMeasure = 1;

struct InstrumentSettings
{
	QString bank;
	QString defaultLyric = QStringLiteral("a");
	QString defaultColor;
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

struct VocaloidStyleInfo
{
	QString color;
	QString id;
	QString fileName;
};

// Mirrors the style folder discovery in VocaloidInstrument: each style folder
// holds a .ddi/.ddb pair; its color is the .ddi basename minus the shared
// bank prefix and the optional "_EVEC" suffix.
QVector<VocaloidStyleInfo> scanVocaloidStyles(const QString& bankFolder)
{
	QVector<VocaloidStyleInfo> styles;
	QStringList bases;
	if (bankFolder.isEmpty() || !QDir(bankFolder).exists())
	{
		return styles;
	}
	const QDir folder(bankFolder);
	for (const QString& sub : folder.entryList({QStringLiteral("*")}, QDir::Dirs | QDir::NoDotAndDotDot))
	{
		const QString subPath = folder.filePath(sub);
		const QStringList subDdis = QDir(subPath).entryList({QStringLiteral("*.ddi")}, QDir::Files);
		if (subDdis.isEmpty())
		{
			continue;
		}
		const QString ddiPath = QDir(subPath).filePath(subDdis.first());
		const QString ddbPath = QFileInfo(ddiPath).absolutePath() + QLatin1Char('/') +
				QFileInfo(ddiPath).completeBaseName() + QStringLiteral(".ddb");
		if (!QFileInfo::exists(ddbPath))
		{
			continue;
		}
		styles.push_back({QString(), sub, QFileInfo(ddiPath).completeBaseName()});
		bases.append(QFileInfo(ddiPath).completeBaseName());
	}
	if (styles.isEmpty())
	{
		return styles;
	}
	QString common = bases.first();
	for (const QString& b : bases)
	{
		int i = 0;
		while (i < common.size() && i < b.size() && common[i] == b[i])
		{
			++i;
		}
		common = common.left(i);
	}
	if (const int us = common.lastIndexOf(QLatin1Char('_')); us >= 0)
	{
		common = common.left(us + 1);
	}
	for (int i = 0; i < styles.size(); ++i)
	{
		QString c = bases[i].mid(common.size());
		if (c.endsWith(QStringLiteral("_EVEC"), Qt::CaseInsensitive))
		{
			c.chop(5);
		}
		styles[i].color = c.isEmpty() ? bases[i] : c;
	}
	std::sort(styles.begin(), styles.end(), [](const VocaloidStyleInfo& a, const VocaloidStyleInfo& b) {
		const bool aOrig = a.color.contains(QStringLiteral("Original"), Qt::CaseInsensitive);
		const bool bOrig = b.color.contains(QStringLiteral("Original"), Qt::CaseInsensitive);
		if (aOrig != bOrig)
		{
			return aOrig;
		}
		return a.color < b.color;
	});
	return styles;
}

VocaloidStyleInfo pickVocaloidStyle(const QString& bankFolder, const QString& wantedColor)
{
	const QVector<VocaloidStyleInfo> styles = scanVocaloidStyles(bankFolder);
	if (!styles.isEmpty())
	{
		if (!wantedColor.isEmpty())
		{
			for (const auto& st : styles)
			{
				if (st.color.compare(wantedColor, Qt::CaseInsensitive) == 0)
				{
					return st;
				}
			}
		}
		for (const auto& st : styles)
		{
			if (st.color.contains(QStringLiteral("Original"), Qt::CaseInsensitive))
			{
				return st;
			}
		}
		return styles.first();
	}
	const QString bankName = bankFolder.isEmpty() ? QStringLiteral("Voice")
			: QFileInfo(bankFolder).fileName();
	VocaloidStyleInfo fallback;
	fallback.color = wantedColor;
	fallback.id = bankName;
	fallback.fileName = wantedColor.isEmpty() ? bankName : bankName + QLatin1Char('_') + wantedColor;
	return fallback;
}

struct VsNoteData
{
	int position = 0;
	int duration = 1;
	int key = 60;
	int velocity = 64;
	int accent = 50;
	int decay = 50;
	QString lyric;
};

struct VsPartData
{
	int startTick = 0;
	int playTime = 0;
	QString name;
	std::vector<VsNoteData> notes;
	// Part-relative tick -> pitch bend in cents.
	std::map<int, double> pitchCents;
};

struct VsTrackData
{
	QString name;
	int voiceIndex = 0;
	int volumeDb = 0;
	int pan64 = 64;
	std::vector<VsPartData> parts;
};

struct VsVoiceData
{
	int pc = 0;
	QString id;
	QString name;
};

QByteArray writeVsqx(const Song& song, const QString& fileName,
			const std::vector<VsTrackData>& tracks, const std::vector<VsVoiceData>& voices,
			int tempo, int beatsPerBar, int beatUnit)
{
	QByteArray xml;
	QXmlStreamWriter w(&xml);
	w.setAutoFormatting(true);
	w.writeStartDocument(QStringLiteral("1.0"), true);

	w.writeStartElement(QStringLiteral("vsq4"));
	w.writeDefaultNamespace(QStringLiteral("http://www.yamaha.co.jp/vocaloid/schema/vsq4/"));
	w.writeAttribute(QStringLiteral("xmlns:xsi"), QStringLiteral("http://www.w3.org/2001/XMLSchema-instance"));
	w.writeAttribute(QStringLiteral("xsi:schemaLocation"),
			QStringLiteral("http://www.yamaha.co.jp/vocaloid/schema/vsq4/ vsq4.xsd"));

	auto cdata = [&w](const QString& name, const QString& text) {
		w.writeStartElement(name);
		w.writeCDATA(text);
		w.writeEndElement();
	};
	auto number = [&w](const QString& name, qint64 value) {
		w.writeTextElement(name, QString::number(value));
	};

	cdata(QStringLiteral("vender"), QStringLiteral("Yamaha corporation"));
	cdata(QStringLiteral("version"), QStringLiteral("4.0.0.3"));

	w.writeStartElement(QStringLiteral("vVoiceTable"));
	for (const auto& voice : voices)
	{
		w.writeStartElement(QStringLiteral("vVoice"));
		number(QStringLiteral("bs"), 0);
		number(QStringLiteral("pc"), voice.pc);
		cdata(QStringLiteral("id"), voice.id);
		cdata(QStringLiteral("name"), voice.name);
		w.writeStartElement(QStringLiteral("vPrm"));
		number(QStringLiteral("bre"), 0);
		number(QStringLiteral("bri"), 0);
		number(QStringLiteral("cle"), 0);
		number(QStringLiteral("gen"), 0);
		number(QStringLiteral("ope"), 0);
		w.writeEndElement();
		w.writeEndElement();
	}
	w.writeEndElement(); // vVoiceTable

	w.writeStartElement(QStringLiteral("mixer"));
	w.writeStartElement(QStringLiteral("masterUnit"));
	number(QStringLiteral("oDev"), 0);
	number(QStringLiteral("rLvl"), 0);
	number(QStringLiteral("vol"), 0);
	w.writeEndElement();
	for (size_t ti = 0; ti < tracks.size(); ++ti)
	{
		w.writeStartElement(QStringLiteral("vsUnit"));
		number(QStringLiteral("tNo"), static_cast<qint64>(ti));
		number(QStringLiteral("iGin"), 0);
		number(QStringLiteral("sLvl"), -898);
		number(QStringLiteral("sEnable"), 0);
		number(QStringLiteral("m"), 0);
		number(QStringLiteral("s"), 0);
		number(QStringLiteral("pan"), tracks[ti].pan64);
		number(QStringLiteral("vol"), tracks[ti].volumeDb);
		w.writeEndElement();
	}
	w.writeStartElement(QStringLiteral("monoUnit"));
	number(QStringLiteral("iGin"), 0);
	number(QStringLiteral("sLvl"), -898);
	number(QStringLiteral("sEnable"), 0);
	number(QStringLiteral("m"), 0);
	number(QStringLiteral("s"), 0);
	number(QStringLiteral("pan"), 64);
	number(QStringLiteral("vol"), 0);
	w.writeEndElement();
	w.writeStartElement(QStringLiteral("stUnit"));
	number(QStringLiteral("iGin"), 0);
	number(QStringLiteral("m"), 0);
	number(QStringLiteral("s"), 0);
	number(QStringLiteral("vol"), -129);
	w.writeEndElement();
	w.writeEndElement(); // mixer

	QString seqName = QFileInfo(song.projectFileName()).completeBaseName();
	if (seqName.isEmpty())
	{
		seqName = QFileInfo(fileName).completeBaseName();
	}
	if (seqName.isEmpty())
	{
		seqName = QStringLiteral("Untitled");
	}

	w.writeStartElement(QStringLiteral("masterTrack"));
	cdata(QStringLiteral("seqName"), seqName);
	cdata(QStringLiteral("comment"), seqName);
	number(QStringLiteral("resolution"), kVsqxTicksPerQuarter);
	number(QStringLiteral("preMeasure"), kVsqxPreMeasure);
	w.writeStartElement(QStringLiteral("timeSig"));
	number(QStringLiteral("m"), 0);
	number(QStringLiteral("nu"), beatsPerBar);
	number(QStringLiteral("de"), beatUnit);
	w.writeEndElement();
	w.writeStartElement(QStringLiteral("tempo"));
	number(QStringLiteral("t"), 0);
	number(QStringLiteral("v"), static_cast<qint64>(tempo) * 100);
	w.writeEndElement();
	w.writeEndElement(); // masterTrack

	for (size_t ti = 0; ti < tracks.size(); ++ti)
	{
		const auto& track = tracks[ti];
		const auto& voice = voices[track.voiceIndex];
		w.writeStartElement(QStringLiteral("vsTrack"));
		number(QStringLiteral("tNo"), static_cast<qint64>(ti));
		cdata(QStringLiteral("name"), track.name);
		cdata(QStringLiteral("comment"), QString());

		for (const auto& part : track.parts)
		{
			w.writeStartElement(QStringLiteral("vsPart"));
			number(QStringLiteral("t"), part.startTick);
			number(QStringLiteral("playTime"), part.playTime);
			cdata(QStringLiteral("name"), part.name);
			cdata(QStringLiteral("comment"), QString());

			w.writeStartElement(QStringLiteral("sPlug"));
			cdata(QStringLiteral("id"), QStringLiteral("ACA9C502-A04B-42b5-B2EB-5CEA36D16FCE"));
			cdata(QStringLiteral("name"), QStringLiteral("VOCALOID2 Compatible Style"));
			cdata(QStringLiteral("version"), QStringLiteral("3.0.0.1"));
			w.writeEndElement();

			w.writeStartElement(QStringLiteral("pStyle"));
			auto styleParam = [&w](const QString& id, int value) {
				w.writeStartElement(QStringLiteral("v"));
				w.writeAttribute(QStringLiteral("id"), id);
				w.writeCharacters(QString::number(value));
				w.writeEndElement();
			};
			styleParam(QStringLiteral("accent"), 50);
			styleParam(QStringLiteral("bendDep"), 8);
			styleParam(QStringLiteral("bendLen"), 0);
			styleParam(QStringLiteral("decay"), 50);
			styleParam(QStringLiteral("fallPort"), 0);
			styleParam(QStringLiteral("opening"), 127);
			styleParam(QStringLiteral("risePort"), 0);
			w.writeEndElement(); // pStyle

			w.writeStartElement(QStringLiteral("singer"));
			number(QStringLiteral("t"), 0);
			number(QStringLiteral("bs"), 0);
			number(QStringLiteral("pc"), voice.pc);
			w.writeEndElement();

			// Pitch bend: compute required PBS range so the whole curve fits.
			double maxAbsCents = 0.0;
			for (const auto& kv : part.pitchCents)
			{
				maxAbsCents = std::max(maxAbsCents, std::abs(kv.second));
			}
			int pbsSemitones = 2;
			if (maxAbsCents > 200.0)
			{
				pbsSemitones = std::clamp(static_cast<int>(std::ceil(maxAbsCents / 100.0 - 1e-6)), 2, 24);
			}

			w.writeStartElement(QStringLiteral("cc"));
			number(QStringLiteral("t"), 0);
			w.writeStartElement(QStringLiteral("v"));
			w.writeAttribute(QStringLiteral("id"), QStringLiteral("S"));
			w.writeCharacters(QString::number(pbsSemitones));
			w.writeEndElement();
			w.writeEndElement();

			for (const auto& kv : part.pitchCents)
			{
				const double cents = kv.second;
				const double frac = cents / 100.0 / pbsSemitones;
				int raw = static_cast<int>(std::lround(frac * (cents < 0.0 ? 8192.0 : 8191.0)));
				raw = std::clamp(raw, -8192, 8191);
				w.writeStartElement(QStringLiteral("cc"));
				number(QStringLiteral("t"), kv.first);
				w.writeStartElement(QStringLiteral("v"));
				w.writeAttribute(QStringLiteral("id"), QStringLiteral("P"));
				w.writeCharacters(QString::number(raw));
				w.writeEndElement();
				w.writeEndElement();
			}

			for (const auto& note : part.notes)
			{
				w.writeStartElement(QStringLiteral("note"));
				number(QStringLiteral("t"), note.position);
				number(QStringLiteral("dur"), note.duration);
				number(QStringLiteral("n"), note.key);
				number(QStringLiteral("v"), note.velocity);
				cdata(QStringLiteral("y"), note.lyric);
				w.writeStartElement(QStringLiteral("nStyle"));
				styleParam(QStringLiteral("accent"), note.accent);
				styleParam(QStringLiteral("bendDep"), 8);
				styleParam(QStringLiteral("bendLen"), 0);
				styleParam(QStringLiteral("decay"), note.decay);
				styleParam(QStringLiteral("fallPort"), 0);
				styleParam(QStringLiteral("opening"), 127);
				styleParam(QStringLiteral("risePort"), 0);
				styleParam(QStringLiteral("vibLen"), 0);
				styleParam(QStringLiteral("vibType"), 0);
				w.writeEndElement(); // nStyle
				w.writeEndElement(); // note
			}
			number(QStringLiteral("plane"), 0);
			w.writeEndElement(); // vsPart
		}
		w.writeEndElement(); // vsTrack
	}

	w.writeEndElement(); // vsq4
	w.writeEndDocument();
	return xml;
}

} // namespace


bool exportVsqx(Song& song, const QString& fileName, QString* errorMessage)
{
	const int tempo = std::max(1, static_cast<int>(song.getTempo()));
	int beatsPerBar = 4;
	int beatUnit = 4;
	auto& meter = song.getTimeSigModel();
	if (meter.numeratorModel().value() > 0) { beatsPerBar = meter.numeratorModel().value(); }
	if (meter.denominatorModel().value() > 0) { beatUnit = meter.denominatorModel().value(); }

	const double tickScale = static_cast<double>(kVsqxTicksPerQuarter) / kLmmsTicksPerQuarter;
	auto toVsqxTick = [tickScale](int lmmsTick) {
		return static_cast<int>(std::lround(lmmsTick * tickScale));
	};
	const double msToVsqxTicks = static_cast<double>(tempo) / 60000.0 * kVsqxTicksPerQuarter;
	const int offsetTicks = kVsqxTicksPerQuarter * beatsPerBar * 4 / std::max(1, beatUnit);

	std::vector<VsTrackData> tracks;
	std::vector<VsVoiceData> voices;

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
		if (!readInstrumentSettings(instTrack, QStringLiteral("vocaloidinstrument"), info))
		{
			continue;
		}

		VsTrackData td;
		td.name = track->name().isEmpty() ? QStringLiteral("Track") : track->name();
		if (instTrack->volumeModel() != nullptr)
		{
			const double pct = instTrack->volumeModel()->value();
			const double db = pct > 0.0 ? 20.0 * std::log10(pct / 100.0) : -60.0;
			td.volumeDb = static_cast<int>(std::lround(std::clamp(db, -60.0, 24.0)));
		}
		if (instTrack->panningModel() != nullptr)
		{
			const double pan = std::clamp(instTrack->panningModel()->value() / 100.0, -1.0, 1.0);
			td.pan64 = std::clamp(static_cast<int>(std::lround(pan * 63.5 + 64.0)), 0, 127);
		}

		QString trackColor = info.defaultColor;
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
			VsPartData part;
			const int clipStart = midiClip->startPosition().getTicks() +
					midiClip->startTimeOffset().getTicks();
			const int clipLength = std::max(1, midiClip->length().getTicks());
			const int clipEnd = clipStart + clipLength;
			const int partLengthTicks = std::max(1, toVsqxTick(clipLength));
			part.startTick = offsetTicks + toVsqxTick(clipStart);
			part.playTime = partLengthTicks;
			part.name = midiClip->name().isEmpty() ? td.name : midiClip->name();

			std::vector<Note*> notes(midiClip->notes().begin(), midiClip->notes().end());
			std::sort(notes.begin(), notes.end(), [](const Note* a, const Note* b) {
				if (a->pos() != b->pos()) { return a->pos() < b->pos(); }
				return a->key() < b->key();
			});

			int maxTick = partLengthTicks;
			for (Note* n : notes)
			{
				if (n == nullptr)
				{
					continue;
				}
				maxTick = std::max(maxTick,
						toVsqxTick(n->pos().getTicks()) + std::max(1, toVsqxTick(n->length().getTicks())));
			}
			part.playTime = maxTick;

			// Existing part pitch curve (pitd, cents at absolute LMMS ticks).
			const auto curveIt = info.partCurves.constFind(QStringLiteral("pitd"));
			if (curveIt != info.partCurves.constEnd())
			{
				for (auto it = curveIt->constBegin(); it != curveIt->constEnd(); ++it)
				{
					const double tick = it.key();
					if (tick < clipStart - 0.5 || tick > clipEnd + 0.5)
					{
						continue;
					}
					const int relTick = std::clamp(
							static_cast<int>(std::lround((tick - clipStart) * tickScale)), 0, maxTick);
					part.pitchCents[relTick] = it.value();
				}
			}

			bool partHasPitch = !part.pitchCents.empty();
			for (Note* n : notes)
			{
				if (n == nullptr)
				{
					continue;
				}
				VsNoteData nd;
				const int notePos = std::max(0, toVsqxTick(n->pos().getTicks()));
				const int noteDur = std::max(1, toVsqxTick(n->length().getTicks()));
				nd.position = notePos;
				nd.duration = noteDur;
				nd.key = std::clamp(n->key(), 0, 127);
				nd.lyric = n->lyric().trimmed().isEmpty() ? info.defaultLyric : n->lyric().trimmed();

				const double effVel = n->exprVel() >= 0.0f ? n->exprVel() : static_cast<double>(n->getVolume());
				nd.velocity = std::clamp(static_cast<int>(std::lround(effVel * 64.0 / 100.0)), 1, 127);
				nd.accent = n->exprAtk() >= 0.0f
						? std::clamp(static_cast<int>(std::lround(n->exprAtk() / 2.0f)), 0, 100)
						: 50;
				nd.decay = n->exprDec() >= 0.0f
						? std::clamp(static_cast<int>(std::lround(50.0f + n->exprDec())), 0, 100)
						: 50;

				if (trackColor.isEmpty() && n->hasVoiceColor() && !n->voiceColor().isEmpty())
				{
					trackColor = n->voiceColor();
				}

				// Fold note pitch points and tuning into the part pitch bend.
				const float tuning = n->tuningCents();
				const auto& pts = n->pitchPoints();
				bool hasNonZero = std::abs(tuning) >= 0.05f;
				for (const auto& pt : pts)
				{
					if (std::abs(pt.y) >= 0.005f)
					{
						hasNonZero = true;
					}
				}
				if (!pts.isEmpty() && hasNonZero)
				{
					int lastTick = notePos;
					double lastCents = 0.0;
					for (const auto& pt : pts)
					{
						const int tick = std::clamp(
								notePos + static_cast<int>(std::lround(pt.xMs * msToVsqxTicks)),
								0, maxTick);
						const double cents = static_cast<double>(tuning) + static_cast<double>(pt.y) * 10.0;
						part.pitchCents[tick] = cents;
						lastTick = tick;
						lastCents = cents;
						partHasPitch = true;
					}
					const int endTick = std::min(maxTick, notePos + noteDur);
					if (std::abs(lastCents) >= 0.05 && endTick > lastTick)
					{
						part.pitchCents[endTick] = 0.0;
						partHasPitch = true;
					}
				}
				else if (std::abs(tuning) >= 0.05f)
				{
					const int endTick = std::min(maxTick, notePos + noteDur);
					part.pitchCents[notePos] = tuning;
					if (endTick > notePos)
					{
						part.pitchCents[endTick] = 0.0;
					}
					partHasPitch = true;
				}

				part.notes.push_back(std::move(nd));
			}
			if (!partHasPitch)
			{
				part.pitchCents.clear();
			}
			// Drop curves that are entirely zero (the default pitch bend).
			bool anyBend = false;
			for (const auto& kv : part.pitchCents)
			{
				if (std::abs(kv.second) >= 0.05)
				{
					anyBend = true;
					break;
				}
			}
			if (!anyBend)
			{
				part.pitchCents.clear();
			}
			td.parts.push_back(std::move(part));
		}

		if (td.parts.empty())
		{
			continue;
		}

		const QString bankFolder = info.bank.isEmpty() ? QString()
				: PathUtil::toAbsolute(info.bank);
		const VocaloidStyleInfo style = pickVocaloidStyle(bankFolder, trackColor);
		int voiceIndex = -1;
		for (size_t vi = 0; vi < voices.size(); ++vi)
		{
			const QString existingKey = voices[vi].id + QLatin1Char('|') + voices[vi].name;
			if (existingKey == style.id + QLatin1Char('|') + style.fileName)
			{
				voiceIndex = static_cast<int>(vi);
				break;
			}
		}
		if (voiceIndex < 0)
		{
			voiceIndex = static_cast<int>(voices.size());
			VsVoiceData voice;
			voice.pc = static_cast<int>(voices.size());
			voice.id = style.id;
			voice.name = style.fileName;
			voices.push_back(std::move(voice));
		}
		td.voiceIndex = voiceIndex;
		tracks.push_back(std::move(td));
	}

	if (tracks.empty())
	{
		if (errorMessage != nullptr)
		{
			*errorMessage = QStringLiteral("No active VOCALOID4 tracks with notes to export.");
		}
		return false;
	}

	const QByteArray data = writeVsqx(song, fileName, tracks, voices, tempo, beatsPerBar, beatUnit);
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
