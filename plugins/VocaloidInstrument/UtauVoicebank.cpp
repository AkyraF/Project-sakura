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

// --- VOCALOID4 .ddi index parser (community format research: ---
// yuukawahiroshi/ddb-tools, MIT license; see parseVocaloidBank).
// Tolerant port of DDIModel's STA/ART record reading: bounds-checked
// cursor, structural magics verified, value fields ignored where the
// reference parser asserts on them. VQM (growl) section is skipped.
struct DdiCursor
{
	const QByteArray& d;
	qint64 pos = 0;
	bool ok = true;
	explicit DdiCursor(const QByteArray& data) : d(data) {}
	bool need(qint64 n) { if (pos + n > d.size()) { ok = false; } return ok; }
	void skip(qint64 n) { if (need(n)) pos += n; }
	quint8 u8() { if (!need(1)) return 0; return static_cast<quint8>(d.at(pos++)); }
	quint16 u16() { if (!need(2)) return 0; quint16 v = static_cast<quint8>(d.at(pos)) | (static_cast<quint16>(static_cast<quint8>(d.at(pos + 1))) << 8); pos += 2; return v; }
	quint32 u32() { if (!need(4)) return 0; quint32 v = 0; for (int i = 0; i < 4; ++i) v |= static_cast<quint32>(static_cast<quint8>(d.at(pos + i))) << (8 * i); pos += 4; return v; }
	quint64 u64() { if (!need(8)) return 0; quint64 v = 0; for (int i = 0; i < 8; ++i) v |= static_cast<quint64>(static_cast<quint8>(d.at(pos + i))) << (8 * i); pos += 8; return v; }
	float f32() { const quint32 bits = u32(); float f; std::memcpy(&f, &bits, 4); return f; }
	double f64() { const quint64 bits = u64(); double v; std::memcpy(&v, &bits, 8); return v; }
	QByteArray bytes(qint64 n) { if (!need(n)) return {}; const QByteArray r = d.mid(pos, n); pos += n; return r; }
	QString magic(int n = 4) { return QString::fromLatin1(bytes(n)); }
	bool expectMagic(const char* m) { const QString got = magic(); if (got != QLatin1String(m)) { ok = false; return false; } return true; }
	QString readStr()
	{
		const quint32 len = u32();
		if (!ok || len > 4096) { ok = false; return {}; }
		return QString::fromUtf8(bytes(len));
	}
	// ARR chunk header: 'ARR ' + u32 + u64 + u32
	void readArr() { expectMagic("ARR "); u32(); u64(); u32(); }
};

struct VocaArtRec
{
	QStringList after; // phonemes after the enclosing block's phoneme
	float pitch1 = 0.0f;
	double duration = 0.0;
	quint64 sndOffsetRaw = 0;
	quint64 sndStartRaw = 0;
	QVector<QVector<quint32>> frameAlign;
};

struct VocaArtBlock
{
	QString phoneme;
	QVector<VocaArtRec> recs;
};

bool parseVocaArtBlock(DdiCursor& c, VocaArtBlock& out, bool legacyV2Layout);

