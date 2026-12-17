/*
 * VocaloidImport.cpp - import .vsqx/.vpr (VOCALOID4) projects into LMMS
 *
 * Copyright (c) 2026 LMMS VST3 fork contributors
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * sell it under the terms of the GNU General Public License (see
 * the file COPYING in the main LMMS source directory for more details).
 *
 * VSQX timing/semantics follow OpenUtau's Vsqx.cs (part-relative
 * note ticks, masterTrack resolution/preMeasure shift, cc PIT/PBS
 * pitch curves). Binary .vsq (VOCALOID2) files are not yet supported.
 */

#include "VocaloidImport.h"

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QVariant>

#include <algorithm>
#include <cmath>

#include <zlib.h>

#include "Engine.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "Note.h"
#include "Song.h"
#include "Track.h"
#include "plugin_export.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT vocaloidimport_plugin_descriptor =
{
	LMMS_STRINGIFY( PLUGIN_NAME ),
	"VOCALOID4 Import",
	QT_TRANSLATE_NOOP( "PluginBrowser",
			"Filter for importing VOCALOID4 projects (.vsqx/.vpr) into LMMS" ),
	"LMMS VST3 fork contributors",
	0x0100,
	Plugin::Type::ImportFilter,
	nullptr,
	"vsqx,vpr,vsq",
	nullptr,
};

PLUGIN_EXPORT Plugin* lmms_plugin_main(Model*, void* data)
{
	return new VocaloidImport(QString::fromUtf8(static_cast<const char*>(data)));
}

} // extern "C"

