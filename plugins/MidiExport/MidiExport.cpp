/*
 * MidiExport.cpp - support for Exporting MIDI files
 *
 * Copyright (c) 2015 Mohamed Abdel Maksoud <mohamed at amaksoud.com>
 * Copyright (c) 2017 Hyunjin Song <tteu.ingog/at/gmail.com>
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

#include "MidiExport.h"

#include <QByteArray>
#include <QDomElement>
#include <QFile>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include "DataFile.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "LocaleHelper.h"
#include "MeterModel.h"
#include "Note.h"
#include "Song.h"
#include "TrackContainer.h"

#include "plugin_export.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT midiexport_plugin_descriptor =
{
	LMMS_STRINGIFY( PLUGIN_NAME ),
	"MIDI Export",
	QT_TRANSLATE_NOOP( "PluginBrowser",
				"Filter for exporting MIDI-files from LMMS" ),
	"Mohamed Abdel Maksoud <mohamed at amaksoud.com> and "
	"Hyunjin Song <tteu.ingog/at/gmail.com>",
	0x0100,
	Plugin::Type::ExportFilter,
	nullptr,
	nullptr,
	nullptr,
} ;

}


namespace
{

constexpr int kMidiTicksPerBeat = 192;
// LMMS positions are in 192-ticks-per-4/4-bar units (48 ticks per quarter
// note). MIDI notes have no absolute time: their positions are counted in
// ticks whose length comes from this header's ticks-per-quarter division.
// Using 192 PPQ (4x LMMS ticks) maps every LMMS tick and duration to an
// exact integer MIDI tick with no rounding.
constexpr int kLmmsTicksPerQuarter = 48;
constexpr int kMidiTicksPerLmmsTick = kMidiTicksPerBeat / kLmmsTicksPerQuarter;

int lmmsTicksToMidi(int ticks)
{
	return ticks * kMidiTicksPerLmmsTick;
}

struct ExportNote
{
	int time = 0;
	int duration = 0;
	int pitch = 60;
	int velocity = 100;
	Note::Type type = Note::Type::Regular;

	bool operator<(const ExportNote& other) const
	{
		return time < other.time;
	}
};

struct ExportTrack
{
	QString name;
	std::vector<ExportNote> notes;
};

// A track has to be audible and actually contain notes to be worth exporting.
bool isActiveTrack(const Track* track)
{
	return track != nullptr && !track->isMuted();
}

void processPatternNotes(std::vector<ExportNote>& notes, int cutPos)
{
	std::sort(notes.begin(), notes.end());
	int cur = INT_MAX;
	int next = INT_MAX;
	for (auto it = notes.rbegin(); it != notes.rend(); ++it)
	{
		if (it->time < cur)
		{
			next = cur;
			cur = it->time;
		}
		if (it->type == Note::Type::Step)
		{
			it->duration = std::min({MidiExport::DefaultBeatLength, next - cur, cutPos - it->time});
		}
	}
}

void appendMidiClipNotes(std::vector<ExportNote>& out, const QDomNode& clipNode,
			int basePitch, double baseVolume, int baseTime, bool processStepDurations = true)
{
	const QDomElement clip = clipNode.toElement();
	if (clip.attribute("muted", "0").toInt() != 0)
	{
		return;
	}

	std::vector<ExportNote> clipNotes;
	for (QDomNode child = clip.firstChild(); !child.isNull(); child = child.nextSibling())
	{
		if (!child.isElement() || child.nodeName() != "note")
		{
			continue;
		}
		const QDomElement note = child.toElement();
		const int len = note.attribute("len", "0").toInt();
		if (len <= 0)
		{
			continue;
		}
		ExportNote n;
		n.pitch = std::clamp(note.attribute("key", "0").toInt() + basePitch, 0, 127);
		const double velocity = baseVolume *
				LocaleHelper::toDouble(note.attribute("vol", "100")) * (127.0 / 200.0);
		n.velocity = std::clamp(static_cast<int>(std::lround(velocity)), 0, 127);
		if (n.velocity <= 0)
		{
			continue;
		}
		n.time = baseTime + note.attribute("pos", "0").toInt();
		n.duration = len;
		n.type = static_cast<Note::Type>(note.attribute("type", "0").toInt());
		clipNotes.push_back(n);
	}

	if (processStepDurations)
	{
		processPatternNotes(clipNotes, INT_MAX);
	}
	out.insert(out.end(), clipNotes.begin(), clipNotes.end());
}

void writePatternClip(std::vector<ExportNote>& src, std::vector<ExportNote>& dst,
			int len, int base, int start, int end)
{
	if (start >= end || len <= 0)
	{
		return;
	}
	start -= base;
	end -= base;
	std::sort(src.begin(), src.end());
	for (const auto& srcNote : src)
	{
		const int first = srcNote.time + static_cast<int>(
				std::ceil(static_cast<double>(start - srcNote.time) / len)) * len;
		for (int time = first; time < end; time += len)
		{
			ExportNote note = srcNote;
			note.time = base + time;
			dst.push_back(note);
		}
	}
}

bool readTrackInstrumentSettings(const QDomElement& element, int masterPitch,
			int& basePitch, double& baseVolume)
{
	basePitch = 0;
	baseVolume = 1.0;
	for (QDomNode n = element.firstChild(); !n.isNull(); n = n.nextSibling())
	{
		if (n.nodeName() == "instrumenttrack")
		{
			const QDomElement it = n.toElement();
			basePitch = 69 - it.attribute("basenote", "69").toInt();
			if (it.attribute("usemasterpitch", "1").toInt())
			{
				basePitch += masterPitch;
			}
			const QString volume = it.hasAttribute("vol")
					? it.attribute("vol")
					: it.attribute("volume", "100");
			baseVolume = LocaleHelper::toDouble(volume) / 100.0;
			return true;
		}
	}
	return false;
}

void appendVarLen(QByteArray& out, uint32_t value)
{
	uint8_t bytes[5];
	int count = 0;
	bytes[count++] = static_cast<uint8_t>(value & 0x7F);
	while ((value >>= 7) != 0)
	{
		bytes[count++] = static_cast<uint8_t>((value & 0x7F) | 0x80);
	}
	for (int i = count - 1; i >= 0; --i)
	{
		out.append(static_cast<char>(bytes[i]));
	}
}

void appendU16(QByteArray& out, uint16_t value)
{
	out.append(static_cast<char>((value >> 8) & 0xFF));
	out.append(static_cast<char>(value & 0xFF));
}

void appendU32(QByteArray& out, uint32_t value)
{
	out.append(static_cast<char>((value >> 24) & 0xFF));
	out.append(static_cast<char>((value >> 16) & 0xFF));
	out.append(static_cast<char>((value >> 8) & 0xFF));
	out.append(static_cast<char>(value & 0xFF));
}

struct MidiEvent
{
	int tick = 0;
	int priority = 0;
	uint32_t order = 0;
	QByteArray data;
};

void addMetaEvent(std::vector<MidiEvent>& events, int tick, int priority,
			uint32_t order, uint8_t type, const QByteArray& payload)
{
	MidiEvent ev;
	ev.tick = tick;
	ev.priority = priority;
	ev.order = order;
	ev.data.append(static_cast<char>(0xFF));
	ev.data.append(static_cast<char>(type));
	appendVarLen(ev.data, static_cast<uint32_t>(payload.size()));
	ev.data.append(payload);
	events.push_back(std::move(ev));
}

QByteArray buildTrackChunk(const ExportTrack& track, int channel, bool includeMeta,
			int tempo, int timeSigNumerator, int timeSigDenominator)
{
	std::vector<MidiEvent> events;
	uint32_t order = 0;

	if (!track.name.isEmpty())
	{
		addMetaEvent(events, 0, 0, order++, 0x03, track.name.toUtf8());
	}

	if (includeMeta)
	{
		const uint32_t microseconds = tempo > 0
				? static_cast<uint32_t>(std::lround(60000000.0 / tempo))
				: 500000;
		QByteArray tempoPayload;
		tempoPayload.append(static_cast<char>((microseconds >> 16) & 0xFF));
		tempoPayload.append(static_cast<char>((microseconds >> 8) & 0xFF));
		tempoPayload.append(static_cast<char>(microseconds & 0xFF));
		addMetaEvent(events, 0, 1, order++, 0x51, tempoPayload);

		int denominator = std::max(1, timeSigDenominator);
		uint8_t denominatorPow = 0;
		while ((1 << denominatorPow) < denominator && denominatorPow < 7)
		{
			++denominatorPow;
		}
		QByteArray timeSigPayload;
		timeSigPayload.append(static_cast<char>(std::clamp(timeSigNumerator, 1, 255)));
		timeSigPayload.append(static_cast<char>(denominatorPow));
		timeSigPayload.append(static_cast<char>(24));
		timeSigPayload.append(static_cast<char>(8));
		addMetaEvent(events, 0, 1, order++, 0x58, timeSigPayload);
	}

	for (const auto& note : track.notes)
	{
		const int startTick = std::max(0, lmmsTicksToMidi(note.time));
		const int endTick = std::max(startTick + 1,
				lmmsTicksToMidi(note.time + std::max(1, note.duration)));
		const uint8_t pitch = static_cast<uint8_t>(std::clamp(note.pitch, 0, 127));
		const uint8_t velocity = static_cast<uint8_t>(std::clamp(note.velocity, 1, 127));

		MidiEvent on;
		on.tick = startTick;
		on.priority = 3; // after note-offs at the same tick
		on.order = order++;
		on.data.append(static_cast<char>(0x90 | channel));
		on.data.append(static_cast<char>(pitch));
		on.data.append(static_cast<char>(velocity));
		events.push_back(std::move(on));

		MidiEvent off;
		off.tick = endTick;
		off.priority = 2;
		off.order = order++;
		off.data.append(static_cast<char>(0x80 | channel));
		off.data.append(static_cast<char>(pitch));
		off.data.append(static_cast<char>(64));
		events.push_back(std::move(off));
	}

	std::sort(events.begin(), events.end(), [](const MidiEvent& a, const MidiEvent& b) {
		if (a.tick != b.tick) { return a.tick < b.tick; }
		if (a.priority != b.priority) { return a.priority < b.priority; }
		return a.order < b.order;
	});

	QByteArray body;
	int lastTick = 0;
	for (const auto& ev : events)
	{
		appendVarLen(body, static_cast<uint32_t>(std::max(0, ev.tick - lastTick)));
		body.append(ev.data);
		lastTick = ev.tick;
	}
	appendVarLen(body, 0);
	body.append(static_cast<char>(0xFF));
	body.append(static_cast<char>(0x2F));
	body.append(static_cast<char>(0x00));

	QByteArray chunk;
	chunk.append("MTrk", 4);
	appendU32(chunk, static_cast<uint32_t>(body.size()));
	chunk.append(body);
	return chunk;
}

} // namespace


MidiExport::MidiExport() : ExportFilter( &midiexport_plugin_descriptor)
{
}




bool MidiExport::tryExport(const TrackContainer::TrackList &tracks,
			const TrackContainer::TrackList &patternStoreTracks,
			int tempo, int masterPitch, const QString &filename)
{
	std::vector<ExportTrack> exportTracks;

	// Pattern track clip ranges, aligned with the pattern columns used by
	// the pattern store instrument tracks. Muted pattern tracks contribute
	// an empty range list so the columns stay aligned.
	std::vector<std::vector<std::pair<int, int>>> plists;
	bool anyActivePattern = false;
	for (Track* track : tracks)
	{
		if (track == nullptr || track->type() != Track::Type::Pattern)
		{
			continue;
		}
		std::vector<std::pair<int, int>> plist;
		if (isActiveTrack(track))
		{
			DataFile dataFile(DataFile::Type::SongProject);
			const QDomElement element = track->saveState(dataFile, dataFile.content());
			for (QDomNode n = element.firstChild(); !n.isNull(); n = n.nextSibling())
			{
				if (n.nodeName() != "patternclip")
				{
					continue;
				}
				const QDomElement clip = n.toElement();
				if (clip.attribute("muted", "0").toInt() != 0)
				{
					continue;
				}
				const int pos = clip.attribute("pos", "0").toInt();
				const int len = clip.attribute("len", "0").toInt();
				if (len > 0)
				{
					plist.emplace_back(pos, pos + len);
				}
			}
			std::sort(plist.begin(), plist.end());
			if (!plist.empty())
			{
				anyActivePattern = true;
			}
		}
		plists.push_back(std::move(plist));
	}

	// Regular instrument tracks from the song editor.
	for (Track* track : tracks)
	{
		if (track == nullptr || track->type() != Track::Type::Instrument ||
				!isActiveTrack(track))
		{
			continue;
		}
		auto* instTrack = dynamic_cast<InstrumentTrack*>(track);
		if (instTrack == nullptr)
		{
			continue;
		}

		DataFile dataFile(DataFile::Type::SongProject);
		const QDomElement element = instTrack->saveState(dataFile, dataFile.content());

		int basePitch = 0;
		double baseVolume = 1.0;
		readTrackInstrumentSettings(element, masterPitch, basePitch, baseVolume);

		std::vector<ExportNote> notes;
		for (QDomNode n = element.firstChild(); !n.isNull(); n = n.nextSibling())
		{
			if (n.nodeName() == "midiclip")
			{
				const QDomElement clip = n.toElement();
				const int baseTime = clip.attribute("pos", "0").toInt() +
						clip.attribute("off", "0").toInt();
				appendMidiClipNotes(notes, n, basePitch, baseVolume, baseTime);
			}
		}

		if (!notes.empty())
		{
			exportTracks.push_back({track->name(), std::move(notes)});
		}
	}

	// Instrument tracks living in the pattern store, expanded over the
	// active pattern track clips.
	if (anyActivePattern)
	{
		for (Track* track : patternStoreTracks)
		{
			if (track == nullptr || track->type() != Track::Type::Instrument ||
					!isActiveTrack(track))
			{
				continue;
			}
			auto* instTrack = dynamic_cast<InstrumentTrack*>(track);
			if (instTrack == nullptr)
			{
				continue;
			}

			DataFile dataFile(DataFile::Type::SongProject);
			const QDomElement element = instTrack->saveState(dataFile, dataFile.content());

			int basePitch = 0;
			double baseVolume = 1.0;
			readTrackInstrumentSettings(element, masterPitch, basePitch, baseVolume);

			std::vector<ExportNote> patternNotes;
			size_t patternIndex = 0;
			for (QDomNode n = element.firstChild(); !n.isNull(); n = n.nextSibling())
			{
				if (n.nodeName() != "midiclip")
				{
					continue;
				}
				const size_t currentIndex = patternIndex++;
				if (currentIndex >= plists.size() || plists[currentIndex].empty())
				{
					continue;
				}

				const QDomElement clip = n.toElement();
				const int len = clip.attribute("steps", "1").toInt() * 12;
				if (len <= 0)
				{
					continue;
				}

				std::vector<ExportNote> patternClip;
				appendMidiClipNotes(patternClip, n, basePitch, baseVolume, 0, false);

				std::vector<ExportNote> expanded;
				for (const auto& range : plists[currentIndex])
				{
					writePatternClip(patternClip, expanded, len, range.first, range.first, range.second);
				}
				processPatternNotes(expanded, INT_MAX);
				patternNotes.insert(patternNotes.end(), expanded.begin(), expanded.end());
			}

			if (!patternNotes.empty())
			{
				exportTracks.push_back({track->name(), std::move(patternNotes)});
			}
		}
	}

	if (exportTracks.empty())
	{
		// Keep the output a valid SMF even when no active track has notes.
		exportTracks.push_back({QString(), {}});
	}

	int timeSigNumerator = 4;
	int timeSigDenominator = 4;
	if (auto* song = Engine::getSong())
	{
		auto& meter = song->getTimeSigModel();
		timeSigNumerator = meter.numeratorModel().value();
		timeSigDenominator = meter.denominatorModel().value();
	}

	// Give every exported track a distinct MIDI channel where possible so
	// importers that split by channel keep the tracks separate. Channel 10
	// (raw 9) is skipped to avoid GM percussion.
	static constexpr std::array<int, 15> kChannels = {
		0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15
	};

	QByteArray fileData;
	fileData.append("MThd", 4);
	appendU32(fileData, 6);
	appendU16(fileData, 1); // format 1: one or more simultaneous tracks
	appendU16(fileData, static_cast<uint16_t>(exportTracks.size()));
	appendU16(fileData, kMidiTicksPerBeat);

	for (size_t i = 0; i < exportTracks.size(); ++i)
	{
		const int channel = kChannels[i % kChannels.size()];
		fileData.append(buildTrackChunk(exportTracks[i], channel, i == 0,
					tempo, timeSigNumerator, timeSigDenominator));
	}

	QFile f(filename);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		return false;
	}
	const qint64 written = f.write(fileData);
	f.close();
	return written == fileData.size();
}



void MidiExport::error()
{
	//qDebug() << "MidiExport error: " << m_error ;
}



extern "C"
{

// necessary for getting instance out of shared lib
PLUGIN_EXPORT Plugin * lmms_plugin_main( Model *, void * _data )
{
	return new MidiExport();
}

}


} // namespace lmms