bool parseVocaArtBlock(DdiCursor& c, VocaArtBlock& out, bool legacyV2Layout)
{
	c.u32(); c.u32(); c.u32();
	c.u32(); // art_idx
	const quint32 artuNum = c.u32();
	if (!c.ok || artuNum > 100000) { c.ok = false; return false; }
	for (quint32 i = 0; i < artuNum && c.ok; ++i)
	{
		c.skip(8);
		const QString blockType = c.magic();
		if (!c.ok) return false;
		if (blockType == QLatin1String("ART "))
		{
			VocaArtBlock sub;
			if (!parseVocaArtBlock(c, sub, legacyV2Layout)) return false;
			for (auto& rec : sub.recs)
			{
				rec.after.prepend(sub.phoneme);
				out.recs.push_back(rec);
			}
			continue;
		}
		if (blockType != QLatin1String("ARTu")) { c.ok = false; return false; }
		c.u32(); c.u32(); c.u32(); c.u32(); // incl. artu_idx
		c.skip(8); c.skip(4); c.skip(4);
		const quint32 artpNum = c.u32();
		if (!c.ok || artpNum > 100000) { c.ok = false; return false; }
		QVector<VocaArtRec> pending;
		for (quint32 j = 0; j < artpNum && c.ok; ++j)
		{
			c.skip(8); // dev_artp_offset
			if (!c.expectMagic("ARTp")) return false;
			c.u32(); c.u32(); c.u32();
			VocaArtRec rec;
			rec.duration = c.f64();
			c.skip(2);
			rec.pitch1 = c.f32();
			c.f32(); c.f32(); c.f32(); c.f32();
			c.u32(); // == 2
			c.u64(); // artp_idx
			if (!c.expectMagic("EMPT")) return false;
			c.u32();
			(void)c.readStr(); // 'SND'
			c.u32(); // snd_len_phoneme
			c.u32();
			if (!c.expectMagic("EMPT")) return false;
			c.u32();
			(void)c.readStr(); // 'EpR'
			if (legacyV2Layout)
			{
				// VOCALOID2 articulation tail: [L = frames in the first
				// phoneme's region][frame count][frame positions: u64 each]
				// [a1 u32][h u16][a2 u32][wave u64 = first-frame byte
				// position in the .ddb][f0,g0-1,g1-1,f1: i32 each], then the
				// object name. There is no alignment/EpR table and no
				// separate wave start: 1024 samples of 16-bit pad precede
				// the first frame (what V3/V4 store explicitly as
				// wave_end - wave_start), so synthesize the V3/V4 style
				// values the caller expects.
				const quint32 firstRegionFrames = c.u32();
				const quint32 frameCount = c.u32();
				if (!c.ok || frameCount > 1000000) { c.ok = false; return false; }
				c.skip(static_cast<qint64>(frameCount) * 8);
				c.u32(); // a1
				c.u16(); // h
				c.u32(); // a2
				const quint64 waveField = c.u64();
				const quint32 f0 = c.u32();
				const quint32 g0 = c.u32();
				const quint32 g1 = c.u32();
				const quint32 f1 = c.u32();
				if (!c.ok) return false;
				constexpr quint64 kV2LeadPadBytes = 2 * 1024; // 1024 samples x 16-bit
				rec.sndStartRaw = waveField;
				rec.sndOffsetRaw = waveField > kV2LeadPadBytes ? waveField - kV2LeadPadBytes : 0;
				rec.frameAlign.clear();
				rec.frameAlign.push_back(QVector<quint32>{0, firstRegionFrames, f0, g0, g1, f1});
				if (c.readStr() != QLatin1String("default")) { c.ok = false; return false; }
				pending.push_back(rec);
				continue;
			}
			// EPR offsets, with the reference parser's fallback layout.
			const qint64 eprPos = c.pos;
			auto readEpr = [&c](bool skipFirst) {
				if (skipFirst) c.skip(4);
				const quint32 n = c.u32();
				if (!c.ok || n > 1000000) { c.ok = false; return; }
				c.skip(static_cast<qint64>(n) * 8);
				c.u32(); // fs
				if (c.u16() != 1) c.ok = false;
			};
			readEpr(false);
			if (!c.ok)
			{
				c.pos = eprPos; c.ok = true;
				readEpr(true);
				if (!c.ok) return false;
			}
			c.u32(); // snd_identifier
			rec.sndOffsetRaw = c.u64();
			rec.sndStartRaw = c.u64();
			// frame_align table followed by the 'default' string.
			const qint64 cur = c.pos;
			const int found = c.d.indexOf(QByteArrayLiteral("default"), static_cast<int>(cur));
			if (found < 0 || found >= cur + 1024) { c.ok = false; return false; }
			const qint64 alignLen = (found - cur) - 4;
			if (alignLen > 4)
			{
				const quint32 groupNum = c.u32();
				if (!c.ok || groupNum > 10000) { c.ok = false; return false; }
				for (quint32 g = 0; g < groupNum; ++g)
				{
					QVector<quint32> grp;
					for (int k = 0; k < 4; ++k) grp.push_back(c.u32());
					rec.frameAlign.push_back(grp);
				}
				c.pos = cur + alignLen;
			}
			else
			{
				c.pos = cur + alignLen;
			}
			if (c.readStr() != QLatin1String("default")) { c.ok = false; return false; }
			if (!c.ok) return false;
			pending.push_back(rec);
		}
		const QString artuPhoneme = c.readStr();
		if (!c.ok) return false;
		for (auto& rec : pending)
		{
			rec.after = QStringList{artuPhoneme};
			out.recs.push_back(rec);
		}
	}
	out.phoneme = c.readStr();
	return c.ok;
}