namespace
{

// VOCALOID tick resolution (vsqx masterTrack/resolution, VPR fixed).
constexpr double kVocaloidTicksPerQuarter = 480.0;

double lmmsScale()
{
	auto* song = Engine::getSong();
	if (!song)
		return 48.0 / kVocaloidTicksPerQuarter;
	const int tpq = song->getPlayPos().ticksPerBeat(song->getTimeSigModel());
	return (tpq > 0 ? tpq : 48) / kVocaloidTicksPerQuarter;
}

int toLmmsTick(double vocaloidTick, double scale)
{
	return static_cast<int>(std::lround(vocaloidTick * scale));
}

// Direct-child element text by any of the candidate tag names.
QString childText(const QDomElement& parent, const QStringList& tags)
{
	for (QDomNode n = parent.firstChild(); !n.isNull(); n = n.nextSibling())
	{
		if (n.isElement() && tags.contains(n.toElement().tagName()))
			return n.toElement().text().trimmed();
	}
	return {};
}

QDomElement firstChild(const QDomElement& parent, const QStringList& tags)
{
	for (QDomNode n = parent.firstChild(); !n.isNull(); n = n.nextSibling())
	{
		if (n.isElement() && tags.contains(n.toElement().tagName()))
			return n.toElement();
	}
	return {};
}

QVector<QDomElement> childElements(const QDomElement& parent, const QStringList& tags)
{
	QVector<QDomElement> out;
	for (QDomNode n = parent.firstChild(); !n.isNull(); n = n.nextSibling())
	{
		if (n.isElement() && tags.contains(n.toElement().tagName()))
			out.push_back(n.toElement());
	}
	return out;
}

QStringList vocaloidRoots()
{
	return {QStringLiteral("C:/Program Files (x86)/VoiceDB"),
			QStringLiteral("C:/Program Files/Common Files/VOCALOID6")};
}

// Find the bank folder containing a style folder named styleId
// (the .ddi/.ddb hash folder under VoiceDB/<bank>/<style>).
QString findBankFolderForStyleId(const QString& styleId)
{
	if (styleId.isEmpty())
		return {};
	for (const QString& root : vocaloidRoots())
	{
		if (!QDir(root).exists())
			continue;
		for (const QString& bank : QDir(root).entryList({QStringLiteral("*")}, QDir::Dirs | QDir::NoDotAndDotDot))
		{
			const QString bankPath = QDir(root).filePath(bank);
			if (QDir(bankPath).filePath(styleId) == QDir(bankPath).filePath(styleId) &&
				QFileInfo(QDir(bankPath).filePath(styleId)).isDir())
				return bankPath;
		}
		if (QFileInfo(QDir(root).filePath(styleId)).isDir())
			return root;
	}
	return {};
}

QString matchStyleColor(Instrument* instrument, const QString& voiceName)
{
	if (!instrument || voiceName.isEmpty())
		return {};
	QString stripped = voiceName;
	if (stripped.endsWith(QStringLiteral("_EVEC"), Qt::CaseInsensitive))
		stripped.chop(5);
	for (const QString& c : instrument->supportedVoiceColors())
	{
		if (!c.isEmpty() && stripped.endsWith(c, Qt::CaseInsensitive))
			return c;
	}
	return {};
}


// Minimal ZIP entry reader (stored + deflate) for .vpr archives;
// Qt6's QZipReader is private, so parse the central directory here.
QByteArray readZipEntryBySuffix(const QString& zipPath, const QString& suffix)
{
	QFile f(zipPath);
	if (!f.open(QIODevice::ReadOnly))
		return {};
	const QByteArray data = f.readAll();
	auto u16 = [&data](qint64 off) -> quint16 {
		return static_cast<quint16>(static_cast<quint8>(data.at(off)))
			| (static_cast<quint16>(static_cast<quint8>(data.at(off + 1))) << 8);
	};
	auto u32 = [&data](qint64 off) -> quint32 {
		quint32 v = 0;
		for (int i = 0; i < 4; ++i)
			v |= static_cast<quint32>(static_cast<quint8>(data.at(off + i))) << (8 * i);
		return v;
	};
	// End of central directory (search last 64 KB).
	qint64 eocd = -1;
	for (qint64 i = data.size() - 22; i >= std::max<qint64>(0, data.size() - 65557); --i)
	{
		if (u32(i) == 0x06054b50u) { eocd = i; break; }
	}
	if (eocd < 0)
		return {};
	const quint32 count = u16(eocd + 10);
	qint64 dirPos = u32(eocd + 16);
	for (quint32 i = 0; i < count; ++i)
	{
		if (dirPos + 46 > data.size() || u32(dirPos) != 0x02014b50u)
			return {};
		const quint16 method = u16(dirPos + 10);
		const quint32 compSize = u32(dirPos + 20);
		const quint32 uncompSize = u32(dirPos + 24);
		const quint16 nameLen = u16(dirPos + 28);
		const quint16 extraLen = u16(dirPos + 30);
		const quint16 commentLen = u16(dirPos + 32);
		const quint32 localOff = u32(dirPos + 42);
		const QByteArray name = data.mid(dirPos + 46, nameLen);
		if (name.toLower().endsWith(suffix.toLower().toUtf8()))
		{
			if (localOff + 30 > static_cast<quint32>(data.size()) || u32(localOff) != 0x04034b50u)
				return {};
			const quint16 lNameLen = u16(localOff + 26);
			const quint16 lExtraLen = u16(localOff + 28);
			const qint64 dataOff = static_cast<qint64>(localOff) + 30 + lNameLen + lExtraLen;
			if (dataOff + compSize > data.size())
				return {};
			if (method == 0)
				return data.mid(dataOff, compSize);
			if (method == 8)
			{
				QByteArray out;
				out.resize(uncompSize);
				uLongf destLen = uncompSize;
				if (uncompress(reinterpret_cast<Bytef*>(out.data()), &destLen,
						reinterpret_cast<const Bytef*>(data.constData() + dataOff), compSize) != Z_OK)
					return {};
				out.resize(static_cast<int>(destLen));
				return out;
			}
			return {};
		}
		dirPos += 46 + nameLen + extraLen + commentLen;
	}
	return {};
}

// Create an InstrumentTrack with a configured VOCALOID4 instrument.
InstrumentTrack* createVocaloidTrack(TrackContainer* tc, const QString& trackName,
		const QString& bankFolder, const QString& voiceName)
{
	auto* track = dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, tc));
	if (!track)
		return nullptr;
	Instrument* instrument = track->loadInstrument(QStringLiteral("vocaloidinstrument"));
	if (!instrument)
		return nullptr;
	if (!trackName.isEmpty())
		track->setName(trackName);
	if (!bankFolder.isEmpty())
	{
		bool bankOk = false;
		QMetaObject::invokeMethod(instrument, "loadBank", Qt::DirectConnection,
				Q_RETURN_ARG(bool, bankOk), Q_ARG(QString, bankFolder));
		if (!bankOk)
			qWarning("[VOCALOID-IMPORT] voicebank load failed: %s", qPrintable(bankFolder));
		const QString color = matchStyleColor(instrument, voiceName);
		if (!color.isEmpty())
			QMetaObject::invokeMethod(instrument, "setDefaultVoiceColorSlot",
					Qt::DirectConnection, Q_ARG(QString, color));
	}
	QMetaObject::invokeMethod(instrument, "setPhonemizerSlot", Qt::DirectConnection,
			Q_ARG(int, 86));
	QMetaObject::invokeMethod(instrument, "setDefaultLyricSlot", Qt::DirectConnection,
			Q_ARG(QString, QStringLiteral("a")));
	return track;
}

