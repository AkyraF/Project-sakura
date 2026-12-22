/*
 * UtauVoicebank.cpp - UTAU voicebank (oto.ini) parsing and alias lookup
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

#include "UtauVoicebank.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QStringConverter>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>

#if defined(Q_OS_WIN)
#include <windows.h>
#endif

namespace lmms
{

namespace
{

int semitoneOf(char letter, bool sharp)
{
	int base = 0;
	switch (letter)
	{
	case 'C': case 'c': base = 0; break;
	case 'D': case 'd': base = 2; break;
	case 'E': case 'e': base = 4; break;
	case 'F': case 'f': base = 5; break;
	case 'G': case 'g': base = 7; break;
	case 'A': case 'a': base = 9; break;
	case 'B': case 'b': base = 11; break;
	default: return -1;
	}
	return base + (sharp ? 1 : 0);
}

// Prefer UTF-8; Japanese banks are traditionally Shift-JIS. Pick the
// decoding with fewer replacement characters.
int replacementCount(const QString& s)
{
	int n = 0;
	for (const QChar c : s)
		if (c == QChar(0xFFFD))
			++n;
	return n;
}

double parseDouble(const QString& s, double fallback)
{
	bool ok = false;
	const double v = s.trimmed().toDouble(&ok);
	return ok ? v : fallback;
}

// Fully parsed voicebank state, cached per folder so multi-track
// projects using the same bank parse oto.ini/character.yaml/
// presamp.ini once instead of once per track.
struct CachedBank
{
	QVector<UtauOtoEntry> entries;
	QVector<UtauSubbank> subbanks;
	QString name;
	QString portraitFile;
	QString imageFile;
	double portraitOpacity = 1.0;
	int portraitHeight = 0;
	QString presampVcvPad = QStringLiteral(" ");
	QString presampVcpad = QStringLiteral(" ");
	QStringList presampPriorities;
	bool presampMustVc = false;
	QString presampCFlags = QStringLiteral("p0");
	QMap<QString, QString> presampReplace;
	QMap<QString, QString> presampPhonemeVowel;
	QMap<QString, QString> presampPhonemeConsonant;
	QStringList presampNums;
	QStringList presampAppends;
	QStringList presampPitches;
	QSet<QString> presampNotCrossfade;
	std::shared_ptr<const UtauVoicebank::AliasIndex> index;
};

} // namespace

QString UtauVoicebank::decodeText(const QByteArray& bytes)
{
	QStringDecoder utf8(QStringDecoder::Utf8);
	const QString fromUtf8 = utf8.decode(bytes);
	QString best = fromUtf8;
	int bestReplacements = replacementCount(fromUtf8);

#if defined(Q_OS_WIN)
	// Japanese UTAU banks are traditionally Shift-JIS. This Qt build's
	// QStringDecoder has no Shift-JIS support (invalid decoder -> empty
	// output), so decode through the Windows CP932 code page instead.
	if (bestReplacements > 0 && !bytes.isEmpty())
	{
		constexpr UINT kCodePage932 = 932;
		const int wlen = MultiByteToWideChar(kCodePage932, 0, bytes.constData(), bytes.size(), nullptr, 0);
		if (wlen > 0)
		{
			QString fromCp932;
			fromCp932.resize(wlen);
			MultiByteToWideChar(kCodePage932, 0, bytes.constData(), bytes.size(),
					reinterpret_cast<LPWSTR>(fromCp932.data()), wlen);
			if (!fromCp932.isEmpty() && replacementCount(fromCp932) < bestReplacements)
				best = fromCp932;
		}
	}
#endif
	return best;
}

int UtauVoicebank::pitchFromName(const QString& s)
{
	static const QRegularExpression re(QStringLiteral("([A-Ga-g])(#)?([0-9])"));
	const auto match = re.match(s);
	if (!match.hasMatch())
		return -1;
	const int semi = semitoneOf(match.captured(1).at(0).toLatin1(), match.captured(2).length() > 0);
	if (semi < 0)
		return -1;
	const int octave = match.captured(3).toInt();
	return (octave + 1) * 12 + semi;
}

QString UtauVoicebank::coreAlias(const QString& alias)
{
	static const QRegularExpression re(QStringLiteral("^[A-Ga-g]#?[0-9][\\s_\\-]*"));
	const auto match = re.match(alias);
	if (match.hasMatch() && match.capturedEnd(0) < alias.length())
		return alias.mid(match.capturedEnd(0));
	return alias;
}

bool UtauVoicebank::load(const QString& folder, QString& error)
{
	QVector<UtauOtoEntry> entries;
	QString name = QFileInfo(folder).fileName();
	static QMap<QString, CachedBank> bankCache;
	static std::mutex bankCacheMutex;
	const QString bankKey = QFileInfo(folder).canonicalFilePath().isEmpty()
			? QFileInfo(folder).absoluteFilePath()
			: QFileInfo(folder).canonicalFilePath();
	{
		std::lock_guard<std::mutex> lock(bankCacheMutex);
		const auto cit = bankCache.constFind(bankKey);
		if (cit != bankCache.constEnd())
		{
			const CachedBank& cb = cit.value();
			m_presampVcvPad = cb.presampVcvPad;
			m_presampVcpad = cb.presampVcpad;
			m_presampPriorities = cb.presampPriorities;
			m_presampMustVc = cb.presampMustVc;
			m_presampCFlags = cb.presampCFlags;
			m_presampReplace = cb.presampReplace;
			m_presampPhonemeVowel = cb.presampPhonemeVowel;
			m_presampPhonemeConsonant = cb.presampPhonemeConsonant;
			m_presampNums = cb.presampNums;
			m_presampAppends = cb.presampAppends;
			m_presampPitches = cb.presampPitches;
			m_presampNotCrossfade = cb.presampNotCrossfade;
			m_portraitFile = cb.portraitFile;
			m_imageFile = cb.imageFile;
			m_portraitOpacity = cb.portraitOpacity;
			m_portraitHeight = cb.portraitHeight;
			m_subbanks = cb.subbanks;
			{
				QMutexLocker locker(&m_mutex);
				m_entries = cb.entries;
				m_index = cb.index;
				m_lookupCache.clear();
			}
			{
				QMutexLocker locker(&m_bufferMutex);
				m_buffers.clear();
				m_bufferOrder.clear();
				m_bufferBytes = 0;
			}
			m_folder = folder;
			m_name = cb.name;
			return true;
		}
	}
	m_presampVcvPad = QStringLiteral(" ");
	m_presampVcpad = QStringLiteral(" ");
	m_presampPriorities = {"k", "ky", "g", "gy", "t", "ty",
			"d", "dy", "ch", "ts", "b", "by", "p", "py", "r", "ry"};

	// presamp.ini overrides, if the bank ships one. OU Ini parsing is
	// untrimmed: pad values keep their spaces (VCVPAD=<space> is a
	// single space, not empty), and [PRIORITY]/[MUSTVC]/[CFLAGS] carry
	// their value as the first bare line under the header (no '=').
	m_presampMustVc = false;
	m_presampCFlags = QStringLiteral("p0");
	m_presampReplace.clear();
	m_presampPhonemeVowel.clear();
	m_presampPhonemeConsonant.clear();
	m_presampNums.clear();
	m_presampAppends.clear();
	m_presampPitches.clear();
	m_presampNotCrossfade.clear();
	{
		QFile presampFile(QDir(folder).filePath(QStringLiteral("presamp.ini")));
		if (presampFile.open(QIODevice::ReadOnly))
		{
			const QString text = decodeText(presampFile.readAll());
			QString section;
			bool priorityDone = false, mustVcDone = false, cflagsDone = false;
			for (const auto& rawLine : text.split('\n'))
			{
				const QString raw = rawLine.endsWith(QLatin1Char('\r'))
						? rawLine.left(rawLine.length() - 1) : rawLine;
				const QString line = raw.trimmed();
				if (line.startsWith('[') && line.endsWith(']'))
				{
					section = line.toUpper();
					continue;
				}
				if (line.isEmpty() || line.startsWith(QLatin1Char(';')) ||
						line.startsWith(QLatin1Char('#')))
					continue;
				if (section == QStringLiteral("[PRIORITY]") && !priorityDone)
				{
					QStringList priorities;
					for (const auto& p : line.split(','))
					{
						const QString t = p.trimmed();
						if (!t.isEmpty())
							priorities.append(t);
					}
					if (!priorities.isEmpty())
						m_presampPriorities = priorities;
					priorityDone = true;
					continue;
				}
				if (section == QStringLiteral("[MUSTVC]") && !mustVcDone)
				{
					if (line == QStringLiteral("1"))
						m_presampMustVc = true;
					else if (line == QStringLiteral("0"))
						m_presampMustVc = false;
					mustVcDone = true;
					continue;
				}
				if (section == QStringLiteral("[CFLAGS]") && !cflagsDone)
				{
					m_presampCFlags = line;
					cflagsDone = true;
					continue;
				}
				if (section == QStringLiteral("[NUM]") ||
						section == QStringLiteral("[APPEND]") ||
						section == QStringLiteral("[PITCH]"))
				{
					if (section == QStringLiteral("[NUM]"))
						m_presampNums.append(line);
					else if (section == QStringLiteral("[APPEND]"))
						m_presampAppends.append(line);
					else
						m_presampPitches.append(line);
					continue;
				}
				const int eq = raw.indexOf('=');
				if (eq < 0)
					continue;
				const QString key = raw.left(eq).trimmed().toUpper();
				const QString valueRaw = raw.mid(eq + 1); // untrimmed (pads!)
				const QString value = valueRaw.trimmed();
				if (section == QStringLiteral("[ALIAS]"))
				{
					if (key == QStringLiteral("VCVPAD"))
						m_presampVcvPad = valueRaw;
					else if (key == QStringLiteral("VCPAD"))
						m_presampVcpad = valueRaw;
				}
				else if (section == QStringLiteral("[REPLACE]"))
				{
					const QString from = raw.left(eq).trimmed();
					if (!from.isEmpty())
						m_presampReplace.insert(from, value);
				}
				else if (section == QStringLiteral("[VOWEL]"))
				{
					// a=あ=ぁ,あ,か,...=100
					const QStringList parts = raw.split(QLatin1Char('='));
					if (parts.size() >= 4)
					{
						const QString vowelLower = parts[0].trimmed();
						for (const auto& sound : parts[2].split(QLatin1Char(',')))
						{
							const QString s = sound.trimmed();
							if (!s.isEmpty() && !vowelLower.isEmpty())
								m_presampPhonemeVowel.insert(s, vowelLower);
						}
					}
				}
				else if (section == QStringLiteral("[CONSONANT]"))
				{
					// k=か,き,く,...=0
					const QStringList parts = raw.split(QLatin1Char('='));
					if (parts.size() >= 3)
					{
						const QString consonant = parts[0].trimmed();
						if (!consonant.isEmpty())
						{
							if (parts.size() >= 3 && parts[2].trimmed() == QStringLiteral("1"))
								m_presampNotCrossfade.insert(consonant);
							m_presampPhonemeConsonant.insert(consonant, consonant);
							for (const auto& sound : parts[1].split(QLatin1Char(',')))
							{
								const QString s = sound.trimmed();
								if (!s.isEmpty())
									m_presampPhonemeConsonant.insert(s, consonant);
							}
						}
					}
				}
			}
		}
	}

	// Phenomizer Engine U loads UTAU voicebanks (oto.ini) only. VOCALOID
	// libraries (.ddi/.ddb) belong to Phenomizer Engine V; reject them here
	// with a clear message instead of half-loading.
	{
		const auto dirHasVocaloidFiles = [](const QString& dir) {
			return !QDir(dir).entryList(
					{QStringLiteral("*.ddi"), QStringLiteral("*.ddb")}, QDir::Files).isEmpty();
		};
		bool looksVocaloid = dirHasVocaloidFiles(folder);
		if (!looksVocaloid)
		{
			for (const QString& sub : QDir(folder).entryList(
					{QStringLiteral("*")}, QDir::Dirs | QDir::NoDotAndDotDot))
			{
				if (dirHasVocaloidFiles(QDir(folder).filePath(sub)))
				{
					looksVocaloid = true;
					break;
				}
			}
		}
		if (looksVocaloid)
		{
			error = QObject::tr("'%1' is a VOCALOID library (.ddi/.ddb); VOCALOID banks can only "
					"be loaded by Phenomizer Engine V. Phenomizer Engine U loads UTAU "
					"voicebanks (oto.ini) only.").arg(folder);
			return false;
		}
	}
	// Bank display name from character.txt ("name=..." line).
	const QString characterPath = QDir(folder).filePath(QStringLiteral("character.txt"));
	QFile characterFile(characterPath);
	if (characterFile.open(QIODevice::ReadOnly))
	{
		const QString text = decodeText(characterFile.readAll());
		for (const auto& line : text.split('\n'))
		{
			const QString trimmed = line.trimmed();
			if (trimmed.startsWith(QStringLiteral("name="), Qt::CaseInsensitive))
			{
				const QString n = trimmed.mid(5).trimmed();
				if (!n.isEmpty())
					name = n;
				break;
			}
		}
	}

	// Subbanks from character.yaml (prefix/suffix/tone_ranges per color).
	m_subbanks.clear();
	m_portraitFile.clear();
	m_imageFile.clear();
	m_portraitOpacity = 1.0;
	m_portraitHeight = 0;
	{
		QFile yamlFile(QDir(folder).filePath(QStringLiteral("character.yaml")));
		if (yamlFile.open(QIODevice::ReadOnly))
		{
			const QString text = decodeText(yamlFile.readAll());
			auto unquote = [](QString v) {
				v = v.trimmed();
				if (v.length() >= 2 && v.startsWith(QLatin1Char('"')) && v.endsWith(QLatin1Char('"')))
					v = v.mid(1, v.length() - 2);
				return v;
			};
			bool inSubbanks = false;
			bool inRanges = false;
			bool hasCur = false;
			UtauSubbank cur;
			auto flush = [&]() {
				if (hasCur)
				{
					m_subbanks.push_back(cur);
					cur = UtauSubbank{};
					hasCur = false;
				}
			};
			static const QRegularExpression pitchRe(QStringLiteral("([A-Ga-g]#?[0-9])"));
			for (const auto& rawLine : text.split('\n'))
			{
				const QString line = rawLine.trimmed();
				if (line.startsWith(QStringLiteral("subbanks:")))
				{
					inSubbanks = true;
					continue;
				}
				if (!inSubbanks)
				{
					if (line.startsWith(QStringLiteral("portrait:")))
						m_portraitFile = unquote(line.mid(9));
					else if (line.startsWith(QStringLiteral("image:")))
						m_imageFile = unquote(line.mid(6));
					else if (line.startsWith(QStringLiteral("portrait_opacity:")))
					{
						bool ok = false;
						const double v = unquote(line.mid(17)).toDouble(&ok);
						if (ok)
							m_portraitOpacity = std::clamp(v, 0.0, 1.0);
					}
					else if (line.startsWith(QStringLiteral("portrait_height:")))
					{
						bool ok = false;
						const int v = unquote(line.mid(16)).toInt(&ok);
						if (ok)
							m_portraitHeight = std::max(0, v);
					}
					continue;
				}
				if (line.startsWith(QStringLiteral("- color:")))
				{
					flush();
					hasCur = true;
					inRanges = false;
					cur.color = utauNormalizeText(unquote(line.mid(8)));
				}
				else if (!hasCur)
				{
					continue;
				}
				else if (line.startsWith(QStringLiteral("prefix:")))
					cur.prefix = utauNormalizeText(unquote(line.mid(7)));
				else if (line.startsWith(QStringLiteral("suffix:")))
					cur.suffix = utauNormalizeText(unquote(line.mid(7)));
				else if (line == QStringLiteral("tone_ranges:"))
					inRanges = true;
				else if (inRanges && line.startsWith(QStringLiteral("- ")))
				{
					int first = -1, last = -1;
					auto matches = pitchRe.globalMatch(line.mid(2));
					while (matches.hasNext())
					{
						const int p = pitchFromName(matches.next().captured(1));
						if (first < 0)
							first = p;
						last = p;
					}
					if (first >= 0)
					{
						cur.toneLo = first;
						cur.toneHi = last >= 0 ? last : first;
					}
				}
				else if (!line.startsWith(QLatin1Char('-')) && !line.isEmpty() &&
						!line.startsWith(QLatin1Char('#')))
				{
					// Left the subbanks list (dedented top-level key is
					// not detectable here; stop only on known siblings).
					if (line.startsWith(QStringLiteral("portrait")) ||
							line.startsWith(QStringLiteral("default_phonemizer")) ||
							line.startsWith(QStringLiteral("version:")))
					{
						flush();
						break;
					}
				}
			}
			flush();
		}
	}

	// Portrait fallback for banks without character.yaml image fields:
	// first root-level *portrait* / *image* picture file.
	if (m_portraitFile.isEmpty() && m_imageFile.isEmpty())
	{
		const QStringList names = QDir(folder).entryList(
				{QStringLiteral("*.png"), QStringLiteral("*.jpg"), QStringLiteral("*.jpeg")},
				QDir::Files);
		for (const auto& n : names)
		{
			if (n.contains(QStringLiteral("portrait"), Qt::CaseInsensitive))
				m_portraitFile = n;
			else if (n.contains(QStringLiteral("image"), Qt::CaseInsensitive))
				m_imageFile = n;
		}
	}

	QDirIterator it(folder, QDirIterator::Subdirectories);
	int otoFiles = 0;
	while (it.hasNext())
	{
		const QString path = it.next();
		if (QFileInfo(path).fileName().compare(QStringLiteral("oto.ini"), Qt::CaseInsensitive) != 0)
			continue;
		++otoFiles;
		parseOtoFile(path, entries);
	}
	qWarning("[UTAU] voicebank scan: %d oto.ini files, %d entries total", otoFiles, entries.size());

	// Assign subbanks and cores (prefix/suffix stripped) per entry.
	for (auto& e : entries)
	{
		int best = -1;
		int bestKey = -1;
		for (int i = 0; i < m_subbanks.size(); ++i)
		{
			const auto& sb = m_subbanks[i];
			if (!sb.prefix.isEmpty() && !e.alias.startsWith(sb.prefix))
				continue;
			if (!sb.suffix.isEmpty() && !e.alias.endsWith(sb.suffix))
				continue;
			const bool toneIn = sb.toneLo >= 0 && e.nominalPitch >= sb.toneLo &&
					e.nominalPitch <= sb.toneHi;
			const int key = (sb.prefix.length() + sb.suffix.length()) * 10 +
					(toneIn ? 5 : 0) + (sb.color.isEmpty() ? 2 : 0);
			if (key > bestKey)
			{
				bestKey = key;
				best = i;
			}
		}
		e.subbankIndex = best;
		if (best >= 0)
		{
			const auto& sb = m_subbanks[best];
			e.core = e.alias.mid(sb.prefix.length(),
					e.alias.length() - sb.prefix.length() - sb.suffix.length());
		}
		else
		{
			e.core = coreAlias(e.alias);
		}
	}

	if (entries.isEmpty())
	{
		error = QObject::tr("No aliases found in %1 (no oto.ini entries). "
				"Is this a UTAU voicebank folder?").arg(folder);
		return false;
	}

	{
		QMutexLocker locker(&m_mutex);
		m_entries = entries;
		auto index = std::make_shared<AliasIndex>();
		for (int i = 0; i < m_entries.size(); ++i)
		{
			const auto& e = m_entries[i];
			index->core[e.core].push_back(i);
			index->alias[e.alias].push_back(i);
			index->coreLower[e.core.toLower()].push_back(i);
			index->aliasLower[e.alias.toLower()].push_back(i);
		}
		m_index = index;
		m_lookupCache.clear();
	}
	{
		QMutexLocker locker(&m_bufferMutex);
		m_buffers.clear();
		m_bufferOrder.clear();
		m_bufferBytes = 0;
	}
	{
		std::lock_guard<std::mutex> lock(bankCacheMutex);
		CachedBank cb;
		cb.entries = m_entries;
		cb.index = m_index;
		cb.subbanks = m_subbanks;
		cb.name = name;
		cb.portraitFile = m_portraitFile;
		cb.imageFile = m_imageFile;
		cb.portraitOpacity = m_portraitOpacity;
		cb.portraitHeight = m_portraitHeight;
		cb.presampVcvPad = m_presampVcvPad;
		cb.presampVcpad = m_presampVcpad;
		cb.presampPriorities = m_presampPriorities;
		cb.presampMustVc = m_presampMustVc;
		cb.presampCFlags = m_presampCFlags;
		cb.presampReplace = m_presampReplace;
		cb.presampPhonemeVowel = m_presampPhonemeVowel;
		cb.presampPhonemeConsonant = m_presampPhonemeConsonant;
		cb.presampNums = m_presampNums;
		cb.presampAppends = m_presampAppends;
		cb.presampPitches = m_presampPitches;
		cb.presampNotCrossfade = m_presampNotCrossfade;
		bankCache[bankKey] = cb;
	}
	m_folder = folder;
	m_name = name;
	return true;
}

void UtauVoicebank::parseOtoFile(const QString& otoPath, QVector<UtauOtoEntry>& out) const
{
	QFile file(otoPath);
	if (!file.open(QIODevice::ReadOnly))
		return;
	const QString text = decodeText(file.readAll());
	const QString otoDir = QFileInfo(otoPath).absolutePath();

	// Pitch implied by the containing folder, e.g. "CALM (D4)".
	const int folderPitch = pitchFromName(QFileInfo(otoDir).fileName());

	for (const auto& rawLine : text.split('\n'))
	{
		const QString line = rawLine.trimmed();
		if (line.isEmpty() || line.startsWith(';'))
			continue;
		const int eq = line.indexOf('=');
		if (eq < 0)
			continue;
		const QString wavName = line.left(eq).trimmed();
		const QStringList fields = line.mid(eq + 1).split(',');
		if (fields.isEmpty() || wavName.isEmpty())
			continue;

		UtauOtoEntry entry;
		entry.alias = utauNormalizeText(fields[0].trimmed());
		if (entry.alias.isEmpty())
			continue;
		entry.wavPath = QDir(otoDir).filePath(wavName);
		// Some banks ship oto.ini files for voice colors/pitches whose
		// wavs are absent (e.g. CALM folders here); skip dead entries.
		if (!QFileInfo::exists(entry.wavPath))
			continue;
		entry.offsetMs = fields.size() > 1 ? parseDouble(fields[1], 0.0) : 0.0;
		entry.consonantMs = fields.size() > 2 ? parseDouble(fields[2], 0.0) : 0.0;
		entry.cutoffMs = fields.size() > 3 ? parseDouble(fields[3], -1.0) : -1.0;
		entry.preutteranceMs = fields.size() > 4 ? parseDouble(fields[4], 0.0) : 0.0;
		entry.overlapMs = fields.size() > 5 ? parseDouble(fields[5], 0.0) : 0.0;

		int pitch = pitchFromName(entry.alias.left(4));
		if (pitch < 0)
			pitch = folderPitch;
		if (pitch < 0)
			pitch = pitchFromName(wavName);
		entry.nominalPitch = pitch >= 0 ? pitch : 60;

		out.push_back(entry);
	}
}

QString UtauVoicebank::colorOfEntry(const UtauOtoEntry& entry) const
{
	if (entry.subbankIndex >= 0 && entry.subbankIndex < m_subbanks.size())
		return m_subbanks[entry.subbankIndex].color;
	return QString();
}

QStringList UtauVoicebank::availableColors() const
{
	// All colors declared in character.yaml subbanks (like OpenUtau's
	// singer color list), in declaration order. A color with no usable
	// oto entries for a given lyric still falls back gracefully in
	// lookup scoring, so listing it is harmless.
	QStringList colors;
	for (const auto& sb : m_subbanks)
	{
		if (!colors.contains(sb.color))
			colors.append(sb.color);
	}
	return colors;
}

bool UtauVoicebank::findAliasForTests(const QStringList& tests, int midiPitch,
		const QString& wantedColor, UtauOtoEntry& out, QString& matchedTest) const
{
	// OpenUtau CheckOtoUntilHit semantics: exact mapped hits are
	// collected across ALL tests; the first color-matching hit in test
	// order wins, otherwise the first hit overall. Our tiered scorer
	// adds two robustness fallbacks on top (OU has none): strong
	// prefix/suffix matches, then loose contains. Crucially, an exact
	// hit on a later test now beats a loose hit on an earlier test —
	// previously a tier-500 loose match on test #1 preempted the exact
	// VCV slice on test #2 and sang the wrong slice.
	auto colorMatches = [this, &wantedColor](const UtauOtoEntry& e) {
		if (e.subbankIndex < 0 || e.subbankIndex >= m_subbanks.size())
			return true; // no subbank info: cannot mismatch
		return m_subbanks[e.subbankIndex].color == wantedColor;
	};

	UtauOtoEntry firstHit;
	QString firstHitTest;
	bool haveFirstHit = false;
	UtauOtoEntry strongHit;
	QString strongTest;
	bool haveStrong = false;
	UtauOtoEntry fallback;
	QString fallbackTest;
	int fallbackTier = -1;

	for (const auto& test : tests)
	{
		UtauOtoEntry candidate;
		int tier = -1;
		if (!findBestForLyric(test, midiPitch, wantedColor, candidate, &tier))
			continue;
		if (tier >= 900)
		{
			if (colorMatches(candidate))
			{
				out = candidate;
				matchedTest = test;
				return true;
			}
			if (!haveFirstHit)
			{
				firstHit = candidate;
				firstHitTest = test;
				haveFirstHit = true;
			}
		}
		else if (tier >= 500)
		{
			if (!haveStrong)
			{
				strongHit = candidate;
				strongTest = test;
				haveStrong = true;
			}
		}
		else if (tier > fallbackTier)
		{
			fallback = candidate;
			fallbackTest = test;
			fallbackTier = tier;
		}
	}
	if (haveFirstHit)
	{
		out = firstHit;
		matchedTest = firstHitTest;
		return true;
	}
	if (haveStrong)
	{
		out = strongHit;
		matchedTest = strongTest;
		return true;
	}
	if (fallbackTier >= 0)
	{
		out = fallback;
		matchedTest = fallbackTest;
		return true;
	}
	return false;
}

bool UtauVoicebank::findBestForLyric(const QString& wantedLyric, int midiPitch,
		const QString& wantedColor, UtauOtoEntry& out, int* tierOut) const
{
	const QString wanted = utauNormalizeText(wantedLyric);
	if (wanted.isEmpty())
		return false;

	auto matchTier = [](const UtauOtoEntry& e, const QString& wanted) {
		const QString& core = e.core.isEmpty() ? e.alias : e.core;
		if (core == wanted)
			return 1000;
		if (e.alias == wanted)
			return 900;
		// Case-insensitive equality (romaji banks recorded as
		// "KA" vs lyric "ka"): below the exact tiers, so an exact
		// hit on any later test still wins (see findAliasForTests).
		if (core.size() == wanted.size() &&
				core.compare(wanted, Qt::CaseInsensitive) == 0)
			return 850;
		if (e.alias.size() == wanted.size() &&
				e.alias.compare(wanted, Qt::CaseInsensitive) == 0)
			return 845;
		if (core.endsWith(wanted))
			return wanted.size() == 1 ? 200 : 600;
		if (core.startsWith(wanted))
			return wanted.size() == 1 ? 200 : 500;
		if (core.contains(wanted))
			return 200;
		return -1;
	};

	const QString cacheKey = wanted + QLatin1Char('|') + QString::number(midiPitch) +
			QLatin1Char('|') + wantedColor;
	// Held for the whole lookup so a concurrent bank reload cannot swap
	// m_entries underneath the scan (returns are by value).
	QMutexLocker locker(&m_mutex);
	{
		const auto it = m_lookupCache.constFind(cacheKey);
		if (it != m_lookupCache.constEnd())
		{
			if (it.value() >= 0 && it.value() < m_entries.size())
			{
				out = m_entries[it.value()];
				if (tierOut)
					*tierOut = matchTier(out, wanted);
				return true;
			}
			if (tierOut)
				*tierOut = -1;
			return false;
		}
	}

	// Exact-tier fast path via load-time indexes: most valid notes
	// hit here in O(candidates) instead of scanning every entry.
	// (The full scan below remains the fallback for prefix/suffix/
	// contains tiers when no exact candidate exists.)
	{
		auto scoreOf = [this, midiPitch, &wantedColor](const UtauOtoEntry& e, int tier) {
			int score = tier;
			if (e.subbankIndex >= 0 && e.subbankIndex < m_subbanks.size())
			{
				const auto& sb = m_subbanks[e.subbankIndex];
				if (sb.toneLo >= 0)
					score += (midiPitch >= sb.toneLo && midiPitch <= sb.toneHi) ? 200 : -200;
				score += (sb.color == wantedColor) ? 300 : -300;
			}
			score -= std::abs(e.nominalPitch - midiPitch) * 15;
			if (e.nominalPitch == midiPitch)
				score += 50;
			return score;
		};
		const QString wantedLower = wanted.toLower();
		struct TierList { const QHash<QString, QVector<int>>* map; const QString* key; int tier; };
		static const QHash<QString, QVector<int>> emptyHash;
		const TierList lists[] = {
			{m_index ? &m_index->core : &emptyHash, &wanted, 1000},
			{m_index ? &m_index->alias : &emptyHash, &wanted, 900},
			{m_index ? &m_index->coreLower : &emptyHash, &wantedLower, 850},
			{m_index ? &m_index->aliasLower : &emptyHash, &wantedLower, 845},
		};
		int fbIndex = -1;
		int fbScore = -100000;
		int fbTier = -1;
		bool any = false;
		for (const auto& tl : lists)
		{
			const auto it = tl.map->constFind(*tl.key);
			if (it == tl.map->constEnd())
				continue;
			for (int idx : it.value())
			{
				any = true;
				const int score = scoreOf(m_entries[idx], tl.tier);
				if (score > fbScore)
				{
					fbScore = score;
					fbIndex = idx;
					fbTier = tl.tier;
				}
			}
		}
		if (any && fbIndex >= 0)
		{
			m_lookupCache[cacheKey] = fbIndex;
			out = m_entries[fbIndex];
			if (tierOut)
				*tierOut = fbTier;
			return true;
		}
	}

	// Single-character tests have no meaningful loose tier (every
	// alias containing the letter would "match"); skip the scan.
	if (wanted.size() == 1)
	{
		m_lookupCache[cacheKey] = -1;
		if (tierOut)
			*tierOut = -1;
		return false;
	}

	int bestIndex = -1;
	int bestScore = -100000;
	int bestTier = -1;
	for (int i = 0; i < m_entries.size(); ++i)
	{
		const auto& e = m_entries[i];
		const int tier = matchTier(e, wanted);
		if (tier < 0)
			continue;
		int score = tier;
		if (e.subbankIndex >= 0 && e.subbankIndex < m_subbanks.size())
		{
			const auto& sb = m_subbanks[e.subbankIndex];
			if (sb.toneLo >= 0)
			{
				score += (midiPitch >= sb.toneLo && midiPitch <= sb.toneHi) ? 200 : -200;
			}
			score += (sb.color == wantedColor) ? 300 : -300;
		}
		score -= std::abs(e.nominalPitch - midiPitch) * 15;
		if (e.nominalPitch == midiPitch)
			score += 50;
		if (score > bestScore)
		{
			bestScore = score;
			bestIndex = i;
			bestTier = tier;
		}
	}

	if (bestIndex < 0)
	{
		m_lookupCache[cacheKey] = -1;
		if (tierOut)
			*tierOut = -1;
		return false;
	}
	m_lookupCache[cacheKey] = bestIndex;
	if (bestIndex >= m_entries.size())
		return false;
	out = m_entries[bestIndex];
	if (tierOut)
		*tierOut = bestTier;
	return true;
}

UtauVoicebank::FrqToneDiff UtauVoicebank::frqToneDiffFor(const UtauOtoEntry& entry) const
{
	const QString cacheKey = entry.wavPath + QLatin1Char('|') +
			QString::number(entry.offsetMs, 'f', 3) + QLatin1Char('|') +
			QString::number(entry.consonantMs, 'f', 3) + QLatin1Char('|') +
			QString::number(entry.cutoffMs, 'f', 3);
	{
		QMutexLocker locker(&m_frqMutex);
		const auto it = m_frqCache.constFind(cacheKey);
		if (it != m_frqCache.constEnd())
			return it.value();
	}

	FrqToneDiff result;
	const int dot = entry.wavPath.lastIndexOf(QLatin1Char('.'));
	if (dot > 0)
	{
		const QString frqPath = entry.wavPath.left(dot) + QStringLiteral("_") +
				entry.wavPath.mid(dot + 1) + QStringLiteral(".frq");
		QFile file(frqPath);
		if (file.open(QIODevice::ReadOnly))
		{
			QDataStream in(&file);
			char header[8] = {};
			in.readRawData(header, 8);
			if (std::string(header, 8) == "FREQ0003")
			{
				qint32 hopSize = 0, length = 0;
				double averageF0 = 0;
				in >> hopSize >> averageF0;
				in.skipRawData(16);
				in >> length;
				if (hopSize > 0 && length > 0 && length < 10000000)
				{
					QVector<double> f0;
					f0.reserve(length);
					for (qint32 i = 0; i < length; ++i)
					{
						double v = 0, amp = 0;
						in >> v >> amp;
						f0.push_back(v);
					}
					// Completion of unvoiced frames (OtoFrq.Completion).
					QVector<double> completed = f0;
					for (int i = 0; i < completed.size(); ++i)
					{
						if (completed[i] > 60)
							continue;
						int mn = i - 1;
						double minFrq = 0;
						while (mn >= 0 && f0[mn] <= 60)
							--mn;
						if (mn >= 0)
							minFrq = f0[mn];
						int mx = i + 1;
						double maxFrq = 0;
						while (mx < f0.size() && f0[mx] <= 60)
							++mx;
						if (mx < f0.size())
							maxFrq = f0[mx];
						if (minFrq <= 60)
							completed[i] = maxFrq;
						else if (maxFrq <= 60)
							completed[i] = minFrq;
						else
							completed[i] = minFrq + (maxFrq - minFrq) * (i - mn) / (mx - mn);
					}
					auto freqToTone = [](double f) {
						return f > 0 ? std::log2(f / 440.0) * 12.0 + 69.0 : 0.0;
					};
					const double averageTone = freqToTone(averageF0);
					auto msToIdx = [hopSize](double ms) {
						return (int)std::floor(ms * 44100.0 / 1000.0 / hopSize);
					};
					const int offset = msToIdx(entry.offsetMs);
					const int consonant = msToIdx(entry.offsetMs + entry.consonantMs);
					const int cutoff = entry.cutoffMs < 0
							? msToIdx(entry.offsetMs - entry.cutoffMs)
							: (int)completed.size() - msToIdx(entry.cutoffMs);
					auto toneDiff = [&](int begin, int end) {
						QVector<double> out;
						for (int i = std::max(0, begin); i < std::min(end, (int)completed.size()); ++i)
							out.push_back(freqToTone(completed[i]) - averageTone);
						return out;
					};
					result.fix = toneDiff(offset, consonant);
					result.stretch = toneDiff(consonant, cutoff);
					result.hopSize = hopSize;
					result.loaded = true;
				}
			}
		}
	}

	{
		QMutexLocker locker(&m_frqMutex);
		m_frqCache[cacheKey] = result;
	}
	return result;
}

std::shared_ptr<const SampleBuffer> UtauVoicebank::bufferFor(const UtauOtoEntry& entry)
{
	{
		QMutexLocker locker(&m_bufferMutex);
		const auto it = m_buffers.constFind(entry.wavPath);
		if (it != m_buffers.constEnd())
			return it.value();
	}
	std::shared_ptr<const SampleBuffer> buffer = SampleBuffer::fromFile(entry.wavPath);
	if (buffer && buffer->size() == 0)
		buffer = nullptr;
	if (buffer)
	{
		QMutexLocker locker(&m_bufferMutex);
		const auto it = m_buffers.constFind(entry.wavPath);
		if (it != m_buffers.constEnd())
			return it.value();
		m_bufferOrder.push_back(entry.wavPath);
		m_bufferBytes += buffer->size() * sizeof(SampleFrame);
		m_buffers[entry.wavPath] = buffer;
		// Bounded decoded-wav cache: evict oldest-inserted buffers
		// (holders keep theirs alive via shared ownership; evicted
		// buffers simply re-decode on next use).
		constexpr size_t kMaxBufferBytes = 512ull * 1024 * 1024;
		while (m_bufferBytes > kMaxBufferBytes && !m_bufferOrder.isEmpty())
		{
			const QString oldest = m_bufferOrder.front();
			m_bufferOrder.erase(m_bufferOrder.begin());
			auto oit = m_buffers.find(oldest);
			if (oit != m_buffers.end())
			{
				m_bufferBytes -= oit.value()->size() * sizeof(SampleFrame);
				m_buffers.erase(oit);
			}
		}
	}
	return buffer;
}

} // namespace lmms
