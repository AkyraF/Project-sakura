/*
 * UtauVoicebank.h - UTAU voicebank (oto.ini) parsing and alias lookup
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

#ifndef LMMS_UTAU_VOICEBANK_H
#define LMMS_UTAU_VOICEBANK_H

#include <QHash>
#include <QMap>
#include <QMutex>
#include <QSet>
#include <QString>
#include <QVector>

#include <memory>

#include "Sample.h"

namespace lmms
{

// Normalize a lyric/alias string for matching: NFC composition (OU's
// string.Normalize()), ideographic space -> ASCII space, full-width
// ASCII -> ASCII, half-width katakana -> full-width katakana (voicing
// marks U+3099/U+309A compose under NFC), BOM dropped. Applied to oto
// aliases at load and to every phonemizer test string, so unusually
// encoded inputs (decomposed dakuten, half-width kana, full-width
// romaji) still recognize the bank's slices.
inline QString utauNormalizeText(const QString& in)
{
	static const QString halfToFull = QStringLiteral(
		"。、「」・ヲァィゥェォャュョッーアイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワン");
	Q_ASSERT(halfToFull.size() == 61);
	QString out;
	out.reserve(in.size());
	for (const QChar c : in)
	{
		const ushort u = c.unicode();
		if (u == 0xFEFF)
			continue;
		if (u == 0x3000)
		{
			out += QLatin1Char(' ');
			continue;
		}
		if (u >= 0xFF01 && u <= 0xFF5E)
		{
			out += QChar(u - 0xFEE0);
			continue;
		}
		if (u >= 0xFF61 && u <= 0xFF9D)
		{
			out += halfToFull.at(u - 0xFF61);
			continue;
		}
		if (u == 0xFF9E)
		{
			out += QChar(0x3099);
			continue;
		}
		if (u == 0xFF9F)
		{
			out += QChar(0x309A);
			continue;
		}
		out += c;
	}
	return out.normalized(QString::NormalizationForm_C);
}

// One row of an oto.ini file: a singable slice of a .wav file.
struct UtauOtoEntry
{
	QString alias;
	QString wavPath; // absolute
	double offsetMs = 0.0; // start of the slice
	double consonantMs = 0.0; // offset -> steady vowel
	double cutoffMs = -1.0; // OpenUtau convention: <0 = duration from offset; >=0 = ms trimmed from file end
	double preutteranceMs = 0.0;
	double overlapMs = 0.0;
	int nominalPitch = 60; // MIDI note the slice was recorded at (best guess)
	QString core; // alias stripped of subbank prefix/suffix (filled at load)
	int subbankIndex = -1; // index into UtauVoicebank subbanks, -1 = none
	// VOCALOID4 segment source (empty for UTAU file-backed entries):
	// the sample lives in a packed .ddb blob at segOffset (nominal
	// index offset; the SND header is located by reverse search).
	QString segDdbPath;
	qint64 segOffset = -1;
};

// One character.yaml subbank: pitch prefix + color suffix + tone range.
struct UtauSubbank
{
	QString color;
	QString prefix;
	QString suffix;
	int toneLo = -1; // MIDI, inclusive (-1 = unbounded)
	int toneHi = -1;
};

// A classic UTAU voicebank folder: character.txt plus oto.ini files in
// the root and/or pitch subfolders. Indexing is done once at load
// (GUI thread); alias lookup and wav decoding are safe to call from
// the audio thread afterwards (decode happens lazily per wav file).
class UtauVoicebank
{
public:
	bool load(const QString& folder, QString& error);
	bool isLoaded() const { return !m_entries.isEmpty(); }
	const QString& folder() const { return m_folder; }
	const QString& name() const { return m_name; }
	const QString& portraitFile() const { return m_portraitFile; }
	const QString& imageFile() const { return m_imageFile; }
	double portraitOpacity() const { return m_portraitOpacity; }
	int portraitHeight() const { return m_portraitHeight; }
	int aliasCount() const { return m_entries.size(); }

	// Voice colors declared in character.yaml subbanks, in
	// declaration order ("" = default color).
	QStringList availableColors() const;

	// Best-matching entry for a lyric at a MIDI pitch in the wanted
	// voice color (by value, so callers on the audio thread never hold
	// a pointer into the index across a bank reload).

	// Try several candidate alias strings in order (VCV phonemizer
	// style: "{prevVowel} {lyric}", "* {lyric}", lyric, "- {lyric}");
	// the first candidate with a strong match wins. matchedTest
	// receives the winning candidate string.
	bool findAliasForTests(const QStringList& tests, int midiPitch,
			const QString& wantedColor, UtauOtoEntry& out, QString& matchedTest) const;

	// Decoded (and cached) wav for an entry, or nullptr on failure.
	std::shared_ptr<const SampleBuffer> bufferFor(const UtauOtoEntry& entry);

	// MOD+ tone-difference data from the entry's .frq file (semitone
	// deviations from the average tone), split at the consonant point.
	struct FrqToneDiff
	{
		QVector<double> fix; // consonant region [offset, consonant)
		QVector<double> stretch; // vowel region [consonant, cutoff)
		int hopSize = 256;
		bool loaded = false;
	};
	// Exact-match alias indexes (built once per bank load, shared
	// across tracks via the parse cache).
	struct AliasIndex
	{
		QHash<QString, QVector<int>> core;
		QHash<QString, QVector<int>> alias;
		QHash<QString, QVector<int>> coreLower;
		QHash<QString, QVector<int>> aliasLower;
	};
	FrqToneDiff frqToneDiffFor(const UtauOtoEntry& entry) const;

	// Presamp settings (defaults from UtauV Presamp.cs; overridden by
	// presamp.ini in the voicebank root when present).
	const QString& presampVcvPad() const { return m_presampVcvPad; }
	const QString& presampVcpad() const { return m_presampVcpad; }
	const QStringList& presampPriorities() const { return m_presampPriorities; }
	bool presampMustVc() const { return m_presampMustVc; }
	const QString& presampCFlags() const { return m_presampCFlags; }
	const QMap<QString, QString>& presampReplace() const { return m_presampReplace; }
	// Dictionary decomposition from presamp.ini [VOWEL]/[CONSONANT]
	// (sound -> vowel/consonant). Empty when the bank ships neither.
	const QMap<QString, QString>& presampPhonemeVowel() const { return m_presampPhonemeVowel; }
	const QMap<QString, QString>& presampPhonemeConsonant() const { return m_presampPhonemeConsonant; }
	const QStringList& presampNums() const { return m_presampNums; }
	const QStringList& presampAppends() const { return m_presampAppends; }
	const QStringList& presampPitches() const { return m_presampPitches; }
	bool hasPresampDict() const { return !m_presampPhonemeVowel.isEmpty() || !m_presampPhonemeConsonant.isEmpty(); }
	bool presampNotCrossfade(const QString& consonant) const
	{ return m_presampNotCrossfade.contains(consonant); }

	// Voice color of an entry's subbank ("" when unknown/default).
	QString colorOfEntry(const UtauOtoEntry& entry) const;

	// Decode voicebank text files (UTF-8 preferred, CP932 fallback).
	static QString decodeText(const QByteArray& bytes);
	// Strip a leading pitch token ("D4_", "F#3 ", ...) from an alias.
	static QString coreAlias(const QString& alias);
	// Parse a pitch name like "C4"/"F#3" anywhere in s; -1 if none.
	static int pitchFromName(const QString& s);

private:
	bool findBestForLyric(const QString& wanted, int midiPitch, const QString& wantedColor,
			UtauOtoEntry& out, int* tierOut) const;
	void parseOtoFile(const QString& otoPath, QVector<UtauOtoEntry>& out) const;
	// VOCALOID4 loader: parse a style folder's .ddi/.ddb pair in place
	// (community format research, yuukawahiroshi/ddb-tools, MIT).
	bool parseVocaloidBank(const QString& ddiPath, const QString& ddbPath,
			QVector<UtauOtoEntry>& out, QString& error) const;

	QString m_folder;
	QString m_name;
	QString m_portraitFile;
	QString m_imageFile;
	double m_portraitOpacity = 1.0;
	int m_portraitHeight = 0;
	QVector<UtauOtoEntry> m_entries;
	QString m_presampVcvPad = QStringLiteral(" ");
	QString m_presampVcpad = QStringLiteral(" ");
	QStringList m_presampPriorities = {"k", "ky", "g", "gy", "t", "ty",
			"d", "dy", "ch", "ts", "b", "by", "p", "py", "r", "ry"};
	bool m_presampMustVc = false;
	QString m_presampCFlags = QStringLiteral("p0");
	QMap<QString, QString> m_presampReplace;
	QMap<QString, QString> m_presampPhonemeVowel;
	QMap<QString, QString> m_presampPhonemeConsonant;
	QStringList m_presampNums, m_presampAppends, m_presampPitches;
	QSet<QString> m_presampNotCrossfade;
	QVector<UtauSubbank> m_subbanks;

	mutable QMutex m_mutex; // guards m_entries swap + m_lookupCache
	mutable QMap<QString, int> m_lookupCache; // "lyric|pitch" -> entry index (-1 = none)
	// Load-time exact-match indexes (guarded by m_mutex, built at load).
	std::shared_ptr<const AliasIndex> m_index; // guarded by m_mutex (immutable after load)

	QMutex m_bufferMutex; // guards m_buffers
	QMap<QString, std::shared_ptr<const SampleBuffer>> m_buffers;
	size_t m_bufferBytes = 0; // guarded by m_bufferMutex
	QVector<QString> m_bufferOrder; // insertion order, FIFO eviction

	mutable QMutex m_frqMutex; // guards m_frqCache
	mutable QMap<QString, FrqToneDiff> m_frqCache;
};

} // namespace lmms

#endif // LMMS_UTAU_VOICEBANK_H