void addImportNote(MidiClip* clip, int posTick, int durTick, int pitch, int velocity,
		const QString& lyric, double scale)
{
	(void)scale;
	if (durTick < 1)
		durTick = 1;
	const int volume = std::clamp(velocity, 0, 127) * 100 / 64;
	Note note(TimePos(durTick), TimePos(posTick), pitch, std::clamp(volume, 0, 200), 0);
	// Default portamento pair (OU CreateNote defaults, snap-first):
	// glides from the previous pitch across the note boundary even
	// before the clip is opened in the piano roll.
	note.setPitchPoints({{-40.0f, 0.0f, 's'}, {40.0f, 0.0f, 's'}});
	note.setPitchSnapFirst(true);
	if (!lyric.isEmpty())
		note.setLyric(lyric);
	clip->addNote(note, false);
}

} // namespace

VocaloidImport::VocaloidImport(const QString& file) :
	ImportFilter(file, &vocaloidimport_plugin_descriptor)
{
}

bool VocaloidImport::tryImport(TrackContainer* tc)
{
	if (!openFile())
		return false;
	const QString path = file().fileName();
	if (path.endsWith(QStringLiteral(".vsqx"), Qt::CaseInsensitive))
		return importVsqx(tc, path);
	if (path.endsWith(QStringLiteral(".vpr"), Qt::CaseInsensitive))
		return importVpr(tc, path);
	if (path.endsWith(QStringLiteral(".vsq"), Qt::CaseInsensitive))
	{
		QMessageBox::warning(nullptr, tr("VOCALOID4 Import"),
				tr("VOCALOID2 .vsq (binary) files are not supported yet.\n"
				   "Re-save the song as .vsqx in VOCALOID and import that instead."));
		return false;
	}
	return false;
}