int vocaloidNominalPitch(float pitchCents)
{
	// pitch1 is cents from A440 (69 + cents/100 = MIDI note).
	if (!std::isfinite(pitchCents))
		return 60;
	return std::clamp(static_cast<int>(std::lround(69.0 + pitchCents / 100.0)), 0, 127);
}

double finiteOr(double v, double fallback)
{
	return std::isfinite(v) ? v : fallback;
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

	// VOCALOID4 banks: a style folder holding a .ddi/.ddb pair loads
	// in place (packed SND segments decoded on demand in bufferFor).
	bool vocaloidHandled = false;
	{
		const QStringList ddis = QDir(folder).entryList({QStringLiteral("*.ddi")}, QDir::Files);
		if (!ddis.isEmpty())
		{
			const QString ddiPath = QDir(folder).filePath(ddis.first());
			const QString ddbPath = QFileInfo(ddiPath).absolutePath() + QLatin1Char('/')
				+ QFileInfo(ddiPath).completeBaseName() + QStringLiteral(".ddb");
			if (QFileInfo::exists(ddbPath))
			{
				QElapsedTimer tmr; tmr.start();
				const bool okParse = parseVocaloidBank(ddiPath, ddbPath, entries, error);
				if (qEnvironmentVariableIsSet("UTAMS_TIMING"))
					qWarning("[TIMING] parseVocaloidBank single %s: %lldms entries=%d", qUtf8Printable(ddiPath), tmr.elapsed(), (int)entries.size());
				if (!okParse)
					return false;
				name = QFileInfo(ddiPath).completeBaseName();
				vocaloidHandled = true;
			}
		}
		else
		{
			// VOCALOID4 bank folder (e.g. VoiceDB/MikuV4x): style
			// subfolders become voice colors, mirroring UTAU
			// subbanks. The folder is the bank (main name); each
			// style's .ddi basename minus the shared bank prefix
			// is its color ("Original", "Sweet", "Dark", ...).
			struct StyleDir { QString color; QString ddiPath; QString ddbPath; };
			QVector<StyleDir> styles;
			QStringList bases;
			for (const QString& sub : QDir(folder).entryList({QStringLiteral("*")}, QDir::Dirs | QDir::NoDotAndDotDot))
			{
				const QString subPath = QDir(folder).filePath(sub);
				const QStringList subDdis = QDir(subPath).entryList({QStringLiteral("*.ddi")}, QDir::Files);
				if (subDdis.isEmpty())
					continue;
				const QString ddiPath = QDir(subPath).filePath(subDdis.first());
				const QString ddbPath = QFileInfo(ddiPath).absolutePath() + QLatin1Char('/')
					+ QFileInfo(ddiPath).completeBaseName() + QStringLiteral(".ddb");
				if (!QFileInfo::exists(ddbPath))
					continue;
				styles.push_back({QString(), ddiPath, ddbPath});
				bases.append(QFileInfo(ddiPath).completeBaseName());
			}
			if (!styles.isEmpty())
			{
				QString common = bases.first();
				for (const auto& b : bases)
				{
					int i = 0;
					while (i < common.size() && i < b.size() && common[i] == b[i])
						++i;
					common = common.left(i);
				}
				if (const int us = common.lastIndexOf('_'); us >= 0)
					common = common.left(us + 1);
				for (int i = 0; i < styles.size(); ++i)
				{
					QString c = bases[i].mid(common.size());
					if (c.endsWith(QStringLiteral("_EVEC"), Qt::CaseInsensitive))
						c.chop(5);
					styles[i].color = c.isEmpty() ? bases[i] : c;
				}
				std::sort(styles.begin(), styles.end(), [](const StyleDir& a, const StyleDir& b) {
					const bool aOrig = a.color.contains(QStringLiteral("Original"), Qt::CaseInsensitive);
					const bool bOrig = b.color.contains(QStringLiteral("Original"), Qt::CaseInsensitive);
					if (aOrig != bOrig)
						return aOrig;
					return a.color < b.color;
				});
				m_subbanks.clear();
				for (const auto& st : styles)
				{
					QVector<UtauOtoEntry> styleEntries;
					QString styleError;
					QElapsedTimer tmr; tmr.start();
					const bool okStyle = parseVocaloidBank(st.ddiPath, st.ddbPath, styleEntries, styleError);
					if (qEnvironmentVariableIsSet("UTAMS_TIMING"))
						qWarning("[TIMING] parseVocaloidBank style %s: %lldms entries=%d", qUtf8Printable(st.color), tmr.elapsed(), (int)styleEntries.size());
					if (!okStyle)
						continue;
					const int sbIndex = static_cast<int>(m_subbanks.size());
					m_subbanks.push_back(UtauSubbank{st.color, QString(), QString(), -1, -1});
					for (auto& e : styleEntries)
					{
						e.subbankIndex = sbIndex;
						entries.push_back(e);
					}
				}
				if (!entries.isEmpty())
				{
					name = QFileInfo(folder).fileName();
					vocaloidHandled = true;
				}
				else
					m_subbanks.clear();
			}
		}
	}

	if (!vocaloidHandled)
	{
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
	} // if (!vocaloidHandled)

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

// Decode one VOCALOID4 SND segment (16-bit PCM, mono/stereo at the
// segment's frame rate) from a .ddb blob. The nominal index offset
// may point a few KB past the header (stationary records), so the
// 'SND ' magic is located by reverse search like the reference
// extractor (stream_reverse_search, 0x8000 window).
std::shared_ptr<const SampleBuffer> decodeSndSegment(const QString& ddbPath, qint64 nominalOffset)
{
	QFile f(ddbPath);
	if (!f.open(QIODevice::ReadOnly))
		return nullptr;
	auto readAt = [&f](qint64 off, quint32& v) {
		if (!f.seek(off)) return false;
		const QByteArray b = f.read(4);
		if (b.size() != 4) return false;
		v = static_cast<quint8>(b[0]) | (static_cast<quint32>(static_cast<quint8>(b[1])) << 8)
			| (static_cast<quint32>(static_cast<quint8>(b[2])) << 16)
			| (static_cast<quint32>(static_cast<quint8>(b[3])) << 24);
		return true;
	};
	qint64 header = -1;
	{
		quint32 magic = 0;
		if (readAt(nominalOffset, magic) && magic == 0x20444e53u)
		{
			header = nominalOffset;
		}
		else
		{
			const qint64 winStart = std::max<qint64>(0, nominalOffset - 0x8000);
			if (f.seek(winStart))
			{
				const QByteArray win = f.read(static_cast<qint64>(nominalOffset - winStart + 4));
				const int idx = win.lastIndexOf(QByteArrayLiteral("SND "));
				if (idx >= 0)
					header = winStart + idx;
			}
		}
	}
	if (header < 0)
		return nullptr;
	quint32 length = 0, rate = 0;
	if (!readAt(header + 4, length) || !readAt(header + 8, rate))
		return nullptr;
	if (!f.seek(header + 12))
		return nullptr;
	const QByteArray chBytes = f.read(2);
	if (chBytes.size() != 2)
		return nullptr;
	const int channels = static_cast<quint8>(chBytes[0]) | (static_cast<quint8>(chBytes[1]) << 8);
	if (length < 18 || length > 64u * 1024 * 1024 || (channels != 1 && channels != 2) || rate == 0)
		return nullptr;
	const QByteArray pcm = f.read(static_cast<qint64>(length - 18));
	const qint64 frames = pcm.size() / (2 * channels);
	if (frames <= 0)
		return nullptr;
	QVector<SampleFrame> out;
	out.reserve(static_cast<size_t>(frames));
	for (qint64 i = 0; i < frames; ++i)
	{
		auto sampleAt = [&pcm](qint64 byteOff) {
			const qint16 v = static_cast<qint16>(static_cast<quint8>(pcm.at(byteOff))
				| (static_cast<quint16>(static_cast<quint8>(pcm.at(byteOff + 1))) << 8));
			return static_cast<float>(v) / 32768.0f;
		};
		const float left = sampleAt(i * 2 * channels);
		const float right = channels >= 2 ? sampleAt(i * 2 * channels + 2) : left;
		out.push_back(SampleFrame(left, right));
	}
	return std::make_shared<const SampleBuffer>(out.data(), out.size(), static_cast<int>(rate));
}

bool UtauVoicebank::parseVocaloidBank(const QString& ddiPath, const QString& ddbPath,
		QVector<UtauOtoEntry>& out, QString& error) const
{
	QFile f(ddiPath);
	if (!f.open(QIODevice::ReadOnly))
	{
		error = QObject::tr("Cannot open VOCALOID4 index %1").arg(ddiPath);
		return false;
	}
	const QByteArray data = f.readAll();
	const QString ddbAbs = QDir::cleanPath(ddbPath);
	const qint64 ddbSize = QFileInfo(ddbPath).size();
	auto makeEntry = [&ddbAbs, ddbSize](const QString& alias, float pitch1, double offsetMs,
			double consonantMs, double preutteranceMs, double overlapMs, quint64 segOffset,
			double durationMs) {
		UtauOtoEntry e;
		e.alias = utauNormalizeText(alias);
		// Vocaloid aliases carry no pitch prefix in the name (pitch is
		// metadata), and tokens like "a#2"/"e#6" would be misread as
		// pitch prefixes by coreAlias() — keep the alias verbatim.
		e.core = e.alias;
		e.nominalPitch = vocaloidNominalPitch(pitch1);
		e.offsetMs = std::clamp(finiteOr(offsetMs, 0.0), 0.0, 60000.0);
		// consonantMs is a length measured from offset (oto convention).
		e.consonantMs = std::clamp(finiteOr(consonantMs, 0.0), 0.0,
				std::clamp(finiteOr(durationMs, 1000.0) - e.offsetMs, 10.0, 600000.0));
		// UTAU cutoff convention: negative = ms to play from offset.
		// Play to the end of the recorded segment.
		e.cutoffMs = -std::clamp(finiteOr(durationMs, 0.0) - e.offsetMs, 10.0, 600000.0);
		e.preutteranceMs = std::clamp(finiteOr(preutteranceMs, 0.0), 0.0, 1000.0);
		e.overlapMs = std::clamp(finiteOr(overlapMs, 0.0), 0.0, 1000.0);
		e.segDdbPath = ddbAbs;
		e.segOffset = segOffset <= static_cast<quint64>(std::max<qint64>(ddbSize, 0))
			? static_cast<qint64>(segOffset) : -1;
		e.wavPath = ddbAbs + QLatin1Char('#') + QString::number(segOffset, 16);
		return e;
	};

	// Index generation detection. VOCALOID2 .ddi files start with a plain
	// "DBS " header without the format-version field (PHDC follows the
	// header flags directly) or with the older "ARR2" root. VOCALOID3/4
	// files carry a version > 2 after the flags. Only the articulation
	// part tail differs (see parseVocaArtBlock); the STA section and the
	// sample data format are shared across generations.
	bool legacyV2Layout = false;
	if (data.size() >= 32)
	{
		const QByteArray topTag = data.mid(8, 4);
		if (topTag == QByteArrayLiteral("ARR2"))
		{
			legacyV2Layout = true;
		}
		else if (topTag == QByteArrayLiteral("DBS ") || topTag == QByteArrayLiteral("DBSe"))
		{
			if (data.mid(24, 4) == QByteArrayLiteral("PHDC"))
			{
				legacyV2Layout = true; // plain VOCALOID2 header, no version field
			}
			else
			{
				quint32 formatVersion = 0;
				std::memcpy(&formatVersion, data.constData() + 24, 4);
				legacyV2Layout = formatVersion <= 2;
			}
		}
	}

	int staEntryCount = 0;
	// ---- STA (stationary phoneme samples) ----
	{
		const QByteArray needle("\x00\x00\x00\x00\x00\x00\x00\x00" "STA ", 12);
		const int staOff = data.indexOf(needle);
		const int arrOff = staOff >= 0 ? data.lastIndexOf(QByteArrayLiteral("ARR "), staOff) : -1;
		if (arrOff < 8)
		{
			error = QObject::tr("Not a VOCALOID .ddi file (STA section not found): %1").arg(ddiPath);
			return false;
		}
		DdiCursor c(data);
		c.pos = arrOff - 8;
		c.skip(8);
		c.readArr();
		c.skip(8);
		if (!c.expectMagic("STA ")) { error = QObject::tr("Corrupt VOCALOID index (STA)."); return false; }
		c.u32();
		c.u64();
		const quint32 stauNum = c.u32();
		if (!c.ok || stauNum > 100000) { error = QObject::tr("Corrupt VOCALOID index (STA count)."); return false; }
		for (quint32 i = 0; i < stauNum && c.ok; ++i)
		{
			c.skip(8);
			if (!c.expectMagic("STAu")) break;
			c.u32(); c.u32(); c.u32(); c.u32();
			c.skip(8);
			const quint32 stapNum = c.u32();
			if (!c.ok || stapNum > 100000) { c.ok = false; break; }
			struct StaTmp { float pitch1; double duration; quint64 sndRaw; };
			QVector<StaTmp> tmp;
			for (quint32 j = 0; j < stapNum && c.ok; ++j)
			{
				c.skip(8);
				if (!c.expectMagic("STAp")) break;
				c.u32(); c.u32(); c.u32();
				const double duration = c.f64();
				c.skip(2);
				const float pitch1 = c.f32();
				c.f32(); c.f32(); c.f32(); c.f32();
				c.u32(); c.u32(); c.skip(8);
				if (!c.expectMagic("EMPT")) break;
				c.u32();
				(void)c.readStr();
				c.u32();
				c.u32();
				if (!c.expectMagic("EMPT")) break;
				c.u32();
				(void)c.readStr();
				c.skip(4);
				const quint32 eprNum = c.u32();
				if (!c.ok || eprNum > 1000000) { c.ok = false; break; }
				c.skip(static_cast<qint64>(eprNum) * 8);
				c.u32();
				c.skip(2);
				c.u32();
				const quint64 sndRaw = c.u64();
				c.skip(16);
				(void)c.readStr();
				tmp.push_back({pitch1, duration, sndRaw});
			}
			const QString phoneme = c.readStr();
			if (!c.ok) break;
			// Stationary audio sounds from the segment start (the
			// lab offset is a frame-grid mark, not silence), and
			// the phoneme keeps sounding past the lab cutoff:
			// offset 0, cutoff at the segment end. Preutterance =
			// lab offset (b0) so placement anticipates by the bleed.
			QFile ddbFile(ddbAbs);
			const bool ddbOk = ddbFile.open(QIODevice::ReadOnly);
			auto staLeadMs = [&ddbFile, ddbOk](quint64 sndRaw) {
				if (!ddbOk)
					return 0.0;
				const qint64 nominal = static_cast<qint64>(sndRaw);
				const qint64 winStart = std::max<qint64>(0, nominal - 0x8000);
				if (!ddbFile.seek(winStart))
					return 0.0;
				const QByteArray win = ddbFile.read(static_cast<qint64>(nominal - winStart + 4));
				const int idx = win.lastIndexOf(QByteArrayLiteral("SND "));
				if (idx < 0)
					return 0.0;
				const qint64 leadBytes = nominal - (winStart + idx) - 18;
				if (leadBytes <= 0)
					return 0.0;
				return static_cast<double>(leadBytes) * 1000.0 / 2.0 / 44100.0;
			};
			for (const auto& t : tmp)
			{
				const double durMs = t.duration * 1000.0;
				const double leadMs = staLeadMs(t.sndRaw);
				const double pre = leadMs > 0.0 ? leadMs : std::min(50.0, durMs * 0.2);
				out.push_back(makeEntry(phoneme, t.pitch1, 0.0, std::min(durMs * 0.3, 80.0), pre, std::clamp(pre * 0.5, 15.0, 50.0), t.sndRaw, durMs));
			}
		}
	}

	staEntryCount = out.size();

	// ---- ART (articulation diphone/triphone samples) ----
	{
		const QByteArray needle("\x00\x00\x00\x00\x00\x00\x00\x00" "ART ", 12);
		const int artOff = data.indexOf(needle);
		const int arrOff = artOff >= 0 ? data.lastIndexOf(QByteArrayLiteral("ARR "), artOff) : -1;
		if (arrOff >= 8)
		{
			DdiCursor c(data);
			c.pos = arrOff - 8;
			c.skip(8);
			c.readArr();
			bool malformed = false;
			while (c.ok && !malformed)
			{
				const qint64 savePos = c.pos;
				const QByteArray first8 = c.bytes(8);
				const bool isZero = first8 == QByteArray(8, '\x00');
				const bool isFf = first8 == QByteArray(8, static_cast<char>(0xFF));
				if (!isZero && !isFf)
				{
					c.pos = savePos;
					(void)c.readStr(); // 'articulation' terminator
					break;
				}
				if (!c.expectMagic("ART ")) { malformed = true; break; }
				VocaArtBlock blk;
				if (!parseVocaArtBlock(c, blk, legacyV2Layout)) { malformed = true; break; }
				for (const auto& rec : blk.recs)
				{
					QStringList phons{blk.phoneme};
					phons += rec.after;
					const double durMs = std::max(0.0, rec.duration * 1000.0);
					double emptMs = rec.sndStartRaw > rec.sndOffsetRaw
						? static_cast<double>(rec.sndStartRaw - rec.sndOffsetRaw) / 2.0 / 44100.0 * 1000.0 : 0.0;
					emptMs = std::clamp(emptMs, 0.0, durMs);
					// Segment audio starts at the header: phoneme
					// attacks sound from 0ms (frame marks are in
					// absolute segment time including the lead-in,
					// and bursts can land after the last mark).
					// Offset 0, consonant = absolute first-phoneme
					// boundary, cutoff = whole segment.
					double consonantMs = durMs * 0.5;
					if (!rec.frameAlign.isEmpty() && rec.frameAlign[0].size() >= 2)
						consonantMs = emptMs + rec.frameAlign[0][1] * 512.0 / 44100.0 / 2.0 * 1000.0;
					consonantMs = std::clamp(consonantMs, 0.0, durMs);
					// oto2seg reverse (CV): preutterance = vowel
					// boundary b1 (absolute), so the vowel lands on
					// the note boundary exactly like UTAU VCV.
					const double pre = consonantMs;
					const quint64 segOff = rec.sndOffsetRaw >= 0x12 ? rec.sndOffsetRaw - 0x12 : rec.sndOffsetRaw;
					out.push_back(makeEntry(phons.join(QLatin1Char(' ')), rec.pitch1,
							0.0, consonantMs, pre, std::clamp(pre * 0.6, 25.0, 80.0), segOff, durMs));
				}
			}
			// Articulation failures degrade to stationary-only banks
			// rather than failing the whole load.
		}
	}

	if (out.isEmpty())
	{
		error = QObject::tr("No VOCALOID samples found in %1").arg(ddiPath);
		return false;
	}
	qWarning("[VOCALOID] loaded %d samples (sta=%d art=%d, %s index) from %s", out.size(),
			staEntryCount, out.size() - staEntryCount,
			legacyV2Layout ? "VOCALOID2" : "VOCALOID3/4", qPrintable(ddiPath));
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
	std::shared_ptr<const SampleBuffer> buffer =
		entry.segOffset >= 0 ? decodeSndSegment(entry.segDdbPath, entry.segOffset)
			: SampleBuffer::fromFile(entry.wavPath);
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