bool VocaloidImport::importVsqx(TrackContainer* tc, const QString& path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly))
		return false;
	QDomDocument doc;
	if (!doc.setContent(&file, nullptr, nullptr, nullptr))
	{
		qWarning("[VOCALOID-IMPORT] failed to parse %s", qPrintable(path));
		return false;
	}
	const QDomElement root = doc.documentElement();
	const bool isV3 = root.tagName() == QLatin1String("vsq3");
	const double scale = lmmsScale();
	const int tpq = static_cast<int>(std::lround(scale * kVocaloidTicksPerQuarter));
	(void)tpq;

	const QDomElement master = firstChild(root, {QStringLiteral("masterTrack")});
	double resolution = kVocaloidTicksPerQuarter;
	int preMeasure = 0;
	int beatPerBar = 4, beatUnit = 4;
	if (!master.isNull())
	{
		const QString resText = childText(master, {QStringLiteral("resolution")});
		if (!resText.isEmpty())
			resolution = std::max(1.0, resText.toDouble());
		preMeasure = childText(master, {QStringLiteral("preMeasure")}).toInt();
		const QDomElement timeSig = firstChild(master, {QStringLiteral("timeSig")});
		if (!timeSig.isNull())
		{
			beatPerBar = childText(timeSig, {QStringLiteral("nu"), QStringLiteral("nume")}).toInt();
			beatUnit = childText(timeSig, {QStringLiteral("de"), QStringLiteral("denomi")}).toInt();
			if (beatPerBar <= 0 || beatUnit <= 0)
			{
				beatPerBar = 4;
				beatUnit = 4;
			}
		}
		// First tempo (song tempo in LMMS is a single value).
		for (const QDomElement& tempoEl : childElements(master, {QStringLiteral("tempo")}))
		{
			const double bpm = childText(tempoEl, {QStringLiteral("v"), QStringLiteral("bpm")}).toDouble() / 100.0;
			if (bpm > 0)
			{
				if (auto* song = Engine::getSong())
					song->tempoModel().setValue(static_cast<int>(std::lround(bpm)));
				break;
			}
		}
	}
	const double partShift = -preMeasure * resolution * beatPerBar * 4 / beatUnit;
	const double tickScale = (tpq > 0 ? tpq : 48) / resolution;

	struct Voice { QString id; QString name; QString pc; };
	QVector<Voice> voices;
	for (const QDomElement& vv : childElements(root, {QStringLiteral("vVoiceTable")}))
		for (const QDomElement& v : childElements(vv, {QStringLiteral("vVoice")}))
			voices.push_back({childText(v, {QStringLiteral("id")}),
					childText(v, {QStringLiteral("name")}),
					childText(v, {QStringLiteral("pc")})});

	auto resolveVoice = [&](const QDomElement& part) -> Voice {
		const QDomElement singer = firstChild(part, {QStringLiteral("singer")});
		if (!singer.isNull() && !voices.isEmpty())
		{
			const QString pc = childText(singer, {QStringLiteral("pc")});
			for (const auto& v : voices)
				if (!pc.isEmpty() && v.pc == pc)
					return v;
			const int bs = childText(singer, {QStringLiteral("bs")}).toInt();
			if (bs >= 0 && bs < voices.size())
				return voices[bs];
			return voices.first();
		}
		return voices.isEmpty() ? Voice{} : voices.first();
	};

	int noteCount = 0;
	int trackCount = 0;
	const QDomNodeList trackNodes = doc.elementsByTagName(isV3 ? QStringLiteral("vsTrack") : QStringLiteral("vsTrack"));
	for (int ti = 0; ti < trackNodes.count(); ++ti)
	{
		const QDomElement trackEl = trackNodes.at(ti).toElement();
		const QString trackName = childText(trackEl, {QStringLiteral("name"), QStringLiteral("trackName")});
		InstrumentTrack* track = nullptr;
		for (const QDomElement& part : childElements(trackEl, {QStringLiteral("vsPart"), QStringLiteral("musicalPart")}))
		{
			const QVector<QDomElement> noteEls = childElements(part, {QStringLiteral("note")});
			if (noteEls.isEmpty())
				continue;
			if (!track)
			{
				const Voice voice = resolveVoice(part);
				const QString bankFolder = findBankFolderForStyleId(voice.id);
				track = createVocaloidTrack(tc, trackName, bankFolder, voice.name);
				if (!track)
					return false;
				++trackCount;
			}
			const double partPos = childText(part, {QStringLiteral("t"), QStringLiteral("posTick")}).toDouble()
					+ partShift;
			const int clipStart = toLmmsTick(partPos, tickScale);
			auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos(clipStart)));
			if (!clip)
				continue;
			for (const QDomElement& noteEl : noteEls)
			{
				const int pos = toLmmsTick(childText(noteEl, {QStringLiteral("t"), QStringLiteral("posTick")}).toDouble(), tickScale);
				const int dur = toLmmsTick(childText(noteEl, {QStringLiteral("dur"), QStringLiteral("durTick")}).toDouble(), tickScale);
				const int pitch = childText(noteEl, {QStringLiteral("n"), QStringLiteral("noteNum")}).toInt();
				const int vel = childText(noteEl, {QStringLiteral("v"), QStringLiteral("velocity")}).toInt();
				QString lyric = childText(noteEl, {QStringLiteral("y"), QStringLiteral("lyric")});
				if (lyric.isEmpty())
					lyric = childText(noteEl, {QStringLiteral("p")}).remove(QLatin1Char(' '));
				addImportNote(clip, pos, dur, pitch, vel, lyric, tickScale);
				++noteCount;
			}
			// Pitch-bend curve from part cc controllers (PIT/PBS).
			QVector<QPair<double, int>> pitList, pbsList;
			for (const QDomElement& cc : childElements(part, {QStringLiteral("cc"), QStringLiteral("mCtrl")}))
			{
				const QDomElement valEl = firstChild(cc, {QStringLiteral("v"), QStringLiteral("attr")});
				if (valEl.isNull())
					continue;
				const QString type = valEl.attribute(QStringLiteral("id"));
				const double t = childText(cc, {QStringLiteral("t"), QStringLiteral("posTick")}).toDouble();
				const int v = valEl.text().trimmed().toInt();
				if (type == QLatin1String("PIT") || type == QLatin1String("P"))
					pitList.push_back({t, v});
				else if (type == QLatin1String("PBS") || type == QLatin1String("S"))
					pbsList.push_back({t, v});
			}
			if (!pitList.isEmpty())
			{
				std::sort(pitList.begin(), pitList.end());
				std::sort(pbsList.begin(), pbsList.end());
				auto semitoneAt = [&pbsList](double t) {
					int semi = 2;
					for (const auto& pr : pbsList)
						if (pr.first <= t) semi = pr.second;
					return semi;
				};
				QStringList pts;
				auto appendPt = [&pts, &partPos, tickScale](double tVsqx, int cents) {
					pts.append(QStringLiteral("%1:%2").arg(toLmmsTick(partPos + tVsqx, tickScale))
							.arg(std::clamp(cents, -1200, 1200)));
				};
				int lastV = 0;
				double lastT = 0;
				bool haveLast = false;
				for (const auto& pr : pitList)
				{
					const double frac = pr.second < 0 ? pr.second / 8192.0 : pr.second / 8191.0;
					const int pit = static_cast<int>(std::lround(frac * semitoneAt(pr.first) * 100.0));
					if (haveLast && pr.first > 0)
					{
						appendPt(pr.first - 5.0, lastV);
						appendPt(pr.first, pit);
					}
					else
						appendPt(pr.first, pit);
					lastT = pr.first;
					lastV = pit;
					haveLast = true;
				}
				if (haveLast && !pts.isEmpty())
				{
					if (auto* instrument = track->instrument())
					{
						QMetaObject::invokeMethod(instrument, "setPartCurveSlot",
								Qt::DirectConnection, Q_ARG(QString, QStringLiteral("pitd")),
								Q_ARG(QString, pts.join(QLatin1Char(','))));
					}
				}
			}
		}
	}

	qWarning("[VOCALOID-IMPORT] %s: %d track(s), %d note(s) imported", qPrintable(path), trackCount, noteCount);
	return trackCount > 0;
}

bool VocaloidImport::importVpr(TrackContainer* tc, const QString& path)
{
	const QByteArray jsonBytes = readZipEntryBySuffix(path, QStringLiteral("sequence.json"));
	if (jsonBytes.isEmpty())
	{
		qWarning("[VOCALOID-IMPORT] %s: no sequence.json in .vpr archive", qPrintable(path));
		return false;
	}
	const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
	if (!doc.isObject())
	{
		qWarning("[VOCALOID-IMPORT] failed to parse sequence.json in %s", qPrintable(path));
		return false;
	}
	const QJsonObject root = doc.object();
	const double scale = lmmsScale();

	// Song tempo from the first master tempo event (BPM * 100).
	{
		const QJsonArray events = root["masterTrack"].toObject()["tempo"].toObject()["events"].toArray();
		if (!events.isEmpty())
		{
			const double bpm = events.first().toObject()["value"].toDouble() / 100.0;
			if (bpm > 0)
			{
				if (auto* song = Engine::getSong())
					song->tempoModel().setValue(static_cast<int>(std::lround(bpm)));
			}
		}
	}

	QMap<QString, QString> voiceNames;
	for (const QJsonValue& v : root["voices"].toArray())
		voiceNames[v.toObject()["compID"].toString()] = v.toObject()["name"].toString();

	int noteCount = 0;
	int trackCount = 0;
	for (const QJsonValue& trackVal : root["tracks"].toArray())
	{
		const QJsonObject trackObj = trackVal.toObject();
		InstrumentTrack* track = nullptr;
		for (const QJsonValue& partVal : trackObj["parts"].toArray())
		{
			const QJsonObject part = partVal.toObject();
			const QJsonArray notes = part["notes"].toArray();
			if (notes.isEmpty())
				continue;
			if (!track)
			{
				QString compId = part["aiVoice"].toObject()["compID"].toString();
				if (compId.isEmpty())
					compId = part["singingVoice"].toObject()["compID"].toString();
				if (compId.isEmpty() && !voiceNames.isEmpty())
					compId = voiceNames.firstKey();
				const QString bankFolder = findBankFolderForStyleId(compId);
				track = createVocaloidTrack(tc, trackObj["name"].toString(), bankFolder, voiceNames.value(compId));
				if (!track)
					return false;
				++trackCount;
			}
			const double partPos = part["pos"].toDouble();
			const int clipStart = toLmmsTick(partPos, scale);
			auto* clip = dynamic_cast<MidiClip*>(track->createClip(TimePos(clipStart)));
			if (!clip)
				continue;
			for (const QJsonValue& noteVal : notes)
			{
				const QJsonObject n = noteVal.toObject();
				// VPR note positions are part-relative (as in VSQX).
				const int pos = toLmmsTick(n["pos"].toDouble(), scale);
				const int dur = toLmmsTick(n["duration"].toDouble(), scale);
				QString lyric = n["lyric"].toString();
				if (lyric.isEmpty())
					lyric = n["phoneme"].toString();
				addImportNote(clip, pos, dur, n["number"].toInt(), n["velocity"].toInt(), lyric, scale);
				++noteCount;
			}
		}
	}

	qWarning("[VOCALOID-IMPORT] %s: %d track(s), %d note(s) imported", qPrintable(path), trackCount, noteCount);
	return trackCount > 0;
}

} // namespace lmms
