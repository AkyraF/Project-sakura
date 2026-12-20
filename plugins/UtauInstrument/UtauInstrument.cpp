/*
 * UtauInstrument.cpp - native UTAU voicebank instrument for LMMS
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

#include "UtauInstrument.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFontMetrics>
#include <QFrame>
#include <QListView>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QDomElement>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QLabel>
#include <QFileDialog>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QProcess>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>
#include <QVBoxLayout>
#include <QTimer>
#include <QtMath>

#include <algorithm>
#include <chrono>
#include <cmath>

#include "AudioEngine.h"
#include "AutomationClip.h"
#include "ConfigManager.h"
#include "AutomationTrack.h"
#include "DetuningHelper.h"
#include "embed.h"
#include "Engine.h"
#include "FileDialog.h"
#include "GuiApplication.h"
#include "InstrumentPlayHandle.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "NotePlayHandle.h"
#include "PathUtil.h"
#include "PianoRoll.h"
#include "PianoView.h"
#include "Song.h"
#include "TextFloat.h"
#include "UtauPresampTables.h"
#include "UtauVowels.h"
#include "lmms_constants.h"

#include <cstring>

#if defined(Q_OS_WIN) && !defined(NOMINMAX)
#define NOMINMAX 1
#endif
#if defined(Q_OS_WIN)
#include <windows.h>
#endif
#include <functional>
#include <queue>

#include <QFile>

#include "worldline/classic/resampler.h"
#include "worldline/phrase_synth.h"
#include "worldline/synth_request.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor Q_DECL_EXPORT utauinstrument_plugin_descriptor =
{
	LMMS_STRINGIFY( PLUGIN_NAME ),
	"Phenomizer Engine U",
	QT_TRANSLATE_NOOP( "PluginBrowser",
			"UTAU voicebank instrument: piano-roll notes sing through oto.ini voicebanks" ),
	"LMMS VST3 fork contributors",
	0x0100,
	Plugin::Type::Instrument,
	new PluginPixmapLoader( "openutau" ),
	nullptr,
	nullptr,
} ;

} // extern "C"

namespace
{

// Basic Hepburn romaji -> kana conversion (longest match, doubled
// consonant -> sokuon). Returns the input unchanged when any syllable
// is unmapped. Banks with kana aliases accept romaji lyrics this way.
QString romajiToKana(const QString& input)
{
	static const QMap<QString, QString> table = {
		{"kya", "きゃ"}, {"kyu", "きゅ"}, {"kyo", "きょ"},
		{"sha", "しゃ"}, {"shu", "しゅ"}, {"sho", "しょ"},
		{"cha", "ちゃ"}, {"chu", "ちゅ"}, {"cho", "ちょ"},
		{"nya", "にゃ"}, {"nyu", "にゅ"}, {"nyo", "にょ"},
		{"hya", "ひゃ"}, {"hyu", "ひゅ"}, {"hyo", "ひょ"},
		{"mya", "みゃ"}, {"myu", "みゅ"}, {"myo", "みょ"},
		{"rya", "りゃ"}, {"ryu", "りゅ"}, {"ryo", "りょ"},
		{"gya", "ぎゃ"}, {"gyu", "ぎゅ"}, {"gyo", "ぎょ"},
		{"ja", "じゃ"}, {"ju", "じゅ"}, {"jo", "じょ"},
		{"bya", "びゃ"}, {"byu", "びゅ"}, {"byo", "びょ"},
		{"pya", "ぴゃ"}, {"pyu", "ぴゅ"}, {"pyo", "ぴょ"},
		{"dya", "ぢゃ"}, {"dyu", "ぢゅ"}, {"dyo", "ぢょ"},
		{"a", "あ"}, {"i", "い"}, {"u", "う"}, {"e", "え"}, {"o", "お"},
		{"ka", "か"}, {"ki", "き"}, {"ku", "く"}, {"ke", "け"}, {"ko", "こ"},
		{"sa", "さ"}, {"shi", "し"}, {"si", "し"}, {"su", "す"}, {"se", "せ"}, {"so", "そ"},
		{"ta", "た"}, {"chi", "ち"}, {"ti", "ち"}, {"tsu", "つ"}, {"tu", "つ"}, {"te", "て"}, {"to", "と"},
		{"na", "な"}, {"ni", "に"}, {"nu", "ぬ"}, {"ne", "ね"}, {"no", "の"},
		{"ha", "は"}, {"hi", "ひ"}, {"fu", "ふ"}, {"hu", "ふ"}, {"he", "へ"}, {"ho", "ほ"},
		{"ma", "ま"}, {"mi", "み"}, {"mu", "む"}, {"me", "め"}, {"mo", "も"},
		{"ya", "や"}, {"yu", "ゆ"}, {"yo", "よ"},
		{"ra", "ら"}, {"ri", "り"}, {"ru", "る"}, {"re", "れ"}, {"ro", "ろ"},
		{"la", "ら"}, {"li", "り"}, {"lu", "る"}, {"le", "れ"}, {"lo", "ろ"},
		{"wa", "わ"}, {"wi", "ゐ"}, {"we", "ゑ"}, {"wo", "を"},
		{"ga", "が"}, {"gi", "ぎ"}, {"gu", "ぐ"}, {"ge", "げ"}, {"go", "ご"},
		{"za", "ざ"}, {"ji", "じ"}, {"zi", "じ"}, {"zu", "ず"}, {"ze", "ぜ"}, {"zo", "ぞ"},
		{"da", "だ"}, {"di", "ぢ"}, {"du", "づ"}, {"de", "で"}, {"do", "ど"},
		{"ba", "ば"}, {"bi", "び"}, {"bu", "ぶ"}, {"be", "べ"}, {"bo", "ぼ"},
		{"pa", "ぱ"}, {"pi", "ぴ"}, {"pu", "ぷ"}, {"pe", "ぺ"}, {"po", "ぽ"},
		{"she", "しぇ"}, {"je", "じぇ"}, {"che", "ちぇ"}, {"tsha", "ちゃ"},
		{"tsa", "つぁ"}, {"tsi", "つぃ"}, {"tse", "つぇ"}, {"tso", "つぉ"},
		{"fa", "ふぁ"}, {"fi", "ふぃ"}, {"fe", "ふぇ"}, {"fo", "ふぉ"},
		{"va", "ゔぁ"}, {"vi", "ゔぃ"}, {"vu", "ゔ"}, {"ve", "ゔぇ"}, {"vo", "ゔぉ"},
		{"n", "ん"},
	};
	const QString s = input.toLower().trimmed();
	QString out;
	int i = 0;
	while (i < s.length())
	{
		const QChar c = s[i];
		if (!c.isLetter())
		{
			out += c;
			++i;
			continue;
		}
		if (c.toLower() == QLatin1Char('n') && i + 1 < s.length() &&
				s[i + 1].toLower() == QLatin1Char('n'))
		{
			// Doubled n is syllabic ん, not sokuon ("anna" -> あんな).
			out += QChar(0x3093);
			++i;
			continue;
		}
		if (i + 1 < s.length() && s[i + 1] == c &&
				QStringLiteral("aiueo").indexOf(c) < 0)
		{
			out += QChar(0x3063); // っ (sokuon)
			++i;
			continue;
		}
		bool matched = false;
		for (int len = 3; len >= 1 && !matched; --len)
		{
			if (i + len > s.length())
				continue;
			const auto it = table.constFind(s.mid(i, len));
			if (it != table.constEnd())
			{
				out += it.value();
				i += len;
				matched = true;
			}
		}
		if (!matched)
			return input;
	}
	return out;
}

double phoneStretch(int velocity)
{
	return std::pow(2.0, 1.0 - velocity / 100.0);
}

// Popup list view that reports a size hint capped at 25 rows: the
// combo popup container sizes itself from the view's size hint, so
// this makes the whole popup 25 rows tall (setMaxVisibleItems alone
// is not reliably honored, and clamping only the view's maximum
// height leaves empty bands inside the full-height container).
class CappedComboView : public QListView
{
public:
	using QListView::QListView;

	QSize sizeHint() const override
	{
		QSize s = QListView::sizeHint();
		s.setHeight(cappedHeight());
		return s;
	}

	QSize minimumSizeHint() const override
	{
		QSize s = QListView::minimumSizeHint();
		s.setHeight(cappedHeight());
		return s;
	}

private:
	int cappedHeight() const
	{
		const int count = model() ? model()->rowCount() : 0;
		if (count <= 0)
			return QListView::sizeHint().height();
		int rowH = sizeHintForRow(0);
		if (rowH <= 0)
			rowH = fontMetrics().height() + 8;
		return qMin(count, 25) * rowH + 2 * frameWidth();
	}
};

// Combo that forces its popup window to 25 rows after Qt shows it.
// Needed under LMMS's Fusion-based style, which ignores both
// setMaxVisibleItems and the view size-hint cap above (popup expands
// to full list height with no scrolling). Resizing the actual popup
// window here is style-independent; repositioning keeps the popup
// anchored to the combo when it opened upward.
class CappedComboBox : public QComboBox
{
public:
	using QComboBox::QComboBox;

protected:
	void showPopup() override
	{
		QComboBox::showPopup();
		auto* view = this->view();
		auto* popup = view ? view->window() : nullptr;
		if (!popup || !popup->isVisible() || !model() || model()->rowCount() <= 25)
			return;
		int rowH = view->sizeHintForRow(0);
		if (rowH <= 0)
			rowH = fontMetrics().height() + 8;
		const int frameW = qobject_cast<QFrame*>(popup)
				? qobject_cast<QFrame*>(popup)->frameWidth() : 1;
		const int desiredH = 25 * rowH + 2 * view->frameWidth() + 2 * frameW;
		const QRect old = popup->geometry();
		const QRect comboGlobal = QRect(mapToGlobal(QPoint(0, 0)), size());
		popup->setFixedHeight(desiredH);
		popup->resize(old.width(), desiredH);
		if (old.bottom() <= comboGlobal.bottom() + 2 && old.top() < comboGlobal.top())
			popup->move(old.x(), old.y() + (old.height() - desiredH));
		else
			popup->move(old.x(), old.y());
	}
};

void capComboPopup(QComboBox* combo)
{
	if (!combo)
		return;
	combo->setMaxVisibleItems(25);
	if (!dynamic_cast<CappedComboView*>(combo->view()))
	{
		auto* view = new CappedComboView(combo);
		view->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
		combo->setView(view);
	}
}

// Library roots for voicebank/resampler dropdowns: configured dirs
// (Settings -> Paths) first, then common OpenUtau locations.
QStringList utauLibraryRoots(const QString& configKey, const QString& subfolder)
{
	QStringList roots;
	auto addRoot = [&roots](const QString& r) {
		if (r.isEmpty())
			return;
		const QString clean = QDir::cleanPath(QFileInfo(r).absoluteFilePath());
		if (QDir(clean).exists() && !roots.contains(clean))
			roots.append(clean);
	};
	addRoot(ConfigManager::inst()->value(
			QStringLiteral("paths"), configKey, QString()));
	addRoot(QCoreApplication::applicationDirPath() + QLatin1Char('/') + subfolder);
	addRoot(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) +
			QStringLiteral("/OpenUtau/") + subfolder);
	addRoot(QDir::homePath() + QStringLiteral("/Documents/OpenUtau/") + subfolder);
	return roots;
}

// Scan library roots for voicebanks. A bank root is a folder carrying
// character.txt/character.yaml (strong); folders with only oto.ini are
// usually pitch/color subbanks of a bank above them, so they are only
// accepted when not nested inside an accepted bank (weak fallback for
// classic character.txt-less banks).
QVector<QPair<QString, QString>> scanVoicebanks(const QStringList& roots)
{
	// Process-wide cache: instrument views are recreated on every
	// track-settings open, and rescanning the Singers tree each time
	// took seconds. Keyed by the roots signature.
	static QMap<QString, QVector<QPair<QString, QString>>> scanCache;
	const QString cacheKey = roots.join(QLatin1Char('|'));
	if (auto cit = scanCache.constFind(cacheKey); cit != scanCache.constEnd())
		return cit.value();
	const auto scanStart = std::chrono::steady_clock::now();

	struct Cand { QString path; bool strong; };
	QVector<Cand> cands;
	QSet<QString> seen;
	// Pruned DFS over directories only: once a folder qualifies as a
	// bank (character markers, or oto.ini alone) we accept it and do
	// NOT descend into it - bank folders contain thousands of wav
	// files and pitch/color subbanks that are not separate banks.
	// This avoids stat-walking every wav in the library. Depth is
	// capped and visited dirs are tracked (junction-loop safe).
	for (const auto& root : roots)
	{
		QVector<QPair<QString, int>> stack;
		QSet<QString> visited;
		const QString rootClean = QDir::cleanPath(QFileInfo(root).absoluteFilePath());
		if (!QDir(rootClean).exists())
			continue;
		stack.push_back({rootClean, 0});
		visited.insert(rootClean);
		while (!stack.isEmpty())
		{
			const auto [dirPath, depth] = stack.takeLast();
			const QDir dir(dirPath);
			const bool strong = QFileInfo::exists(dir.filePath(QStringLiteral("character.txt"))) ||
					QFileInfo::exists(dir.filePath(QStringLiteral("character.yaml")));
			const bool weak = !strong &&
					QFileInfo::exists(dir.filePath(QStringLiteral("oto.ini")));
			if (strong || weak)
			{
				if (!seen.contains(dirPath))
				{
					seen.insert(dirPath);
					cands.push_back({dirPath, strong});
				}
				continue; // prune: never descend into a bank folder
			}
			if (depth >= 6)
				continue;
			for (const auto& sub : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden))
			{
				const QString subPath = QDir::cleanPath(dir.filePath(sub));
				if (!visited.contains(subPath))
				{
					visited.insert(subPath);
					stack.push_back({subPath, depth + 1});
				}
			}
		}
	}
	auto byDepth = [](const Cand& a, const Cand& b) {
		const int da = a.path.count(QLatin1Char('/'));
		const int db = b.path.count(QLatin1Char('/'));
		return da != db ? da < db : a.path < b.path;
	};
	QVector<QString> accepted;
	auto underAccepted = [&accepted](const QString& p) {
		for (const auto& acc : accepted)
			if (p == acc || p.startsWith(acc + QLatin1Char('/')))
				return true;
		return false;
	};
	for (bool wantStrong : {true, false})
	{
		QVector<Cand> pass;
		for (const auto& c : cands)
			if (c.strong == wantStrong)
				pass.push_back(c);
		std::sort(pass.begin(), pass.end(), byDepth);
		for (const auto& c : pass)
		{
			if ((int)accepted.size() >= 500)
				break;
			if (!underAccepted(c.path))
				accepted.push_back(c.path);
		}
	}
	QVector<QPair<QString, QString>> out;
	for (const auto& path : accepted)
	{
		QString display = QFileInfo(path).fileName();
		const QDir dir(path);
		QFile cf(dir.filePath(QStringLiteral("character.txt")));
		if (cf.open(QIODevice::ReadOnly))
		{
			const QString text = UtauVoicebank::decodeText(cf.readAll());
			for (const auto& line : text.split(QLatin1Char('\n')))
			{
				const QString trimmed = line.trimmed();
				if (trimmed.startsWith(QStringLiteral("name="), Qt::CaseInsensitive))
				{
					const QString n = trimmed.mid(5).trimmed();
					if (!n.isEmpty())
						display = n;
					break;
				}
			}
		}
		else
		{
			QFile yf(dir.filePath(QStringLiteral("character.yaml")));
			if (yf.open(QIODevice::ReadOnly))
			{
				const QString text = UtauVoicebank::decodeText(yf.readAll());
				for (const auto& line : text.split(QLatin1Char('\n')))
				{
					if (line.startsWith(QStringLiteral("name:")))
					{
						QString n = line.mid(5).trimmed();
						if (n.length() >= 2 && n.startsWith(QLatin1Char('"')) &&
								n.endsWith(QLatin1Char('"')))
							n = n.mid(1, n.length() - 2);
						if (!n.isEmpty())
							display = n;
						break;
					}
				}
			}
		}
		out.push_back({display, path});
	}
	std::sort(out.begin(), out.end(),
			[](const auto& a, const auto& b) {
				const int c = a.first.localeAwareCompare(b.first);
				return c != 0 ? c < 0 : a.second < b.second;
			});
	if (scanCache.size() > 4)
		scanCache.clear();
	scanCache[cacheKey] = out;
	qWarning("[UTAU] voicebank scan: %d banks in %lld ms (roots: %s)",
			(int)out.size(),
			(long long)std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::steady_clock::now() - scanStart).count(),
			qPrintable(cacheKey));
	return out;
}

// Scan library roots for resampler executables: at the root and one
// subfolder deep (per-resampler packages). Deeper recursion would pull
// in bundled toolchains (e.g. a resampler's embedded python env).
// Duplicate file names from different folders are disambiguated with
// their parent folder name.
QVector<QPair<QString, QString>> scanResamplers(const QStringList& roots)
{
	static QMap<QString, QVector<QPair<QString, QString>>> scanCache;
	const QString cacheKey = roots.join(QLatin1Char('|'));
	if (auto cit = scanCache.constFind(cacheKey); cit != scanCache.constEnd())
		return cit.value();
	QVector<QString> paths;
	QSet<QString> seen;
	auto addExe = [&paths, &seen](const QString& path) {
		const QFileInfo fi(path);
		if (fi.fileName().startsWith(QStringLiteral("OpenUtau"), Qt::CaseInsensitive))
			return; // OpenUtau itself is not a resampler
		const QString clean = QDir::cleanPath(fi.absoluteFilePath());
		if (seen.contains(clean))
			return;
		seen.insert(clean);
		paths.push_back(clean);
	};
	for (const auto& root : roots)
	{
		const QDir rootDir(root);
		if (!rootDir.exists())
			continue;
		for (const auto& f : rootDir.entryList({QStringLiteral("*.exe")}, QDir::Files))
			addExe(rootDir.filePath(f));
		for (const auto& sub : rootDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
		{
			const QDir subDir(rootDir.filePath(sub));
			for (const auto& f : subDir.entryList({QStringLiteral("*.exe")}, QDir::Files))
				addExe(subDir.filePath(f));
		}
	}
	QMap<QString, int> nameCounts;
	for (const auto& p : paths)
		nameCounts[QFileInfo(p).fileName()]++;
	QVector<QPair<QString, QString>> out;
	for (const auto& p : paths)
	{
		const QFileInfo fi(p);
		QString display = fi.fileName();
		if (nameCounts[display] > 1)
			display = QFileInfo(fi.absolutePath()).fileName() + QLatin1Char('/') + display;
		out.push_back({display, p});
	}
	std::sort(out.begin(), out.end(),
			[](const auto& a, const auto& b) {
				const int c = a.first.localeAwareCompare(b.first);
				return c != 0 ? c < 0 : a.second < b.second;
			});
	if (scanCache.size() > 4)
		scanCache.clear();
	scanCache[cacheKey] = out;
	return out;
}

// OpenUtau UVibrato.Evaluate (sine part; simplex-noise variation omitted).
double evalVibratoCents(float length, float period, float depth, float inPct,
		float outPct, float shift, float drift, double tMs, double durMs)
{
	if (length <= 0 || durMs <= 0)
		return 0;
	const double nStart = 1.0 - length / 100.0;
	const double nIn = length / 100.0 * inPct / 100.0;
	const double nInPos = nStart + nIn;
	const double nOut = length / 100.0 * outPct / 100.0;
	const double nOutPos = 1.0 - nOut;
	const double nPos = tMs / durMs;
	if (nPos < nStart)
		return 0;
	const double nPeriod = period / durMs;
	const double t = (nPos - nStart) / nPeriod + shift / 100.0;
	double y = std::sin(2 * 3.141592653589793 * t) * depth + (depth / 100.0) * drift;
	if (nPos < nInPos)
		y *= (nPos - nStart) / nIn;
	else if (nPos > nOutPos)
		y *= (1.0 - nPos) / nOut;
	return y;
}

// UNote.UVibrato.EvaluateVolume (no-variation branch): gain factor.
double evalVibratoVolFactor(float length, float period, float inPct, float outPct,
		float shift, float volLink, double tMs, double durMs)
{
	if (length <= 0 || volLink == 0 || durMs <= 0)
		return 1.0;
	const double nStart = 1.0 - length / 100.0;
	const double nIn = length / 100.0 * inPct / 100.0;
	const double nInPos = nStart + nIn;
	const double nOut = length / 100.0 * outPct / 100.0;
	const double nOutPos = 1.0 - nOut;
	const double nPos = tMs / durMs;
	double sh = shift;
	double vl = volLink;
	if (vl < 0)
	{
		sh += 50;
		if (sh > 100)
			sh -= 100;
		vl = -vl;
	}
	const double nPeriod = period / durMs;
	const double t = (nPos - nStart) / nPeriod + sh / 100.0;
	double reduction = (-std::sin(2 * 3.141592653589793 * t) / 2 + 0.3) * vl / 100;
	if (nPos < nStart)
		reduction = 0;
	else if (nPos < nInPos)
		reduction *= (nPos - nStart) / nIn;
	else if (nPos > nOutPos)
		reduction *= (1.0 - nPos) / nOut;
	return 1.0 - reduction;
}

struct LyricDecomp
{
	QString consonant;
	QString vowel;
	bool hasConsonant = false;
	bool hasVowel = false;
	bool isPriority = false;
};

// PresampPhoneme decomposition (simplified from UtauV Presamp.cs
// MakePhonemeList): consonant from the longest kana/romaji prefix,
// vowel from the final kana/letter.
LyricDecomp decomposeLyric(const UtauVoicebank& bank, const QString& lyricIn)
{
	LyricDecomp d;
	const QString lyric = utauNormalizeText(lyricIn).trimmed();
	if (lyric.isEmpty())
		return d;

	if (bank.hasPresampDict())
	{
		// Dictionary-driven decomposition (presamp.ini [VOWEL]/
		// [CONSONANT]) with OU ParseAlias suffix/pad stripping.
		QString alias = lyric;
		for (const QString pad : {bank.presampVcpad(), bank.presampVcvPad()})
		{
			if (!pad.isEmpty() && alias.contains(pad))
			{
				const QStringList parts = alias.split(pad);
				if (parts.size() > 1)
					alias = parts[1];
				break;
			}
		}
		if (!alias.isEmpty())
		{
			QString rest = alias.mid(1);
			for (const auto& list : {bank.presampNums(), bank.presampAppends(), bank.presampPitches()})
			{
				for (const auto& suf : list)
				{
					if (!suf.isEmpty() && rest.contains(suf))
						rest = rest.split(suf)[0];
				}
			}
			if (rest.contains(QLatin1Char('_')))
				rest = rest.split(QLatin1Char('_'))[0];
			alias = alias.left(1) + rest;
		}
		if (alias != QStringLiteral("・"))
			alias.remove(QChar(0x30FB));
		const auto& vowels = bank.presampPhonemeVowel();
		const auto& consonants = bank.presampPhonemeConsonant();
		const auto vi = vowels.constFind(alias);
		if (vi != vowels.constEnd())
			d.vowel = vi.value();
		const auto ci = consonants.constFind(alias);
		if (ci != consonants.constEnd())
			d.consonant = ci.value();
		if (d.vowel.isEmpty() && !alias.isEmpty())
		{
			const auto li = vowels.constFind(alias.right(1));
			if (li != vowels.constEnd())
				d.vowel = li.value();
		}
		d.hasConsonant = !d.consonant.isEmpty();
		d.hasVowel = !d.vowel.isEmpty();
		d.isPriority = bank.presampPriorities().contains(lyric);
		return d;
	}
	bool allAscii = true;
	for (const QChar c : lyric)
		if (!c.isLetter() || c.unicode() >= 128)
			allAscii = false;
	if (lyric == QStringLiteral("R") || lyric == QStringLiteral("息") ||
			lyric == QStringLiteral("吸") || lyric == QStringLiteral("-") ||
			lyric == QStringLiteral("B") || lyric == QStringLiteral("H"))
	{
		// Breath/ending markers do not decompose in Presamp's PhonemeList.
		return d;
	}
	if (allAscii)
	{
		const QString lower = lyric.toLower();
		if (lower == QStringLiteral("n"))
		{
			d.vowel = QStringLiteral("n");
		}
		else if (lower.length() > 1 && lower.endsWith(QLatin1Char('n')) &&
				!QStringLiteral("aiueo").contains(lower.at(lower.length() - 2)))
		{
			d.vowel = QStringLiteral("n");
			d.consonant = lower.left(lower.length() - 1);
		}
		else if (!lower.isEmpty() && QStringLiteral("aiueo").contains(lower.right(1)))
		{
			d.vowel = lower.right(1);
			d.consonant = lower.left(lower.length() - 1);
		}
		else if (!lower.isEmpty())
		{
			// Consonant-only romaji lyric ("k", "ky", "ts"): decomposes
			// with a consonant and no vowel (PhonemeList consonant entry).
			d.consonant = lower;
		}
	}
	else
	{
		// Katakana syllables decompose through the hiragana table
		// (the katakana consonant entries in the presamp table are
		// unreliable and produced vowel-only gibberish).
		QString hira = lyric;
		for (int i = 0; i < hira.length(); ++i)
		{
			const ushort u = hira.at(i).unicode();
			if (u >= 0x30A1 && u <= 0x30F6)
				hira[i] = QChar(u - 0x60);
		}
		const auto& cmap = utauKanaToConsonant();
		if (hira.size() >= 2 && cmap.contains(hira.left(2)))
			d.consonant = cmap[hira.left(2)];
		else if (cmap.contains(hira.left(1)))
			d.consonant = cmap[hira.left(1)];
		const auto it = utauVowelLookup().constFind(hira.right(1));
		if (it != utauVowelLookup().constEnd())
			d.vowel = it.value();
	}
	d.hasConsonant = !d.consonant.isEmpty();
	d.hasVowel = !d.vowel.isEmpty();
	// OU Presamp.cs marks only the consonant-string PhonemeList entries
	// (e.g. "k") as priority — kana syllables are NOT priority as coded
	// upstream, so the priority test branch fires only for lyrics that
	// are exactly a priority consonant string.
	d.isPriority = bank.presampPriorities().contains(lyric);
	Q_UNUSED(bank)
	return d;
}

QString vowelFromLyric(const QString& lyricIn)
{
	const QString lyric = utauNormalizeText(lyricIn).trimmed();
	if (lyric.isEmpty())
		return QString();
	const auto& table = utauVowelLookup();
	auto lookupLast = [&table](const QString& s) -> QString {
		if (s.isEmpty())
			return QString();
		const auto it = table.constFind(s.right(1));
		return it != table.constEnd() ? it.value() : QString();
	};
	if (const QString v = lookupLast(lyric); !v.isEmpty())
		return v;
	// Whole-lyric "ng": the lookup table's multi-char key can never
	// match a single trailing character.
	if (lyric.endsWith(QStringLiteral("ng"), Qt::CaseInsensitive))
		return QStringLiteral("N");
	if (lyric.size() == 1)
	{
		const QString low = lyric.toLower();
		if (low != lyric)
		{
			const auto it = table.constFind(low);
			if (it != table.constEnd())
				return it.value();
		}
	}
	// Romaji prev lyric ("ka" -> last kana か -> "a").
	const QString kana = romajiToKana(lyric);
	if (kana != lyric)
	{
		if (const QString v = lookupLast(kana); !v.isEmpty())
			return v;
	}
	// Trailing long-vowel mark(s): the vowel lives in the kana before ー.
	QString stripped = lyric;
	while (stripped.endsWith(QChar(0x30FC)))
		stripped.chop(1);
	if (stripped.size() != lyric.size())
	{
		if (const QString v = lookupLast(stripped); !v.isEmpty())
			return v;
	}
	return QString();
}

// VOCALOID4 (JP) phoneme symbols are X-SAMPA: mapped from the romaji
// consonant/vowel pieces decomposeLyric() produces (u -> M, sh -> S,
// ch -> tS, palatalized consonants take a trailing ').
QString vocaloidVowelPhoneme(const QString& romajiVowel)
{
	if (romajiVowel == QLatin1String("u"))
		return QStringLiteral("M");
	// Standalone syllabic nasal (ん / "n" as a whole note) is the
	// syllabic nasal N, not the onset consonant n.
	if (romajiVowel == QLatin1String("n"))
		return QStringLiteral("N");
	return romajiVowel;
}

QString vocaloidConsonantPhoneme(const QString& romajiCons, const QString& romajiVowel)
{
	static const QMap<QString, QString> table = {
		{"ky", "k'"}, {"gy", "g'"}, {"sh", "S"}, {"ji", "dZ"},
		{"ty", "t'"}, {"ts", "ts"}, {"ch", "tS"}, {"dy", "d'"},
		{"ny", "n"}, {"hy", "h\\"}, {"by", "b'"}, {"py", "p'"},
		{"my", "m'"}, {"ry", "4'"}, {"y", "j"}, {"f", "p\\"}, {"r", "4"},
	};
	const auto it = table.constFind(romajiCons);
	QString c = it != table.constEnd() ? it.value() : romajiCons;
	// Japanese /r/ tap is phoneme "4". Before /i/ the bank stores
	// palatalized onsets (p' b' t' d' k' g' m' 4') and plain C+i
	// diphones do not exist, so palatalize before the i vowel.
	if (c == QLatin1String("j") && romajiVowel == QLatin1String("i"))
		c = QStringLiteral("dZ");
	else if (c == QLatin1String("h") && romajiVowel == QLatin1String("u"))
		c = QStringLiteral("p\\");
	if (romajiVowel == QLatin1String("i") && !c.isEmpty() &&
			!c.endsWith(QLatin1Char('\'')))
	{
		static const QStringList palatalizing = {
			"p", "b", "t", "d", "k", "g", "m", "4"};
		if (palatalizing.contains(c))
			c += QLatin1Char('\'');
	}
	return c;
}

} // namespace

UtauInstrument::UtauInstrument(InstrumentTrack* instrumentTrack) :
	Instrument(instrumentTrack, &utauinstrument_plugin_descriptor, nullptr,
			Flag::IsSingleStreamed | Flag::IsMidiBased)
{
	// Single-streamed (midi-based) instruments need an explicit play
	// handle driving play() (same pattern as VeSTige).
	auto* playHandle = new InstrumentPlayHandle(this, instrumentTrack);
	Engine::audioEngine()->addPlayHandle(playHandle);

	m_snapshotTimer = new QTimer(this);
	connect(m_snapshotTimer, &QTimer::timeout, this, &UtauInstrument::refreshSnapshot);
	m_snapshotTimer->start(150);

	// Coalesced forced rebuild after clip moves settle (250 ms after
	// the last movePosition): covers drag paths that never reach
	// ClipView's release hook (MoveSelection, keyboard moves, swaps).
	m_clipMoveTimer = new QTimer(this);
	m_clipMoveTimer->setSingleShot(true);
	m_clipMoveTimer->setInterval(250);
	connect(m_clipMoveTimer, &QTimer::timeout, this, [this]() {
		m_forceSnapshotRebuild.store(true);
		refreshSnapshot();
		{
			std::lock_guard<std::mutex> lock(m_workerMutex);
			m_forceRender = true;
		}
		m_workerCv.notify_all();
	});
	QTimer::singleShot(0, this, &UtauInstrument::refreshSnapshot);

	m_workerThread = std::thread([this]() { workerLoop(); });
	m_previewThread = std::thread([this]() { previewBakeLoop(); });
}

UtauInstrument::~UtauInstrument()
{
	m_workerStop = true;
	{
		std::lock_guard<std::mutex> lock(m_workerMutex);
	}
	m_workerCv.notify_all();
	if (m_workerThread.joinable())
		m_workerThread.join();
	{
		std::lock_guard<std::mutex> lock(m_previewWorkMutex);
		m_previewWorkStop = true;
		m_hasPendingPreviewJob = false;
	}
	m_previewWorkCv.notify_all();
	if (m_previewThread.joinable())
		m_previewThread.join();
}

void UtauInstrument::setDefaultLyric(const QString& lyric)
{
	m_defaultLyric = lyric.trimmed().isEmpty() ? QStringLiteral("a") : lyric;
	refreshSnapshot();
}

bool UtauInstrument::loadBank(const QString& folder)
{
	QString error;
	if (!m_bank.load(folder, error))
	{
		collectErrorForUI(tr("Could not load UTAU voicebank %1: %2").arg(folder, error));
		return false;
	}
	m_bankFolder = PathUtil::toShortestRelative(folder);
	{
		// Prefer the square character image; the tall portrait crop
		// loses too much in header/panel-shaped slots.
		const QString& portraitFile = !m_bank.imageFile().isEmpty()
				? m_bank.imageFile() : m_bank.portraitFile();
		m_portraitPath = portraitFile.isEmpty() ? QString()
				: (QFileInfo(portraitFile).isAbsolute() ? portraitFile
						: QDir(folder).filePath(portraitFile));
		m_portraitOpacity = m_bank.portraitOpacity();
		m_portraitHeight = m_bank.portraitHeight();
		m_portraitCache = QPixmap();
		m_portraitCachePath.clear();
		const QString& tallFile = !m_bank.portraitFile().isEmpty()
				? m_bank.portraitFile() : m_bank.imageFile();
		m_portraitTallPath = tallFile.isEmpty() ? QString()
				: (QFileInfo(tallFile).isAbsolute() ? tallFile
						: QDir(folder).filePath(tallFile));
		m_portraitTallCache = QPixmap();
		m_portraitTallCachePath.clear();
	}
	clearPhraseCache();
	qWarning("[UTAU] Loaded voicebank '%s' (%d aliases, colors: %s) from %s",
			qPrintable(m_bank.name()), m_bank.aliasCount(),
			qPrintable(m_bank.availableColors().join(QStringLiteral(", "))),
			qPrintable(folder));
	emit dataChanged();
	refreshSnapshot();
	return true;
}

QStringList UtauInstrument::supportedVoiceColors() const
{
	return m_bank.availableColors();
}


const QVector<UtauInstrument::PhonemeInfo>& UtauInstrument::phonemeTimeline() const
{
	// GUI-thread callers only (paint/hit-test); snapshot rebuilds also
	// run on the GUI thread, so the reference stays valid for the
	// duration of a call and avoids a full copy per frame.
	return m_phonemeTimeline;
}

QPixmap UtauInstrument::instrumentPortrait() const
{
	if (m_portraitPath.isEmpty())
		return {};
	if (m_portraitCachePath != m_portraitPath)
	{
		m_portraitCachePath = m_portraitPath;
		m_portraitCache.load(m_portraitPath);
	}
	return m_portraitCache;
}

QPixmap UtauInstrument::instrumentPortraitTall() const
{
	if (m_portraitTallPath.isEmpty())
		return instrumentPortrait();
	if (m_portraitTallCachePath != m_portraitTallPath)
	{
		m_portraitTallCachePath = m_portraitTallPath;
		m_portraitTallCache.load(m_portraitTallPath);
	}
	return m_portraitTallCache;
}

QString UtauInstrument::renderStatusText() const
{
	if (!m_bank.isLoaded())
		return tr("No voicebank loaded");
	std::shared_ptr<const Snapshot> snap;
	{
		std::lock_guard<std::mutex> lock(m_snapshotMutex);
		snap = m_snapshot;
	}
	const int total = snap ? (int)snap->phrases.size() : 0;
	int ready = 0;
	if (snap)
	{
		std::lock_guard<std::mutex> lock(m_cacheMutex);
		for (const auto& phrase : snap->phrases)
			if (m_phraseCache.contains(phrase.hashKey))
				++ready;
	}
	if (!isTrackAudible())
		return tr("Muted — not rendering (%1/%2 phrases ready)").arg(ready).arg(total);
	if (total == 0)
		return tr("No notes to render");
	if (ready >= total)
		return tr("Ready — all %1 phrases rendered").arg(total);
	return tr("Rendering… %1/%2 phrases").arg(ready).arg(total);
}

void UtauInstrument::onClipMoved(Clip* clip, int deltaTicks)
{
	Q_UNUSED(clip)
	if (deltaTicks == 0)
		return;
	{
		std::lock_guard<std::mutex> lock(m_cacheMutex);
		for (auto& curve : m_partCurves)
		{
			QMap<double, double> shifted;
			for (auto it = curve.constBegin(); it != curve.constEnd(); ++it)
			{
				const double newKey = it.key() + deltaTicks;
				if (newKey >= 0)
					shifted[newKey] = it.value();
			}
			curve = shifted;
		}
	}
	// Wake the worker with a reprioritize flag: the 150ms snapshot
	// timer rebuilds from the changed hash, and the worker brings
	// the playhead phrase forward instead of rendering in stale
	// order. No explicit refresh here (fires per move event).
	{
		std::lock_guard<std::mutex> lock(m_workerMutex);
		m_forceRender = true;
	}
	m_workerCv.notify_all();
	if (m_clipMoveTimer)
		m_clipMoveTimer->start(); // restart countdown; fires after settling
}

void UtauInstrument::onClipDragEnded(Clip* clip)
{
	Q_UNUSED(clip)
	if (m_clipMoveTimer)
		m_clipMoveTimer->stop();
	// Clip drag finished: rebuild the snapshot now (bypassing the
	// drag debounce) and reprioritize the worker, so rendering for
	// the clip's new position starts immediately instead of waiting
	// for the snapshot timer / some unrelated edit.
	m_forceSnapshotRebuild.store(true);
	refreshSnapshot();
	{
		std::lock_guard<std::mutex> lock(m_workerMutex);
		m_forceRender = true;
	}
	m_workerCv.notify_all();
}

void UtauInstrument::setPartCurvePoint(const QString& abbr, double tick, double value)
{
	{
		std::lock_guard<std::mutex> lock(m_cacheMutex);
		m_partCurves[abbr][tick] = value;
	}
	refreshSnapshot();
}

void UtauInstrument::setPartCurvePoints(const QString& abbr, const QMap<double, double>& pts)
{
	{
		std::lock_guard<std::mutex> lock(m_cacheMutex);
		auto& curve = m_partCurves[abbr];
		for (auto it = pts.constBegin(); it != pts.constEnd(); ++it)
			curve[it.key()] = it.value();
	}
	refreshSnapshot();
}

void UtauInstrument::setPartCurveSlot(const QString& abbr, const QString& points)
{
	std::lock_guard<std::mutex> slotLock(m_cacheMutex);
	auto& curve = m_partCurves[abbr];
	for (const auto& pair : points.split(QLatin1Char(',')))
	{
		const int colon = pair.indexOf(QLatin1Char(':'));
		if (colon < 0)
			continue;
		bool ok1 = false, ok2 = false;
		const double tick = pair.left(colon).toDouble(&ok1);
		const double value = pair.mid(colon + 1).toDouble(&ok2);
		if (ok1 && ok2)
			curve[tick] = value;
	}
}

void UtauInstrument::setDefaultVoiceColor(const QString& color)
{
	m_defaultColor = color;
	clearPhraseCache();
	refreshSnapshot();
}

// --- Phonemizer registry (UtauV parity) ------------------------------------
// Every [Phonemizer] registration from the UtauV source tree (name,
// tag, author, type), sorted by tag like PhonemizerFactory.BuildList.
// Strategy: 0 VCV, 1 Presamp, 2 CVVC, 3 Direct, 4 EN-JA hybrid.
struct PhonemizerDef
{
	int code;
	const char* name;
	const char* tag;
	const char* author;
	const char* language;
	const char* typeName;
	int strategy;
};

// AI/ML-singer phonemizers (DiffSinger, Enunu, Neutrino, Voicevox,
// Vogen) are not supported by this UTAU oto engine - excluded from
// the menu (their codes stay reserved and resolve to Direct).
static bool isAiPhonemizerTag(const QString& tag)
{
	return tag.startsWith(QStringLiteral("DIFFS")) ||
			tag.startsWith(QStringLiteral("ENUNU")) ||
			tag.startsWith(QStringLiteral("NEUTRINO")) ||
			tag.startsWith(QStringLiteral("VOGEN")) ||
			tag.contains(QStringLiteral("VOICEVOX"));
}
static const PhonemizerDef kPhonemizerRegistry[] = {
	{10, "German Diphone Phonemizer", "DE DIPHONE", "Lotte V", "DE", "GermanDiphonePhonemizer", 3}, // GermanDiphonePhonemizer
	{11, "German VCCV Phonemizer", "DE VCCV", "Lotte V", "DE", "GermanVCCVPhonemizer", 2}, // GermanVCCVPhonemizer
	{12, "Default Phonemizer", "DEFAULT", "", "", "DefaultPhonemizer", 3}, // DefaultPhonemizer
	{13, "DiffSinger Phonemizer", "DIFFS", "", "", "DiffSingerPhonemizer", 3}, // DiffSingerPhonemizer
	{14, "DiffSinger BRAPA Phonemizer", "DIFFS BRAPA", "HAI-D", "PT", "DiffSingerBrapaPhonemizer", 3}, // DiffSingerBrapaPhonemizer
	{15, "DiffSinger German Phonemizer", "DIFFS DE", "", "DE", "DiffSingerGermanPhonemizer", 3}, // DiffSingerGermanPhonemizer
	{16, "DiffSinger German Marzipan Phonemizer", "DIFFS DE MARZ", "", "DE", "DiffSingerGermanMarzipanPhonemizer", 3}, // DiffSingerGermanMarzipanPhonemizer
	{17, "DiffSinger English Phonemizer", "DIFFS EN", "", "EN", "DiffSingerEnglishPhonemizer", 3}, // DiffSingerEnglishPhonemizer
	{18, "DiffSinger English+ Phonemizer", "DIFFS EN+", "Cadlaxa", "EN", "DiffSingerARPAPlusEnglishPhonemizer", 3}, // DiffSingerARPAPlusEnglishPhonemizer
	{19, "DiffSinger Spanish Phonemizer", "DIFFS ES", "", "ES", "DiffSingerSpanishPhonemizer", 3}, // DiffSingerSpanishPhonemizer
	{20, "DiffSinger Spanish+ Phonemizer", "DIFFS ES+", "", "ES", "DiffSingerSpanishPlusPhonemizer", 3}, // DiffSingerSpanishPlusPhonemizer
	{21, "DiffSinger Filipino Phonemizer", "DIFFS FIL", "julieraptor", "FIL", "DiffSingerFilipinoPhonemizer", 3}, // DiffSingerFilipinoPhonemizer
	{22, "DiffSinger Rule-based Filipino Phonemizer", "DIFFS FIL", "UtaUtaUtau", "", "DiffSingerRuleBasedFilipinoPhonemizer", 3}, // DiffSingerRuleBasedFilipinoPhonemizer
	{23, "DiffSinger French Millefeuille Phonemizer", "DIFFS FR MILLE", "", "FR", "DiffSingerFrenchMillefeuillePhonemizer", 3}, // DiffSingerFrenchMillefeuillePhonemizer
	{24, "DiffSinger Italian Phonemizer", "DIFFS IT", "", "IT", "DiffSingerItalianPhonemizer", 3}, // DiffSingerItalianPhonemizer
	{25, "DiffSinger Japanese Phonemizer", "DIFFS JA", "", "JA", "DiffSingerJapanesePhonemizer", 3}, // DiffSingerJapanesePhonemizer
	{26, "DiffSinger Korean G2P Phonemizer", "DIFFS KO", "Cardroid6", "KO", "DiffSingerKoreanG2PPhonemizer", 3}, // DiffSingerKoreanG2PPhonemizer
	{27, "DiffSinger Korean Phonemizer", "DIFFS KO", "EX3", "KO", "DiffSingerKoreanPhonemizer", 3}, // DiffSingerKoreanPhonemizer
	{28, "DiffSinger Portuguese Phonemizer", "DIFFS PT", "", "PT", "DiffSingerPortuguesePhonemizer", 3}, // DiffSingerPortuguesePhonemizer
	{29, "DiffSinger Rhythmizer Phonemizer", "DIFFS RHY", "", "ZH", "DiffSingerRhythmizerPhonemizer", 3}, // DiffSingerRhythmizerPhonemizer
	{30, "DiffSinger Russian Phonemizer", "DIFFS RU", "", "RU", "DiffSingerRussianPhonemizer", 3}, // DiffSingerRussianPhonemizer
	{31, "DiffSinger Thai Phonemizer", "DIFFS TH", "", "TH", "DiffSingerThaiPhonemizer", 3}, // DiffSingerThaiPhonemizer
	{32, "DiffSinger Ukrainian Phonemizer", "DIFFS UK", "", "UK", "DiffSingerUkrainianPhonemizer", 3}, // DiffSingerUkrainianPhonemizer
	{33, "DiffSinger Chinese Phonemizer", "DIFFS ZH", "", "ZH", "DiffSingerChinesePhonemizer", 3}, // DiffSingerChinesePhonemizer
	{34, "DiffSinger Jyutping Phonemizer", "DIFFS ZH-YUE", "", "ZH-YUE", "DiffSingerJyutpingPhonemizer", 3}, // DiffSingerJyutpingPhonemizer
	{35, "English Arpasing Phonemizer", "EN ARPA", "", "EN", "ArpasingPhonemizer", 2}, // ArpasingPhonemizer
	{36, "Arpasing+ Phonemizer", "EN ARPA+", "Cadlaxa", "EN", "ArpasingPlusPhonemizer", 2}, // ArpasingPlusPhonemizer
	{37, "English C+V Phonemizer", "EN C+V", "Cadlaxa", "EN", "EnglishCpVPhonemizer", 3}, // EnglishCpVPhonemizer
	{38, "English to Japanese Phonemizer", "EN to JA", "TUBS", "EN", "ENtoJAPhonemizer", 6}, // ENtoJAPhonemizer (EN G2P -> JA syllable -> VCV); for JP VCV banks
	{39, "English VCCV Phonemizer", "EN VCCV", "cubialpha & Mim", "EN", "EnglishVCCVPhonemizer", 8}, // EnglishVCCVPhonemizer (proper VCCV, strategy 8)
	{40, "English X-SAMPA phonemizer", "EN X-SAMPA", "Lotte V", "EN", "EnXSampaPhonemizer", 3}, // EnXSampaPhonemizer
	{4, "English–Japanese Hybrid (Akyra)", "EN-JA Hybrid VCV+VCCV", "Akyra", "EN,JA", "EnJaHybridPhonemizer", 7}, // UtauV EnJaHybridPhonemizer: JA -> VCV, EN -> EnglishVCCV
	{41, "Enunu Phonemizer", "ENUNU", "", "", "EnunuPhonemizer", 3}, // EnunuPhonemizer
	{42, "Enunu English Phonemizer", "ENUNU EN", "O3", "EN", "EnunuEnglishPhonemizer", 3}, // EnunuEnglishPhonemizer
	{43, "Enunu Korean Phonemizer", "ENUNU KO", "EX3", "KO", "EnunuKoreanPhonemizer", 3}, // EnunuKoreanPhonemizer
	{44, "Enunu Onnx Phonemizer", "ENUNU X", "", "", "EnunuOnnxPhonemizer", 3}, // EnunuOnnxPhonemizer
	{45, "Enunu Onnx English Phonemizer", "ENUNU X EN", "", "EN", "EnunuOnnxEnglishPhonemizer", 3}, // EnunuOnnxEnglishPhonemizer
	{46, "Spanish Makkusan Phonemizer", "ES MAKKU", "Lotte V", "ES", "SpanishMakkusanPhonemizer", 3}, // SpanishMakkusanPhonemizer
	{47, "Spanish Syllable-Based Phonemizer", "ES SYL", "Lotte V", "ES", "SpanishSyllableBasedPhonemizer", 3}, // SpanishSyllableBasedPhonemizer
	{48, "Spanish to Japanese Phonemizer", "ES to JA", "Lotte V", "ES", "EStoJAPhonemizer", 3}, // EStoJAPhonemizer
	{49, "Spanish VCCV Phonemizer", "ES VCCV", "Lotte V", "ES", "SpanishVCCVPhonemizer", 2}, // SpanishVCCVPhonemizer
	{50, "Filipino to Japanese Phonemizer", "FIL to JA", "Cadlaxa", "FIL", "FILtoJAPhonemizer", 3}, // FILtoJAPhonemizer
	{51, "Filipino Phonemizer", "FIL VCV & CVVC", "Cadlaxa", "FIL", "FilipinoPhonemizer", 2}, // FilipinoPhonemizer
	{52, "French CVVC Phonemizer", "FR CVVC", "Mim", "FR", "FrenchCVVCPhonemizer", 2}, // FrenchCVVCPhonemizer
	{53, "French CMUSphinx Phonemizer", "FR SPHINX", "", "FR", "FrenchCMUSphinxPhonemizer", 3}, // FrenchCMUSphinxPhonemizer
	{54, "French VCCV m2RUg Phonemizer", "FR VCCV", "Mim", "FR", "FrenchVCCVPhonemizer", 2}, // FrenchVCCVPhonemizer
	{55, "Italian CVVC Phonemizer", "IT CVVC", "DJ-001", "IT", "ItalianCVVCPhonemizer", 2}, // ItalianCVVCPhonemizer
	{56, "Italian Syllable-Based Phonemizer", "IT SYL", "Lotte V", "IT", "ItalianSyllableBasedPhonemizer", 3}, // ItalianSyllableBasedPhonemizer
	{2, "Japanese CVVC Phonemizer (legacy)", "JA CVVC", "TUBS", "JA", "JapaneseCVVCPhonemizer", 2}, // JapaneseCVVCPhonemizer
	{0, "Japanese VCV Phonemizer (legacy)", "JA VCV", "", "JA", "JapaneseVCVPhonemizer", 0}, // JapaneseVCVPhonemizer
	{1, "Japanese presamp Phonemizer", "JA VCV & CVVC", "Maiko", "JA", "JapanesePresampPhonemizer", 1}, // JapanesePresampPhonemizer
	{57, "Korean C+V Phonemizer", "KO C+V", "SODAsoo", "KO", "KoreanCPlusVPhonemizer", 3}, // KoreanCPlusVPhonemizer
	{58, "Korean CBNN Phonemizer", "KO CBNN", "EX3", "KO", "KoreanCBNNPhonemizer", 3}, // KoreanCBNNPhonemizer
	{59, "Korean CV Phonemizer", "KO CV", "EX3", "KO", "KoreanCVPhonemizer", 3}, // KoreanCVPhonemizer
	{60, "KoreanCVCPhonemizer", "KO CVC", "NANA", "KO", "KoreanCVCPhonemizer", 2}, // KoreanCVCPhonemizer
	{61, "Korean CVCCV Phonemizer", "KO CVCCV", "RYUUSEI", "KO", "KoreanCVCCVPhonemizer", 2}, // KoreanCVCCVPhonemizer
	{62, "Korean CVVC Phonemizer", "KO CVVC", "RYUUSEI & EX3", "KO", "KoreanCVVCStandardPronunciationPhonemizer", 2}, // KoreanCVVCStandardPronunciationPhonemizer
	{63, "KO to JA Phonemizer", "KO to JA", "Lotte V", "KO", "KOtoJAPhonemizer", 3}, // KOtoJAPhonemizer
	{64, "Korean VCV Phonemizer", "KO VCV", "ldc", "KO", "KoreanVCVPhonemizer", 0}, // KoreanVCVPhonemizer
	{65, "Neutrino Label Phonemizer", "NEUTRINO", "", "", "NeutrinoLabelPhonemizer", 3}, // NeutrinoLabelPhonemizer
	{66, "Polish CVC Phonemizer", "PL CVC", "Heiden.BZR", "PL", "PolishCVCPhonemizer", 2}, // PolishCVCPhonemizer
	{67, "Brazilian Portuguese CVC Phonemizer", "PT-BR CVC", "HAI-D", "PT", "BrazilianPortugueseCVCPhonemizer", 2}, // BrazilianPortugueseCVCPhonemizer
	{68, "Russian CVC Phonemizer", "RU CVC", "Heiden.BZR", "RU", "RussianCVCPhonemizer", 2}, // RussianCVCPhonemizer
	{69, "Russian VCCV Phonemizer", "RU VCCV", "Heiden.BZR", "RU", "RussianVCCVPhonemizer", 2}, // RussianVCCVPhonemizer
	{70, "Simple Voicevox ENtoJA Phonemizer", "S-VOICEVOX EN to JA", "TUBS & ROKU10SHI", "EN", "SimpleVoicevoxENtoJAPhonemizer", 3}, // SimpleVoicevoxENtoJAPhonemizer
	{71, "Simple Voicevox Japanese Phonemizer", "S-VOICEVOX JA", "", "JA", "SimpleVoicevoxPhonemizer", 3}, // SimpleVoicevoxPhonemizer
	{72, "Thai VCCV Phonemizer", "TH VCCV", "PRINTmov", "TH", "ThaiVCCVPhonemizer", 2}, // ThaiVCCVPhonemizer
	{73, "Turkish CVVC Phonemizer", "TR CVVC", "ise", "TR", "TurkishCVVCPhonemizer", 2}, // TurkishCVVCPhonemizer
	{74, "Vietnamese CVVC Phonemizer", "VIE CVVC", "Jani Tran", "VI", "VietnameseCVVCPhonemizer", 2}, // VietnameseCVVCPhonemizer
	{75, "Vietnamese VCV Phonemizer", "VIE VCV", "Jani Tran", "VI", "VietnameseVCVPhonemizer", 0}, // VietnameseVCVPhonemizer
	{76, "Vietnamese VINA Phonemizer", "VIE VINA", "Jani Tran - Hoang Phuc", "VI", "VietnameseVINAPhonemizer", 3}, // VietnameseVINAPhonemizer
	{77, "Vogen Chinese Mandarin Phonemizer", "VOGEN ZH", "", "ZH", "VogenMandarinPhonemizer", 3}, // VogenMandarinPhonemizer
	{78, "Vogen Chinese Yue Phonemizer", "VOGEN ZH-YUE", "", "ZH-YUE", "VogenYuePhonemizer", 3}, // VogenYuePhonemizer
	{79, "Voicevox Japanese Phonemizer", "VOICEVOX JA", "", "JA", "VoicevoxPhonemizer", 3}, // VoicevoxPhonemizer
	{80, "Chinese CVV (十月式整音扩张) Phonemizer", "ZH CVV", "", "ZH", "ChineseCVVPhonemizer", 2}, // ChineseCVVPhonemizer
	{81, "Chinese CVV Plus Phonemizer", "ZH CVV+", "2xxbin", "ZH", "ChineseCVVPlusPhonemizer", 2}, // ChineseCVVPlusPhonemizer
	{82, "Chinese CVVC Phonemizer", "ZH CVVC", "", "ZH", "ChineseCVVCPhonemizer", 2}, // ChineseCVVCPhonemizer
	{83, "Presamp Sample Phonemizer", "ZH CVVC", "", "ZH", "PresampSamplePhonemizer", 2}, // PresampSamplePhonemizer
	{84, "Cantonese CVVC Phonemizer", "ZH-YUE CVVC", "Lotte V", "ZH-YUE", "CantoneseCVVCPhonemizer", 2}, // CantoneseCVVCPhonemizer
	{85, "Cantonese Syo-Style Phonemizer", "ZH-YUE SYO", "Lotte V", "ZH-YUE", "CantoneseSyoPhonemizer", 3}, // CantoneseSyoPhonemizer
	{86, "Phenomizer Engine V (VOCALOID4 .ddb)", "VOCALOID4", "Akyra", "JA", "Vocaloid4Phonemizer", 5}, // VOCALOID4 banks (SND segments)
};

static const PhonemizerDef* phonemizerDefForCode(int code)
{
	for (const auto& def : kPhonemizerRegistry)
		if (def.code == code)
			return &def;
	return nullptr;
}

QVector<UtauInstrument::PhonemizerMenuEntry> UtauInstrument::phonemizerMenuEntries()
{
	QVector<PhonemizerMenuEntry> out;
	for (const auto& def : kPhonemizerRegistry)
	{
		if (def.code == 86)
			continue; // VOCALOID4 phonemizer is not a UTAU-side option (incompatible bank format)
		const QString tag = QString::fromUtf8(def.tag);
		if (isAiPhonemizerTag(tag))
			continue;
		out.push_back({def.code, QString::fromUtf8(def.name), tag,
				QString::fromUtf8(def.author), QString::fromUtf8(def.language)});
	}
	return out;
}

int UtauInstrument::phonemizerStrategyForCode(int code)
{
	if (code == 3)
		return 3; // legacy Direct (internal, not in menu)
	const PhonemizerDef* def = phonemizerDefForCode(code);
	return def ? def->strategy : 0;
}

int UtauInstrument::phonemizerCodeForName(const QString& nameOrType)
{
	const QString input = nameOrType.trimmed();
	if (input.isEmpty())
		return -1;
	for (const auto& def : kPhonemizerRegistry)
	{
		if (input == QString::fromUtf8(def.name) ||
				input == QString::fromUtf8(def.tag) ||
				input.endsWith(QString::fromUtf8(def.typeName)))
			return def.code;
	}
	return -1;
}

// EN-JA hybrid helpers, ported from UtauV's EnJaHybridPhonemizer
// (Japanese detection + cross-language neighbour vowel proxies).
static bool isJapaneseLyricHybrid(const QString& lyric)
{
	if (lyric.isEmpty())
		return false;
	for (const QChar c : lyric)
	{
		const ushort u = c.unicode();
		if ((u >= 0x3040 && u <= 0x309F) || (u >= 0x30A0 && u <= 0x30FF))
			return true;
	}
	return lyric.startsWith(QStringLiteral("ja:"), Qt::CaseInsensitive);
}

static QString mapJaToEnVowel(const QString& jaLyric, bool tail)
{
	static const QMap<QChar, QString> table = {
			{u'あ', "a"}, {u'か', "a"}, {u'さ', "a"}, {u'た', "a"}, {u'な', "a"},
			{u'は', "a"}, {u'ま', "a"}, {u'や', "a"}, {u'ら', "a"}, {u'わ', "a"},
			{u'い', "i"}, {u'き', "i"}, {u'し', "i"}, {u'ち', "i"}, {u'に', "i"},
			{u'ひ', "i"}, {u'み', "i"}, {u'り', "i"},
			{u'う', "u"}, {u'く', "u"}, {u'す', "u"}, {u'つ', "u"}, {u'ぬ', "u"},
			{u'ふ', "u"}, {u'む', "u"}, {u'ゆ', "u"}, {u'る', "u"},
			{u'え', "e"}, {u'け', "e"}, {u'せ', "e"}, {u'て', "e"}, {u'ね', "e"},
			{u'へ', "e"}, {u'め', "e"}, {u'れ', "e"},
			{u'お', "o"}, {u'こ', "o"}, {u'そ', "o"}, {u'と', "o"}, {u'の', "o"},
			{u'ほ', "o"}, {u'も', "o"}, {u'よ', "o"}, {u'ろ', "o"}, {u'を', "o"},
			{u'ん', "n"}};
	if (tail)
	{
		for (int i = jaLyric.length() - 1; i >= 0; --i)
			if (table.contains(jaLyric[i]))
				return table[jaLyric[i]];
	}
	else
	{
		for (const QChar c : jaLyric)
			if (table.contains(c))
				return table[c];
	}
	return QStringLiteral("a");
}

static QString mapEnToJaVowel(const QString& enLyric, bool tail)
{
	auto vowelOf = [](QChar c) -> QString {
		switch (c.toLower().unicode())
		{
		case u'a': return QStringLiteral("\u3042");
		case u'e': return QStringLiteral("\u3048");
		case u'i': return QStringLiteral("\u3044");
		case u'o': return QStringLiteral("\u304A");
		case u'u': return QStringLiteral("\u3046");
		default: return QString();
		}
	};
	if (tail)
	{
		for (int i = enLyric.length() - 1; i >= 0; --i)
			if (const QString v = vowelOf(enLyric[i]); !v.isEmpty())
				return v;
	}
	else
	{
		for (const QChar c : enLyric)
			if (const QString v = vowelOf(c); !v.isEmpty())
				return v;
	}
	return QStringLiteral("\u3046");
}


// --- EN -> JA conversion (strategy 6): English G2P (rule-based) then
// nearest Japanese syllable per note, sung through the VCV engine.
// This is how English lyrics should be sung on Japanese VCV/CVVC
// banks: onset consonant cluster -> first Japanese consonant,
// nucleus vowel -> nearest Japanese vowel; codas are carried by the
// VCV transitions to the next note (existing machinery).
static QString enToJaSyllable(const QString& rawLyric);

static bool isEnPhonemeToken(const QString& t)
{
	static const QSet<QString> kPh = {
		"AA","AE","AH","AO","AW","AY","EH","ER","EY","IH","IY","OW","OY","UH","UW",
		"B","CH","D","DH","F","G","HH","JH","K","L","M","N","NG","P","R","S","SH",
		"T","TH","V","W","Y","Z","ZH"};
	return kPh.contains(t.toUpper());
}

static QString enG2PInitial(const QString& wIn)
{
	// Minimal exception table for very common function words.
	static const QMap<QString, QString> exc = {
		{"the", "DH AH"}, {"then", "DH EH N"}, {"than", "DH AE N"}, {"that", "DH AE T"},
		{"this", "DH IH S"}, {"there", "DH EH R"}, {"they", "DH EY"}, {"them", "DH EH M"},
		{"a", "AH"}, {"an", "AE N"}, {"are", "AA R"}, {"was", "W AA Z"}, {"were", "W ER"},
		{"to", "T UW"}, {"do", "D UW"}, {"of", "AH V"}, {"off", "AO F"}, {"one", "W AH N"},
		{"once", "W AH N S"}, {"two", "T UW"}, {"you", "Y UW"}, {"your", "Y AO R"},
		{"yours", "Y AO R Z"}, {"heart", "HH AA R T"}, {"world", "W ER L D"},
		{"every", "EH V R IY"}, {"everywhere", "EH V R IY W EH R"},
	};
	const QString w = wIn.toLower();
	const auto it = exc.constFind(w);
	return it != exc.constEnd() ? it.value() : QString();
}

// Returns ARPAbet tokens (space separated) for an English token.
static QString enG2P(const QString& raw)
{
	QString w = raw.trimmed().toLower();
	// Strip surrounding punctuation/brackets (hints handled upstream).
	while (!w.isEmpty() && !w.at(0).isLetter())
		w.remove(0, 1);
	while (!w.isEmpty() && !w.at(w.length()-1).isLetter())
		w.chop(1);
	if (w.isEmpty())
		return QString();

	// Already phoneme-spelled input ("hh ah l ow", "/HH AH L OW/")?
	{
		const QStringList parts = QString(raw).remove(QLatin1Char('/')).simplified().split(QLatin1Char(' '));
		bool allPh = parts.size() >= 2;
		for (const QString& p : parts)
		{
			if (!isEnPhonemeToken(p))
			{
				allPh = false;
				break;
			}
		}
		if (allPh)
		{
			QStringList up;
			for (const QString& p : parts)
				up << p.toUpper();
			return up.join(QLatin1Char(' '));
		}
	}

	if (const QString e = enG2PInitial(w); !e.isEmpty())
		return e;

	// Silent initial clusters.
	if (w.startsWith(QStringLiteral("kn")) || w.startsWith(QStringLiteral("gn")))
		w.remove(0, 1);
	else if (w.startsWith(QStringLiteral("wr")))
		w.remove(0, 1);

	// Magic-e: consonant + vowel + consonant + final e -> long vowel.
	bool magicE = false;
	{
		static const QRegularExpression re(QStringLiteral("^[bcdfghjklmnpqrstvwxz][aeiou][bcdfghjklmnpqrstvwxyze]e$"));
		// simpler explicit check below
		Q_UNUSED(re);
		if (w.length() >= 4 && w.endsWith(QLatin1Char('e')))
		{
			const QChar v = w.at(w.length() - 3);
			const QChar c1 = w.at(w.length() - 4);
			const QChar c2 = w.at(w.length() - 2);
			const QString cons(QStringLiteral("bcdfghjklmnpqrstvwxz"));
			if (cons.contains(v) == false && QStringLiteral("aeiou").contains(v)
					&& cons.contains(c1) && cons.contains(c2))
			{
				magicE = true;
				w.chop(1);
			}
		}
	}

	QStringList out;
	const int n = w.length();
	int i = 0;
	auto at = [&](int k) -> QChar { return (k >= 0 && k < n) ? w.at(k) : QChar(); };
	auto isVowelCh = [](QChar c) { return QStringLiteral("aeiouy").contains(c); };

	while (i < n)
	{
		const QChar c = w.at(i);
		const QChar c2 = at(i + 1);
		const QString two = QString(c) + QString(c2);

		// Consonant digraphs
		if (two == QStringLiteral("ch")) { out << "CH"; i += 2; continue; }
		if (two == QStringLiteral("sh")) { out << "SH"; i += 2; continue; }
		if (two == QStringLiteral("th")) { out << "TH"; i += 2; continue; }
		if (two == QStringLiteral("ph")) { out << "F"; i += 2; continue; }
		if (two == QStringLiteral("wh")) { out << "W"; i += 2; continue; }
		if (two == QStringLiteral("ng")) { out << "NG"; i += 2; continue; }
		if (two == QStringLiteral("ck")) { out << "K"; i += 2; continue; }
		if (two == QStringLiteral("qu")) { out << "K" << "W"; i += 2; continue; }
		if (two == QStringLiteral("gh") && c2 == QLatin1Char('h'))
		{
			// gh: mostly silent at end of syllable, else G
			out << "G";
			i += 2;
			continue;
		}
		if (c == QLatin1Char('x')) { out << "K" << "S"; ++i; continue; }

		// Vowel digraphs
		if (two == QStringLiteral("ee") || two == QStringLiteral("ea")) { out << "IY"; i += 2; continue; }
		if (two == QStringLiteral("oo")) { out << "UW"; i += 2; continue; }
		if (two == QStringLiteral("ou") || two == QStringLiteral("ow")) { out << (i + 2 >= n ? "AW" : "AW"); i += 2; continue; }
		if (two == QStringLiteral("oi") || two == QStringLiteral("oy")) { out << "OY"; i += 2; continue; }
		if (two == QStringLiteral("au") || two == QStringLiteral("aw")) { out << "AO"; i += 2; continue; }
		if (two == QStringLiteral("ai") || two == QStringLiteral("ay")) { out << "AY"; i += 2; continue; }
		if (two == QStringLiteral("ey")) { out << "EY"; i += 2; continue; }
		if (two == QStringLiteral("ie")) { out << ((i + 2 >= n) ? "AY" : "IY"); i += 2; continue; }
		if (two == QStringLiteral("ui")) { out << "UW"; i += 2; continue; }
		if (two == QStringLiteral("eu")) { out << "Y UW"; i += 2; continue; }
		if (two == QStringLiteral("oa")) { out << "OW"; i += 2; continue; }

		if (QStringLiteral("aeiou").contains(c))
		{
			QString v;
			const bool longV = magicE && i == 1;
			switch (c.unicode())
			{
			case u'a': v = longV ? "EY" : "AE"; break;
			case u'e': v = longV ? "IY" : "EH"; break;
			case u'i': v = longV ? "AY" : "IH"; break;
			case u'o': v = longV ? "OW" : "AA"; break;
			default: v = longV ? "UW" : "AH"; break; // u
			}
			out << v;
			++i;
			continue;
		}
		if (c == QLatin1Char('y'))
		{
			// consonantal y before a vowel, else vowel i
			out << (i + 1 < n && QStringLiteral("aeiou").contains(c2) ? "Y" : "IY");
			++i;
			continue;
		}
		if (c == QLatin1Char('c'))
		{
			out << ((c2 == QLatin1Char('e') || c2 == QLatin1Char('i') || c2 == QLatin1Char('y')) ? "S" : "K");
			++i;
			continue;
		}
		if (c == QLatin1Char('g'))
		{
			const bool soft = (c2 == QLatin1Char('e') || c2 == QLatin1Char('i') || c2 == QLatin1Char('y'));
			out << (soft ? "JH" : "G");
			++i;
			continue;
		}
		if (c == QLatin1Char('h')) { out << "HH"; ++i; continue; }
		if (c == QLatin1Char('r')) { out << "R"; ++i; continue; }

		// Plain consonant letter -> ARPAbet
		QString ph;
		switch (c.unicode())
		{
		case u'b': ph = "B"; break;
		case u'd': ph = "D"; break;
		case u'f': ph = "F"; break;
		case u'j': ph = "JH"; break;
		case u'k': ph = "K"; break;
		case u'l': ph = "L"; break;
		case u'm': ph = "M"; break;
		case u'n': ph = "N"; break;
		case u'p': ph = "P"; break;
		case u'q': ph = "K"; break;
		case u's': ph = "S"; break;
		case u't': ph = "T"; break;
		case u'v': ph = "V"; break;
		case u'w': ph = "W"; break;
		case u'z': ph = "Z"; break;
		default: break;
		}
		if (!ph.isEmpty())
			out << ph;
		++i;
	}
	return out.join(QLatin1Char(' '));
}

static QString enToJaSyllable(const QString& rawLyric)
{
	const QString ph = enG2P(rawLyric);
	if (ph.isEmpty())
		return QString();

	static const QMap<QString, QString> kOnset = {
		{"P", "p"}, {"B", "b"}, {"T", "t"}, {"D", "d"}, {"K", "k"}, {"G", "g"},
		{"CH", "ch"}, {"JH", "j"}, {"SH", "sh"}, {"ZH", "j"}, {"S", "s"}, {"Z", "z"},
		{"F", "f"}, {"V", "v"}, {"TH", "s"}, {"DH", "z"}, {"M", "m"}, {"N", "n"},
		{"NG", "n"}, {"L", "r"}, {"R", "r"}, {"W", "w"}, {"Y", "y"}, {"HH", "h"},
	};
	static const QMap<QString, QString> kVowel = {
		{"IY", "i"}, {"IH", "i"}, {"EY", "e"}, {"EH", "e"}, {"AE", "a"}, {"AA", "a"},
		{"AH", "a"}, {"AO", "o"}, {"OW", "o"}, {"UW", "u"}, {"UH", "u"},
		{"ER", "a"}, {"AY", "a"}, {"AW", "a"}, {"OY", "o"},
	};
	static const QSet<QString> kVowels = {
		"AA","AE","AH","AO","AW","AY","EH","ER","EY","IH","IY","OW","OY","UH","UW"};

	const QStringList toks = ph.split(QLatin1Char(' '), Qt::SkipEmptyParts);
	QString onset;
	QString vowel = QStringLiteral("a");
	for (const QString& t : toks)
	{
		if (kVowels.contains(t))
		{
			vowel = kVowel.value(t, QStringLiteral("a"));
			break;
		}
		if (onset.isEmpty())
		{
			onset = kOnset.value(t);
		}
	}
	if (onset.isEmpty())
		return vowel;
	// Romaji assembly with Japanese orthography rules the VCV
	// builder understands (si->shi etc. handled by its tests).
	if (onset == "sh" && vowel == "i")
		return QStringLiteral("shi");
	if (onset == "ch" && vowel == "i")
		return QStringLiteral("chi");
	if (onset == "j" && vowel == "i")
		return QStringLiteral("ji");
	if (onset == "f" && vowel == "u")
		return QStringLiteral("fu");
	if (onset == "s" && vowel == "i")
		return QStringLiteral("shi");
	if (onset == "t" && vowel == "i")
		return QStringLiteral("chi");
	if (onset == "ts" && vowel == "u")
		return QStringLiteral("tsu");
	// Archaic/absent kana syllables: w/y rows only have a/u/o (ya/yu/yo).
	if ((onset == "w" || onset == "y") && (vowel == "e" || vowel == "i" || vowel == "u"))
		return vowel;
	return onset + vowel;
}

// --- Proper English VCCV (strategies 7/8) ---------------------------------
// Faithful port of UtauV/OpenUtau EnglishVCCVPhonemizer.ProcessSyllable /
// ProcessEnding (decompiled from the user's UtauV2 install), driven by the
// snapshot builder: JA lyrics go to VCV, EN lyrics go here (hybrid code 4),
// pure EN VCCV is code 39. G2P front-end is our rule-based enG2P (the
// original ships an ONNX ArpabetG2p pack, not portable); symbols are then
// mapped ARPAbet -> VCCV symbols exactly like dictionaryReplacements.

struct VccvSyllable
{
	QString prevV;
	QStringList cc;
	QString v;
	int tone = 60;
	int vowelTone = 60;
	int prevWordConsonantsCount = 0;
};

static bool vccvIsVowelSymbol(const QString& s)
{
	static const QSet<QString> kV = {"a","@","u","0","8","I","e","3","A","i","E","O","Q","6","o","1ng","9","&","x","1","Y","L","W","8n","Ang","9l"};
	return kV.contains(s);
}

static QStringList enVccvSymbols(const QString& rawLyric)
{
	const QString ph = enG2P(rawLyric);
	QStringList out;
	if (ph.isEmpty())
		return out;
	static const QMap<QString, QString> kRepl = {
		{"ax","x"},{"aa","a"},{"ae","@"},{"ah","u"},{"ao","9"},{"aw","8"},{"ay","I"},
		{"eh","e"},{"er","3"},{"ey","A"},{"hh","h"},{"hhy","hh"},{"ih","i"},{"iy","E"},
		{"jh","j"},{"ow","O"},{"oy","Q"},{"uh","6"},{"uw","o"},{"dx","dd"}};
	for (const QString& t : ph.split(QLatin1Char(' '), Qt::SkipEmptyParts))
	{
		const QString low = t.toLower();
		const auto it = kRepl.constFind(low);
		out << (it != kRepl.constEnd() ? it.value() : low);
	}
	return out;
}

namespace vccvdetail {

struct Ctx
{
	std::function<bool(const QString&, int)> hasOto;
	bool isYamlFallbacks = false;
};

inline const QMap<QString, QString>& vcExceptions()
{
	static const QMap<QString, QString> m = {
		{"i ng","1 ng"},{"ing","1ng"},{"0 r","0r-"},{"9r","0r"},{"9r-","0r-"},
		{"er-","Ar-"},{"er","Ar"},{"@m","&m"},{"@n","&n"},{"@m-","&m-"},{"@n-","&n-"},
		{"@ ng","Ang-"},{"@ng","Ang"},{"ang","9ng"},{"a ng","9ng-"},{"al","9l"},
		{"al-","9l-"},{"0 l","0l-"},{"Ol","0l"},{"ir","Er"},{"ir-","Er-"},{"6 r","or-"}};
	return m;
}
inline const QMap<QString, QString>& vvExceptions()
{
	static const QMap<QString, QString> m = {
		{"o","w"},{"O","w"},{"8","w"},{"W","w"},{"A","y"},{"I","y"},{"Y","y"},
		{"E","y"},{"Q","y"},{"i","y"},{"3","r"}};
	return m;
}
inline const QMap<QString, QString>& ccFallbackMap()
{
	static const QMap<QString, QString> m = {
		{"z","s"},{"g","k"},{"zh","sh"},{"j","ch"},{"b","p"},{"v","f"},{"d","t"},{"dh","th"}};
	return m;
}
inline const QMap<QString, QString>& vcVowelsMap()
{
	static const QMap<QString, QString> m = {{"Ang","ng"},{"8n","n"},{"9l","l"}};
	return m;
}
inline const QMap<QString, QString>& vcccExceptionsMap()
{
	static const QMap<QString, QString> m = {
		{"spr","sp"},{"spl","sp"},{"skr","sk"},{"str","st"},{"skw","sk"},{"sky","sk"},{"spy","sp"},{"skt","sk"}};
	return m;
}
inline const QMap<QString, QString>& yamlFallbacksMap()
{
	static const QMap<QString, QString> m = {{"h","hh"}};
	return m;
}
inline bool inList(const QStringList& l, const QString& s) { return l.contains(s); }
inline QString lastOf(const QStringList& l) { return l.isEmpty() ? QString() : l.last(); }
inline QString atOr(const QStringList& l, int i) { return (i >= 0 && i < l.size()) ? l.at(i) : QString(); }

inline QString checkVcExceptions(const QString& vc)
{
	const auto& m = vcExceptions();
	const auto it = m.constFind(vc);
	return it != m.constEnd() ? it.value() : vc;
}

inline QString validateAlias(Ctx& ctx, QString alias)
{
	if (ctx.isYamlFallbacks)
	{
		QList<QPair<QString, QString>> items;
		for (auto it = yamlFallbacksMap().constBegin(); it != yamlFallbacksMap().constEnd(); ++it)
			items.append({it.key(), it.value()});
		std::sort(items.begin(), items.end(), [](const auto& a, const auto& b){ return a.first.length() > b.first.length(); });
		for (const auto& kv : items)
			alias = alias.replace(kv.first, kv.second);
	}
	alias = alias.replace(QStringLiteral("6r"), QStringLiteral("3"));
	return alias;
}

inline QStringList processSyllable(Ctx& ctx, VccvSyllable syllable)
{
	static const QStringList ccNoParsing = {"sk","sm","sn","sp","st","hy"};
	static const QStringList stopCs = {"b","d","g","k","p","t"};
	static const QStringList ucvCs = {"r","l","w","y","f"};
	static const QStringList starlightccs = {"rl","ll","nn","mm","rf","mf","lf"};
	static const QStringList cccExceptions = {"spr","spl","skr","str","skw","sky","spy","skt"};
	const auto& vcVowels = vcVowelsMap();
	const auto& vvExc = vvExceptions();

	if (syllable.prevV == QStringLiteral("-") || syllable.prevV == QStringLiteral("R"))
		syllable.prevV = QString();
	const QString prevV_ = syllable.prevV;
	const QStringList ccList = syllable.cc;
	const QString v_ = syllable.v;
	const QStringList currentWordCc = ccList.mid(syllable.prevWordConsonantsCount);
	const QStringList previousWordCc = ccList.mid(0, syllable.prevWordConsonantsCount);
	const int pwcc = syllable.prevWordConsonantsCount;
	const auto hasOto = [&](const QString& a, int tone) { return ctx.hasOto(a, tone); };

	for (auto it = yamlFallbacksMap().constBegin(); it != yamlFallbacksMap().constEnd(); ++it)
	{
		if (!hasOto(it.key(), syllable.tone))
		{
			ctx.isYamlFallbacks = true;
			break;
		}
	}

	QString mainAlias;
	bool hasMain = false;
	QStringList out;
	const bool isStartingV = prevV_.isEmpty() && ccList.isEmpty();
	const bool isVV = !prevV_.isEmpty() && ccList.isEmpty();
	const bool isStartingCV1 = prevV_.isEmpty() && ccList.size() == 1;
	const bool isStartingCVm = prevV_.isEmpty() && ccList.size() > 1;
	const bool isVCV1 = !prevV_.isEmpty() && ccList.size() == 1;
	const bool isVCVm = !prevV_.isEmpty() && ccList.size() > 1;

	if (isStartingV)
	{
		mainAlias = QStringLiteral("-") + v_;
		hasMain = true;
	}
	else if (isVV)
	{
		mainAlias = prevV_ + v_;
		hasMain = true;
		if (!hasOto(mainAlias, syllable.vowelTone))
		{
			mainAlias = prevV_ + QLatin1Char(' ') + v_;
			if (vvExc.contains(prevV_) && prevV_ != v_)
			{
				QString t5 = prevV_ + QLatin1Char(' ') + vvExc.value(prevV_);
				if (!hasOto(t5, syllable.vowelTone))
					t5 = prevV_ + vvExc.value(prevV_);
				out.append(t5);
				mainAlias = vvExc.value(prevV_) + v_;
			}
			if (vcVowels.contains(prevV_) && !hasOto(mainAlias, syllable.vowelTone))
			{
				out.append(prevV_);
				mainAlias = QLatin1Char('_') + v_;
			}
			if (!hasOto(mainAlias, syllable.vowelTone))
				mainAlias = v_;
		}
	}
	else if (isStartingCV1)
	{
		mainAlias = QStringLiteral("-") + ccList.at(0) + v_;
		hasMain = true;
		if (!hasOto(mainAlias, syllable.tone))
			mainAlias = (ccList.at(0) == QStringLiteral("h") && v_ == QStringLiteral("E"))
					? QStringLiteral("-hhE") : ccList.at(0) + v_;
	}
	else if (isStartingCVm)
	{
		mainAlias = QLatin1Char('_') + lastOf(ccList) + v_;
		hasMain = true;
		if (!hasOto(mainAlias, syllable.tone))
			mainAlias = lastOf(ccList) + v_;
		QString text6;
		if (ccList.size() == 2)
		{
			text6 = QStringLiteral("-") + ccList.at(0) + ccList.at(1) + v_;
			if (hasOto(text6, syllable.tone))
				mainAlias = text6;
			else if (ccList.at(0) == QStringLiteral("h"))
			{
				text6 = QStringLiteral("-hh") + ccList.at(1) + v_;
				if (hasOto(text6, syllable.tone))
					mainAlias = text6;
			}
		}
		if (ccList.size() == 3)
		{
			text6 = QStringLiteral("-") + ccList.at(0) + ccList.at(1) + ccList.at(2);
			if (hasOto(text6, syllable.tone))
				out.append(text6);
			else if (ccList.at(0) == QStringLiteral("h"))
			{
				text6 = QStringLiteral("-hh") + ccList.at(1) + v_;
				if (hasOto(text6, syllable.tone))
					mainAlias = text6;
			}
		}
		if (!hasOto(text6, syllable.tone))
		{
			for (int i = 0; i < ccList.size() - 1; ++i)
			{
				QString text7 = ccList.at(i) + ccList.at(i + 1);
				if (i == 0 && hasOto(QStringLiteral("-") + ccList.at(i) + ccList.at(i + 1), syllable.tone))
					text7 = QStringLiteral("-") + ccList.at(i) + ccList.at(i + 1);
				if (hasOto(text7, syllable.tone))
					out.append(text7);
			}
		}
	}
	else
	{
		QString text8 = prevV_ + atOr(ccList, 0) + QLatin1Char('-');
		QString text9;
		if (isVCV1)
		{
			mainAlias = lastOf(ccList) + v_;
			hasMain = true;
			QString alias = prevV_ + QLatin1Char(' ') + lastOf(ccList);
			alias = !hasOto(alias, syllable.vowelTone)
					? prevV_ + lastOf(ccList) : prevV_ + QLatin1Char(' ') + lastOf(ccList);
			if (!hasOto(mainAlias, syllable.vowelTone))
			{
				if (lastOf(ccList) == QStringLiteral("ng"))
					mainAlias = QLatin1Char('_') + v_;
				if (ccList.at(0) == QStringLiteral("h") && v_ == QStringLiteral("E"))
					mainAlias = QStringLiteral("hhE");
			}
			if (pwcc == 1 && currentWordCc.isEmpty() && !previousWordCc.isEmpty() &&
					(lastOf(previousWordCc) == QStringLiteral("r") || lastOf(previousWordCc) == QStringLiteral("l")))
			{
				if (hasOto(prevV_ + lastOf(previousWordCc) + QLatin1Char('-'), syllable.vowelTone) &&
						hasOto(lastOf(previousWordCc) + QLatin1Char(' ') + v_, syllable.vowelTone))
				{
					mainAlias = lastOf(previousWordCc) + QLatin1Char(' ') + v_;
					alias = prevV_ + lastOf(previousWordCc) + QLatin1Char('-');
				}
				else
					alias = prevV_ + lastOf(previousWordCc) + QLatin1Char('-');
			}
			if (!hasOto(alias, syllable.vowelTone))
			{
				if (vcVowels.contains(prevV_))
					alias = prevV_ + QLatin1Char('-');
				text9 = vcVowels.value(prevV_) + QLatin1Char(' ') + ccList.at(0);
			}
			alias = checkVcExceptions(alias);
			out.append(alias);
			if (!text9.isEmpty())
				out.append(text9);
		}
		else if (isVCVm)
		{
			const bool flag = prevV_ == QStringLiteral("i") && ccList.at(0) == QStringLiteral("ng");
			const bool flag2 = prevV_ == QStringLiteral("1") && ccList.at(0) == QStringLiteral("ng");
			const bool flag3 = prevV_ == QStringLiteral("1") && ccList.at(0) == QStringLiteral("n");
			mainAlias = lastOf(ccList) + v_;
			hasMain = true;
			if (ccList.size() == 2)
			{
				const QString text10 = ccList.at(0) + ccList.at(1);
				bool flag4 = false;
				if (ccList.size() - pwcc > 1 && inList(ccNoParsing, text10))
					flag4 = true;
				if (flag4)
				{
					mainAlias = text10 + v_;
					if (text10 == QStringLiteral("hy"))
						mainAlias = QStringLiteral("hhy") + v_;
					if (!hasOto(mainAlias, syllable.vowelTone))
						mainAlias = QLatin1Char('_') + v_;
					QString item2 = prevV_ + QLatin1Char(' ') + text10;
					if (text10 == QStringLiteral("hy"))
						item2 = prevV_ + QStringLiteral(" hh");
					out.append(item2);
				}
				QString text11 = prevV_ + ccList.at(0) + QLatin1Char(' ') + ccList.at(1);
				if (flag || flag2 || flag3)
				{
					text11 = QStringLiteral("1ng ") + ccList.at(1);
					if (ccList.at(1) == QStringLiteral("k") && pwcc != 1)
						text11 = QStringLiteral("1nk-");
				}
				if (hasOto(text11, syllable.vowelTone))
					out.append(text11);
				if (out.isEmpty())
				{
					text9 = ccList.at(0) + ccList.at(1);
					if (hasOto(text9, syllable.vowelTone) && pwcc != 1 &&
							inList(ucvCs, ccList.at(1)) && !inList(starlightccs, ccList.at(0) + ccList.at(1)))
					{
						text8 = prevV_ + QLatin1Char(' ') + ccList.at(0);
						mainAlias = QLatin1Char('_') + lastOf(ccList) + v_;
						if (pwcc == ccList.size())
						{
							text8 = prevV_ + ccList.at(0) + QLatin1Char('-');
							if (inList(stopCs, lastOf(ccList)))
								mainAlias = QStringLiteral("-") + v_;
						}
						if (ccList.at(0) == QStringLiteral("s") && ccList.at(1) == QStringLiteral("p"))
							text8 = prevV_ + QStringLiteral(" sp");
						out.append(text8);
						out.append(text9);
					}
					else
					{
						text9 = ccList.at(0) + QLatin1Char(' ') + ccList.at(1);
						if (!hasOto(text9, syllable.vowelTone) && ccFallbackMap().contains(ccList.at(1)))
							text9 = ccList.at(0) + QLatin1Char(' ') + ccFallbackMap().value(ccList.at(1));
						if (hasOto(text9, syllable.vowelTone))
						{
							if (!hasOto(text8, syllable.vowelTone))
								text8 = checkVcExceptions(text8);
							if (!hasOto(text8, syllable.vowelTone))
								text8 = prevV_ + QLatin1Char(' ') + ccList.at(0);
							if (ccList.at(0) == QStringLiteral("s") && ccList.at(1) == QStringLiteral("p"))
								text8 = prevV_ + QStringLiteral(" sp");
							out.append(text8);
							out.append(text9);
						}
						else
						{
							text8 = !(ccList.at(0) == QStringLiteral("s") && ccList.at(1) == QStringLiteral("p"))
									? prevV_ + ccList.at(0) : prevV_ + QStringLiteral(" sp");
							if (!hasOto(text8, syllable.vowelTone) && vcVowels.contains(prevV_))
							{
								text8 = prevV_ + QLatin1Char('-');
								text9 = vcVowels.value(prevV_) + ccList.at(0);
								if (!hasOto(text9, syllable.vowelTone) && text9.contains(QStringLiteral("ng")) &&
										ccList.at(0) == QStringLiteral("k"))
									text9 = QStringLiteral("nk");
							}
							out.append(text8);
							if (!text9.isEmpty() && hasOto(text9, syllable.vowelTone))
								out.append(text9);
						}
					}
				}
			}
			if (ccList.size() > 2 && out.isEmpty())
			{
				QString text12 = prevV_ + ccList.at(0) + ccList.at(1) + QLatin1Char(' ') + ccList.at(2);
				int num3 = 2;
				bool flag5 = false;
				if (flag || flag2 || flag3)
				{
					text12 = QStringLiteral("1ng ") + ccList.at(1);
					flag5 = true;
					num3 = 1;
					if (pwcc == 2)
						text12 = QStringLiteral("1ng") + ccList.at(1);
					if (ccList.at(1) == QStringLiteral("k") && pwcc >= 2)
					{
						text12 = QStringLiteral("1nk");
						num3 = 2;
						if (ccList.at(2) == QStringLiteral("s") && pwcc == 3)
						{
							text12 = QStringLiteral("1nks");
							num3 = 3;
						}
					}
				}
				QString text13 = ccList.at(ccList.size() - 3) + ccList.at(ccList.size() - 2) + ccList.at(ccList.size() - 1);
				bool flag6 = false;
				int num4 = ccList.size() - 1;
				if (inList(cccExceptions, text13) && ccList.size() - 3 >= pwcc)
				{
					QString text14 = prevV_ + ccList.at(0) + QLatin1Char('-');
					if (vcVowels.contains(prevV_))
						text14 = prevV_ + QLatin1Char('-');
					if (ccList.size() == 3)
					{
						const QString text15 = vcccExceptionsMap().value(text13);
						text14 = prevV_ + QLatin1Char(' ') + text15;
					}
					if (ccList.size() == 4)
						text14 = prevV_ + ccList.at(0);
					if (text14 == QStringLiteral("ing"))
						text14 = QStringLiteral("1ng");
					out.append(text14);
					num3 = 0;
					num4 -= 2;
				}
				else
				{
					text13 = ccList.at(ccList.size() - 2) + ccList.at(ccList.size() - 1);
					const QString text16 = ccList.at(0) + ccList.at(1);
					if (ccList.size() - pwcc > 1 && inList(ccNoParsing, text13))
						flag6 = true;
					if (flag6)
					{
						mainAlias = ccList.at(ccList.size() - 2) + ccList.at(ccList.size() - 1) + v_;
						if (text13 == QStringLiteral("hy"))
							mainAlias = QStringLiteral("hhy") + v_;
						text12 = QStringLiteral("1ng ") + ccList.at(1) + ccList.at(2);
						if (text13 == QStringLiteral("hy"))
							text12 = QStringLiteral("1ng hhy");
						if (flag5 && hasOto(text12, syllable.vowelTone))
						{
							text12 = QStringLiteral("1ng ") + ccList.at(1) + ccList.at(2);
							if (text13 == QStringLiteral("hy"))
								text12 = QStringLiteral("1ng hhy");
							out.append(text12);
							num3 = 2;
						}
						else
						{
							text12 = prevV_ + ccList.at(0) + QLatin1Char('-');
							if (text12 == QStringLiteral("ing-"))
								text12 = QStringLiteral("1ng-");
							out.append(text12);
							if (hasOto(ccList.at(0) + QLatin1Char(' ') + ccList.at(1) + ccList.at(2), syllable.vowelTone))
							{
								out.append(ccList.at(0) + QLatin1Char(' ') + ccList.at(1) + ccList.at(2));
								num3 = 2;
							}
							else
							{
								mainAlias = QStringLiteral("-") + ccList.at(ccList.size() - 2) + ccList.at(ccList.size() - 1) + v_;
								if (text13 == QStringLiteral("hy"))
									mainAlias = QStringLiteral("-hhy") + v_;
								num3 = 0;
							}
						}
					}
					if (out.isEmpty())
					{
						if (hasOto(text12, syllable.vowelTone))
							out.append(text12);
						else
							num3 = 0;
						if (out.isEmpty())
						{
							text8 = prevV_ + ccList.at(0) + QLatin1Char('-');
							if (ccList.size() - pwcc - 1 > 0 && !flag6 &&
									!hasOto(ccList.at(0) + QLatin1Char(' ') + ccList.at(1), syllable.vowelTone))
								text8 = prevV_ + ccList.at(0);
							if (!hasOto(text8, syllable.vowelTone))
							{
								text8 = checkVcExceptions(prevV_ + ccList.at(0)) + QLatin1Char('-');
								if (!hasOto(text8, syllable.vowelTone))
									text8 = prevV_ + QLatin1Char(' ') + ccList.at(0);
								if (vcVowels.contains(prevV_))
									text8 = prevV_ + QLatin1Char('-');
							}
							if (pwcc == 1 && inList(stopCs, ccList.at(0)) &&
									!hasOto(ccList.at(0) + QLatin1Char(' ') + ccList.at(1), syllable.vowelTone) &&
									!vcVowels.contains(prevV_))
							{
								text8 = prevV_ + ccList.at(0);
								if (vcVowels.contains(prevV_))
									text8 = prevV_ + QLatin1Char('-');
							}
							if (text16 == QStringLiteral("sp"))
								text8 = prevV_ + QStringLiteral(" sp");
							out.append(text8);
						}
					}
				}
				for (int l = num3; l < num4; ++l)
				{
					text9 = ccList.at(l) + ccList.at(l + 1) + QLatin1Char('-');
					if (vcVowels.contains(prevV_) && out.size() == 1)
					{
						QString text17 = vcVowels.value(prevV_) + ccList.at(l) + QLatin1Char('-');
						if (l == pwcc - 1 && !hasOto(ccList.at(l) + QLatin1Char(' ') + ccList.at(l + 1), syllable.vowelTone))
							text17 = vcVowels.value(prevV_) + ccList.at(l);
						text17 = text17.replace(QStringLiteral("ngk"), QStringLiteral("nk"));
						out.append(text17);
					}
					if (flag6 && l == ccList.size() - 3)
					{
						text9 = ccList.at(l) + QLatin1Char(' ') + ccList.at(l + 1) + ccList.at(l + 2);
						if (vcVowels.contains(prevV_))
							text9 = vcVowels.value(prevV_) + QLatin1Char(' ') + ccList.at(l) + ccList.at(l + 1);
					}
					if (l == pwcc - 1)
					{
						text9 = ccList.at(l) + QLatin1Char(' ') + ccList.at(l + 1);
						if (vcVowels.contains(prevV_) && l > 0 && !out.contains(ccList.at(l - 1) + ccList.at(l)))
							text9 = ccList.at(l - 1) + ccList.at(l);
					}
					if (l == pwcc - 2)
					{
						text9 = ccList.at(l) + ccList.at(l + 1);
						if (vcVowels.contains(prevV_) && out.size() < l + 1)
							text9 = vcVowels.value(prevV_) + ccList.at(l);
						if (hasOto(ccList.at(l + 1) + QLatin1Char(' ') + ccList.at(l + 2), syllable.vowelTone))
							text9 = ccList.at(l) + ccList.at(l + 1) + QLatin1Char('-');
						if (!hasOto(text9, syllable.vowelTone))
						{
							text9 = ccList.at(l) + ccList.at(l + 1) + QLatin1Char('-');
							if (vcVowels.contains(prevV_))
								text9 = vcVowels.value(prevV_) + ccList.at(l) + QLatin1Char('-');
							if (!hasOto(text9, syllable.vowelTone))
								text9 = ccList.at(l) + QLatin1Char(' ') + ccList.at(l + 1);
						}
					}
					if (!hasOto(text9, syllable.vowelTone) && l != pwcc - 1)
					{
						text9 = ccList.at(l) + ccList.at(l + 1);
						if (hasOto(ccList.at(l) + QLatin1Char(' ') + ccList.at(l + 1), syllable.vowelTone))
							text9 = ccList.at(l) + QLatin1Char(' ') + ccList.at(l + 1);
					}
					if (flag6 && l == ccList.size() - 2)
						text9.clear();
					text9 = text9.replace(QStringLiteral("ngk"), QStringLiteral("nk"));
					if (!text9.isEmpty() && hasOto(text9, syllable.vowelTone))
						out.append(text9);
				}
				if (ccList.size() - pwcc - 1 > 0 && !flag6)
					mainAlias = QLatin1Char('_') + lastOf(ccList) + v_;
				if (inList(cccExceptions, text13))
					out.append(text13);
			}
		}
	}
	if (hasMain && !hasOto(mainAlias, syllable.vowelTone))
		mainAlias = !ccList.isEmpty() ? lastOf(ccList) + v_ : v_;
	if (hasMain)
		out.append(mainAlias);
	return out;
}

inline QStringList processEnding(Ctx& ctx, const QString& prevVraw, const QStringList& ccRaw, int tone)
{
	const auto& vcVowels = vcVowelsMap();
	const auto hasOto = [&](const QString& a, int t) { return ctx.hasOto(a, t); };
	QStringList list;
	const QString prevV_ = prevVraw;
	if (ccRaw.isEmpty())
	{
		const QString a = prevV_ + QLatin1Char('-');
		if (hasOto(a, tone))
			list.append(a);
		return list;
	}
	QString vc = prevV_ + ccRaw.at(0);
	QString text2;
	if (ccRaw.size() == 1)
	{
		vc = checkVcExceptions(vc) + QLatin1Char('-');
		if (!hasOto(vc, tone))
		{
			if (vcVowels.contains(prevVraw))
				vc = prevV_ + QLatin1Char('-');
			text2 = vcVowels.value(prevV_) + ccRaw.at(0) + QLatin1Char('-');
			if (text2 == QStringLiteral("ngk-"))
				text2 = QStringLiteral("nk-");
		}
		list.append(vc);
		if (!text2.isEmpty())
			list.append(text2);
		return list;
	}
	vc = checkVcExceptions(prevV_ + ccRaw.at(0)) + QLatin1Char('-');
	int num2 = 0;
	QString text3;
	QString text4 = prevV_;
	if (prevV_ == QStringLiteral("i") && ccRaw.at(0) == QStringLiteral("ng"))
		text4 = QStringLiteral("1");
	if (ccRaw.size() > 2)
	{
		text3 = text4 + ccRaw.at(0) + ccRaw.at(1) + ccRaw.at(2) + QLatin1Char('-');
		vc = text3;
		num2 = 2;
		if (text3 == QStringLiteral("1ngks-"))
			text3 = QStringLiteral("1nks-");
		if (!hasOto(text3, tone))
		{
			text3 = ccRaw.at(0) + ccRaw.at(1) + ccRaw.at(2) + QLatin1Char('-');
			vc = text4 + ccRaw.at(0) + QLatin1Char('-');
			num2 = 2;
		}
	}
	if (!hasOto(text3, tone) || text3.isEmpty())
	{
		text3 = text4 + ccRaw.at(0) + ccRaw.at(1) + QLatin1Char('-');
		vc = text3;
		num2 = 1;
		if (text3 == QStringLiteral("1ngk-"))
			text3 = QStringLiteral("1nk-");
	}
	if (!hasOto(text3, tone))
	{
		text3 = text4 + ccRaw.at(0) + QLatin1Char('-');
		vc = text3;
		num2 = 0;
	}
	if (ccRaw.at(0) + ccRaw.at(1) == QStringLiteral("sp"))
	{
		text3 = text4 + QLatin1Char(' ') + ccRaw.at(0) + ccRaw.at(1);
		vc = text3;
		num2 = 1;
	}
	if (vcVowels.contains(prevV_))
	{
		vc = prevV_ + QLatin1Char('-');
		text3 = vc;
		num2 = 0;
	}
	if (hasOto(text3, tone))
	{
		if (hasOto(vc, tone))
			list.append(vc);
		if (vc != text3 && !text3.isEmpty())
			list.append(text3);
	}
	for (int i = num2; i < ccRaw.size() - 1; ++i)
	{
		text2 = ccRaw.at(i) + ccRaw.at(i + 1) + QLatin1Char('-');
		if (vcVowels.contains(prevV_) && list.size() == 1)
		{
			QString text6 = vcVowels.value(prevV_) + ccRaw.at(i) + QLatin1Char('-');
			text6 = text6.replace(QStringLiteral("ngk"), QStringLiteral("nk"));
			list.append(text6);
		}
		if (!hasOto(text2, tone))
		{
			text2 = ccRaw.at(i) + ccRaw.at(i + 1);
			if (vcVowels.contains(prevV_) && list.size() == 1)
				list.append(vcVowels.value(prevV_) + ccRaw.at(i));
		}
		if (!hasOto(text2, tone))
		{
			text2 = ccRaw.at(i) + QLatin1Char(' ') + ccRaw.at(i + 1);
			if (vcVowels.contains(prevV_) && list.size() == 1)
				list.append(vcVowels.value(prevV_) + QLatin1Char(' ') + ccRaw.at(i));
		}
		if (!hasOto(text2, tone))
		{
			text2 = ccRaw.at(i) + QLatin1Char('x');
			if (vcVowels.contains(prevV_) && list.size() == 1)
				list.append(vcVowels.value(prevV_) + QLatin1Char('x'));
			if (i == ccRaw.size() - 2)
			{
				list.append(text2);
				text2 = ccRaw.at(i + 1) + QLatin1Char('x');
				if (vcVowels.contains(prevV_) && list.size() == 1)
					list.append(ccRaw.at(i) + QLatin1Char('x'));
			}
		}
		text2 = text2.replace(QStringLiteral("ngk"), QStringLiteral("nk"));
		if (hasOto(text2, tone))
			list.append(text2);
	}
	return list;
}

} // namespace vccvdetail

int UtauInstrument::effectivePhonemizerFor(const QString& lyric) const

{
	const int strategy = phonemizerStrategyForCode(m_phonemizer);
	if (strategy == 7)
		return isJapaneseLyricHybrid(lyric) ? 0 : 7;
	if (strategy == 6)
		return isJapaneseLyricHybrid(lyric) ? 0 : 6;
	if (strategy == 8)
		return 8;
	if (strategy != 4)
		return strategy;
	return isJapaneseLyricHybrid(lyric) ? 0 : 2;
}

void UtauInstrument::setPhonemizer(int phonemizer)
{
	m_phonemizer = (phonemizer != 86 && (phonemizer == 3 || phonemizerDefForCode(phonemizer)))
			? phonemizer : 0;
	clearPhraseCache();
	refreshSnapshot();
}

// --- Alias selection (phonemizer-dependent) -------------------------------
bool UtauInstrument::selectEntryFor(const UtauVoicebank& bank, const QString& lyric,
		int midiPitch, const QString& prevLyric, const QString& nextLyric,
		int posTick, int prevEndTick, int phonemizer, const QString& wantedColorIn,
		int alternate, const QString& overrideAlias,
		UtauOtoEntry& entry, QString& matchedTest)
{
	Q_UNUSED(nextLyric)
	const QString wantedColorNorm = utauNormalizeText(wantedColorIn).trimmed();
	const QString& wantedColor = wantedColorNorm;
	if (!overrideAlias.isEmpty())
	{
		// User phoneme override: forced alias (index 0).
		const QString ovrAlias = utauNormalizeText(overrideAlias);
		QStringList tests = {ovrAlias};
		if (alternate > 0)
			tests = {ovrAlias + QString::number(alternate), ovrAlias};
		const bool found = bank.findAliasForTests(tests, midiPitch, wantedColor, entry, matchedTest);
		return found;
	}
	// Phonetic hints: "[...]" in the lyric is extracted and used as the
	// alias test (Presamp/CVVC: sole test; VCV/Direct: first fallback).
	// The remaining lyric (hint stripped) drives decomposition.
	auto stripHint = [](const QString& in, QString* hintOut) {
		QString out = in;
		const int open = out.indexOf(QLatin1Char('['));
		if (open >= 0)
		{
			const int close = out.indexOf(QLatin1Char(']'), open);
			if (close > open)
			{
				if (hintOut)
					*hintOut = out.mid(open + 1, close - open - 1).trimmed();
				out.remove(open, close - open + 1);
			}
		}
		return out.trimmed();
	};
	QString hint;
	QString prevHint;
	QString lyricWork = stripHint(utauNormalizeText(lyric), &hint);
	QString prevWork = stripHint(utauNormalizeText(prevLyric), &prevHint);
	QString nextWork = stripHint(utauNormalizeText(nextLyric), nullptr);
	Q_UNUSED(nextWork)
	if (phonemizer == 1)
	{
		// Presamp [REPLACE]: exact whole-lyric substitutions (ini map,
		// or the small built-in kana defaults when the bank has none).
		auto applyReplace = [&bank](const QString& in) {
			const auto& map = bank.presampReplace();
			if (!map.isEmpty())
			{
				const auto it = map.constFind(in);
				return it != map.constEnd() ? it.value() : in;
			}
			if (in == QStringLiteral("を")) return QStringLiteral("お");
			if (in == QStringLiteral("ぢ")) return QStringLiteral("じ");
			if (in == QStringLiteral("づ")) return QStringLiteral("ず");
			return in;
		};
		lyricWork = applyReplace(lyricWork);
		prevWork = applyReplace(prevWork);
		nextWork = applyReplace(nextWork);
	}

	// Neighbour = previous note in the same phrase: adjacent OR
	// overlapping (PhonemizerRunner), any positive gap breaks legato.
	const bool legato = (!prevLyric.isEmpty() && prevEndTick >= posTick);
	// OU: the previous neighbour's vowel comes from its phonetic
	// hint when it has one, else its lyric.
	const QString prevForVowel = !prevHint.isEmpty() ? prevHint : prevWork;
	const QString prevVowel = legato ? vowelFromLyric(prevForVowel) : QString();
	QStringList tests;
	bool hintOnly = false;
	if (!hint.isEmpty() && (phonemizer == 1 || phonemizer == 2))
	{
		// Presamp/CVVC: hint replaces the lyric as the sole test
		// (ParseLyricFromNote returns the hint when present).
		tests = {hint};
		hintOnly = true;
	}
	else if (phonemizer == 3)
	{
		// Direct lyric lookup
		tests = {lyricWork};
		if (!hint.isEmpty())
			tests.prepend(hint);
	}
	else if (phonemizer == 2)
	{
		// Japanese CVVC (legacy), main phoneme only (trailing VC is
		// inserted separately by the snapshot builder).
		if (!legato)
			tests = {QStringLiteral("- ") + lyricWork, lyricWork};
		else if (utauPlainVowels().contains(lyricWork) || utauNonVowels().contains(lyricWork))
		{
			if (!prevVowel.isEmpty())
				tests = {prevVowel + QLatin1Char(' ') + lyricWork,
						QStringLiteral("* ") + lyricWork, lyricWork};
			else
				// Prev has no vowel (breath/R): OU emits no tests and
				// falls through to the raw lyric.
				tests = {lyricWork};
		}
		else
			tests = {QStringLiteral("* ") + lyricWork, lyricWork};
		if (!hint.isEmpty())
			tests.prepend(hint);
	}
	else if (phonemizer == 1)
	{
		// Japanese Presamp main phoneme (pads from presamp.ini or
		// defaults). Branch order follows JapanesePresampPhonemizer.cs.
		const QString& vcvpad = bank.presampVcvPad();
		const QString& vcpad = bank.presampVcpad();
		const QString initial = QStringLiteral("-") + vcvpad + lyricWork;
		const QString cfLyric = QStringLiteral("*") + vcpad + lyricWork;
		const QChar dot(0x30FB); // ・
		QString vowelUpper;
		for (const QChar c : lyricWork)
		{
			if (QStringLiteral("あいうえおんン").contains(c))
			{
				vowelUpper = QString(c);
				break;
			}
		}
		const QStringList glottalCVtests = {
				QString(dot) + vcpad + vowelUpper, QString(dot) + vowelUpper,
				vowelUpper + dot,
				QStringLiteral("-") + vcvpad + vowelUpper + dot,
				QStringLiteral("-") + vcvpad + vowelUpper,
				initial, lyricWork, vowelUpper};
		const QRegularExpression glottalVcRe(
				QStringLiteral("[aiueonN]") + QRegularExpression::escape(vcpad) +
				QStringLiteral("・$"));

		if (!legato)
		{
			// Phrase start.
			if (lyricWork.contains(dot))
			{
				tests = {QStringLiteral("-") + vcvpad + vowelUpper + dot,
						QString(dot) + vcpad + vowelUpper, vowelUpper + dot,
						QString(dot) + vowelUpper,
						QStringLiteral("-") + vcvpad + vowelUpper,
						initial, lyricWork};
			}
			else
				tests = {initial, lyricWork};
		}
		else
		{
			const auto prevDecomp = decomposeLyric(bank, prevWork);
			const auto curDecomp = decomposeLyric(bank, lyricWork);
			const bool prevIsGlottalVC = (prevWork == QString(dot)) ||
					glottalVcRe.match(prevWork).hasMatch();
			if (prevIsGlottalVC)
			{
				tests = glottalCVtests;
			}
			else if (prevWork.contains(QChar(0x3063))) // っ (sokuon prev)
			{
				tests = {lyricWork, initial};
			}
			else if (lyricWork.contains(dot) && glottalVcRe.match(lyricWork).hasMatch())
			{
				tests = {lyricWork};
			}
			else if (lyricWork == QString(dot) && prevDecomp.hasVowel)
			{
				tests = {prevDecomp.vowel + vcpad + QString(dot), lyricWork};
			}
			else if (lyricWork.contains(dot) && prevDecomp.hasVowel)
			{
				tests = {prevDecomp.vowel + vcvpad + lyricWork,
						prevDecomp.vowel + vcvpad + vowelUpper + dot,
						prevDecomp.vowel + vcvpad + dot + vowelUpper};
				tests += glottalCVtests;
			}
			else if (lyricWork.contains(dot) && prevDecomp.hasConsonant)
			{
				tests = glottalCVtests;
			}
			else if (curDecomp.isPriority)
			{
				tests = {lyricWork, initial};
			}
			else if (lyricWork == QStringLiteral("っ") && prevDecomp.hasVowel)
			{
				// Sokuon as current note: closure slice before plain っ.
				tests = {prevDecomp.vowel + vcvpad + lyricWork,
						prevDecomp.vowel + vcpad + lyricWork, lyricWork};
				const auto nextDecomp = decomposeLyric(bank, nextWork);
				if (nextDecomp.hasConsonant)
				{
					tests.insert(2, prevDecomp.vowel + vcpad + nextDecomp.consonant);
				}
			}
			else if (prevDecomp.hasVowel)
			{
				tests = {prevDecomp.vowel + vcvpad + lyricWork,
						prevDecomp.vowel + vcpad + lyricWork, cfLyric, lyricWork};
			}
			else if (prevDecomp.hasConsonant)
			{
				// Prev decomposed with consonant but no vowel.
				tests = {lyricWork, initial};
			}
			else
			{
				// Prev does not decompose (R, breath, ...).
				tests = {initial, lyricWork};
			}
		}
		if (!hint.isEmpty())
			tests.prepend(hint);
	}
	else if (phonemizer == 5)
	{
		// VOCALOID4: the lyric decomposes to romaji consonant+vowel;
		// bank aliases are X-SAMPA phonemes (stationary samples) and
		// "prev curr" articulations (some carrying #2/#6 style
		// suffix variants). Prefer the articulation containing this
		// syllable's onset, then the VC transition into the
		// consonant, then stationary phonemes. Long-vowel mark is
		// stripped so the vowel comes from the preceding kana.
		QString work = lyricWork;
		while (work.endsWith(QChar(0x30FC)))
			work.chop(1);
		const auto curDecomp = decomposeLyric(bank, work);
		QString cPhon = vocaloidConsonantPhoneme(curDecomp.consonant, curDecomp.vowel);
		QString vPhon = curDecomp.hasVowel ? vocaloidVowelPhoneme(curDecomp.vowel) : QString();
		if (!curDecomp.hasVowel && curDecomp.consonant == QLatin1String("n"))
		{
			vPhon = QStringLiteral("N");
			cPhon.clear();
		}
		QString prevPhon;
		if (legato)
		{
			const auto pv = decomposeLyric(bank, prevWork);
			prevPhon = pv.hasVowel ? vocaloidVowelPhoneme(pv.vowel)
				: vocaloidConsonantPhoneme(pv.consonant, pv.vowel);
		}
		auto artVariants = [](const QString& a, const QString& b) {
			return QStringList{a + QLatin1Char(' ') + b,
					a + QStringLiteral("#2 ") + b, a + QStringLiteral("#6 ") + b,
					a + QLatin1Char(' ') + b + QStringLiteral("#2"),
					a + QLatin1Char(' ') + b + QStringLiteral("#6")};
		};
		QString altC = cPhon;
		if (altC.endsWith(QLatin1Char('\'')))
			altC.chop(1);
		if (!cPhon.isEmpty() && !vPhon.isEmpty())
		{
			tests = artVariants(cPhon, vPhon);
			if (altC != cPhon)
				tests += artVariants(altC, vPhon);
			// Bank gaps: "ni" has no n/n' diphone (the syllabic
			// N + i articulation is the closest recorded transition);
			// "hi" lives on the palatal fricative h\ in most banks.
			// Both exact-match ahead of stationary fallbacks.
			if (cPhon == QLatin1String("n") && vPhon == QLatin1String("i"))
				tests += artVariants(QStringLiteral("N"), vPhon);
			if (cPhon == QLatin1String("h") && vPhon == QLatin1String("i"))
				tests += artVariants(QStringLiteral("h\\"), vPhon);
			// Own-vowel stationary fallback ranks ahead of the
			// prevVC diphone: as a main phone the VC segment would
			// sing the previous vowel and lose this syllable's
			// vowel entirely. The consonant still arrives via the
			// previous note's trailing VC.
			tests += {cPhon, vPhon, cPhon + vPhon};
			if (!prevPhon.isEmpty())
				tests += artVariants(prevPhon, cPhon);
			tests += {lyricWork};
		}
		else if (!vPhon.isEmpty())
		{
			if (!prevPhon.isEmpty())
				tests += artVariants(prevPhon, vPhon);
			tests += {vPhon, lyricWork};
		}
		else if (!cPhon.isEmpty())
		{
			if (!prevPhon.isEmpty())
				tests += artVariants(prevPhon, cPhon);
			tests += {cPhon, lyricWork};
		}
		else
			tests = {lyricWork};
		if (!hint.isEmpty())
			tests.prepend(hint);
	}
	else if (!prevVowel.isEmpty())
	{
		// Japanese VCV (legacy)
		tests = {prevVowel + QLatin1Char(' ') + lyricWork, QStringLiteral("* ") + lyricWork,
				lyricWork, QStringLiteral("- ") + lyricWork};
		if (!hint.isEmpty())
			tests.prepend(hint);
	}
	else
	{
		tests = {QStringLiteral("- ") + lyricWork, lyricWork};
		if (!hint.isEmpty())
			tests.prepend(hint);
	}

	const QString kanaLyric = romajiToKana(lyricWork);
	if (!hintOnly && kanaLyric != lyricWork)
	{
		// Kana variants first: Japanese banks alias-match on kana
		// syllables, and loose romaji tests (e.g. plain "i") can
		// otherwise hit unrelated slices whose core merely starts
		// with that letter (e.g. "i あ" sounding like "ia").
		// Replace only the trailing lyric occurrence (tests are built
		// as prefix + lyric; a global replace would also rewrite a
		// prevVowel letter identical to a one-letter lyric).
		QStringList kanaTests;
		for (const auto& t : tests)
		{
			QString converted = t;
			if (converted.endsWith(lyricWork))
				converted.replace(converted.length() - lyricWork.length(), lyricWork.length(), kanaLyric);
			kanaTests.append(converted);
		}
		tests = kanaTests + tests;
	}

	if (alternate > 0)
	{
		// OU checkOtoUntilHit tries test+alt before test, per test.
		QStringList expanded;
		for (const auto& t : tests)
		{
			expanded.append(t + QString::number(alternate));
			expanded.append(t);
		}
		tests = expanded;
	}

	if (!hintOnly)
	{
		// Kana-script variants (hiragana <-> katakana) appended after
		// every primary test: banks whose aliases use the other
		// script still match, without ever preempting a primary hit.
		QStringList variants;
		for (const auto& t : tests)
		{
			QString v;
			v.reserve(t.size());
			for (const QChar c : t)
			{
				const ushort u = c.unicode();
				if (u >= 0x3041 && u <= 0x3096)
					v += QChar(u + 0x60);
				else if (u >= 0x30A1 && u <= 0x30F6)
					v += QChar(u - 0x60);
				else
					v += c;
			}
			if (v != t && !tests.contains(v) && !variants.contains(v))
				variants.append(v);
		}
		tests += variants;
	}

	const bool found = bank.findAliasForTests(tests, midiPitch, wantedColor, entry, matchedTest);
	if (!found)
	{
		// Log every distinct failing lyric/pitch/color exactly once
		// (never capped away): a silent note must always be
		// diagnosable from the console, however rare it is.
		static std::mutex missMutex;
		static QSet<QString> missLogged;
		const QString missKey = lyric + QLatin1Char('|') + QString::number(midiPitch) +
				QLatin1Char('|') + wantedColor;
		std::lock_guard<std::mutex> locker(missMutex);
		if (!missLogged.contains(missKey))
		{
			missLogged.insert(missKey);
			qWarning("[UTAU] no alias for lyric '%s' (pitch %d, color '%s', phonemizer %d)",
					qPrintable(lyric), midiPitch, qPrintable(wantedColor), phonemizer);
		}
	}
	return found;
}

UtauInstrument::TempoMap UtauInstrument::buildTempoMap(double ticksPerQuarter)
{
	TempoMap map;
	map.ticksPerQuarter = ticksPerQuarter > 0 ? ticksPerQuarter : 48;
	double baseBpm = 120.0;
	if (auto* song = Engine::getSong())
	{
		baseBpm = song->tempoModel().value() > 0 ? song->tempoModel().value() : 120.0;
		// Find the existing tempo automation clip without creating one.
		AutomationClip* tempoClip = nullptr;
		if (auto* at = song->globalAutomationTrack())
		{
			for (Clip* c : at->getClips())
			{
				auto* a = dynamic_cast<AutomationClip*>(c);
				if (!a)
					continue;
				for (const auto& obj : a->objects())
				{
					if (obj.data() == &song->tempoModel())
					{
						tempoClip = a;
						break;
					}
				}
				if (tempoClip)
					break;
			}
		}
		if (tempoClip && tempoClip->hasAutomation())
		{
			map.isLinear = tempoClip->progressionType() == AutomationClip::ProgressionType::Linear;
			for (auto it = tempoClip->getTimeMap().constBegin();
					it != tempoClip->getTimeMap().constEnd(); ++it)
			{
				map.segTicks.push_back(it.key());
				map.segBpms.push_back(std::max(1.0, (double)it.value().getInValue()));
			}
		}
	}
	if (map.segTicks.isEmpty())
	{
		map.segTicks.push_back(0);
		map.segBpms.push_back(baseBpm);
		map.isLinear = false;
	}
	// Cumulative ms at each segment start.
	map.segMs.assign(map.segTicks.size(), 0);
	auto segMsPerTick = [&map](int i) {
		return 60000.0 / map.segBpms[i] / map.ticksPerQuarter;
	};
	// Before the first segment, extrapolate with its bpm from tick 0.
	map.segMs[0] = map.segTicks[0] * segMsPerTick(0);
	for (size_t i = 1; i < map.segTicks.size(); ++i)
	{
		const double dt = map.segTicks[i] - map.segTicks[i - 1];
		double avgBpm = map.segBpms[i - 1];
		if (map.isLinear)
			avgBpm = (map.segBpms[i - 1] + map.segBpms[i]) / 2;
		map.segMs[i] = map.segMs[i - 1] + dt * 60000.0 / avgBpm / map.ticksPerQuarter;
	}
	return map;
}

UtauInstrument::TempoMap UtauInstrument::tempoMapForSnapshot(double ticksPerQuarter) const
{
	std::lock_guard<std::mutex> lock(m_tempoCacheMutex);
	uint64_t sig = 1469598103934665603ULL;
	auto mix = [&sig](uint64_t v) { sig ^= v; sig *= 1099511628211ULL; };
	auto mixD = [&mix](double d) { uint64_t u = 0; std::memcpy(&u, &d, sizeof(u)); mix(u); };
	mixD(ticksPerQuarter);
	if (auto* song = Engine::getSong())
	{
		mixD(song->tempoModel().value());
		if (auto* at = song->globalAutomationTrack())
		{
			for (Clip* c : at->getClips())
			{
				auto* a = dynamic_cast<AutomationClip*>(c);
				if (!a)
					continue;
				bool isTempo = false;
				for (const auto& obj : a->objects())
					if (obj.data() == &song->tempoModel()) { isTempo = true; break; }
				if (!isTempo)
					continue;
				mix(a->hasAutomation() ? 1 : 0);
				mix((uint64_t)(int)a->progressionType());
				for (auto it = a->getTimeMap().constBegin(); it != a->getTimeMap().constEnd(); ++it)
				{
					mix((uint64_t)(int64_t)it.key());
					mixD(it.value().getInValue());
				}
				break;
			}
		}
	}
	if (m_cachedTempoValid && sig == m_cachedTempoSig)
		return m_cachedTempoMap;
	TempoMap map = buildTempoMap(ticksPerQuarter);
	m_cachedTempoMap = map;
	m_cachedTempoSig = sig;
	m_cachedTempoValid = true;
	return map;
}

double UtauInstrument::TempoMap::bpmAt(double tick) const
{
	if (segTicks.isEmpty())
		return 120.0;
	int idx = 0;
	for (int i = 0; i < (int)segTicks.size(); ++i)
		if (tick >= segTicks[i])
			idx = i;
	if (isLinear && idx + 1 < (int)segTicks.size() && tick > segTicks[idx])
	{
		const double span = segTicks[idx + 1] - segTicks[idx];
		if (span > 0)
		{
			const double t = (tick - segTicks[idx]) / span;
			return segBpms[idx] + (segBpms[idx + 1] - segBpms[idx]) * t;
		}
	}
	return segBpms[idx];
}

double UtauInstrument::TempoMap::tickToMs(double tick) const
{
	if (segTicks.isEmpty())
		return tick * 60000.0 / 120.0 / ticksPerQuarter;
	int idx = 0;
	for (int i = 0; i < (int)segTicks.size(); ++i)
		if (tick >= segTicks[i])
			idx = i;
	const double dt = tick - segTicks[idx];
	if (isLinear && idx + 1 < (int)segTicks.size())
	{
		// Integral of the linear bpm ramp from seg start to tick.
		const double span = segTicks[idx + 1] - segTicks[idx];
		const double b0 = segBpms[idx];
		const double b1 = segBpms[idx + 1];
		// ms = ∫ 60000/(bpm(t)*tpq) dt, bpm linear: (60000*span/(tpq*(b1-b0))) * ln(b1/b0)
		const double bAt = b0 + (b1 - b0) * (span > 0 ? dt / span : 0);
		if (std::abs(b1 - b0) < 1e-9 || bAt <= 0 || b0 <= 0)
			return segMs[idx] + dt * 60000.0 / b0 / ticksPerQuarter;
		return segMs[idx] + 60000.0 * span / (ticksPerQuarter * (b1 - b0)) *
				std::log(bAt / b0);
	}
	return segMs[idx] + dt * 60000.0 / segBpms[idx] / ticksPerQuarter;
}

double UtauInstrument::TempoMap::msToTick(double ms) const
{
	if (segTicks.isEmpty())
		return ms * 120.0 * ticksPerQuarter / 60000.0;
	// Invert via segment search on segMs (monotonic), then refine.
	int idx = 0;
	for (int i = 0; i < (int)segMs.size(); ++i)
		if (ms >= segMs[i])
			idx = i;
	double lo = segTicks[idx];
	double hi = segTicks[idx] + 1;
	if (idx + 1 < (int)segTicks.size())
		hi = segTicks[idx + 1];
	else
		hi = segTicks[idx] + std::max(1.0, (ms - segMs[idx]) * segBpms[idx] * ticksPerQuarter / 60000.0 + 1);
	for (int iter = 0; iter < 24; ++iter)
	{
		const double mid = (lo + hi) / 2;
		if (tickToMs(mid) < ms)
			lo = mid;
		else
			hi = mid;
	}
	return (lo + hi) / 2;
}

double UtauInstrument::pitdCentsAt(double absTick) const
{
	const auto cit = m_partCurves.constFind(QStringLiteral("pitd"));
	if (cit == m_partCurves.constEnd() || cit->isEmpty())
		return 0;
	const auto& curve = cit.value();
	if (absTick < curve.firstKey() || absTick > curve.lastKey())
		return 0;
	auto it = curve.upperBound(absTick);
	if (it == curve.constBegin())
		return it.value();
	--it;
	if (it.key() == absTick)
		return it.value();
	auto nx = std::next(it);
	if (nx == curve.constEnd())
		return 0;
	const double span = nx.key() - it.key();
	if (span <= 0)
		return it.value();
	return it.value() + (nx.value() - it.value()) * (absTick - it.key()) / span;
}

std::vector<int> UtauInstrument::buildPitchBend(const Note* note, double durationMs,
		int noteStartTick, const TempoMap& tempoMap,
		double prevAdjTone, bool prevContiguous, double* bendStartOut,
		double smoothStartMs, double smoothLandMs) const
{
	std::vector<int> bend;
	if (!note)
		return bend;
	const double startMs = tempoMap.tickToMs(noteStartTick);
	const double currAdjTone = note->key() + note->tuningCents() / 100.0;

	// Pitch-point evaluation (OU RenderPhrase semantics, per note).
	struct EvalPoint { double xMs, yCents; char shape; };
	QVector<EvalPoint> points;
	points.reserve(note->pitchPoints().size());
	for (const auto& p : note->pitchPoints())
		points.push_back({p.xMs, p.y * 10.0, p.shape});
	// Smooth note-to-note portamento (opt-in): notes without pitch points
	// get the same automatic glide pair as the VOCALOID4 copy when
	// tick-adjacent to the previous note, so both engines portamento
	// identically. Legacy mode is unchanged (no auto pair).
	bool autoPortaPair = false;
	if (m_portamentoMode == 1 && prevContiguous && points.isEmpty())
	{
		const double prevDelta = (prevAdjTone - currAdjTone) * 100.0;
		points.push_back({-40.0, prevDelta, 's'});
		points.push_back({40.0, 0.0, 's'});
		autoPortaPair = true;
	}
	const int origCount = points.size();
	// Automatic/default portamento pair: two points around the note
	// boundary (snap-first start, zero landing). Only these are retimed
	// to the phonemizer's onset in smooth mode; custom pitch curves keep
	// their authored timing in both portamento modes.
	const bool defaultPortaGlide = prevContiguous && origCount == 2 &&
			points[0].xMs < -0.5 && points[1].xMs > 0.5 &&
			std::abs(points[1].yCents) < 0.5 &&
			(autoPortaPair || note->pitchSnapFirst());
	const double origGlideStart = points.isEmpty() ? 0.0 : points.first().xMs;
	const double origGlideLand = points.isEmpty() ? 0.0 : points.last().xMs;
	if (!points.isEmpty() && note->pitchSnapFirst())
	{
		points[0].yCents = prevContiguous ? (prevAdjTone - currAdjTone) * 100.0 : 0.0;
	}
	bool appendedEnd = false;
	if (!points.isEmpty())
	{
		if (points.first().xMs > 0)
			points.prepend({0, points.first().yCents, 'l'});
		if (points.last().xMs < durationMs)
		{
			points.append({durationMs, points.last().yCents, 'l'});
			appendedEnd = true;
		}
	}
	// Bend array covers [bendStart, durationMs]: negative bendStart
	// keeps the pre-note half of portamento glides (points with
	// x < 0) instead of clipping them at the note boundary.
	//
	// Smooth mode retimes the automatic/default note-to-note glide to
	// the phonemizer's timing: it begins where the note's first phoneme
	// starts sounding (smoothStartMs, relative to the note start) and
	// lands on the main phone's anchor / vowel boundary (smoothLandMs).
	// Both the UTAU and VOCALOID4 copies derive this from their own
	// phone timing, so the pitch transition matches the phonemes and the
	// two engines agree. Custom pitch curves and legacy mode are
	// unaffected.
	const bool warpGlide = m_portamentoMode == 1 && defaultPortaGlide &&
			smoothStartMs < -0.5 && smoothLandMs > smoothStartMs + 0.5;
	double bendStart = (m_portamentoMode != 1 || points.isEmpty())
		? 0.0
		: std::min(0.0, points.first().xMs);
	if (warpGlide)
		bendStart = smoothStartMs;
	if (bendStartOut)
	{
		*bendStartOut = bendStart;
	}
	const int count = std::max(1, (int)std::ceil((durationMs - bendStart) / 5.0));
	bend.assign(count, 0);
	auto pitchDelta = [&points, origCount, appendedEnd](double tMs) {
		if (points.isEmpty())
			return 0.0;
		if (tMs <= points.first().xMs)
			return points.first().yCents;
		for (int i = 0; i + 1 < points.size(); ++i)
		{
			if (tMs >= points[i].xMs && tMs < points[i + 1].xMs)
			{
				const bool rightAuto = appendedEnd && (i + 1 == points.size() - 1);
				if (points[i].shape == 'p' && origCount > 2 && !rightAuto &&
						points[i].xMs != points[i + 1].xMs)
				{
					const auto& p_1 = i > 0 ? points[i - 1] : points[i];
					const auto& p0 = points[i];
					const auto& p1 = points[i + 1];
					const auto& p2 = (i + 2 < points.size()) ? points[i + 2] : points[i + 1];
					const double m0 = (p1.yCents - p_1.yCents) * (p1.xMs - p0.xMs) /
							std::max(1e-9, p1.xMs - p_1.xMs);
					const double m1 = (p2.yCents - p0.yCents) * (p1.xMs - p0.xMs) /
							std::max(1e-9, p2.xMs - p0.xMs);
					const double a = 2 * p0.yCents - 2 * p1.yCents + m0 + m1;
					const double b = -3 * p0.yCents + 3 * p1.yCents - 2 * m0 - m1;
					const double t = (tMs - p0.xMs) / (p1.xMs - p0.xMs);
					return ((a * t + b) * t + m0) * t + p0.yCents;
				}
				const double x0 = points[i].xMs, x1 = points[i + 1].xMs;
				const double y0 = points[i].yCents, y1 = points[i + 1].yCents;
				if (x1 - x0 < 0.001)
					return y1;
				const double t = (tMs - x0) / (x1 - x0);
				switch (points[i].shape)
				{
				case 'i': return y0 + (y1 - y0) * (1.0 - std::cos(t * 3.141592653589793 / 2));
				case 'o': return y0 + (y1 - y0) * std::sin(t * 3.141592653589793 / 2);
				case 'l': return y0 + (y1 - y0) * t;
				default: return y0 + (y1 - y0) * (1.0 - std::cos(t * 3.141592653589793)) / 2;
				}
			}
		}
		return points.last().yCents;
	};
	auto evalDelta = [&](double tMs) -> double {
		if (!warpGlide)
			return pitchDelta(tMs);
		if (tMs <= smoothStartMs)
			return pitchDelta(origGlideStart);
		if (tMs < smoothLandMs)
		{
			const double f = (tMs - smoothStartMs) / (smoothLandMs - smoothStartMs);
			return pitchDelta(origGlideStart + f * (origGlideLand - origGlideStart));
		}
		return pitchDelta(tMs + (origGlideLand - smoothLandMs));
	};

	auto* detuneClip = (note->detuning() && note->detuning()->automationClip())
			? note->detuning()->automationClip() : nullptr;
	for (int i = 0; i < count; ++i)
	{
		const double tMs = bendStart + i * 5.0;
		double cents = note->tuningCents() + evalDelta(tMs);
		const double absTick = tempoMap.msToTick(startMs + tMs);
		cents += pitdCentsAt(absTick);
		if (detuneClip)
		{
			// Pre-note glide samples (smooth mode) read the clip's value
			// at the note start instead of the negative-tick zero.
			const double tick = std::max(0.0, absTick - noteStartTick);
			cents += detuneClip->valueAt(TimePos((int)std::lround(tick))) * 100.0f;
		}
		bend[i] = std::clamp((int)std::lround(cents), -2048, 2047);
	}
	return bend;
}

// MOD+ (RenderPhrase.cs:406-477, ms-domain form): .frq tone-difference
// layer under the phrase pitch, scaled by the phone's mod+ value with
// envelope fades at adjacent boundaries.
double UtauInstrument::modPlusCentsAt(const Phrase& phrase, double absMs) const
{
	const PhrasePhone* phone = nullptr;
	int idx = -1;
	for (int i = 0; i < phrase.phones.size(); ++i)
	{
		if (absMs >= phrase.phones[i].positionMs)
		{
			phone = &phrase.phones[i];
			idx = i;
		}
		else
			break;
	}
	if (!phone && !phrase.phones.isEmpty())
	{
		phone = &phrase.phones.first();
		idx = 0;
	}
	if (!phone || phone->modp == 0)
		return 0;

	const auto frq = m_bank.frqToneDiffFor(phone->entry);
	if (!frq.loaded)
		return 0;

	const double stretch = phoneStretch(phone->velocity);
	const double frqFrameMs = (double)frq.hopSize * 1000.0 / 44100.0;
	if (frqFrameMs <= 0)
		return 0;
	const double modStartMs = phone->positionMs -
			std::min(phone->preutterMs, phone->entry.preutteranceMs * stretch);
	const double startStretchMs = phone->positionMs +
			(phone->entry.consonantMs - phone->entry.preutteranceMs) * stretch;
	const double endMs = phone->positionMs + phone->durationMs -
			(phone->tailIntrudeMs - phone->tailOverlapMs);
	if (absMs < modStartMs || absMs > endMs)
		return 0;

	auto sampleDiff = [](const QVector<double>& arr, double pt) {
		if (arr.isEmpty())
			return 0.0;
		pt = std::clamp(pt, 0.0, (double)arr.size() - 1);
		const int lo = (int)std::floor(pt);
		const int hi = std::min(lo + 1, (int)arr.size() - 1);
		const double f = pt - lo;
		return arr[lo] * (1.0 - f) + arr[hi] * f;
	};

	double stretchFactor = 1;
	if (!frq.stretch.isEmpty() &&
			frq.stretch.size() * frqFrameMs < (endMs - startStretchMs) &&
			frq.stretch.size() * frqFrameMs > 0)
		stretchFactor = (endMs - startStretchMs) / (frq.stretch.size() * frqFrameMs);

	double diffSemi;
	if (absMs >= startStretchMs)
		diffSemi = sampleDiff(frq.stretch, (absMs - startStretchMs) / frqFrameMs / stretchFactor);
	else
		diffSemi = sampleDiff(frq.fix,
				frq.fix.size() + (absMs - startStretchMs) / frqFrameMs / stretch);
	diffSemi *= phone->modp / 100.0;

	// Envelope fades at adjacent boundaries (OU Fade()).
	const double envSpan = phone->envelope[4][0] - phone->envelope[0][0];
	if (envSpan > 0 && endMs > modStartMs)
	{
		const double pct = (absMs - modStartMs) / (endMs - modStartMs);
		const double env1x = (phone->envelope[1][0] - phone->envelope[0][0]) / envSpan;
		const double env3x = (phone->envelope[3][0] - phone->envelope[0][0]) / envSpan;
		const bool prevAdjacent = idx > 0 &&
				phrase.phones[idx - 1].endMs >= phone->positionMs - 0.5;
		const bool nextAdjacent = idx + 1 < phrase.phones.size() &&
				phrase.phones[idx + 1].positionMs <= phone->endMs + 0.5;
		if (prevAdjacent && pct < env1x && env1x > 0)
			diffSemi *= std::clamp(100.0 * pct / env1x, 0.0, 100.0) / 100.0;
		if (nextAdjacent && pct > env3x && env3x < 1)
			diffSemi *= std::clamp(100.0 * (1.0 - pct) / (1.0 - env3x), 0.0, 100.0) / 100.0;
	}
	return diffSemi * 100.0;
}

double UtauInstrument::pitchCentsAt(const Phrase& phrase, double absMs) const
{
	if (phrase.notes.isEmpty())
		return 6000.0;
	const SnapNote* note = &phrase.notes.first();
	const SnapNote* active = &phrase.notes.first();
	for (const auto& cand : phrase.notes)
	{
		if (absMs >= cand.startMs + cand.bendStartMs)
			note = &cand;
		else
			break;
	}
	// Vibrato belongs to the note actually sounding at absMs: in smooth
	// mode the pitch curve hands over early (at the phoneme onset /
	// glide start), which must not cut the previous note's vibrato
	// short or start the next note's vibrato before its boundary.
	for (const auto& cand : phrase.notes)
	{
		if (absMs >= cand.startMs)
			active = &cand;
		else
			break;
	}
	double detune = 0.0;
	if (!note->detuneCents.empty())
	{
		double rel = std::max(0.0, absMs - note->startMs - note->bendStartMs);
		const double idx = rel / 5.0;
		const size_t i = (size_t)idx;
		const double frac = idx - (double)i;
		if (i >= note->detuneCents.size())
			detune = note->detuneCents.back();
		else if (i + 1 < note->detuneCents.size())
			detune = note->detuneCents[i] * (1.0 - frac) + note->detuneCents[i + 1] * frac;
		else
			detune = note->detuneCents[i];
	}
	double cents = note->pitch * 100.0 + detune;
	if (active->vibLength > 0)
	{
		const double relMs = std::max(0.0, absMs - active->startMs);
		const double durMs = std::max(1.0, active->endMs - active->startMs);
		cents += evalVibratoCents(active->vibLength, active->vibPeriod, active->vibDepth,
				active->vibIn, active->vibOut, active->vibShift, active->vibDrift, relMs, durMs);
	}
	cents += modPlusCentsAt(phrase, absMs);
	return cents;
}

double UtauInstrument::songPosMs() const
{
	auto* song = Engine::getSong();
	if (!song)
		return m_outputPosMs;
	// Elapsed timeline seconds are accumulated by the core under tempo
	// automation (unlike ticks*framesPerTick at the current tempo).
	const auto& timeline = song->getTimeline(song->playMode());
	double ms = timeline.getElapsedSeconds() * 1000.0;
	if (song->playMode() == Song::PlayMode::MidiClip)
	{
		// Preview timeline ticks are clip-relative, but snapshot
		// phrases are in absolute song time: add the clip's offset
		// (converted through the tempo map).
		if (auto* clip = song->midiClipToPlay())
		{
			const int tpq = song->getPlayPos().ticksPerBeat(song->getTimeSigModel());
			const TempoMap map = tempoMapForSnapshot(tpq > 0 ? tpq : 48);
			ms += map.tickToMs(clip->startPosition().getTicks());
		}
	}
	return ms;
}

// --- Snapshot / phrase building (GUI thread) ------------------------------
bool UtauInstrument::isTrackAudible() const
{
	const auto* track = instrumentTrack();
	return track && !track->isMuted();
}

void UtauInstrument::refreshSnapshot()
{
	std::lock_guard<std::mutex> buildLock(m_buildMutex);
	struct SnapTimer {
		QElapsedTimer t;
		SnapTimer() { t.start(); }
		~SnapTimer() {
			if (qEnvironmentVariableIsSet("UTAMS_TIMING") && t.elapsed() > 16)
				qWarning("[TIMING] refreshSnapshot: %lldms", t.elapsed());
		}
	} snapTimer;
	// During export the snapshot is frozen: export plays the
	// snapshot it started with; rebuilding mid-export races the
	// inline renders (and crashed GUI exports).
	if (auto* song = Engine::getSong(); song && song->isExporting())
	{
		std::lock_guard<std::mutex> lock(m_snapshotMutex);
		if (m_snapshot && !m_snapshot->phrases.isEmpty())
			return;
	}
	// Not loaded or muted: keep an empty snapshot and queue no renders.
	// The phrase cache is retained, so unmuting is instant.
	if (!m_bank.isLoaded() || !isTrackAudible())
	{
		bool changed = false;
		{
			std::lock_guard<std::mutex> lock(m_snapshotMutex);
			if (m_snapshot && !m_snapshot->phrases.isEmpty())
			{
				m_snapshot = std::make_shared<const Snapshot>();
				m_phonemeTimeline.clear();
				++m_snapshotVersion;
				changed = true;
			}
		}
		if (changed)
		{
			{
				std::lock_guard<std::mutex> wlock(m_workerMutex);
				m_queuedVersion = m_snapshotVersion.load();
			}
			m_workerCv.notify_all();
		}
		return;
	}
	auto* track = instrumentTrack();
	if (!track)
		return;

	int ticksPerQuarter = 48;
	if (auto* song = Engine::getSong())
		ticksPerQuarter = song->getPlayPos().ticksPerBeat(song->getTimeSigModel());
	if (ticksPerQuarter <= 0)
		ticksPerQuarter = 48;
	// Tempo map (automation clip segments or constant base tempo):
	// all snapshot times are integrated through it, so multi-tempo
	// songs keep correct absolute placement.
	const TempoMap tempoMap = tempoMapForSnapshot(ticksPerQuarter);

	struct FlatNote
	{
		const Note* note = nullptr;
		int posTick = 0;
		int endTick = 0;
	};
	QVector<FlatNote> flat;
	// Incremental 64-bit hash over every snapshot-relevant field
	// (no QString building: this runs every 150 ms per track).
	uint64_t hashValue = 1469598103934665603ULL;
	auto mixU = [&hashValue](uint64_t v) { hashValue ^= v; hashValue *= 1099511628211ULL; };
	auto mixS = [&mixU](const QString& s) { mixU((uint64_t)qHash(s)); };
	auto mixD = [&mixU](double d) { uint64_t u = 0; std::memcpy(&u, &d, sizeof(u)); mixU(u); };
	auto mixI = [&mixU](long long v) { mixU((uint64_t)v); };
	mixS(m_bankFolder);
	mixS(m_defaultLyric);
	mixU((uint64_t)(uint32_t)m_engineMode);
	mixS(m_externalResampler);
	mixS(m_engineMode == 2 ? m_resamplerFlags : QString());
	mixU((uint64_t)(uint32_t)m_phonemizer);
	mixS(m_defaultColor);
	mixU((uint64_t)(uint32_t)m_portamentoMode);
	mixU((uint64_t)tempoMap.segTicks.size());
	for (int i = 0; i < tempoMap.segTicks.size(); ++i)
	{
		mixD(tempoMap.segTicks[i]);
		mixD(tempoMap.segBpms[i]);
	}
	mixD((double)ticksPerQuarter);
	// Muted clips are skipped (like core playback), except in piano-roll
	// preview mode where LMMS always plays the clip being edited.
	const bool clipPreview = Engine::getSong() &&
			Engine::getSong()->playMode() == Song::PlayMode::MidiClip;
	for (Clip* c : track->getClips())
	{
		auto* clip = dynamic_cast<MidiClip*>(c);
		if (!clip)
			continue;
		if (clip->isMuted() && !clipPreview)
			continue;
		const int base = clip->startPosition().getTicks();
		for (Note* n : clip->notes())
		{
			flat.push_back({n, base + n->pos().getTicks(), base + n->endPos().getTicks()});
			mixS(n->lyric());
			mixI(n->key());
			mixI(base + n->pos().getTicks());
			mixI(n->length().getTicks());
			mixI(n->getVolume());
			mixU(n->hasVoiceColor() ? 1 : 0);
			mixS(n->voiceColor());
			mixD(n->exprVel());
			mixD(n->exprVol());
			mixD(n->exprAtk());
			mixD(n->exprDec());
			mixD(n->exprNorm());
			mixD(n->exprMod());
			mixD(n->exprModp());
			mixI(n->exprGen());
			mixI(n->exprBre());
			mixI(n->exprLpf());
			mixI(n->toneShift());
			mixI(n->alternate());
			mixU(n->direct() ? 1 : 0);
			mixS(n->phonemeOverrideAlias());
			mixD(n->overrideOffsetTicks());
			mixD(n->overridePreutterDelta());
			mixD(n->overrideOverlapDelta());
			mixD(n->overrideAttackDelta());
			mixD(n->overrideReleaseDelta());
			for (int oi = 1; oi < 3; ++oi)
			{
				const auto& ovr = n->phonemeOverride(oi);
				mixS(ovr.alias);
				mixD(ovr.offsetTicks);
				mixD(ovr.preutterDelta);
				mixD(ovr.overlapDelta);
				mixD(ovr.attackDelta);
				mixD(ovr.releaseDelta);
			}
			mixD(n->vibLength());
			mixD(n->vibPeriod());
			mixD(n->vibDepth());
			mixD(n->vibIn());
			mixD(n->vibOut());
			mixD(n->vibShift());
			mixD(n->vibDrift());
			mixD(n->vibVolLink());
			mixD(n->tuningCents());
			mixU(n->pitchSnapFirst() ? 1 : 0);
			for (const auto& pp : n->pitchPoints())
			{
				mixD(pp.xMs);
				mixD(pp.y);
				mixU((uint64_t)(uint8_t)pp.shape);
			}
			if (n->detuning() && n->detuning()->automationClip())
			{
				const auto& tm = n->detuning()->automationClip()->getTimeMap();
				mixU((uint64_t)tm.size());
				for (auto it = tm.constBegin(); it != tm.constEnd(); ++it)
				{
					mixI(it.key());
					mixD(it.value().getInValue());
				}
			}
		}
	}
	{
		std::lock_guard<std::mutex> lock(m_cacheMutex);
		for (auto cit = m_partCurves.constBegin(); cit != m_partCurves.constEnd(); ++cit)
		{
			mixS(cit.key());
			mixU((uint64_t)cit.value().size());
			for (auto it = cit.value().constBegin(); it != cit.value().constEnd(); ++it)
			{
				mixD(it.key());
				mixD(it.value());
			}
		}
	}
	const QString cheapHash = QString::number(hashValue, 16);
	{
		std::lock_guard<std::mutex> lock(m_snapshotMutex);
		if (m_snapshot && m_snapshot->hash == cheapHash)
			return;
	}
	// Debounce rapid hash churn (note/clip drags rebuild snapshots
	// on the GUI thread): wait until the hash is stable for 150 ms
	// before rebuilding, unless no rebuild happened for 2 s.
	{
		const auto now = std::chrono::steady_clock::now();
		if (!m_pendingHashValid || hashValue != m_pendingHash)
		{
			m_pendingHash = hashValue;
			m_pendingHashValid = true;
			m_pendingHashSince = now;
		}
		const auto stableMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				now - m_pendingHashSince).count();
		const auto sinceBuildMs = std::chrono::duration_cast<std::chrono::milliseconds>(
				now - m_lastSnapshotBuildTime).count();
		const bool exporting = Engine::getSong() && Engine::getSong()->isExporting();
		const bool forceRebuild = m_forceSnapshotRebuild.exchange(false);
		if (!exporting && !forceRebuild && stableMs < 150 && sinceBuildMs < 2000)
			return; // snapshot timer retries; settles after the drag
		m_pendingHashValid = false;
		m_lastSnapshotBuildTime = now;
	}
	QElapsedTimer rebuildTimer;
	rebuildTimer.start();
	std::sort(flat.begin(), flat.end(),
			[](const FlatNote& a, const FlatNote& b) { return a.posTick < b.posTick; });

	// Build snapshot notes (with sampled detuning).
	QVector<SnapNote> notes;
	notes.reserve(flat.size());
	double prevAdjToneSnap = 0;
	int prevEndTickSnap = -1;
	for (const auto& fn : flat)
	{
		SnapNote sn;
		sn.lyric = fn.note->lyric().trimmed().isEmpty() ? m_defaultLyric : fn.note->lyric().trimmed();
		sn.color = fn.note->voiceColor();
		sn.hasColor = fn.note->hasVoiceColor();
		sn.pitch = fn.note->key();
		sn.velocity = std::clamp((int)std::lround((double)fn.note->getVolume()), 0, 200);
		sn.exprVel = fn.note->exprVel();
		sn.exprVol = fn.note->exprVol();
		sn.exprAtk = fn.note->exprAtk();
		sn.exprDec = fn.note->exprDec();
		sn.exprNorm = fn.note->exprNorm();
		sn.exprMod = fn.note->exprMod();
		sn.exprModp = fn.note->exprModp();
		sn.exprGen = fn.note->exprGen();
		sn.exprBre = fn.note->exprBre();
		sn.exprLpf = fn.note->exprLpf();
		sn.toneShift = fn.note->toneShift();
		sn.alternate = fn.note->alternate();
		sn.direct = fn.note->direct();
		for (int oi = 0; oi < 3; ++oi)
		{
			const auto& ovr = fn.note->phonemeOverride(oi);
			sn.ovrAlias[oi] = ovr.alias;
			sn.ovrOffsetTicks[oi] = ovr.offsetTicks;
			sn.ovrPreutterDelta[oi] = ovr.preutterDelta;
			sn.ovrOverlapDelta[oi] = ovr.overlapDelta;
			sn.ovrAttackDelta[oi] = ovr.attackDelta;
			sn.ovrReleaseDelta[oi] = ovr.releaseDelta;
		}
		sn.vibLength = fn.note->vibLength();
		sn.vibPeriod = fn.note->vibPeriod();
		sn.vibDepth = fn.note->vibDepth();
		sn.vibIn = fn.note->vibIn();
		sn.vibOut = fn.note->vibOut();
		sn.vibShift = fn.note->vibShift();
		sn.vibDrift = fn.note->vibDrift();
		sn.vibVolLink = fn.note->vibVolLink();
		sn.startMs = tempoMap.tickToMs(fn.posTick);
		sn.endMs = tempoMap.tickToMs(fn.endTick);
		const double durMs = std::max(0.0, sn.endMs - sn.startMs);
		const bool prevContiguousSnap = prevEndTickSnap >= 0 && prevEndTickSnap == fn.posTick;
		sn.detuneCents = buildPitchBend(fn.note, durMs, fn.posTick, tempoMap,
				prevAdjToneSnap, prevContiguousSnap, &sn.bendStartMs);
		prevAdjToneSnap = fn.note->key() + fn.note->tuningCents() / 100.0;
		prevEndTickSnap = fn.endTick;
		if (sn.detuneCents.empty())
			sn.detuneCents.assign(std::max(1, (int)std::ceil(durMs / 5.0)), 0);
		notes.push_back(std::move(sn));
	}

	// Pass 1: phonemes with ValidateOverlap timing (per note group,
	// global sequence). Extender notes (lyric "+") extend the previous
	// phoneme across their pitches, like OpenUtau extenders: one
	// phoneme spans the main note plus its contiguous "+" notes.
	struct PhoneTmp
	{
		int noteIndex = -1; // main note
		int lastIndex = -1; // last extender note of the group
		UtauOtoEntry entry;
		bool transition = false;
		double preutterMs = 0;
		double overlapMs = 0;
		double tailIntrudeMs = 0;
		double tailOverlapMs = 0;
		bool adjacentPrev = false;
		bool overlapped = false;
		bool valid = false;
		// Effective expressions/envelope for this phone
		float vol = 100, atk = 100, dec = 0;
		float atkDelta = 0, relDelta = 0;
		bool crossfade = true;
		// Inserted phones (Presamp preC / trailing VC): positioned
		// independently of the main note start, and must not re-add
		// the group's notes in Pass 2.
		bool isPreC = false;
		bool isTrailingVc = false;
		bool noNotes = false;
		int phoneIndex = 0;
		int effPhon = 0;
		double vcConsPortionMs = 0;
		bool hasCustomPos = false;
		double customPosMs = 0;
	};
	QVector<PhoneTmp> tmpPhones;
	QString prevLyric;
	int prevEndTick = -1;
	double prevNoteEndMs = 0;
	double prevPreutterMs = 0;
	double prevGroupDurMs = 0;
	QStringList prevEnTailCc;
	QString prevEnLastVowel;
	int prevEnTone = 60;
	bool prevWasEnCc = false;

	auto stripHintLocal = [](const QString& in, QString* hintOut) {
		QString out = in;
		const int open = out.indexOf(QLatin1Char('['));
		if (open >= 0)
		{
			const int close = out.indexOf(QLatin1Char(']'), open);
			if (close > open)
			{
				if (hintOut)
					*hintOut = out.mid(open + 1, close - open - 1).trimmed();
				out.remove(open, close - open + 1);
			}
		}
		return out.trimmed();
	};
	auto effVelOf = [](const SnapNote& s) {
		return s.exprVel >= 0
				? std::clamp((int)std::lround(s.exprVel), 0, 200) : s.velocity;
	};
	// OU UPhoneme.ValidateOverlap core (clamp chain), deltas applied last.
	auto validateOverlap = [](PhoneTmp& phone, const UtauOtoEntry& entry, double stretch,
			double gapMs, double prevDurMs, double prevPreutterMs, bool hasPrev,
			double preutterDelta, double overlapDelta) {
		double autoPreutter = entry.preutteranceMs * stretch;
		double autoOverlap = entry.overlapMs * stretch;
		bool adjacent = false;
		if (hasPrev)
		{
			double maxPreutter = autoPreutter;
			if (gapMs <= 0)
			{
				adjacent = true;
				if (autoOverlap > 0)
				{
					if (autoPreutter - autoOverlap > prevDurMs * 0.5f)
						maxPreutter = prevDurMs * 0.5f / (autoPreutter - autoOverlap) * autoPreutter;
				}
				else
				{
					maxPreutter = std::min(maxPreutter, prevDurMs * 0.9);
				}
				maxPreutter = std::min(maxPreutter, prevDurMs);
				if (prevPreutterMs < 5)
					maxPreutter = std::min(maxPreutter, prevDurMs + prevPreutterMs - 5);
			}
			else if (gapMs < autoPreutter)
			{
				maxPreutter = gapMs;
			}
			if (autoPreutter > maxPreutter && autoPreutter > 0)
			{
				const double ratio = maxPreutter / autoPreutter;
				autoPreutter = maxPreutter;
				autoOverlap *= ratio;
			}
			if (autoOverlap < 0)
				autoOverlap = std::max(autoOverlap, std::min(0.0, 35 - prevDurMs + autoPreutter));
		}
		phone.preutterMs = std::max(0.0, autoPreutter + preutterDelta);
		phone.overlapMs = autoOverlap + overlapDelta;
		phone.adjacentPrev = adjacent;
		phone.overlapped = adjacent && phone.overlapMs > 0;
	};

	for (int i = 0; i < notes.size(); )
	{
		int groupEnd = i;
		while (groupEnd + 1 < notes.size() &&
				notes[groupEnd + 1].lyric.startsWith(QLatin1Char('+')) &&
				notes[groupEnd + 1].startMs <= notes[groupEnd].endMs + 0.5)
			++groupEnd;
		const auto& sn = notes[i];
		const auto& groupLast = notes[groupEnd];
		// Overlapping notes are errors in OU and excluded from
		// phonemization; skip the whole group (extenders included).
		if (prevEndTick >= 0 && flat[i].posTick < prevEndTick)
		{
			static std::atomic<int> overlapLog{0};
			if (overlapLog.fetch_add(1) < 5)
				qWarning("[UTAU] skipping overlapping note at tick %d (OU overlap error)", flat[i].posTick);
			i = groupEnd + 1;
			continue;
		}
		PhoneTmp phone;
		phone.noteIndex = i;
		phone.lastIndex = groupEnd;
		UtauOtoEntry entry;
		QString matchedTest;
		const int posTick = flat[i].posTick;
		const QString nextLyric = (groupEnd + 1 < notes.size()) ? notes[groupEnd + 1].lyric : QString();
		const QString wantedColor = sn.hasColor ? sn.color : m_defaultColor;
		const int lookupPitch = sn.pitch + sn.toneShift;
		// Effective strategy for this lyric (EN-JA hybrid resolves
		// per lyric); hybrid also proxies cross-language neighbours
		// to a same-language vowel so transitions build correctly.
		const int effPhon = effectivePhonemizerFor(sn.lyric);
		QString adjPrevLyric = prevLyric;
		QString adjNextLyric = nextLyric;
		if (phonemizerStrategyForCode(m_phonemizer) == 7)
		{
			const bool curJa = isJapaneseLyricHybrid(sn.lyric);
			auto adjustNeighbour = [&curJa](const QString& nb, bool isPrev) {
				if (nb.isEmpty() || isJapaneseLyricHybrid(nb) == curJa)
					return nb;
				if (curJa)
					return isPrev ? mapEnToJaVowel(nb, true) : mapEnToJaVowel(nb, false);
				return isPrev ? mapJaToEnVowel(nb, true) : mapJaToEnVowel(nb, false);
			};
			adjPrevLyric = adjustNeighbour(prevLyric, true);
			adjNextLyric = adjustNeighbour(nextLyric, false);
		}
		QString effLyric = sn.lyric;
		int selPhon = effPhon;
		if (effPhon == 6)
		{
			selPhon = 0; // converted syllable sung with VCV engine
			const QString conv = enToJaSyllable(sn.lyric);
			if (!conv.isEmpty())
			{
				effLyric = conv;
				if (!adjPrevLyric.isEmpty() && !isJapaneseLyricHybrid(adjPrevLyric))
				{
					if (const QString pc = enToJaSyllable(adjPrevLyric); !pc.isEmpty())
					{
						adjPrevLyric = pc;
					}
				}
				if (!adjNextLyric.isEmpty() && !isJapaneseLyricHybrid(adjNextLyric))
				{
					if (const QString nc = enToJaSyllable(adjNextLyric); !nc.isEmpty())
					{
						adjNextLyric = nc;
					}
				}
			}
		}
		// Proper English VCCV (hybrid EN side / pure EN VCCV): generate
		// the full phone sequence for this group via the ported
		// EnglishVCCV ProcessSyllable/ProcessEnding, placed backwards
		// from each vowel note (OU MakePhonemes spacing), then flow
		// through the generic ValidateOverlap machinery.
		if ((effPhon == 7 || effPhon == 8) && sn.ovrAlias[0].isEmpty() && sn.ovrAlias[1].isEmpty())
		{
			const QString lyricWorkV = stripHintLocal(sn.lyric, nullptr);
			const QStringList symbols = enVccvSymbols(lyricWorkV);
			if (!symbols.isEmpty())
			{
				const bool contiguousPrevEn = prevWasEnCc && prevEndTick == posTick;
				QVector<int> vidx;
				for (int si = 0; si < symbols.size(); ++si)
					if (vccvIsVowelSymbol(symbols.at(si)))
						vidx.push_back(si);
				if (vidx.isEmpty())
					vidx.push_back(symbols.size() - 1);

				vccvdetail::Ctx ctx;
				ctx.hasOto = [this, &wantedColor](const QString& a, int tone) {
					UtauOtoEntry e; QString m;
					return m_bank.findAliasForTests({a}, tone, wantedColor, e, m);
				};
				auto resolveAlias = [this, &wantedColor, &ctx](const QString& alias, int tone,
						UtauOtoEntry& outEntry) {
					QString m;
					if (m_bank.findAliasForTests({vccvdetail::validateAlias(ctx, alias)}, tone, wantedColor, outEntry, m))
						return true;
					return m_bank.findAliasForTests({alias}, tone, wantedColor, outEntry, m);
				};
				auto spacingOf = [](const UtauOtoEntry& e, double stretch) {
					return e.overlapMs < 0 ? (e.preutteranceMs - e.overlapMs) * stretch
							: e.preutteranceMs * stretch;
				};

				double chainPrevPreutter = prevPreutterMs;
				double chainPrevPosSnapshot = prevNoteEndMs;
				double chainPrevDurMs = prevGroupDurMs;
				bool chainHasPrev = !tmpPhones.isEmpty();
				int groupPhoneIdx = 0;
				int lastVowelNoteIndex = i;
				int lastVowelTonePitch = lookupPitch;

				// Vowel slots: one per vowel; OU HandleNotEnoughNotes splits
				// the last note equally when vowels outnumber group notes.
				struct VowelSlot { int noteIndex; double posMs; double durMs; };
				QVector<VowelSlot> vowelSlots;
				{
					const int groupNoteCount = groupEnd - i + 1;
					for (int k = 0; k < vidx.size(); ++k)
					{
						VowelSlot slot;
						if (k < groupNoteCount)
						{
							slot.noteIndex = i + k;
							slot.posMs = notes[i + k].startMs;
							slot.durMs = notes[i + k].endMs - notes[i + k].startMs;
						}
						else
						{
							const double slice = (groupLast.endMs - groupLast.startMs) / (vidx.size() - groupNoteCount + 1);
							slot.noteIndex = groupEnd;
							slot.posMs = groupLast.startMs + (k - groupNoteCount + 1) * slice;
							slot.durMs = slice;
						}
						vowelSlots.push_back(slot);
					}
				}
				for (int k = 0; k < vidx.size(); ++k)
				{
					const int vowelNoteIndex = vowelSlots[k].noteIndex;
					const auto& vn = notes[vowelNoteIndex];
					const int vowelTonePitch = vn.pitch + vn.toneShift;
					lastVowelNoteIndex = vowelNoteIndex;
					lastVowelTonePitch = vowelTonePitch;
					VccvSyllable sy;
					sy.v = symbols.at(vidx[k]);
					sy.vowelTone = vowelTonePitch;
					if (k == 0)
					{
						sy.prevV = contiguousPrevEn ? prevEnLastVowel : QString();
						sy.cc = contiguousPrevEn ? prevEnTailCc : QStringList{};
						for (int si = 0; si < vidx[0]; ++si)
							sy.cc.append(symbols.at(si));
						sy.prevWordConsonantsCount = contiguousPrevEn ? prevEnTailCc.size() : 0;
						sy.tone = contiguousPrevEn ? prevEnTone : vowelTonePitch;
					}
					else
					{
						sy.prevV = symbols.at(vidx[k - 1]);
						for (int si = vidx[k - 1] + 1; si < vidx[k]; ++si)
							sy.cc.append(symbols.at(si));
						sy.tone = notes[vowelSlots[k - 1].noteIndex].pitch +
								notes[vowelSlots[k - 1].noteIndex].toneShift;
					}
					QStringList aliases = vccvdetail::processSyllable(ctx, sy);
					if (aliases.isEmpty())
						aliases = {sy.v};

					const double stretchV = phoneStretch(effVelOf(vn));
					const double vowelPosMs = vowelSlots[k].posMs +
							(k == 0 ? sn.ovrOffsetTicks[0] * tempoMap.msPerUstTickAt(posTick) : 0.0);
					QVector<UtauOtoEntry> entries(aliases.size());
					QVector<char> foundFlags(aliases.size(), 0);
					QVector<double> spacings(aliases.size(), 0.0);
					for (int j = 0; j < aliases.size(); ++j)
					{
						const int toneJ = (j == aliases.size() - 1) ? vowelTonePitch : sy.tone;
						foundFlags[j] = resolveAlias(aliases.at(j), toneJ, entries[j]) ? 1 : 0;
						spacings[j] = foundFlags[j] ? spacingOf(entries[j], stretchV) : 80.0;
					}
					QVector<double> positions(aliases.size(), vowelPosMs);
					for (int j = (int)aliases.size() - 2; j >= 0; --j)
						positions[j] = positions[j + 1] - spacings[j + 1];
					const double containerMs = (k > 0)
							? vowelSlots[k - 1].durMs
							: (contiguousPrevEn ? prevGroupDurMs : -1.0);
					if (containerMs > 0 && aliases.size() > 1)
					{
						const double totalSpan = vowelPosMs - positions.first();
						const double maxSpan = containerMs * 0.8;
						if (totalSpan > maxSpan && totalSpan > 0)
						{
							const double f = maxSpan / totalSpan;
							for (int j = 0; j < aliases.size() - 1; ++j)
								positions[j] = vowelPosMs - (vowelPosMs - positions[j]) * f;
						}
					}

					for (int j = 0; j < aliases.size(); ++j)
					{
						const bool isMain = (k == 0 && j == aliases.size() - 1);
						PhoneTmp pt;
						pt.noteIndex = vowelNoteIndex;
						pt.lastIndex = groupEnd;
						pt.effPhon = effPhon;
						pt.valid = foundFlags[j] != 0;
						pt.noNotes = !isMain;
						pt.phoneIndex = groupPhoneIdx++;
						pt.transition = pt.valid && aliases.at(j) != vn.lyric;
						pt.vol = vn.exprVol >= 0 ? vn.exprVol : 100.0f;
						pt.atk = vn.exprAtk >= 0 ? vn.exprAtk : 100.0f;
						pt.dec = vn.exprDec >= 0 ? vn.exprDec : 0.0f;
						pt.atkDelta = (j == aliases.size() - 1) ? sn.ovrAttackDelta[0] : 0.0f;
						pt.relDelta = (j == aliases.size() - 1) ? sn.ovrReleaseDelta[0] : 0.0f;
						pt.crossfade = true;
						if (pt.valid)
						{
							pt.entry = entries[j];
							const double thisPos = positions[j];
							double gapMs = 0.0;
							double prevDur = chainPrevDurMs;
							bool hasPrevV = chainHasPrev;
							if (j == 0 && k == 0)
							{
								gapMs = thisPos - prevNoteEndMs;
								hasPrevV = !tmpPhones.isEmpty();
							}
							else if (j > 0)
							{
								prevDur = std::max(1.0, positions[j] - positions[j - 1]);
								hasPrevV = true;
							}
							else
							{
								prevDur = std::max(1.0, thisPos - chainPrevPosSnapshot);
								hasPrevV = true;
							}
							if (!isMain)
							{
								pt.hasCustomPos = true;
								pt.customPosMs = thisPos;
							}
							validateOverlap(pt, entries[j], stretchV, gapMs, prevDur,
									chainPrevPreutter, hasPrevV, 0.0, 0.0);
							if (hasPrevV && !tmpPhones.isEmpty())
							{
								auto& prevPhone = tmpPhones.last();
								prevPhone.tailIntrudeMs = pt.adjacentPrev
										? std::max(pt.preutterMs, pt.preutterMs - pt.overlapMs) : 0;
								prevPhone.tailOverlapMs = pt.adjacentPrev
										? std::max(pt.overlapMs, 0.0) : 0;
							}
							chainPrevPreutter = pt.preutterMs;
							chainPrevDurMs = prevDur;
							chainHasPrev = true;
							chainPrevPosSnapshot = thisPos;
						}
						tmpPhones.push_back(pt);
					}
				}

				// Tail consonants after the last vowel: carry into the
				// next EN syllable when contiguous EN follows, else
				// emit ProcessEnding phones (phrase end / gap / JA-next).
				const QStringList tailCc = symbols.mid(vidx.last() + 1);
				bool nextContiguousEn = false;
				if (groupEnd + 1 < notes.size() &&
						flat[groupEnd + 1].posTick == flat[groupEnd].endTick)
				{
					const int nextEff = effectivePhonemizerFor(notes[groupEnd + 1].lyric);
					nextContiguousEn = (nextEff == 7 || nextEff == 8);
				}
				if (nextContiguousEn)
				{
					prevEnTailCc = tailCc;
					prevEnLastVowel = symbols.at(vidx.last());
					prevEnTone = lastVowelTonePitch;
					prevWasEnCc = true;
				}
				else
				{
					prevWasEnCc = false;
					const QStringList endAliases = vccvdetail::processEnding(
							ctx, symbols.at(vidx.last()), tailCc, lastVowelTonePitch);
					if (!endAliases.isEmpty())
					{
						const auto& vnL = notes[lastVowelNoteIndex];
						const double stretchL = phoneStretch(effVelOf(vnL));
						QVector<UtauOtoEntry> eEntries(endAliases.size());
						QVector<char> eFound(endAliases.size(), 0);
						QVector<double> eSpacings(endAliases.size(), 0.0);
						for (int j = 0; j < endAliases.size(); ++j)
						{
							eFound[j] = resolveAlias(endAliases.at(j), lastVowelTonePitch, eEntries[j]) ? 1 : 0;
							eSpacings[j] = eFound[j] ? spacingOf(eEntries[j], stretchL) : 80.0;
						}
						double totalLen = 0;
						for (double s : eSpacings)
							totalLen += s;
						double endPos = std::max(chainPrevPosSnapshot + 5.0,
								groupLast.endMs - totalLen);
						double prevDurE = std::max(1.0, endPos - chainPrevPosSnapshot);
						for (int j = 0; j < endAliases.size(); ++j)
						{
							PhoneTmp pt;
							pt.noteIndex = lastVowelNoteIndex;
							pt.lastIndex = groupEnd;
							pt.effPhon = effPhon;
							pt.valid = eFound[j] != 0;
							pt.noNotes = true;
							pt.phoneIndex = groupPhoneIdx++;
							pt.transition = true;
							pt.vol = vnL.exprVol >= 0 ? vnL.exprVol : 100.0f;
							pt.atk = vnL.exprAtk >= 0 ? vnL.exprAtk : 100.0f;
							pt.dec = vnL.exprDec >= 0 ? vnL.exprDec : 0.0f;
							pt.crossfade = true;
							if (pt.valid)
							{
								pt.entry = eEntries[j];
								pt.hasCustomPos = true;
								pt.customPosMs = endPos;
								validateOverlap(pt, eEntries[j], stretchL, 0.0, prevDurE,
										chainPrevPreutter, true, 0.0, 0.0);
								if (!tmpPhones.isEmpty())
								{
									auto& prevPhone = tmpPhones.last();
									prevPhone.tailIntrudeMs = pt.adjacentPrev
											? std::max(pt.preutterMs, pt.preutterMs - pt.overlapMs) : 0;
									prevPhone.tailOverlapMs = pt.adjacentPrev
											? std::max(pt.overlapMs, 0.0) : 0;
								}
								chainPrevPreutter = pt.preutterMs;
								prevDurE = std::max(1.0, eSpacings[j]);
							}
							tmpPhones.push_back(pt);
							endPos += eSpacings[j];
						}
					}
				}

				prevWasEnCc = false;
		prevLyric = sn.lyric;
				prevEndTick = flat[groupEnd].endTick;
				prevNoteEndMs = groupLast.endMs;
				prevGroupDurMs = groupLast.endMs - sn.startMs;
				prevPreutterMs = chainPrevPreutter;
				i = groupEnd + 1;
				continue;
			}
		}
		if (effPhon == 7 || effPhon == 8)
			selPhon = 3;
		const bool found = selectEntryFor(m_bank, effLyric, lookupPitch, adjPrevLyric,
				adjNextLyric, posTick, prevEndTick, selPhon, wantedColor,
				sn.alternate, sn.ovrAlias[0], entry, matchedTest);
		phone.transition = found && (matchedTest != effLyric);
		phone.effPhon = effPhon;
		phone.valid = found;
		phone.vol = sn.exprVol >= 0 ? sn.exprVol : 100.0f;
		phone.atk = sn.exprAtk >= 0 ? sn.exprAtk : 100.0f;
		phone.dec = sn.exprDec >= 0 ? sn.exprDec : 0.0f;
		phone.atkDelta = sn.ovrAttackDelta[0];
		phone.relDelta = sn.ovrReleaseDelta[0];
		phone.crossfade = !m_bank.presampNotCrossfade(
				decomposeLyric(m_bank, stripHintLocal(effLyric, nullptr)).consonant);
		if (found)
		{
			phone.entry = entry;
			const int effVel = effVelOf(sn);
			// VOCALOID4 timing matches UTAU VCV: loader preutterance
			// (measured vowel boundary) drives placement via the
			// generic ValidateOverlap/envelope machinery.
			const double stretch = phoneStretch(effVel);
			const double effPosMs = sn.startMs + sn.ovrOffsetTicks[0] * tempoMap.msPerUstTickAt(posTick);
			double gapMs = effPosMs - prevNoteEndMs;
			double prevDurMs = prevGroupDurMs;
			double prevPreutterForClamp = prevPreutterMs;
			bool hasPrev = !tmpPhones.isEmpty();

			// Presamp preC: insert "-{vcvpad}{consonant}" before the main
			// phoneme at phrase start / after a non-decomposing prev.
			if (effPhon == 1)
			{
				QString curHint;
				const QString curWorkP = stripHintLocal(sn.lyric, &curHint);
				const bool hasPrevNeighbour = (prevEndTick >= posTick);
				const auto prevDecompP = decomposeLyric(m_bank, stripHintLocal(prevLyric, nullptr));
				const bool prevDecompFailed = hasPrevNeighbour && !prevDecompP.hasVowel && !prevDecompP.hasConsonant;
				const bool preCFlag = !hasPrevNeighbour || prevDecompFailed;
				const auto curDecompP = decomposeLyric(m_bank, curWorkP);
				const QString& vcvpadP = m_bank.presampVcvPad();
				if (curHint.isEmpty() && preCFlag && curDecompP.hasConsonant &&
						!m_bank.presampPriorities().contains(curDecompP.consonant) &&
						!entry.alias.contains(vcvpadP))
				{
					UtauOtoEntry preEntry;
					QString preMatched;
					const QString preTest = !sn.ovrAlias[2].isEmpty() ? sn.ovrAlias[2]
							: QStringLiteral("-") + vcvpadP + curDecompP.consonant;
					if (m_bank.findAliasForTests({preTest}, lookupPitch, wantedColor, preEntry, preMatched) &&
							m_bank.colorOfEntry(preEntry) == wantedColor)
					{
						double preLenMs = std::max(30.0 * tempoMap.msPerUstTickAt(posTick),
								entry.preutteranceMs * stretch);
						if (hasPrevNeighbour)
							preLenMs = std::min(preLenMs, prevGroupDurMs / 2);
						else if (prevEndTick >= 0)
							preLenMs = std::min(preLenMs, std::max(0.0, sn.startMs - prevNoteEndMs));
						if (preLenMs > 0)
						{
							PhoneTmp prePhone;
							prePhone.noteIndex = i;
							prePhone.lastIndex = groupEnd;
							prePhone.entry = preEntry;
							prePhone.valid = true;
							prePhone.isPreC = true;
							prePhone.hasCustomPos = true;
							prePhone.customPosMs = sn.startMs - preLenMs +
									sn.ovrOffsetTicks[2] * tempoMap.msPerUstTickAt(posTick);
							validateOverlap(prePhone, preEntry, stretch,
									prePhone.customPosMs - prevNoteEndMs,
									prevGroupDurMs, prevPreutterMs, hasPrev,
									sn.ovrPreutterDelta[2], sn.ovrOverlapDelta[2]);
							prePhone.atkDelta = sn.ovrAttackDelta[2];
							prePhone.relDelta = sn.ovrReleaseDelta[2];
							if (hasPrev && !tmpPhones.isEmpty())
							{
								auto& prevPhone = tmpPhones.last();
								prevPhone.tailIntrudeMs = prePhone.adjacentPrev
										? std::max(prePhone.preutterMs, prePhone.preutterMs - prePhone.overlapMs) : 0;
								prevPhone.tailOverlapMs = prePhone.adjacentPrev
										? std::max(prePhone.overlapMs, 0.0) : 0;
							}
							tmpPhones.push_back(prePhone);
							gapMs = 0;
							prevDurMs = preLenMs;
							prevPreutterForClamp = prePhone.preutterMs;
							hasPrev = true;
						}
					}
				}
			}

			validateOverlap(phone, entry, stretch, gapMs, prevDurMs,
					prevPreutterForClamp, hasPrev, sn.ovrPreutterDelta[0], sn.ovrOverlapDelta[0]);
			if (hasPrev && !tmpPhones.isEmpty())
			{
				auto& prevPhone = tmpPhones.last();
				prevPhone.tailIntrudeMs = phone.adjacentPrev
						? std::max(phone.preutterMs, phone.preutterMs - phone.overlapMs) : 0;
				prevPhone.tailOverlapMs = phone.adjacentPrev ? std::max(phone.overlapMs, 0.0) : 0;
			}
			prevPreutterMs = phone.preutterMs;
		}
		else
		{
			prevPreutterMs = 0;
		}
		tmpPhones.push_back(phone);

		// Trailing VC phoneme (Presamp/CVVC): a short vowel->consonant
		// closure slice at the tail of this note, so the next consonant
		// crossfades from it instead of cold-attacking over the vowel.
		bool vcInserted = false;
		double vcPreutterMs = 0, vcLenMs = 0;
		if (found && (effPhon == 1 || effPhon == 2 || effPhon == 5) &&
				groupEnd + 1 < notes.size() &&
				flat[groupEnd + 1].posTick == flat[groupEnd].endTick)
		{
			const SnapNote& nextSn = notes[groupEnd + 1];
			QString nextHint;
			const QString nextWork = stripHintLocal(nextSn.lyric, &nextHint);
			QString curHintV;
			const QString curWork = stripHintLocal(sn.lyric, &curHintV);
			const auto curDecompV = decomposeLyric(m_bank, curWork);
			const auto nextDecompV = decomposeLyric(m_bank, nextWork);
			const QString nextColor = nextSn.hasColor ? nextSn.color : m_defaultColor;
			const int nextLookupPitch = nextSn.pitch + nextSn.toneShift;
			auto substituteConsonant = [](const QString& c) -> QString {
				static const QMap<QString, QString> subs = {
						{"ty", "t"}, {"ch", "t"}, {"ts", "t"}, {"j", "d"}, {"dy", "d"},
						{"gy", "g"}, {"ky", "k"}, {"py", "p"}, {"ny", "n"}, {"ry", "r"},
						{"my", "m"}, {"hy", "h"}, {"f", "h"}, {"by", "b"}, {"v", "b"},
						{"dz", "z"}, {"l", "r"}, {"ly", "l"}};
				const auto it = subs.constFind(c);
				return it != subs.constEnd() ? it.value() : QString();
			};

			QStringList vcCandidates;
			bool vcOk = nextHint.isEmpty();
			if (effPhon == 1)
			{
				const QString& vcvpad = m_bank.presampVcvPad();
				const QString& vcpad = m_bank.presampVcpad();
				const double totalMs = groupLast.endMs - sn.startMs;
				if (totalMs < 100.0 && !m_bank.presampMustVc())
					vcOk = false;
				if (!curDecompV.hasVowel)
					vcOk = false;
				const QString vowel = curDecompV.vowel;
				if (vcOk)
				{
					const QRegularExpression vcvRe(QStringLiteral("[aiueonN]") +
							QRegularExpression::escape(vcvpad));
					const QRegularExpression vcRe(QStringLiteral("[aiueonN]") +
							QRegularExpression::escape(vcpad));
					if (vcvRe.match(nextWork).hasMatch() || vcRe.match(nextWork).hasMatch())
						vcOk = false;
				}
				if (vcOk && nextWork.contains(QChar(0x30FB)))
				{
					if (nextWork == QStringLiteral("・"))
					{
						vcOk = false;
					}
					else
					{
						QString vowelUpperNext;
						for (const QChar c : nextWork)
						{
							if (QStringLiteral("あいうえおんン").contains(c))
							{
								vowelUpperNext = QString(c);
								break;
							}
						}
						if (vowelUpperNext.isEmpty())
						{
							vcOk = false;
						}
						else
						{
							QStringList probe = {vowel + vcvpad + nextWork,
									vowel + vcvpad + vowelUpperNext + QStringLiteral("・"),
									vowel + vcvpad + QStringLiteral("・") + vowelUpperNext,
									QStringLiteral("・") + vcpad + vowelUpperNext,
									QStringLiteral("・") + vowelUpperNext,
									vowelUpperNext + QStringLiteral("・"),
									QStringLiteral("-") + vcvpad + vowelUpperNext + QStringLiteral("・"),
									QStringLiteral("-") + vcvpad + vowelUpperNext,
									QStringLiteral("-") + vcvpad + nextWork,
									nextWork, vowelUpperNext};
							UtauOtoEntry probeEntry;
							QString probeTest;
							if (m_bank.findAliasForTests(probe, nextLookupPitch, nextColor, probeEntry, probeTest) &&
									probeEntry.alias.contains(vowel + vcvpad))
								vcOk = false;
							if (vcOk)
								vcCandidates = {vowel + vcpad + QStringLiteral("・")};
						}
					}
				}
				else if (vcOk)
				{
					if (!nextDecompV.hasConsonant)
					{
						vcOk = false;
					}
					else
					{
						if (!nextDecompV.isPriority)
						{
							QStringList probe = {vowel + vcvpad + nextWork,
									vowel + vcpad + nextWork, nextWork};
							UtauOtoEntry probeEntry;
							QString probeTest;
							if (m_bank.findAliasForTests(probe, nextLookupPitch, nextColor, probeEntry, probeTest))
							{
								const QRegularExpression vcvRe(QStringLiteral("[aiueonN]") +
										QRegularExpression::escape(vcvpad));
								const QRegularExpression vcRe(QStringLiteral("[aiueonN]") +
										QRegularExpression::escape(vcpad));
								if (vcvRe.match(probeEntry.alias).hasMatch() ||
										vcRe.match(probeEntry.alias).hasMatch())
									vcOk = false;
							}
						}
						if (vcOk)
						{
							vcCandidates = {vowel + vcpad + nextDecompV.consonant};
							const QString sub = substituteConsonant(nextDecompV.consonant);
							if (!sub.isEmpty())
								vcCandidates.append(vowel + vcpad + sub);
						}
					}
				}
			}
			else if (effPhon == 5)
			{
				// VOCALOID4 trailing VC: recorded vowel->consonant
				// transition at this note's tail (flow into next).
				const QString vPhon = curDecompV.hasVowel
						? vocaloidVowelPhoneme(curDecompV.vowel) : QString();
				const QString nextCPhon = vocaloidConsonantPhoneme(nextDecompV.consonant, nextDecompV.vowel);
				if (vPhon.isEmpty() || nextCPhon.isEmpty() || !nextDecompV.hasConsonant)
					vcOk = false;
				else
					vcCandidates = {vPhon + QLatin1Char(' ') + nextCPhon,
							vPhon + QStringLiteral("#2 ") + nextCPhon,
							vPhon + QLatin1Char(' ') + nextCPhon + QStringLiteral("#2")};
			}
			else // CVVC
			{
				if (nextWork.size() == 1 && utauPlainVowels().contains(nextWork))
					vcOk = false;
				// OU CVVC: the trailing-VC vowel comes from the hint-replaced lyric.
				const QString vowel = vowelFromLyric(curHintV.isEmpty() ? curWork : curHintV);
				if (vowel.isEmpty() || !nextDecompV.hasConsonant)
					vcOk = false;
				if (vcOk)
				{
					vcCandidates = {vowel + QLatin1Char(' ') + nextDecompV.consonant};
					const QString sub = substituteConsonant(nextDecompV.consonant);
					if (!sub.isEmpty())
						vcCandidates.append(vowel + QLatin1Char(' ') + sub);
				}
			}

			if (!sn.ovrAlias[1].isEmpty())
				vcCandidates = {sn.ovrAlias[1]};
			if (vcOk && !vcCandidates.isEmpty())
			{
				UtauOtoEntry vcEntry;
				QString vcMatched;
				if (m_bank.findAliasForTests(vcCandidates, lookupPitch, wantedColor, vcEntry, vcMatched) &&
						m_bank.colorOfEntry(vcEntry) == wantedColor)
				{
					double baseMs = 120.0 * tempoMap.msPerUstTickAt(flat[groupEnd].endTick);
					UtauOtoEntry nextEntry;
					QString nextMatched;
					if (m_bank.findAliasForTests({nextWork}, nextLookupPitch, nextColor, nextEntry, nextMatched))
					{
						baseMs = nextEntry.overlapMs < 0
								? (nextEntry.preutteranceMs - nextEntry.overlapMs)
								: nextEntry.preutteranceMs;
					}
					double vcLen = baseMs * phoneStretch(effVelOf(nextSn));
					double vcConsPortionMs = 0;
					double vcDecayLeadMs = 0;
					const double totalMs = groupLast.endMs - sn.startMs;
					if (effPhon == 1)
						vcLen = std::min(totalMs / 2, std::max(30.0 * tempoMap.msPerUstTickAt(flat[groupEnd].endTick), vcLen));
					else if (effPhon == 5)
					{
						// Measured geometry: keep the vowel decay tail
						// (the flow bridge into closure, ~last third of
						// the vowel chunk) plus the consonant portion at
						// natural speed, window ending on the boundary.
						vcConsPortionMs = std::max(0.0, -vcEntry.cutoffMs - vcEntry.consonantMs);
						vcDecayLeadMs = std::clamp(
								(vcEntry.consonantMs - vcEntry.preutteranceMs) * 0.35, 30.0, 80.0);
						// Window length only (chain clamp): the VC phone
						// is positioned by the boundary (extra V ends
						// there); its duration comes from the moved
						// main-phone position in Pass 2.
						vcLen = std::min(totalMs * 0.5, vcConsPortionMs);
					}
					else
						vcLen = std::min(totalMs / 2, vcLen);
					if (vcLen > 0)
					{
						if (effPhon == 5)
							vcEntry.preutteranceMs = vcEntry.consonantMs;
						PhoneTmp vcPhone;
						vcPhone.noteIndex = i;
						vcPhone.lastIndex = groupEnd;
						vcPhone.entry = vcEntry;
						vcPhone.valid = true;
						vcPhone.isTrailingVc = true;
						vcPhone.effPhon = effPhon;
						vcPhone.vcConsPortionMs = vcConsPortionMs;
						vcPhone.hasCustomPos = true;
						vcPhone.customPosMs = groupLast.endMs - vcLen +
								sn.ovrOffsetTicks[1] * tempoMap.msPerUstTickAt(flat[groupEnd].endTick);
						const double mainPosMs = sn.startMs +
								sn.ovrOffsetTicks[0] * tempoMap.msPerUstTickAt(posTick);
						validateOverlap(vcPhone, vcEntry, 1.0, 0.0,
								vcPhone.customPosMs - mainPosMs, phone.preutterMs, true,
								sn.ovrPreutterDelta[1], sn.ovrOverlapDelta[1]);
						if (effPhon == 5)
						{
							// Placement lead = decay portion kept: skipOver
							// trims the vowel head before the decay, the
							// decay + consonant play at natural speed.
							vcPhone.preutterMs = vcDecayLeadMs;
						}
						vcPhone.atkDelta = sn.ovrAttackDelta[1];
						vcPhone.relDelta = sn.ovrReleaseDelta[1];
						auto& mainTmp = tmpPhones.last();
						mainTmp.tailIntrudeMs = vcPhone.adjacentPrev
								? std::max(vcPhone.preutterMs, vcPhone.preutterMs - vcPhone.overlapMs) : 0;
						mainTmp.tailOverlapMs = vcPhone.adjacentPrev
								? std::max(vcPhone.overlapMs, 0.0) : 0;
						tmpPhones.push_back(vcPhone);
						vcInserted = true;
						vcPreutterMs = vcPhone.preutterMs;
						vcLenMs = vcLen;
					}
				}
			}
		}

		prevLyric = sn.lyric;
		prevEndTick = flat[groupEnd].endTick;
		prevNoteEndMs = groupLast.endMs;
		prevGroupDurMs = groupLast.endMs - sn.startMs;
		if (vcInserted)
		{
			// The next main phoneme's Prev is the VC phone (OU chain).
			prevPreutterMs = vcPreutterMs;
			prevGroupDurMs = vcLenMs;
		}
		i = groupEnd + 1;
	}

	// Smooth note-to-note portamento alignment (smooth mode only): the
	// phonemizer already places each note's phones relative to its
	// boundary (preutterance, Presamp preC / VCCV lead-ins, VOCALOID4
	// articulation / trailing VC). Re-time the automatic note-to-note
	// glide to begin where this note's first phoneme starts sounding and
	// to land on its main phone's anchor (the vowel boundary), so the
	// note arrives on pitch exactly when its phoneme does - identically
	// in the UTAU and VOCALOID4 engines, without touching custom pitch
	// curves or the legacy clip-at-note mode.
	if (m_portamentoMode == 1)
	{
		QVector<double> smoothGlideOnset(notes.size(), 0.0);
		QVector<double> smoothGlideLand(notes.size(), 0.0);
		QVector<char> smoothHasOnset(notes.size(), 0);
		QVector<char> smoothHasLand(notes.size(), 0);
		for (const auto& tp : tmpPhones)
		{
			if (!tp.valid || tp.isTrailingVc || tp.noteIndex < 0 ||
					tp.noteIndex >= notes.size())
				continue;
			const auto& sn = notes[tp.noteIndex];
			const double posMs = tp.hasCustomPos ? tp.customPosMs
					: sn.startMs + sn.ovrOffsetTicks[tp.isPreC ? 2 : 0] *
							tempoMap.msPerUstTickAt(flat[tp.noteIndex].posTick);
			const double onsetMs = posMs - tp.preutterMs;
			if (!smoothHasOnset[tp.noteIndex] || onsetMs < smoothGlideOnset[tp.noteIndex])
			{
				smoothHasOnset[tp.noteIndex] = 1;
				smoothGlideOnset[tp.noteIndex] = onsetMs;
			}
			if (!tp.isPreC && !tp.noNotes)
			{
				smoothHasLand[tp.noteIndex] = 1;
				smoothGlideLand[tp.noteIndex] = posMs;
			}
		}
		for (int ni = 1; ni < notes.size(); ++ni)
		{
			if (notes[ni].lyric.startsWith(QLatin1Char('+')))
				continue; // extender note: same phoneme group as previous note
			if (!smoothHasOnset[ni] || !smoothHasLand[ni])
				continue;
			if (flat[ni - 1].endTick != flat[ni].posTick)
				continue; // legato note-to-note transitions only
			const double noteStart = notes[ni].startMs;
			const double prevSpan = std::max(0.0, noteStart - notes[ni - 1].startMs);
			// Never start the glide before the previous note starts (and
			// never after the landing anchor): keeps pitch ownership
			// thresholds monotonic for pitchCentsAt and the transition
			// continuous with the previous note's landed pitch.
			const double startRel = std::max(smoothGlideOnset[ni] - noteStart, -prevSpan);
			const double landRel = smoothGlideLand[ni] - noteStart;
			if (startRel >= -0.5 || startRel >= landRel - 0.5)
				continue;
			const double durMs = notes[ni].endMs - noteStart;
			if (durMs <= 1.0)
				continue;
			const double prevAdj = flat[ni - 1].note->key() +
					flat[ni - 1].note->tuningCents() / 100.0;
			double newBendStart = 0.0;
			notes[ni].detuneCents = buildPitchBend(flat[ni].note, durMs, flat[ni].posTick,
					tempoMap, prevAdj, true, &newBendStart, startRel, landRel);
			notes[ni].bendStartMs = newBendStart;
			if (notes[ni].detuneCents.empty())
			{
				notes[ni].detuneCents.assign(
						std::max(1, (int)std::ceil((durMs - startRel) / 5.0)), 0);
			}
		}
	}

	// Pass 2: group into phrases (split on gaps), durations + envelopes.
	auto snapshot = std::make_shared<Snapshot>();
	snapshot->hash = cheapHash;
	QVector<PhonemeInfo> errorPhonemes;
	QVector<PhrasePhone> curPhones;
	QVector<SnapNote> curNotes;
	double curPhraseTempo = tempoMap.bpmAt(0);
	auto flushPhrase = [&]() {
		if (curPhones.isEmpty())
		{
			curNotes.clear();
			return;
		}
		// OU safety clamp: phoneme positions never cross (min 10 UST
		// ticks before the next phoneme).
		for (int ci = (int)curPhones.size() - 2; ci >= 0; --ci)
		{
			const double nextTick = tempoMap.msToTick(curPhones[ci + 1].positionMs);
			const double maxPos = curPhones[ci + 1].positionMs -
					10.0 * tempoMap.msPerUstTickAt(nextTick);
			if (curPhones[ci].positionMs > maxPos)
				curPhones[ci].positionMs = maxPos;
		}
		Phrase phrase;
		phrase.notes = curNotes;
		phrase.tempo = curPhraseTempo;
		phrase.leadingMs = curPhones.first().preutterMs;
		phrase.startMs = curPhones.first().positionMs - phrase.leadingMs;
		phrase.startTick = tempoMap.msToTick(phrase.startMs);
		phrase.msPerTick = ticksPerQuarter > 0
				? 60000.0 / curPhraseTempo / ticksPerQuarter : 10.0;
		for (size_t i = 0; i < curPhones.size(); ++i)
		{
			auto& phone = curPhones[i];
			const double nextPos = (i + 1 < curPhones.size())
					? curPhones[i + 1].positionMs : phone.endMs;
			phone.durationMs = nextPos - phone.positionMs;
			const bool nextOverlapped = (i + 1 < curPhones.size()) &&
					curPhones[i + 1].overlapped && curPhones[i + 1].crossfade;
			const double fadeIn = (phone.crossfade && phone.overlapped) ? phone.overlapMs : 5.0;
			const double fadeOut = nextOverlapped ? phone.tailOverlapMs : 35.0;
			const double p0x = -phone.preutterMs;
			// OU: p1.X = max(p0+5, p0+fadeIn+attackDelta) (5 ms attack floor)
			const double p1x = std::max(p0x + 5.0, p0x + fadeIn + phone.atkDelta);
			const double p2x = std::max(0.0, p1x);
			const double p4x = phone.durationMs - phone.tailIntrudeMs + phone.tailOverlapMs;
			const double p3x = std::max(p2x, p4x - fadeOut - phone.relDelta);
			// OU envelope Y: p1 = atk*vol/100, p2 = vol, p3 = vol*(1-dec/100)
			phone.envelope[0][0] = p0x; phone.envelope[0][1] = 0;
			phone.envelope[1][0] = p1x; phone.envelope[1][1] = phone.atk * phone.volume / 100.0;
			phone.envelope[2][0] = p2x; phone.envelope[2][1] = phone.volume;
			phone.envelope[3][0] = p3x; phone.envelope[3][1] = phone.volume * (1.0 - phone.dec / 100.0);
			phone.envelope[4][0] = p4x; phone.envelope[4][1] = 0;
		}
		phrase.endMs = curPhones.last().positionMs + curPhones.last().envelope[4][0];
		for (size_t phi = 0; phi < curPhones.size(); ++phi)
		{
			const auto& ph = curPhones[phi];
			PhonemeInfo info;
			info.alias = ph.entry.alias;
			info.note = ph.sourceNote;
			info.overrideIndex = ph.phoneIndex;
			const double stretchI = phoneStretch(ph.velocity);
			info.autoPreutterMs = ph.entry.preutteranceMs * stretchI;
			info.autoOverlapMs = ph.entry.overlapMs * stretchI;
			info.preutterMs = ph.preutterMs;
			info.fadeInMs = (ph.crossfade && ph.overlapped) ? ph.overlapMs : 5.0;
			const bool nextOv = phi + 1 < curPhones.size() &&
					curPhones[phi + 1].overlapped && curPhones[phi + 1].crossfade;
			info.fadeOutMs = nextOv ? ph.tailOverlapMs : 35.0;
			info.wavPath = ph.entry.wavPath;
			info.startTick = tempoMap.msToTick(ph.positionMs);
			for (int e = 0; e < 5; ++e)
			{
				info.envelopeTicks[e] = tempoMap.msToTick(ph.positionMs + ph.envelope[e][0]) - info.startTick;
				info.envelopeY[e] = ph.envelope[e][1];
			}
			snapshot->phonemes.push_back(info);
		}
		phrase.phones = curPhones;
		QString key = m_bankFolder + QLatin1Char('|') + QString::number(m_engineMode) +
				QLatin1Char('|') + m_externalResampler + QLatin1Char('|') + m_resamplerFlags +
				QLatin1Char('|') + QString::number(m_phonemizer) + QLatin1Char('|') +
				QString::number(m_portamentoMode);
		for (const auto& ph : phrase.phones)
		{
			// Position relative to the phrase start: moving an intact
			// passage must not invalidate its cached audio.
			key += QLatin1Char('|') + ph.entry.wavPath + QLatin1Char(':') +
					QString::number(ph.tone) + QLatin1Char(':') +
					QString::number((int)std::lround(ph.positionMs - phrase.startMs)) + QLatin1Char(':') +
					QString::number((int)std::lround(ph.durationMs)) + QLatin1Char(':') +
					QString::number(ph.velocity) + QLatin1Char(':') +
					QString::number((int)std::lround(ph.volume)) + QLatin1Char(':') +
					QString::number((int)std::lround(ph.atk)) + QLatin1Char(':') +
					QString::number((int)std::lround(ph.dec)) + QLatin1Char(':') +
					QString::number((int)std::lround(ph.modulation)) + QLatin1Char(':') +
					QString::number((int)std::lround(ph.modp)) + QLatin1Char(':') +
					QString::number(ph.flagG) + QLatin1Char(',') +
					QString::number(ph.flagP) + QLatin1Char(',') +
					QString::number(ph.flagB) + QLatin1Char(',') +
					QString::number(ph.flagH) + QLatin1Char(':') +
					(ph.direct ? QStringLiteral("1") : QStringLiteral("0")) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.preutterMs)) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.overlapMs)) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.entry.offsetMs)) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.entry.consonantMs)) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.entry.cutoffMs)) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.entry.preutteranceMs)) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.entry.overlapMs)) +
					QLatin1Char(':') + QString::number((int)std::lround(phrase.tempo)) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.tailIntrudeMs)) +
					QLatin1Char(':') + QString::number((int)std::lround(ph.tailOverlapMs));
			for (int e = 0; e < 5; ++e)
				key += QLatin1Char(':') + QString::number((int)std::lround(ph.envelope[e][0])) +
						QLatin1Char(',') + QString::number((int)std::lround(ph.envelope[e][1]));
		}
		for (const auto& n : phrase.notes)
		{
			quint64 h = 0;
			for (int v : n.detuneCents)
				h = h * 131 + static_cast<quint64>(v + 2048);
			key += QLatin1Char('|') + n.lyric + QLatin1Char(':') +
					(n.hasColor ? QStringLiteral("1") : QStringLiteral("0")) + n.color +
					QLatin1Char(':') + QString::number(h) +
					QLatin1Char(':') + QString::number((int)std::lround(n.vibLength)) +
					QLatin1Char(',') + QString::number((int)std::lround(n.vibPeriod)) +
					QLatin1Char(',') + QString::number((int)std::lround(n.vibDepth)) +
					QLatin1Char(',') + QString::number((int)std::lround(n.vibIn)) +
					QLatin1Char(',') + QString::number((int)std::lround(n.vibOut)) +
					QLatin1Char(',') + QString::number((int)std::lround(n.vibShift)) +
					QLatin1Char(',') + QString::number((int)std::lround(n.vibDrift)) +
					QLatin1Char(',') + QString::number((int)std::lround(n.vibVolLink));
		}
		// Part curves affecting this phrase's tick range.
		{
			const double endTick = tempoMap.msToTick(phrase.endMs);
			for (auto cit = m_partCurves.constBegin(); cit != m_partCurves.constEnd(); ++cit)
			{
				for (auto pit = cit.value().lowerBound(phrase.startTick);
						pit != cit.value().constEnd() && pit.key() <= endTick; ++pit)
				{
					key += QLatin1Char('|') + cit.key() + QLatin1Char('@') +
							QString::number(pit.key(), 'f', 0) + QLatin1Char(':') +
							QString::number(pit.value(), 'g', 5);
				}
			}
		}
		phrase.hashKey = key;
		snapshot->phrases.push_back(std::move(phrase));
		curPhones.clear();
		curNotes.clear();
	};
	for (int i = 0; i < tmpPhones.size(); ++i)
	{
		const auto& tp = tmpPhones[i];
		const auto& sn = notes[tp.noteIndex];
		if (!tp.valid)
		{
			// OU keeps error notes in the phrase note list for pitch
			// purposes even though they emit no phoneme.
			if (!tp.isPreC && !tp.isTrailingVc && !tp.noNotes)
			{
				PhonemeInfo errInfo;
				errInfo.alias = sn.lyric;
				errInfo.startTick = tempoMap.msToTick(sn.startMs);
				errInfo.note = flat[tp.noteIndex].note;
				errInfo.error = true;
				errInfo.errorText = tr("Oto not found for \"%1\".").arg(sn.lyric);
				errorPhonemes.push_back(errInfo);
				if (!curNotes.isEmpty() && sn.startMs > curNotes.last().endMs + 0.5)
					flushPhrase();
				for (int k = tp.noteIndex; k <= tp.lastIndex; ++k)
					curNotes.push_back(notes[k]);
			}
			continue;
		}
		if (!tp.isPreC && !tp.isTrailingVc && !tp.noNotes && !curNotes.isEmpty() &&
				sn.startMs > curNotes.last().endMs + 0.5)
			flushPhrase();
		PhrasePhone phone;
		phone.entry = tp.entry;
		phone.transition = tp.transition;
		phone.tone = sn.pitch;
		phone.velocity = (tp.isPreC || tp.isTrailingVc) ? 100
				: (sn.exprVel >= 0
						? std::clamp((int)std::lround(sn.exprVel), 0, 200) : sn.velocity);
		phone.volume = tp.vol;
		phone.atk = tp.atk;
		phone.dec = tp.dec;
		phone.modulation = (tp.isPreC || tp.isTrailingVc) ? 0 : sn.exprMod;
		phone.modp = (tp.isPreC || tp.isTrailingVc) ? 0 : sn.exprModp;
		phone.flagG = (tp.isPreC || tp.isTrailingVc) ? 0 : sn.exprGen;
		phone.flagB = (tp.isPreC || tp.isTrailingVc) ? 0 : sn.exprBre;
		phone.flagH = (tp.isPreC || tp.isTrailingVc) ? 0 : sn.exprLpf;
		phone.flagP = tp.isPreC && m_bank.presampCFlags() == QStringLiteral("p0") ? 0
				: (tp.isTrailingVc ? 86
						: (sn.exprNorm >= 0 ? (int)std::lround(sn.exprNorm) : 86));
		// VOCALOID4 trailing VC: direct overlay of the recorded
		// transition (WORLD smears the consonant transient away);
		// other strategies keep the proven synth path.
		phone.direct = tp.isTrailingVc ? (tp.effPhon == 5)
				: (tp.isPreC ? false : sn.direct);
		phone.crossfade = tp.crossfade;
		phone.isPreC = tp.isPreC;
		phone.noNotes = tp.noNotes;
		phone.phoneIndex = tp.isPreC ? 2 : tp.isTrailingVc ? 1 : tp.phoneIndex;
		phone.isTrailingVc = tp.isTrailingVc;
		phone.atkDelta = tp.atkDelta;
		phone.relDelta = tp.relDelta;
		phone.sourceNote = flat[tp.noteIndex].note;
		phone.positionMs = tp.hasCustomPos ? tp.customPosMs
				: sn.startMs + sn.ovrOffsetTicks[tp.isTrailingVc ? 1 : tp.isPreC ? 2 : 0] *
						tempoMap.msPerUstTickAt(flat[tp.noteIndex].posTick);
		phone.endMs = notes[tp.lastIndex].endMs;
		phone.preutterMs = tp.preutterMs;
		phone.overlapMs = tp.overlapMs;
		phone.tailIntrudeMs = tp.tailIntrudeMs;
		phone.tailOverlapMs = tp.tailOverlapMs;
		phone.overlapped = tp.overlapped;
		if (curPhones.isEmpty())
			curPhraseTempo = tempoMap.bpmAt(flat[tp.noteIndex].posTick);
		curPhones.push_back(phone);
		if (!tp.isPreC && !tp.isTrailingVc && !tp.noNotes)
		{
			for (int k = tp.noteIndex; k <= tp.lastIndex; ++k)
				curNotes.push_back(notes[k]);
		}
	}
	flushPhrase();
	for (const auto& e : errorPhonemes)
		snapshot->phonemes.push_back(e);
	std::sort(snapshot->phonemes.begin(), snapshot->phonemes.end(),
			[](const PhonemeInfo& a, const PhonemeInfo& b) { return a.startTick < b.startTick; });

	if (!errorPhonemes.isEmpty())
	{
		QStringList distinctErrors;
		for (const auto& e : errorPhonemes)
			if (!distinctErrors.contains(e.alias))
				distinctErrors.append(e.alias);
		qWarning("[UTAU] snapshot: %d note(s) have no oto (lyrics: %s)",
				(int)errorPhonemes.size(),
				qPrintable(distinctErrors.mid(0, 12).join(QStringLiteral(", "))));
	}
	qWarning("[UTAU] snapshot rebuilt: %d phrase(s), first start %.1f ms (%lld ms, engine=%d ext='%s')",
			(int)snapshot->phrases.size(),
			snapshot->phrases.isEmpty() ? -1.0 : snapshot->phrases.first().startMs,
			(long long)rebuildTimer.elapsed(), m_engineMode,
			qPrintable(m_externalResampler));
	{
		std::lock_guard<std::mutex> lock(m_snapshotMutex);
		m_snapshot = snapshot;
		m_phonemeTimeline = snapshot->phonemes;
	}
	{
		std::lock_guard<std::mutex> lock(m_workerMutex);
		m_queuedVersion = ++m_snapshotVersion;
	}
	m_workerCv.notify_all();
}

// --- Rendering -------------------------------------------------------------
std::shared_ptr<UtauInstrument::PhraseAudio> UtauInstrument::renderPhraseWorldline(const Phrase& phrase)
{
	auto audio = std::make_shared<PhraseAudio>();
	audio->startMs = phrase.startMs;
	int outFs = 0;

	// Disk cache (OU caches wdl-v1-{phrase.hash}.wav): keyed by the
	// phrase content hash, stores the pre-direct-overlay mono synth.
	const QString diskCachePath = QDir(QStandardPaths::writableLocation(
			QStandardPaths::CacheLocation) + QStringLiteral("/lmms-utau/phrases")).filePath(
			QString::fromLatin1(QCryptographicHash::hash(phrase.hashKey.toUtf8(),
					QCryptographicHash::Sha1).toHex()) + QStringLiteral(".bin"));
	std::vector<double> renderedMono;
	bool diskHit = false;
	static std::mutex diskCacheMutex;
	{
		std::lock_guard<std::mutex> cacheLock(diskCacheMutex);
		QFile cacheFile(diskCachePath);
		if (cacheFile.open(QIODevice::ReadOnly))
		{
			QDataStream in(&cacheFile);
			char magic[8] = {};
			qint32 rate = 0, count = 0;
			in.readRawData(magic, 8);
			in >> rate >> count;
			if (std::string(magic, 8) == "LMMSUTAU" && rate > 0 && count > 0 &&
					count < 400000000)
			{
				std::vector<float> buf((size_t)count);
				if (in.readRawData(reinterpret_cast<char*>(buf.data()),
						(int)(count * sizeof(float))) == count * (qint64)sizeof(float))
				{
					renderedMono.assign(buf.begin(), buf.end());
					outFs = rate;
					diskHit = true;
				}
			}
		}
	}

	try
	{
		// WORLD analysis/synthesis is not thread-safe: serialize
		// cache-miss renders (export inline + background worker can
		// otherwise synth the same cold phrase concurrently).
		std::lock_guard<std::mutex> synthLock(Engine::utauSynthMutex());
		worldline::PhraseSynth synth;
		if (!diskHit)
		{
		for (const auto& phone : phrase.phones)
		{
			auto buffer = m_bank.bufferFor(phone.entry);
			if (!buffer || buffer->size() == 0)
				continue;
			if (outFs == 0)
				outFs = buffer->sampleRate();
			std::vector<double> mono;
			mono.reserve(buffer->size());
			for (size_t i = 0; i < buffer->size(); ++i)
			{
				const auto& frame = buffer->data()[i];
				mono.push_back((frame[0] + frame[1]) * 0.5);
			}
			std::string frqData;
			{
				const int dot = phone.entry.wavPath.lastIndexOf('.');
				if (dot > 0)
				{
					const QString frqPath = phone.entry.wavPath.left(dot) + "_" +
							phone.entry.wavPath.mid(dot + 1) + ".frq";
					QFile frqFile(frqPath);
					if (frqFile.open(QIODevice::ReadOnly))
					{
						const QByteArray bytes = frqFile.readAll();
						frqData.assign(bytes.constData(), bytes.size());
					}
				}
			}
			const double stretch = phoneStretch(phone.velocity);
			const double skipOverMs = std::max(0.0, phone.entry.preutteranceMs * stretch - phone.preutterMs);
			const double durCorrection = phone.preutterMs - phone.tailIntrudeMs + phone.tailOverlapMs;
			double durRequired = phone.durationMs + durCorrection + skipOverMs;
			durRequired = std::max(durRequired, phone.entry.consonantMs);
			durRequired = std::ceil(durRequired / 50.0 + 0.5) * 50.0;

			// Per-phoneme pitch bend (cents rel. tone, 5-tick samples).
			const double pitchLeadingMs = phone.entry.preutteranceMs * stretch;
			const double intervalMs = 5.0 * 60000.0 / (phrase.tempo * 480.0);
			const double pitchCountMs = (phone.positionMs + phone.envelope[4][0]) -
					(phone.positionMs - pitchLeadingMs);
			const int pitchCount = std::max(0, (int)std::ceil(
					pitchCountMs * phrase.tempo / 60000.0 * 480.0 / 5.0));
			std::vector<int> bend(pitchCount, 0);
			for (int i = 0; i < pitchCount; ++i)
			{
				const double sampleMs = phone.positionMs - pitchLeadingMs + i * intervalMs;
				bend[i] = std::clamp((int)std::lround(
						pitchCentsAt(phrase, sampleMs) - phone.tone * 100.0), -2048, 2047);
			}

			SynthRequest request{};
			request.sample_fs = buffer->sampleRate();
			request.sample_length = static_cast<int32_t>(mono.size());
			request.sample = mono.data();
			request.frq_length = static_cast<int32_t>(frqData.size());
			request.frq = frqData.data();
			request.tone = phone.tone;
			request.con_vel = phone.velocity;
			request.offset = phone.entry.offsetMs;
			request.required_length = durRequired;
			request.consonant = phone.entry.consonantMs;
			request.cut_off = phone.entry.cutoffMs;
			{
				// Never play past the decoded buffer (some banks
				// overstate segment durations; worldline Trim OOBs).
				const double bufDurMs = (double)buffer->size() * 1000.0
						/ std::max(1, (int)buffer->sampleRate());
				request.offset = std::clamp(request.offset, 0.0, std::max(0.0, bufDurMs - 10.0));
				const double availMs = bufDurMs - request.offset;
				if (request.cut_off < 0)
					request.cut_off = -std::clamp(-request.cut_off, 10.0, std::max(10.0, availMs - 10.0));
				request.consonant = std::clamp(request.consonant, 1.0, std::max(1.0, availMs * 0.95));
			}
			// OU: volume = VOL (0 for direct phones), modulation = MOD*0.01,
			// flag_g = GEN expression, flag_P = NORM expression (default 86).
			request.volume = phone.direct ? 0.0 : phone.volume;
			request.modulation = phone.modulation / 100.0;
			request.tempo = phrase.tempo;
			request.flag_g = phone.flagG;
			request.flag_P = phone.flagP;
			request.flag_Mv = 100;
			if (!bend.empty())
			{
				request.pitch_bend_length = static_cast<int32_t>(bend.size());
				request.pitch_bend = bend.data();
			}
			const double posRelMs = (phone.positionMs - phone.preutterMs) - phrase.startMs;
			const double lengthMs = phone.envelope[4][0] - phone.envelope[0][0];
			const double fadeInMs = phone.envelope[1][0] - phone.envelope[0][0];
			const double fadeOutMs = phone.envelope[4][0] - phone.envelope[3][0];
			synth.AddRequest(request, posRelMs, skipOverMs, lengthMs, fadeInMs, fadeOutMs, nullptr);
		}
		if (outFs == 0)
			return nullptr;
		const int frames = (int)std::ceil((phrase.endMs - phrase.startMs) / 10.0);
		std::vector<double> f0(frames), gender(frames, 0.5), tension(frames, 0.5),
				breathiness(frames, 0.5), voicing(frames, 1.0);
		QMap<QString, QMap<double, double>> curvesCopy;
		{
			std::lock_guard<std::mutex> lock(m_cacheMutex);
			for (const char* ab : {"genc", "brec", "tenc", "voic"})
			{
				const auto cit = m_partCurves.constFind(QString::fromLatin1(ab));
				if (cit != m_partCurves.constEnd())
					curvesCopy.insert(QString::fromLatin1(ab), cit.value());
			}
		}
		auto sampleCurve = [&curvesCopy](const QString& abbr, double tick, double def) {
			const auto cit = curvesCopy.constFind(abbr);
			if (cit == curvesCopy.constEnd() || cit->isEmpty())
				return def;
			const auto& curve = cit.value();
			if (tick < curve.firstKey() || tick > curve.lastKey())
				return def;
			auto it = curve.upperBound(tick);
			if (it == curve.constBegin())
				return it.value();
			--it;
			if (it.key() == tick)
				return it.value();
			auto nx = std::next(it);
			if (nx == curve.constEnd())
				return def;
			const double span = nx.key() - it.key();
			if (span <= 0)
				return it.value();
			return it.value() + (nx.value() - it.value()) * (tick - it.key()) / span;
		};
		for (int i = 0; i < frames; ++i)
		{
			const double absMs = phrase.startMs + i * 10.0;
			const double cents = pitchCentsAt(phrase, absMs);
			f0[i] = 440.0 * std::pow(2.0, (cents / 100.0 - 69.0) / 12.0);
			if (!m_partCurves.isEmpty() && phrase.msPerTick > 0)
			{
				const double tick = phrase.startTick + (absMs - phrase.startMs) / phrase.msPerTick;
				gender[i] = 0.5 + 0.005 * sampleCurve(QStringLiteral("genc"), tick, 0);
				tension[i] = 0.5 + 0.005 * sampleCurve(QStringLiteral("tenc"), tick, 0);
				breathiness[i] = 0.5 + 0.005 * sampleCurve(QStringLiteral("brec"), tick, 0);
				voicing[i] = std::clamp(0.01 * sampleCurve(QStringLiteral("voic"), tick, 100), 0.0, 1.0);
			}
		}
		synth.SetCurves(f0.data(), gender.data(), tension.data(), breathiness.data(),
				voicing.data(), frames, nullptr);
		renderedMono = synth.Synth(nullptr);
		if (renderedMono.empty())
		{
			qWarning("[UTAU] worldline phrase synth returned no audio");
			return nullptr;
		}
		} // if (!diskHit)
		if (!diskHit)
		{
			std::lock_guard<std::mutex> cacheLock(diskCacheMutex);
			QDir().mkpath(QFileInfo(diskCachePath).absolutePath());
			QFile cacheFile(diskCachePath);
			if (cacheFile.open(QIODevice::WriteOnly))
			{
				QDataStream out(&cacheFile);
				out.writeRawData("LMMSUTAU", 8);
				out << (qint32)outFs << (qint32)renderedMono.size();
				std::vector<float> buf(renderedMono.begin(), renderedMono.end());
				out.writeRawData(reinterpret_cast<const char*>(buf.data()),
						(int)(buf.size() * sizeof(float)));
			}
		}
		audio->samples = toEngineStereo(renderedMono, outFs);

		// Direct phones (DIR expression): OU zeroes their synth volume
		// (done above) and overlays the raw oto samples with the phone
		// envelope. Place them with the same geometry as the concat
		// path: slice sample 0 at position - preutter*stretch.
		auto envelopeGain = [](const PhrasePhone& phone, double tRelMs) {
			const auto& e = phone.envelope;
			if (tRelMs <= e[0][0])
				return e[0][1] / 100.0;
			for (int i = 1; i < 5; ++i)
			{
				if (tRelMs <= e[i][0])
				{
					const double x0 = e[i - 1][0], y0 = e[i - 1][1];
					const double x1 = e[i][0], y1 = e[i][1];
					if (x1 <= x0)
						return y1 / 100.0;
					return (y0 + (y1 - y0) * (tRelMs - x0) / (x1 - x0)) / 100.0;
				}
			}
			return e[4][1] / 100.0;
		};
		const double engineRate = getSampleRate();
		for (const auto& phone : phrase.phones)
		{
			if (!phone.direct)
				continue;
			auto buffer = m_bank.bufferFor(phone.entry);
			if (!buffer || buffer->size() == 0)
				continue;
			const double stretch = phoneStretch(phone.velocity);
			const double pitchLeadingMs = phone.entry.preutteranceMs * stretch;
			const double sliceStartMs = phone.positionMs - pitchLeadingMs;
			const double bufRate = buffer->sampleRate();
			const double durMs = phone.envelope[4][0] + pitchLeadingMs;
			const long long outFrames = std::llround(durMs * engineRate / 1000.0);
			for (long long f = 0; f < outFrames; ++f)
			{
				const double tMs = sliceStartMs + (double)f * 1000.0 / engineRate;
				const long long idx = std::llround((tMs - phrase.startMs) * engineRate / 1000.0);
				if (idx < 0 || idx >= (long long)audio->samples.size())
					continue;
				const double srcMs = phone.entry.offsetMs + (tMs - sliceStartMs);
				const double srcPos = srcMs * bufRate / 1000.0;
				const size_t si = (size_t)srcPos;
				if (si + 1 >= buffer->size())
					continue;
				const double frac = srcPos - (double)si;
				const double s0 = (buffer->data()[si][0] + buffer->data()[si][1]) * 0.5;
				const double s1 = (buffer->data()[si + 1][0] + buffer->data()[si + 1][1]) * 0.5;
				const double gain = envelopeGain(phone, tMs - phone.positionMs);
				const float s = (float)((s0 * (1.0 - frac) + s1 * frac) * gain);
				audio->samples[(size_t)idx][0] += s;
				audio->samples[(size_t)idx][1] += s;
			}
		}
	}
	catch (...)
	{
		qWarning("[UTAU] worldline phrase render failed");
		return nullptr;
	}
	return audio;
}

bool UtauInstrument::renderPhoneExternal(const PhrasePhone& phone, const Phrase& phrase,
		std::vector<SampleFrame>& sliceOut)
{
	const QString exe = PathUtil::toAbsolute(m_externalResampler);
	if (m_externalResampler.isEmpty() || !QFileInfo::exists(exe))
		return false;
	const double stretch = phoneStretch(phone.velocity);
	const double skipOverMs = std::max(0.0, phone.entry.preutteranceMs * stretch - phone.preutterMs);
	const double durCorrection = phone.preutterMs - phone.tailIntrudeMs + phone.tailOverlapMs;
	double durRequired = phone.durationMs + durCorrection + skipOverMs;
	durRequired = std::max(durRequired, phone.entry.consonantMs);
	durRequired = std::ceil(durRequired / 50.0 + 0.5) * 50.0;

	const double pitchLeadingMs = phone.entry.preutteranceMs * stretch;
	const double intervalMs = 5.0 * 60000.0 / (phrase.tempo * 480.0);
	const double pitchCountMs = (phone.positionMs + phone.envelope[4][0]) -
			(phone.positionMs - pitchLeadingMs);
	const int pitchCount = std::max(0, (int)std::ceil(
			pitchCountMs * phrase.tempo / 60000.0 * 480.0 / 5.0));
	std::vector<int> bend(pitchCount, 0);
	for (int i = 0; i < pitchCount; ++i)
	{
		const double sampleMs = phone.positionMs - pitchLeadingMs + i * intervalMs;
		bend[i] = std::clamp((int)std::lround(pitchCentsAt(phrase, sampleMs) - phone.tone * 100.0),
				-2048, 2047);
	}

	static const char* toneNames[] = {"C", "C#", "D", "D#", "E", "F",
			"F#", "G", "G#", "A", "A#", "B"};
	const QString toneName = QString::fromLatin1(toneNames[phone.tone % 12]) +
			QString::number(phone.tone / 12 - 1);
	auto num = [](double v) { return QLocale::c().toString(v, 'g', 10); };

	auto encodeInt12 = [](const std::vector<int>& data) {
		static const char* alphabet =
				"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		QString out;
		QString last;
		int dups = 0;
		for (int dval : data)
		{
			int v = dval < 0 ? dval + 4096 : dval;
			v &= 0xFFF;
			QString b;
			b.append(QChar::fromLatin1(alphabet[(v >> 6) & 0x3F]));
			b.append(QChar::fromLatin1(alphabet[v & 0x3F]));
			if (b == last)
			{
				++dups;
			}
			else if (dups == 0)
			{
				out += b;
			}
			else
			{
				out += QLatin1Char('#') + QString::number(dups) + QLatin1Char('#') + b;
				dups = 0;
			}
			last = b;
		}
		if (dups != 0)
			out += QLatin1Char('#') + QString::number(dups) + QLatin1Char('#');
		return out;
	};

	const QDir cacheDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) +
			QStringLiteral("/lmms-utau"));
	cacheDir.mkpath(QStringLiteral("."));
	const QString outPath = cacheDir.filePath(QStringLiteral("resamp_") +
			QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".wav"));

	// VOCALOID4 segments live packed in .ddb (no WAV file exists to
	// hand the resampler): materialize the decoded segment to a
	// temp WAV and pass that path instead of the pseudo-path.
	QString inputPath = phone.entry.wavPath;
	QString tempInPath;
	if (phone.entry.segOffset >= 0)
	{
		auto segBuffer = m_bank.bufferFor(phone.entry);
		if (!segBuffer || segBuffer->size() == 0)
			return false;
		tempInPath = cacheDir.filePath(QStringLiteral("resamp_in_") +
				QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".wav"));
		QFile waveFile(tempInPath);
		if (!waveFile.open(QIODevice::WriteOnly))
			return false;
		const int rate = std::max(1, (int)segBuffer->sampleRate());
		const quint32 dataBytes = static_cast<quint32>(segBuffer->size() * 2 * 2);
		auto putU32 = [&waveFile](quint32 v) {
			const char b[4] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF),
				static_cast<char>((v >> 16) & 0xFF), static_cast<char>((v >> 24) & 0xFF)};
			waveFile.write(b, 4);
		};
		auto putU16 = [&waveFile](quint16 v) {
			const char b[2] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF)};
			waveFile.write(b, 2);
		};
		waveFile.write("RIFF", 4); putU32(36 + dataBytes); waveFile.write("WAVE", 4);
		waveFile.write("fmt ", 4); putU32(16); putU16(1); putU16(2);
		putU32(static_cast<quint32>(rate)); putU32(static_cast<quint32>(rate * 4));
		putU16(4); putU16(16);
		waveFile.write("data", 4); putU32(dataBytes);
		QByteArray pcm;
		pcm.reserve(static_cast<int>(segBuffer->size() * 4));
		for (size_t i = 0; i < segBuffer->size(); ++i)
			for (int chn = 0; chn < 2; ++chn)
			{
				const qint16 v = static_cast<qint16>(std::clamp(
						segBuffer->data()[i][chn] * 32767.0f, -32767.0f, 32767.0f));
				pcm.append(static_cast<char>(v & 0xFF));
				pcm.append(static_cast<char>((v >> 8) & 0xFF));
			}
		waveFile.write(pcm);
		waveFile.close();
		inputPath = tempInPath;
	}

	// Per-phoneme flag string from expressions (OU GetResamplerFlags:
	// flag letter + signed value), then the user/global flags string.
	QString exprFlags;
	if (phone.flagG != 0)
		exprFlags += QStringLiteral("g%1").arg(phone.flagG);
	if (phone.flagB != 0)
		exprFlags += QStringLiteral("B%1").arg(phone.flagB);
	if (phone.flagH != 0)
		exprFlags += QStringLiteral("H%1").arg(phone.flagH);
	exprFlags += QStringLiteral("P%1").arg(phone.flagP);

	QStringList args;
	args << inputPath << outPath << toneName << QString::number(phone.velocity)
			<< exprFlags + m_resamplerFlags << num(phone.entry.offsetMs) << num(durRequired)
			<< num(phone.entry.consonantMs) << num(phone.entry.cutoffMs)
			<< QString::number((int)std::lround(phone.volume))
			<< QString::number((int)std::lround(phone.modulation))
			<< QLatin1Char('!') + num(phrase.tempo) << encodeInt12(bend);

	QProcess process;
	process.setProgram(exe);
	process.setArguments(args);
	process.start();
	if (!process.waitForFinished(15000))
	{
		process.kill();
		qWarning("[UTAU] external resampler timed out: %s", qPrintable(exe));
		QFile::remove(outPath);
		if (!tempInPath.isEmpty())
			QFile::remove(tempInPath);
		return false;
	}
	if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0)
	{
		qWarning("[UTAU] external resampler %s failed (exit %d)", qPrintable(exe),
				process.exitCode());
		QFile::remove(outPath);
		if (!tempInPath.isEmpty())
			QFile::remove(tempInPath);
		return false;
	}
	auto outBuffer = SampleBuffer::fromFile(outPath);
	QFile::remove(outPath);
	if (!tempInPath.isEmpty())
		QFile::remove(tempInPath);
	if (!outBuffer || outBuffer->size() == 0)
		return false;
	std::vector<double> mono;
	mono.reserve(outBuffer->size());
	for (size_t i = 0; i < outBuffer->size(); ++i)
	{
		const auto& frame = outBuffer->data()[i];
		mono.push_back((frame[0] + frame[1]) * 0.5);
	}
	sliceOut = toEngineStereo(mono, outBuffer->sampleRate());
	double slicePeak = 0.0;
	for (double v : mono)
		slicePeak = std::max(slicePeak, std::abs(v));
	if (slicePeak == 0.0)
		qWarning("[UTAU] external resampler produced silence for '%s' (tone %s) - falling back",
				qPrintable(phone.entry.wavPath), qPrintable(toneName));
	return !sliceOut.empty() && slicePeak > 0.0;
}

bool UtauInstrument::renderPhoneSimple(const PhrasePhone& phone, std::vector<SampleFrame>& sliceOut,
		size_t* loopStartOut, size_t* loopEndOut)
{
	auto buffer = m_bank.bufferFor(phone.entry);
	if (!buffer || buffer->size() == 0)
		return false;
	Sample sample(buffer);
	sample.setFrequency(DefaultBaseFreq);
	const double rate = static_cast<double>(buffer->sampleRate());
	const int totalFrames = static_cast<int>(buffer->size());
	auto msToFrames = [rate](double ms) { return (int)std::lround(ms * rate / 1000.0); };
	const int startFrame = std::clamp(msToFrames(phone.entry.offsetMs), 0, totalFrames - 1);
	int endFrame;
	if (phone.entry.cutoffMs < 0)
		endFrame = std::clamp(msToFrames(phone.entry.offsetMs - phone.entry.cutoffMs),
				startFrame + 1, totalFrames);
	else
		endFrame = std::clamp(totalFrames - msToFrames(phone.entry.cutoffMs),
				startFrame + 1, totalFrames);
	int loopStartFrame = std::clamp(
			msToFrames(phone.entry.offsetMs + phone.entry.consonantMs), startFrame, endFrame - 1);
	if (loopStartFrame <= startFrame)
		loopStartFrame = startFrame + (endFrame - startFrame) / 2;
	sample.setAllPointFrames(startFrame, endFrame, loopStartFrame, endFrame);

	const double stretch = phoneStretch(phone.velocity);
	const double skipOverMs = std::max(0.0, phone.entry.preutteranceMs * stretch - phone.preutterMs);
	const double durCorrection = phone.preutterMs - phone.tailIntrudeMs + phone.tailOverlapMs;
	double durRequired = phone.durationMs + durCorrection + skipOverMs;
	durRequired = std::max(durRequired, phone.entry.consonantMs);
	durRequired = std::ceil(durRequired / 50.0 + 0.5) * 50.0;

	const size_t frames = (size_t)std::max(1.0, (double)std::lround(durRequired * getSampleRate() / 1000.0));
	sliceOut.assign(frames, SampleFrame());
	Sample::PlaybackState state;
	state.setFrameIndex(startFrame);
	const double ratio = std::pow(2.0, static_cast<double>(phone.entry.nominalPitch - phone.tone) / 12.0);
	sample.play(sliceOut.data(), &state, frames, Sample::Loop::On, ratio);
	if (loopStartOut || loopEndOut)
	{
		// Oto loop points in slice frames (same conversion as preview).
		const double conv = (getSampleRate() / rate) * ratio;
		const size_t ls = (size_t)std::lround((loopStartFrame - startFrame) * conv);
		const size_t le = (size_t)std::lround((endFrame - startFrame) * conv);
		if (loopStartOut)
			*loopStartOut = ls;
		if (loopEndOut)
			*loopEndOut = std::min(le, sliceOut.size());
	}
	return true;
}

std::shared_ptr<UtauInstrument::PhraseAudio> UtauInstrument::renderPhraseConcat(const Phrase& phrase)
{
	auto audio = std::make_shared<PhraseAudio>();
	audio->startMs = phrase.startMs;
	const double engineRate = getSampleRate();
	const size_t totalFrames = (size_t)std::max(1.0,
			(double)std::lround((phrase.endMs - phrase.startMs) * engineRate / 1000.0));
	audio->samples.assign(totalFrames, SampleFrame());

	auto envelopeGain = [](const PhrasePhone& phone, double tRelMs) {
		const auto& e = phone.envelope;
		if (tRelMs <= e[0][0])
			return e[0][1] / 100.0;
		for (int i = 1; i < 5; ++i)
		{
			if (tRelMs <= e[i][0])
			{
				const double x0 = e[i - 1][0], y0 = e[i - 1][1];
				const double x1 = e[i][0], y1 = e[i][1];
				if (x1 <= x0)
					return y1 / 100.0;
				return (y0 + (y1 - y0) * (tRelMs - x0) / (x1 - x0)) / 100.0;
			}
		}
		return e[4][1] / 100.0;
	};

	// Collect envelope-applied segments first so placement can be
	// convergence-corrected (OU SharpWavtool phase compensation)
	// before mixing.
	struct Segment
	{
		std::vector<SampleFrame> samples; // envelope already applied
		long long startIdx = 0;
		long long correction = 0;
		const PhrasePhone* phone = nullptr;
	};
	std::vector<Segment> segments;
	for (const auto& phone : phrase.phones)
	{
		std::vector<SampleFrame> slice;
		bool ok = false;
		if (phone.direct)
		{
			// Direct phones bypass the resampler: raw oto slice.
			auto buffer = m_bank.bufferFor(phone.entry);
			if (buffer && buffer->size() > 0)
			{
				const double bufRate = buffer->sampleRate();
				const long long startFrame = std::llround(phone.entry.offsetMs * bufRate / 1000.0);
				long long lenFrames;
				const double totalMs = (double)buffer->size() * 1000.0 / bufRate;
				if (phone.entry.cutoffMs < 0)
					lenFrames = std::llround(-phone.entry.cutoffMs * bufRate / 1000.0);
				else
					lenFrames = std::llround((totalMs - phone.entry.offsetMs - phone.entry.cutoffMs) * bufRate / 1000.0);
				lenFrames = std::clamp(lenFrames, 0LL, (long long)buffer->size() - startFrame);
				std::vector<double> mono;
				mono.reserve((size_t)std::max(0LL, lenFrames));
				for (long long i = 0; i < lenFrames; ++i)
				{
					const auto& fr = buffer->data()[(size_t)(startFrame + i)];
					mono.push_back((fr[0] + fr[1]) * 0.5);
				}
				slice = toEngineStereo(mono, (int)bufRate);
				ok = !slice.empty();
			}
		}
		else if (m_engineMode == 2)
		{
			ok = renderPhoneExternal(phone, phrase, slice);
			if (!ok)
			{
				// Resampler failed/silent: fall back to the simple
				// slice so the note still sounds (at constant
				// pitch) instead of disappearing entirely.
				ok = renderPhoneSimple(phone, slice, nullptr, nullptr);
			}
		}
		else
		{
			size_t loopStartIdx = 0, loopEndIdx = 0;
			ok = renderPhoneSimple(phone, slice, &loopStartIdx, &loopEndIdx);
			if (ok && !slice.empty())
			{
				// Simple engine: apply the pitch-bend curve (pitch
				// points + PITD + detune + vibrato, via pitchCentsAt)
				// by varispeed-warping the constant-ratio slice.
				// Worldline gets this via its f0 curve and external
				// resamplers via their bend input; simple slices were
				// previously rendered at constant pitch.
				const double warpStretch = phoneStretch(phone.velocity);
				const double warpStartMs = phone.positionMs -
						phone.entry.preutteranceMs * warpStretch;
				std::vector<float> bends(slice.size());
				float maxAbsBend = 0.0f;
				for (size_t i = 0; i < slice.size(); ++i)
				{
					const double tMs = warpStartMs + (double)i * 1000.0 / engineRate;
					const float b = (float)(pitchCentsAt(phrase, tMs) - phone.tone * 100.0);
					bends[i] = b;
					maxAbsBend = std::max(maxAbsBend, std::abs(b));
				}
				if (maxAbsBend > 1.0f)
				{
					std::vector<SampleFrame> warped(slice.size());
					const size_t loopRegionLen =
							loopEndIdx > loopStartIdx ? loopEndIdx - loopStartIdx : 0;
					double pos = 0.0;
					for (size_t i = 0; i < slice.size(); ++i)
					{
						if (pos >= (double)slice.size() && loopRegionLen > 0)
							pos = (double)loopStartIdx +
									std::fmod(pos - (double)loopStartIdx,
											(double)loopRegionLen);
						const size_t i0 = std::min((size_t)pos, slice.size() - 1);
						const size_t i1 = std::min(i0 + 1, slice.size() - 1);
						const float frac = (float)(pos - (double)i0);
						warped[i][0] = slice[i0][0] * (1.0f - frac) + slice[i1][0] * frac;
						warped[i][1] = slice[i0][1] * (1.0f - frac) + slice[i1][1] * frac;
						pos += std::pow(2.0, (double)bends[i] / 1200.0);
						if (pos >= (double)slice.size() && loopRegionLen == 0)
							pos = (double)slice.size() - 1;
					}
					slice = std::move(warped);
				}
			}
		}
		if (!ok || slice.empty())
			continue;
		const double stretch = phoneStretch(phone.velocity);
		// OU SharpWavtool geometry: slice sample `skipOver` lands at
		// position-preutter, so slice sample 0 sits at
		// position - preutter*stretch (pitch leading). Samples before
		// the envelope p0 get zero gain, discarding the skip region
		// exactly like OU (the old +skipOver placement shifted every
		// overlapped phone late by 2*skipOver).
		const double sliceStartMs = phone.positionMs - phone.entry.preutteranceMs * stretch;
		Segment seg;
		seg.phone = &phone;
		seg.samples.resize(slice.size());
		for (size_t i = 0; i < slice.size(); ++i)
		{
			const double tMs = sliceStartMs + (double)i * 1000.0 / engineRate;
			const double gain = envelopeGain(phone, tMs - phone.positionMs);
			seg.samples[i][0] = slice[i][0] * (float)gain;
			seg.samples[i][1] = slice[i][1] * (float)gain;
		}
		seg.startIdx = std::lround((sliceStartMs - phrase.startMs) * engineRate / 1000.0);
		segments.push_back(std::move(seg));
	}
	if (segments.empty())
		return nullptr;

	// Convergence: shift each segment by at most half a period so its
	// head phase aligns with the previous segment's tail in the
	// overlap region (correlation search; OU uses peak-phase math).
	std::vector<double> mixMono(audio->samples.size(), 0.0);
	auto placeSegment = [&](const Segment& seg, bool applyToAudio) {
		for (size_t i = 0; i < seg.samples.size(); ++i)
		{
			const long long idx = seg.startIdx + seg.correction + (long long)i;
			if (idx < 0 || idx >= (long long)audio->samples.size())
				continue;
			if (applyToAudio)
			{
				audio->samples[(size_t)idx][0] += seg.samples[i][0];
				audio->samples[(size_t)idx][1] += seg.samples[i][1];
			}
			mixMono[(size_t)idx] += (seg.samples[i][0] + seg.samples[i][1]) * 0.5;
		}
	};
	for (size_t si = 0; si < segments.size(); ++si)
	{
		auto& seg = segments[si];
		if (si > 0)
		{
			const double cents = pitchCentsAt(phrase, seg.phone->positionMs);
			const double freq = 440.0 * std::pow(2.0, (cents / 100.0 - 69.0) / 12.0);
			if (freq > 20.0)
			{
				const long long period = std::max(2LL, std::llround(engineRate / freq));
				const long long maxLag = period / 2;
				// Overlap span between previous mix end and this segment.
				long long overlapBegin = seg.startIdx;
				long long overlapEnd = seg.startIdx + (long long)seg.samples.size();
				// Previous content ends where mix is nonzero tail region:
				// use the previous segment's placed end as the bound.
				const auto& prev = segments[si - 1];
				overlapEnd = std::min(overlapEnd, prev.startIdx + prev.correction + (long long)prev.samples.size());
				double bestScore = -1e30;
				long long bestLag = 0;
				for (long long lag = (overlapEnd > overlapBegin ? -maxLag : 0);
						lag <= (overlapEnd > overlapBegin ? maxLag : 0); ++lag)
				{
					double score = 0;
					for (long long idx = overlapBegin; idx < overlapEnd; ++idx)
					{
						if (idx < 0 || idx >= (long long)mixMono.size())
							continue;
						const long long sampleIdx = idx - (seg.startIdx + lag);
						if (sampleIdx < 0 || sampleIdx >= (long long)seg.samples.size())
							continue;
						const double s = (seg.samples[(size_t)sampleIdx][0] + seg.samples[(size_t)sampleIdx][1]) * 0.5;
						score += mixMono[(size_t)idx] * s;
					}
					if (score > bestScore)
					{
						bestScore = score;
						bestLag = lag;
					}
				}
				seg.correction = bestLag;
			}
		}
		placeSegment(seg, true);
	}
	return audio;
}

std::shared_ptr<UtauInstrument::PhraseAudio> UtauInstrument::renderPhrase(const Phrase& phrase)
{
	auto audio = (m_engineMode == 0)
			? renderPhraseWorldline(phrase) : renderPhraseConcat(phrase);
	if (!audio || audio->samples.empty())
		return audio;
	// Vibrato volume-link (OU dynamics modulation), applied post-synth.
	const double rate = getSampleRate();
	for (const auto& note : phrase.notes)
	{
		if (note.vibVolLink == 0 || note.vibLength <= 0)
			continue;
		const double durMs = std::max(1.0, note.endMs - note.startMs);
		const long long begin = std::llround((note.startMs - audio->startMs) * rate / 1000.0);
		const long long end = std::llround((note.endMs - audio->startMs) * rate / 1000.0);
		for (long long i = std::max(0LL, begin);
				i < std::min(end, (long long)audio->samples.size()); ++i)
		{
			const double tMs = (double)i * 1000.0 / rate + audio->startMs - note.startMs;
			const double factor = evalVibratoVolFactor(note.vibLength, note.vibPeriod,
					note.vibIn, note.vibOut, note.vibShift, note.vibVolLink, tMs, durMs);
			audio->samples[(size_t)i][0] *= (float)factor;
			audio->samples[(size_t)i][1] *= (float)factor;
		}
	}
	return audio;
}

std::vector<SampleFrame> UtauInstrument::toEngineStereo(const std::vector<double>& mono, int fs) const
{
	std::vector<SampleFrame> out;
	if (mono.empty() || fs <= 0)
		return out;
	const double ratio = getSampleRate() / static_cast<double>(fs);
	const size_t outFrames = (size_t)std::llround(mono.size() * ratio);
	out.resize(outFrames);
	for (size_t i = 0; i < outFrames; ++i)
	{
		const double pos = static_cast<double>(i) / ratio;
		const size_t idx = static_cast<size_t>(pos);
		const double frac = pos - static_cast<double>(idx);
		double s = mono[idx];
		if (idx + 1 < mono.size())
			s = mono[idx] * (1.0 - frac) + mono[idx + 1] * frac;
		out[i] = SampleFrame(static_cast<float>(s), static_cast<float>(s));
	}
	return out;
}

// --- Worker ------------------------------------------------------------------
// Shared render thread pool: phrase renders run in parallel across
// cores (half the logical processors, capped at 8, leaving headroom
// for UI/audio/OS on normal machines). One pool for all tracks, so
// total concurrency stays bounded regardless of track count.
struct RenderPool
{
	std::mutex mutex;
	std::condition_variable cvWork;
	std::queue<std::function<void()>> tasks;
	int idle = 0;
	int workers = 0;
	bool stop = false;
	std::vector<std::thread> threads;

	explicit RenderPool(int n) : workers(n)
	{
		for (int i = 0; i < n; ++i)
			threads.emplace_back([this]() { loop(); });
	}
	~RenderPool()
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			stop = true;
		}
		cvWork.notify_all();
		for (auto& t : threads)
			if (t.joinable())
				t.join();
	}
	void loop()
	{
#if defined(Q_OS_WIN)
		// Background rendering must not starve the GUI/audio threads.
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
		while (true)
		{
			std::function<void()> task;
			{
				std::unique_lock<std::mutex> lock(mutex);
				++idle;
				cvWork.wait(lock, [this]() { return stop || !tasks.empty(); });
				--idle;
				if (stop && tasks.empty())
					return;
				task = std::move(tasks.front());
				tasks.pop();
			}
			task();
		}
	}
	void submit(std::function<void()> task)
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			tasks.push(std::move(task));
		}
		cvWork.notify_one();
	}
};
RenderPool& renderPool()
{
	static RenderPool pool([]() {
		unsigned hw = std::thread::hardware_concurrency();
		return hw == 0 ? 2 : (int)std::min(8u, std::max(2u, hw / 2));
	}());
	return pool;
}

void UtauInstrument::insertPhraseCache(const QString& key, std::shared_ptr<PhraseAudio> audio)
{
	if (!audio)
		return;
	const size_t bytes = audio->samples.size() * sizeof(SampleFrame);
	std::lock_guard<std::mutex> lock(m_cacheMutex);
	const auto it = m_phraseCache.find(key);
	if (it != m_phraseCache.end())
		m_phraseCacheBytes -= it.value()->samples.size() * sizeof(SampleFrame);
	else
		m_phraseCacheOrder.push_back(key);
	m_phraseCacheBytes += bytes;
	m_phraseCache[key] = audio;
	// Bounded memory: evict oldest-inserted phrases (disk cache still
	// holds Worldline audio; external phrases re-render on demand).
	constexpr size_t kMaxPhraseCacheBytes = 384ull * 1024 * 1024;
	while (m_phraseCacheBytes > kMaxPhraseCacheBytes && !m_phraseCacheOrder.isEmpty())
	{
		const QString oldest = m_phraseCacheOrder.front();
		m_phraseCacheOrder.erase(m_phraseCacheOrder.begin());
		auto oit = m_phraseCache.find(oldest);
		if (oit != m_phraseCache.end())
		{
			m_phraseCacheBytes -= oit.value()->samples.size() * sizeof(SampleFrame);
			m_phraseCache.erase(oit);
		}
	}
}

void UtauInstrument::clearPhraseCache()
{
	std::lock_guard<std::mutex> lock(m_cacheMutex);
	m_phraseCache.clear();
	m_phraseCacheOrder.clear();
	m_phraseCacheBytes = 0;
}

void UtauInstrument::workerLoop()
{
	uint64_t renderedVersion = 0;
	while (true)
	{
		std::shared_ptr<const Snapshot> snap;
		{
			std::unique_lock<std::mutex> lock(m_workerMutex);
			m_workerCv.wait(lock, [&]() {
				return m_workerStop.load() || m_forceRender.load() ||
						m_queuedVersion != renderedVersion;
			});
			if (m_workerStop.load())
				return;
			m_forceRender = false;
			renderedVersion = m_queuedVersion;
		}
		{
			std::lock_guard<std::mutex> slock(m_snapshotMutex);
			snap = m_snapshot;
		}
		if (!snap || snap->phrases.isEmpty())
		{
			emit preRenderFinished(0, false);
			continue;
		}
		if (auto* song = Engine::getSong(); song && song->isExporting())
		{
			// Export renders inline on the export thread; the
			// worker must not render concurrently with it.
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			continue;
		}
		int done = 0;
		// Render phrases nearest the current playhead first, so pressing
		// play in the middle of the song gets audio quickly.
		QVector<int> order;
		order.reserve(snap->phrases.size());
		for (int i = 0; i < snap->phrases.size(); ++i)
			order.push_back(i);
		const double playheadMs = songPosMs();
		// OU RenderPriority buckets: phrase containing the playhead,
		// then future phrases by distance, then past phrases last.
		auto bucket = [&](const Phrase& p) {
			if (playheadMs >= p.startMs && playheadMs <= p.endMs)
				return 0;
			return p.startMs > playheadMs ? 1 : 2;
		};
		std::sort(order.begin(), order.end(), [&](int a, int b) {
			const auto& pa = snap->phrases[a];
			const auto& pb = snap->phrases[b];
			const int ba = bucket(pa), bb = bucket(pb);
			if (ba != bb)
				return ba < bb;
			if (ba == 1)
				return pa.startMs < pb.startMs;
			if (ba == 2)
				return pa.endMs > pb.endMs;
			return pa.startMs < pb.startMs;
		});
		// Fast path: everything already cached (the common case after
		// clip moves / seeks) - finish without per-phrase work.
		{
			bool allCached = true;
			{
				std::lock_guard<std::mutex> lock(m_cacheMutex);
				for (const auto& p : snap->phrases)
					if (!m_phraseCache.contains(p.hashKey)) { allCached = false; break; }
			}
			if (allCached)
			{
				qWarning("[UTAU] Render finished: %d/%d phrases",
						(int)snap->phrases.size(), (int)snap->phrases.size());
				emit preRenderFinished((int)snap->phrases.size(), false);
				continue;
			}
		}
		bool superseded = false;
		QVector<int> failed;
		// Parallel batch: submit every uncached phrase (already in
		// playhead-priority order) to the shared render pool and wait
		// for completion. Tasks recheck supersede/stop before rendering;
		// the coordinator thread waits on the latch. A newer snapshot
		// supersedes this pass by version check (rendered phrases stay
		// cached by content hash); rendering only ever ends when every
		// phrase of the newest snapshot is rendered.
		auto renderBatch = [&](const QVector<int>& indices, QVector<int>& failedOut) {
			failedOut.clear();
			if (indices.isEmpty())
				return;
			std::mutex doneMutex;
			std::condition_variable doneCv;
			int remaining = (int)indices.size();
			std::mutex failedMutex;
			for (int idx : indices)
			{
				renderPool().submit([&, idx]() {
					auto finishOne = [&]() {
						std::lock_guard<std::mutex> lock(doneMutex);
						if (--remaining == 0)
							doneCv.notify_all();
					};
					if (m_workerStop.load() || m_snapshotVersion.load() != renderedVersion)
					{
						finishOne();
						return;
					}
					const auto& phrase = snap->phrases[idx];
					auto audio = renderPhrase(phrase);
					if (audio && !audio->samples.empty())
					{
						insertPhraseCache(phrase.hashKey, audio);
					}
					else
					{
						qWarning("[UTAU] phrase render failed (will retry): '%s'",
								qPrintable(phrase.hashKey.left(80)));
						std::lock_guard<std::mutex> lock(failedMutex);
						failedOut.push_back(idx);
					}
					finishOne();
				});
			}
			std::unique_lock<std::mutex> lock(doneMutex);
			doneCv.wait(lock, [&]() { return remaining == 0; });
		};
		QVector<int> todo;
		todo.reserve(order.size());
		for (int idx : order)
		{
			bool cached = false;
			{
				std::lock_guard<std::mutex> lock(m_cacheMutex);
				cached = m_phraseCache.contains(snap->phrases[idx].hashKey);
			}
			if (cached)
				++done;
			else
				todo.push_back(idx);
		}
		renderBatch(todo, failed);
		done += (int)todo.size() - (int)failed.size();
		if (m_workerStop.load())
			return;
		if (m_snapshotVersion.load() != renderedVersion)
			continue;
		// Retry failed phrases until they render (or a newer snapshot
		// supersedes this pass, or the instrument is destroyed):
		// rendering never stops with notes unrendered.
		while (!failed.isEmpty())
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
			if (m_workerStop.load())
				return;
			if (m_snapshotVersion.load() != renderedVersion)
			{
				superseded = true;
				break;
			}
			QVector<int> stillFailed;
			const int before = (int)failed.size();
			renderBatch(failed, stillFailed);
			done += before - (int)stillFailed.size();
			if (m_snapshotVersion.load() != renderedVersion)
			{
				superseded = true;
				break;
			}
			failed = stillFailed;
		}
		if (superseded)
			continue;
		m_forceRender.exchange(false);
		qWarning("[UTAU] Render finished: %d/%d phrases", done, (int)snap->phrases.size());
		emit preRenderFinished(done, false);
	}
}

// --- Direct voicebank preview (editor click/hold) --------------------------
// Auditions one phoneme straight from the bank, extended the way the
// engine itself extends phonemes (Worldline long render, or the simple
// engine's internal oto loop bake) - no output-domain looping, so no
// seam. Sustains while held (keys and notes alike), fades on release.
// Monophonic: a new preview replaces the old.
// Live-note preview hook: piano-widget clicks/glissando and external
// MIDI reach us here via NotePlayHandles (audio thread), so the bake
// itself is queued to the GUI thread. Only while stopped - during
// playback/export the phrase engine owns the sound.
bool UtauInstrument::handleMidiEvent(const MidiEvent& event, const TimePos& time, f_cnt_t offset)
{
	Q_UNUSED(time) Q_UNUSED(offset)
	if (auto* song = Engine::getSong();
			!song || (!song->isPlaying() && !song->isExporting()))
	{
		if (event.type() == MidiNoteOn && event.velocity() > 0)
		{
			const int key = event.key();
			const int vel = event.velocity();
			QMetaObject::invokeMethod(this, [this, key, vel]() {
				previewVoicebankNote(key, QString(), QString(),
						std::max(vel, 80), true, 0);
			}, Qt::QueuedConnection);
		}
		else if (event.type() == MidiNoteOff)
		{
			stopVoicebankPreview();
		}
	}
	return true;
}

void UtauInstrument::publishPreviewVoice(const PreviewSlice& sliceInfo, int baseKey)
{
	auto voice = std::make_shared<PreviewVoice>();
	voice->samples = sliceInfo.samples;
	voice->loopStart = 0;
	voice->loopEnd = sliceInfo.samples ? sliceInfo.samples->size() : 0;
	voice->loop = false; // baked slice already carries phoneme extension
	voice->baseKey = baseKey;
	{
		std::lock_guard<std::mutex> lock(m_previewMutex);
		m_previewVoice = voice;
	}
}

void UtauInstrument::enqueuePreviewBake(int midiKey, const UtauOtoEntry& entry,
		const QString& lyric, int vel100, int vel127, const QString& cacheKey,
		const std::shared_ptr<PreviewVoice>& expectedVoice)
{
	PreviewJob job;
	job.midiKey = midiKey;
	job.entry = entry;
	job.lyric = lyric;
	job.cacheKey = cacheKey;
	job.vel100 = vel100;
	job.vel127 = vel127;
	job.generation = ++m_previewGeneration;
	job.expectedVoice = expectedVoice;
	{
		std::lock_guard<std::mutex> lock(m_previewWorkMutex);
		m_pendingPreviewJob = job;
		m_hasPendingPreviewJob = true;
	}
	m_previewWorkCv.notify_all();
}

// Bake a preview slice at a true pitch (Worldline extension, simple
// fallback) - the expensive part of previewVoicebankNote, callable
// from the preview bake thread. Returns nullptr on failure.
std::shared_ptr<const std::vector<SampleFrame>> UtauInstrument::bakePreviewSlice(
		const UtauOtoEntry& entry, int midiKey, const QString& lyric,
		const QString& cacheKey, int vel100, int vel127)
{
	const double previewDurMs = 6000.0;
	const double stretchP = phoneStretch(vel100);
	const double preMs = entry.preutteranceMs * stretchP;
	std::vector<SampleFrame> slice;
	bool baked = false;
	{
		Phrase previewPhrase;
		previewPhrase.startMs = -preMs;
		previewPhrase.endMs = previewDurMs;
		previewPhrase.tempo = Engine::getSong()
				? Engine::getSong()->tempoModel().value() : 120.0;
		if (previewPhrase.tempo <= 0)
			previewPhrase.tempo = 120.0;
		previewPhrase.startTick = 0;
		previewPhrase.msPerTick = 60000.0 / previewPhrase.tempo / 48.0;
		SnapNote sn;
		sn.lyric = lyric;
		sn.pitch = midiKey;
		sn.velocity = vel100;
		sn.startMs = 0;
		sn.endMs = previewDurMs;
		previewPhrase.notes.push_back(sn);
		PhrasePhone phone;
		phone.entry = entry;
		phone.tone = midiKey;
		phone.velocity = vel100;
		phone.volume = 100;
		phone.atk = 100;
		phone.dec = 0;
		phone.modulation = 0;
		phone.modp = 0;
		phone.flagP = 86;
		phone.direct = false;
		phone.crossfade = true;
		phone.positionMs = 0;
		phone.endMs = previewDurMs;
		phone.preutterMs = preMs;
		phone.overlapMs = 0;
		phone.durationMs = previewDurMs;
		phone.envelope[0][0] = -preMs;         phone.envelope[0][1] = 0;
		phone.envelope[1][0] = 0;               phone.envelope[1][1] = 100;
		phone.envelope[2][0] = previewDurMs * 0.5; phone.envelope[2][1] = 100;
		phone.envelope[3][0] = previewDurMs - 35;  phone.envelope[3][1] = 100;
		phone.envelope[4][0] = previewDurMs;    phone.envelope[4][1] = 0;
		previewPhrase.phones.push_back(phone);
		previewPhrase.hashKey = QStringLiteral("preview|") + cacheKey;
		if (auto audio = renderPhraseWorldline(previewPhrase);
				audio && !audio->samples.empty())
		{
			slice = audio->samples;
			const float gain = vel127 / 127.0f;
			float peak = 0.0f;
			for (auto& fr : slice)
			{
				fr[0] *= gain;
				fr[1] *= gain;
				peak = std::max({peak, std::abs(fr[0]), std::abs(fr[1])});
			}
			if (peak > 0.0f)
				baked = true;
			else
			{
				qWarning("[UTAU preview] worldline bake silent for '%s', falling back",
						qPrintable(entry.alias));
				slice.clear();
			}
		}
	}
	if (!baked)
	{
		PhrasePhone phone;
		phone.entry = entry;
		phone.tone = midiKey;
		phone.velocity = vel100;
		phone.durationMs = previewDurMs;
		phone.preutterMs = entry.preutteranceMs * stretchP;
		if (!renderPhoneSimple(phone, slice) || slice.empty())
			return nullptr;
		const float gain = vel127 / 127.0f;
		const size_t attackFrames = (size_t)std::max(1.0, getSampleRate() * 0.005);
		for (size_t i = 0; i < slice.size(); ++i)
		{
			const float g = gain * (i < attackFrames
					? (float)i / (float)attackFrames : 1.0f);
			slice[i][0] *= g;
			slice[i][1] *= g;
		}
	}
	if (slice.empty())
		return nullptr;
	return std::make_shared<const std::vector<SampleFrame>>(std::move(slice));
}

// Background preview bakes: during drags/glissandi the sounding
// voice glides (varispeed) while the true-pitch slice bakes here;
// on completion it replaces the glided voice if it is still the
// live one (latest generation, not released).
void UtauInstrument::previewBakeLoop()
{
#if defined(Q_OS_WIN)
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
	while (true)
	{
		PreviewJob job;
		{
			std::unique_lock<std::mutex> lock(m_previewWorkMutex);
			m_previewWorkCv.wait(lock, [&]() {
				return m_previewWorkStop || m_hasPendingPreviewJob;
			});
			if (m_previewWorkStop)
				return;
			job = m_pendingPreviewJob;
			m_hasPendingPreviewJob = false;
		}
		if (auto* song = Engine::getSong(); song && song->isExporting())
			continue; // never bake previews during export
		auto samples = bakePreviewSlice(job.entry, job.midiKey, job.lyric,
				job.cacheKey, job.vel100, job.vel127);
		if (!samples)
			continue;
		PreviewSlice sliceInfo;
		sliceInfo.samples = samples;
		sliceInfo.loopStart = 0;
		sliceInfo.loopEnd = samples->size();
		{
			std::lock_guard<std::mutex> lock(m_previewMutex);
			while (m_previewCache.size() > 64)
				m_previewCache.erase(m_previewCache.begin());
			m_previewCache[job.cacheKey] = sliceInfo;
		}
		auto newVoice = std::make_shared<PreviewVoice>();
		newVoice->samples = samples;
		newVoice->loopStart = 0;
		newVoice->loopEnd = samples->size();
		newVoice->loop = false;
		newVoice->baseKey = job.midiKey;
		{
			std::lock_guard<std::mutex> lock(m_previewMutex);
			if (job.generation != m_previewGeneration.load() ||
					m_previewVoice != job.expectedVoice ||
					job.expectedVoice->releasing.load())
				continue;
			m_previewVoice = newVoice;
		}
	}
}

void UtauInstrument::previewVoicebankNote(int midiKey, const QString& lyric,
		const QString& voiceColor, int velocity, bool sustainLoop, int toneShift)
{
	if (!m_bank.isLoaded() || !isTrackAudible())
		return;
	QString effLyric = lyric.isEmpty() ? m_defaultLyric : lyric;
	const QString effColor = voiceColor.isEmpty() ? m_defaultColor : voiceColor;
	const int vel127 = std::clamp(velocity, 1, 127);
	const int vel100 = std::clamp(vel127 * 100 / 127, 1, 100);
	// Glide-revive is only for note drags (same lyric, rapid-fire
	// steps). Discrete auditions must fresh-attack, or clicking
	// ka->ki->ku just glides the old vowel with no consonants.
	const auto previewNow = std::chrono::steady_clock::now();
	const bool glideCandidate = effLyric == m_lastPreviewLyric &&
			std::chrono::duration_cast<std::chrono::milliseconds>(
					previewNow - m_lastPreviewTime).count() < 300;
	m_lastPreviewLyric = effLyric;
	m_lastPreviewTime = previewNow;

	UtauOtoEntry entry;
	QString matched;
	int effPhon = effectivePhonemizerFor(effLyric);
	if (effPhon == 6)
	{
		const QString conv = enToJaSyllable(effLyric);
		if (!conv.isEmpty())
		{
			effLyric = conv;
		}
		effPhon = 0;
	}
	if (effPhon == 7 || effPhon == 8)
	{
		// Preview the VCCV syllable's vowel phone (direct alias).
		const QStringList syms = enVccvSymbols(effLyric);
		if (!syms.isEmpty())
		{
			VccvSyllable sy;
			int firstVowel = -1;
			for (int si = 0; si < syms.size(); ++si)
				if (vccvIsVowelSymbol(syms.at(si))) { firstVowel = si; break; }
			if (firstVowel < 0)
				firstVowel = syms.size() - 1;
			sy.v = syms.at(firstVowel);
			sy.tone = midiKey + toneShift;
			sy.vowelTone = midiKey + toneShift;
			for (int si = 0; si < firstVowel; ++si)
				sy.cc.append(syms.at(si));
			vccvdetail::Ctx ctx;
			ctx.hasOto = [this, &effColor](const QString& a, int tone) {
				UtauOtoEntry e; QString m;
				return m_bank.findAliasForTests({a}, tone, effColor, e, m);
			};
			const QStringList aliases = vccvdetail::processSyllable(ctx, sy);
			if (!aliases.isEmpty())
				effLyric = aliases.last();
			effPhon = 3;
		}
	}
	// OU tone-shift semantics: oto lookup at tone+shift (source slice
	// changes), sung at the written tone (phone.tone = midiKey).
	const int lookupPitch = midiKey + toneShift;
	bool found = selectEntryFor(m_bank, effLyric, lookupPitch, QString(), QString(),
			0, 0, effPhon, effColor, 0, QString(), entry, matched);
	if (!found && effPhon != 3)
		found = selectEntryFor(m_bank, effLyric, lookupPitch, QString(), QString(),
				0, 0, 3, effColor, 0, QString(), entry, matched);
	if (!found)
	{
		qWarning("[UTAU preview] no alias for lyric '%s' key %d color '%s'",
				qPrintable(effLyric), midiKey, qPrintable(effColor));
		return;
	}

	const QString cacheKey = entry.wavPath + QLatin1Char('|') + entry.alias +
			QLatin1Char('|') + QString::number(midiKey) +
			QLatin1Char('|') + QString::number(lookupPitch) +
			QLatin1Char('|') + QString::number(vel100);
	PreviewSlice sliceInfo;
	bool cacheHit = false;
	{
		std::lock_guard<std::mutex> lock(m_previewMutex);
		const auto sliceIt = m_previewCache.constFind(cacheKey);
		if (sliceIt != m_previewCache.constEnd())
		{
			sliceInfo = sliceIt.value();
			cacheHit = true;
		}
	}
	if (!cacheHit)
	{
		std::shared_ptr<PreviewVoice> activeVoice;
		{
			std::lock_guard<std::mutex> lock(m_previewMutex);
			activeVoice = m_previewVoice;
		}
		if (activeVoice && glideCandidate && glideVoicebankPreview(midiKey))
		{
			// Drag/glissando step with a voice sounding: glide it now
			// and bake the true-pitch slice on the preview thread,
			// which swaps it in when ready (no GUI-thread bake hitch).
			enqueuePreviewBake(midiKey, entry, effLyric, vel100, vel127,
					cacheKey, activeVoice);
			return;
		}
		auto bakedSamples = bakePreviewSlice(entry, midiKey, effLyric,
				cacheKey, vel100, vel127);
		if (!bakedSamples)
			return;
		sliceInfo.samples = bakedSamples;
		sliceInfo.loopStart = 0;
		sliceInfo.loopEnd = bakedSamples->size();
		{
			std::lock_guard<std::mutex> lock(m_previewMutex);
			while (m_previewCache.size() > 64)
				m_previewCache.erase(m_previewCache.begin());
			m_previewCache[cacheKey] = sliceInfo;
		}
	}

	publishPreviewVoice(sliceInfo, midiKey);
}

void UtauInstrument::stopVoicebankPreview()
{
	std::shared_ptr<PreviewVoice> voice;
	{
		std::lock_guard<std::mutex> lock(m_previewMutex);
		voice = m_previewVoice;
	}
	if (voice)
		voice->releasing = true;
}

bool UtauInstrument::glideVoicebankPreview(int midiKey)
{
	std::shared_ptr<PreviewVoice> voice;
	{
		std::lock_guard<std::mutex> lock(m_previewMutex);
		voice = m_previewVoice;
	}
	if (!voice || !voice->samples || voice->samples->empty())
		return false;
	if (voice->posFrames >= (double)(voice->loopEnd ? voice->loopEnd : voice->samples->size()))
		return false;
	// A voice in its release fade (glissando note-off just before
	// this note-on) is revived instead of rebaked.
	voice->releasing.store(false);
	voice->targetCents.store(std::clamp((double)(midiKey - voice->baseKey) * 100.0, -2400.0, 2400.0));
	return true;
}

void UtauInstrument::mixPreviewVoice(SampleFrame* workingBuffer, f_cnt_t frames)
{
	if (auto* song = Engine::getSong(); song && song->isExporting())
		return; // never let a GUI preview leak into an offline render
	std::shared_ptr<PreviewVoice> voice;
	{
		std::lock_guard<std::mutex> lock(m_previewMutex);
		voice = m_previewVoice;
	}
	if (!voice || !voice->samples || voice->samples->empty())
		return;
	const auto& samples = *voice->samples;
	const double rate = getSampleRate() > 0 ? getSampleRate() : 44100.0;
	const float releaseStep = 1.0f / (float)std::max(1.0, 0.08 * rate);
	const size_t fadeFrames = (size_t)std::max(1.0, 0.08 * rate);
	// The baked slice already carries the phoneme's own length
	// extension (see previewVoicebankNote); playback is linear with
	// an end fade - no looping seam.
	const size_t naturalEnd = voice->loopEnd > 0 ? voice->loopEnd : samples.size();
	bool finished = false;
	// Portamento: current pitch exponentially approaches the target
	// (70 ms time constant) instead of stepping per semitone/block.
	const double smoothAlpha = 1.0 - std::exp(-1.0 / (0.07 * rate));
	for (f_cnt_t i = 0; i < frames; ++i)
	{
		if (voice->loop && voice->loopEnd > voice->loopStart &&
				voice->posFrames >= (double)voice->loopEnd)
		{
			const double loopSpan = (double)(voice->loopEnd - voice->loopStart);
			voice->posFrames = voice->loopStart +
					std::fmod(voice->posFrames - voice->loopStart, loopSpan);
		}
		else if (!voice->loop && voice->posFrames >= (double)naturalEnd)
		{
			finished = true;
			break;
		}
		if (voice->posFrames >= (double)samples.size())
		{
			finished = true;
			break;
		}
		if (voice->releasing.load())
		{
			voice->gain -= releaseStep;
			if (voice->gain <= 0.0f)
			{
				voice->gain = 0.0f;
				finished = true;
				break;
			}
		}
		float g = voice->gain;
		if (!voice->loop)
		{
			const double remaining = (double)naturalEnd - voice->posFrames;
			if (remaining < (double)fadeFrames)
				g *= (float)(remaining / (double)fadeFrames);
		}
		// Linear-interpolated playback at the voice ratio (1.0 for a
		// normal bake; != 1 while gliding during note drags).
		const size_t idx = (size_t)voice->posFrames;
		const double frac = voice->posFrames - (double)idx;
		const SampleFrame& s0 = samples[idx];
		const SampleFrame& s1 = idx + 1 < samples.size() ? samples[idx + 1] : s0;
		workingBuffer[i][0] += (s0[0] * (1.0f - (float)frac) + s1[0] * (float)frac) * g;
		workingBuffer[i][1] += (s0[1] * (1.0f - (float)frac) + s1[1] * (float)frac) * g;
		voice->currentCents += (voice->targetCents.load() - voice->currentCents) * smoothAlpha;
		voice->posFrames += std::pow(2.0, voice->currentCents / 1200.0);
	}
	if (finished || (!voice->loop && voice->posFrames >= naturalEnd))
	{
		std::lock_guard<std::mutex> lock(m_previewMutex);
		if (m_previewVoice == voice)
			m_previewVoice.reset();
	}
}

// --- Playback ------------------------------------------------------------------
void UtauInstrument::play(SampleFrame* workingBuffer)
{
	static std::atomic<int> playCalls{0};
	const int callNo = playCalls.fetch_add(1);
	const f_cnt_t frames = Engine::audioEngine()->framesPerPeriod();
	if (!isTrackAudible())
	{
		// Muted/off track: stay silent and never trigger inline renders.
		zeroSampleFrames(workingBuffer, frames);
		m_outputPosMs = songPosMs();
		m_outputInit = true;
		return;
	}
	if (auto* song = Engine::getSong();
			song && !song->isPlaying() && !song->isExporting())
	{
		// Paused (e.g. scrubbing the playhead): stay silent but keep the
		// output position synced so playback starts at the right place.
		zeroSampleFrames(workingBuffer, frames);
		m_outputPosMs = songPosMs();
		m_outputInit = true;
		mixPreviewVoice(workingBuffer, frames);
		return;
	}
	const double periodMs = frames * 1000.0 / getSampleRate();
	const double actualMs = songPosMs();
	const bool exporting = Engine::getSong() && Engine::getSong()->isExporting();
	if (!m_outputInit || std::abs(actualMs - m_outputPosMs) > 50.0)
	{
		m_outputPosMs = actualMs;
		if (m_outputInit && !exporting)
		{
			// Seek/loop jump: ask the worker to reprioritize phrases
			// nearest the new playhead. The worker polls this atomic
			// between phrases; no render work happens on this thread.
			m_forceRender = true;
		}
	}
	m_outputInit = true;

	zeroSampleFrames(workingBuffer, frames);

	std::shared_ptr<const Snapshot> snap;
	{
		std::lock_guard<std::mutex> lock(m_snapshotMutex);
		snap = m_snapshot;
	}
	if ((!snap || snap->phrases.isEmpty()) && exporting)
	{
		// Offline export only: the GUI timer may have been starved, so
		// build the snapshot now. Realtime playback never builds or
		// renders on the audio thread (that caused dropouts/stutter);
		// unrendered phrases simply stay silent until the worker —
		// which renders nearest-the-playhead first — catches up.
		refreshSnapshot();
		std::lock_guard<std::mutex> lock(m_snapshotMutex);
		snap = m_snapshot;
	}
	if (snap)
	{
		const double rate = getSampleRate();
		for (const auto& phrase : snap->phrases)
		{
			if (phrase.endMs < m_outputPosMs)
				continue;
			if (phrase.startMs >= m_outputPosMs + periodMs)
				break;
			std::shared_ptr<PhraseAudio> audio;
			{
				std::lock_guard<std::mutex> lock(m_cacheMutex);
				const auto it = m_phraseCache.constFind(phrase.hashKey);
				if (it != m_phraseCache.constEnd())
					audio = it.value();
			}
			if (!audio && exporting)
			{
				// Export renders inline (no realtime deadline). Realtime
				// playback never renders on the audio thread: a blocking
				// Worldline phrase synth here overruns the audio period
				// and audibly stutters/drops chunks of the song.
				audio = renderPhrase(phrase);
				if (audio)
				{
					insertPhraseCache(phrase.hashKey, audio);
				}
			}
			if (!audio)
			{
				// Ask the worker to bring this phrase forward (it
				// renders nearest-the-playhead first); throttled so
				// a sustained miss does not churn the ordering.
				if (callNo % 50 == 0)
					m_forceRender = true;
				continue;
			}
			// Cached audio is content-keyed and position-relative:
			// mix it at the phrase's CURRENT snapshot position, not the
			// absolute startMs stamped in at render time (stale after
			// clip moves - reading from it lands past the phrase).
			const double segStart = std::max(m_outputPosMs, phrase.startMs);
			const double audioEndMs = phrase.startMs +
					(double)audio->samples.size() * 1000.0 / rate;
			const double segEnd = std::min(m_outputPosMs + periodMs, audioEndMs);
			if (segEnd <= segStart)
				continue;
			const size_t srcIdx = (size_t)std::lround((segStart - phrase.startMs) * rate / 1000.0);
			const size_t dstIdx = (size_t)std::lround((segStart - m_outputPosMs) * rate / 1000.0);
			size_t count = (size_t)std::lround((segEnd - segStart) * rate / 1000.0);
			count = std::min({count, audio->samples.size() - srcIdx,
					(size_t)frames - dstIdx});
			for (size_t i = 0; i < count; ++i)
			{
				workingBuffer[dstIdx + i][0] += audio->samples[srcIdx + i][0];
				workingBuffer[dstIdx + i][1] += audio->samples[srcIdx + i][1];
			}
		}
	}
	// Preview voices are for stopped-state audition only (handled by
	// the paused branch above); never leak a stale slice into playback.
	if (auto* song = Engine::getSong(); !song || !song->isPlaying())
		mixPreviewVoice(workingBuffer, frames);
	m_outputPosMs += periodMs;
}

QString UtauInstrument::nodeName() const
{
	return utauinstrument_plugin_descriptor.name;
}

void UtauInstrument::setPortamentoMode(int mode)
{
	m_portamentoMode = (mode == 1) ? 1 : 0;
	clearPhraseCache();
	m_forceSnapshotRebuild.store(true);
	refreshSnapshot();
}

void UtauInstrument::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	Q_UNUSED(doc)
	parent.setAttribute("bank", m_bankFolder);
	parent.setAttribute("defaultlyric", m_defaultLyric);
	parent.setAttribute("engine", QString::number(m_engineMode));
	parent.setAttribute("externalresampler", PathUtil::toShortestRelative(m_externalResampler));
	parent.setAttribute("resamplerflags", m_resamplerFlags);
	parent.setAttribute("phonemizer", QString::number(m_phonemizer));
	parent.setAttribute("portamentomode", QString::number(m_portamentoMode));
	parent.setAttribute("defaultcolor", m_defaultColor);
	for (auto cit = m_partCurves.constBegin(); cit != m_partCurves.constEnd(); ++cit)
	{
		if (cit.value().isEmpty())
			continue;
		auto el = doc.createElement(QStringLiteral("partcurve"));
		el.setAttribute(QStringLiteral("abbr"), cit.key());
		QStringList pts;
		for (auto pit = cit.value().constBegin(); pit != cit.value().constEnd(); ++pit)
			pts.append(QStringLiteral("%1:%2").arg(pit.key(), 0, 'f', 1).arg(pit.value(), 0, 'g', 6));
		el.setAttribute(QStringLiteral("points"), pts.join(QLatin1Char(',')));
		parent.appendChild(el);
	}
}

void UtauInstrument::loadSettings(const QDomElement& element)
{
	setDefaultLyric(element.attribute("defaultlyric"));
	m_engineMode = element.attribute("engine", QStringLiteral("0")).toInt();
	m_portamentoMode = element.attribute("portamentomode", "0").toInt() == 1 ? 1 : 0;
	m_externalResampler = PathUtil::toAbsolute(element.attribute("externalresampler"));
	m_resamplerFlags = element.attribute("resamplerflags");
	{
		const int savedPhonemizer = element.attribute("phonemizer", QStringLiteral("0")).toInt();
		m_phonemizer = savedPhonemizer == 86 ? 0 : savedPhonemizer; // see phonemizerMenuEntries
	}
	m_defaultColor = element.attribute("defaultcolor");
	m_partCurves.clear();
	for (auto child = element.firstChildElement(QStringLiteral("partcurve"));
			!child.isNull(); child = child.nextSiblingElement(QStringLiteral("partcurve")))
	{
		const QString points = child.attribute(QStringLiteral("points"));
		if (!points.isEmpty())
			setPartCurveSlot(child.attribute(QStringLiteral("abbr")), points);
	}
	const QString bank = element.attribute("bank");
	if (!bank.isEmpty())
		loadBank(PathUtil::toAbsolute(bank));
}

gui::PluginView* UtauInstrument::instantiateView(QWidget* parent)
{
	return new gui::UtauInstrumentView(this, parent);
}

namespace gui
{

UtauInstrumentView::UtauInstrumentView(Instrument* instrument, QWidget* parent) :
	InstrumentView(instrument, parent)
{
	auto* layout = new QVBoxLayout(this);
	layout->setContentsMargins(8, 8, 8, 8);

	{
		auto* headerTitle = new QLabel(tr("Phenomizer Engine U"), this);
		headerTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 16px;"));
		layout->addWidget(headerTitle);
		auto* headerSub = new QLabel(tr("UTAU voicebanks — piano-roll notes sing through "
				"oto.ini banks. Pick yours below."), this);
		headerSub->setWordWrap(true);
		layout->addWidget(headerSub);
	}

	m_portraitLabel = new QLabel(this);
	m_portraitLabel->setAlignment(Qt::AlignCenter);
	m_portraitLabel->setVisible(false);
	layout->addWidget(m_portraitLabel);

	m_bankLabel = new QLabel(tr("No voicebank loaded"), this);
	m_bankLabel->setWordWrap(true);
	layout->addWidget(m_bankLabel);

	m_infoLabel = new QLabel(this);
	m_infoLabel->setWordWrap(true);
	layout->addWidget(m_infoLabel);

	// Voicebank library dropdown: banks installed under the voicebanks
	// directory from Settings -> Paths (plus common OpenUtau locations).
	layout->addWidget(new QLabel(tr("Voicebank:"), this));
	m_bankCombo = new CappedComboBox(this);
	capComboPopup(m_bankCombo);
	m_bankCombo->setToolTip(tr("Voicebanks found in the UTAU voicebanks directory "
			"(Settings > Paths). Pick one to load it."));
	connect(m_bankCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			[this](int) {
				if (!m_instrument || !m_bankCombo)
					return;
				const QString path = m_bankCombo->currentData().toString();
				if (path.isEmpty())
					return;
				const QString current = m_instrument->bankFolder().isEmpty()
						? QString()
						: QDir::cleanPath(PathUtil::toAbsolute(m_instrument->bankFolder()));
				if (QDir::cleanPath(path) == current)
					return;
				Engine::audioEngine()->requestChangeInModel();
				m_instrument->loadBank(path);
				Engine::audioEngine()->doneChangeInModel();
				refresh();
			});
	layout->addWidget(m_bankCombo);

	// VOCALOID4 banks: separate loader section. Pick a style's .ddi
	// under the VoiceDB folder; segments decode in place at render
	// time (nothing is extracted) and the Vocaloid phonemizer is
	// selected automatically.

	auto* lyricRow = new QHBoxLayout;
	lyricRow->addWidget(new QLabel(tr("Default lyric (notes without lyric):"), this));
	m_defaultLyricEdit = new QLineEdit(this);
	m_defaultLyricEdit->setPlaceholderText(QStringLiteral("a"));
	lyricRow->addWidget(m_defaultLyricEdit);
	layout->addLayout(lyricRow);

	connect(m_defaultLyricEdit, &QLineEdit::editingFinished, this, [this]() {
		if (m_instrument)
			m_instrument->setDefaultLyric(m_defaultLyricEdit->text());
	});

	// Resampler engine menu: built-in Worldline, simple playback, or an
	// external classic UTAU resampler executable (e.g. TIPS/fresamp).
	layout->addWidget(new QLabel(tr("Resampler engine:"), this));
	m_engineCombo = new QComboBox(this);
	m_engineCombo->addItems({tr("Worldline (built-in)"), tr("Simple playback"),
			tr("External resampler (.exe)")});
	layout->addWidget(m_engineCombo);

	// Resampler library dropdown: .exe files in the resamplers directory
	// from Settings -> Paths. Picking one switches to the external engine.
	layout->addWidget(new QLabel(tr("External resampler:"), this));
	m_resamplerCombo = new CappedComboBox(this);
	capComboPopup(m_resamplerCombo);
	m_resamplerCombo->setToolTip(tr("Resamplers found in the UTAU resamplers directory "
			"(Settings > Paths). Picking one selects it and switches the engine "
			"above to External resampler."));
	connect(m_resamplerCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			[this](int) {
				if (!m_instrument || !m_resamplerCombo)
					return;
				const QString path = m_resamplerCombo->currentData().toString();
				if (path.isEmpty())
					return;
				const QString current = m_instrument->externalResampler().isEmpty()
						? QString()
						: QDir::cleanPath(PathUtil::toAbsolute(m_instrument->externalResampler()));
				if (QDir::cleanPath(path) == current && m_instrument->engineMode() == 2)
					return;
				m_instrument->setExternalResampler(path);
				m_instrument->setEngineMode(2);
				refresh();
			});
	layout->addWidget(m_resamplerCombo);

	m_externalLabel = new QLabel(this);
	m_externalLabel->setWordWrap(true);
	layout->addWidget(m_externalLabel);

	auto* flagsRow = new QHBoxLayout;
	flagsRow->addWidget(new QLabel(tr("Resampler flags:"), this));
	m_flagsEdit = new QLineEdit(this);
	m_flagsEdit->setPlaceholderText(QStringLiteral("e.g. g-7P86Mv100"));
	flagsRow->addWidget(m_flagsEdit);
	layout->addLayout(flagsRow);
	connect(m_flagsEdit, &QLineEdit::editingFinished, this, [this]() {
		if (m_instrument)
			m_instrument->setResamplerFlags(m_flagsEdit->text().trimmed());
	});

	connect(m_engineCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			[this](int index) {
				if (m_instrument)
					m_instrument->setEngineMode(index);
				refresh();
			});

	layout->addWidget(new QLabel(tr("Phonemizer:"), this));
	// Two-level selection: language category first (the full UtauV
	// list is far too long to browse flat), then the phonemizers in
	// that category. AI-singer phonemizers are excluded (see
	// phonemizerMenuEntries). Item data carries the registry code;
	// legacy codes 0/1/2 keep their meaning, Direct (3) internal.
	m_phonemizerCategoryCombo = new QComboBox(this);
	{
		const QMap<QString, QString> langNames = {
				{QStringLiteral("JA"), tr("Japanese")},
				{QStringLiteral("EN"), tr("English")},
				{QStringLiteral("EN,JA"), tr("English-Japanese Hybrid")},
				{QStringLiteral("KO"), tr("Korean")},
				{QStringLiteral("ZH"), tr("Chinese")},
				{QStringLiteral("ZH-YUE"), tr("Cantonese")},
				{QStringLiteral("FR"), tr("French")},
				{QStringLiteral("DE"), tr("German")},
				{QStringLiteral("ES"), tr("Spanish")},
				{QStringLiteral("FIL"), tr("Filipino")},
				{QStringLiteral("IT"), tr("Italian")},
				{QStringLiteral("PL"), tr("Polish")},
				{QStringLiteral("PT"), tr("Portuguese")},
				{QStringLiteral("RU"), tr("Russian")},
				{QStringLiteral("TH"), tr("Thai")},
				{QStringLiteral("TR"), tr("Turkish")},
				{QStringLiteral("VI"), tr("Vietnamese")},
				{QStringLiteral(""), tr("Default")}};
		auto langDisplay = [&langNames](const QString& lang) {
			return langNames.value(lang, lang);
		};
		QStringList langs;
		for (const auto& e : UtauInstrument::phonemizerMenuEntries())
			if (!langs.contains(e.language))
				langs.append(e.language);
		std::sort(langs.begin(), langs.end(), [&](const QString& a, const QString& b) {
			if (a == QStringLiteral("JA"))
				return true;
			if (b == QStringLiteral("JA"))
				return false;
			return langDisplay(a).localeAwareCompare(langDisplay(b)) < 0;
		});
		for (const auto& lang : langs)
			m_phonemizerCategoryCombo->addItem(langDisplay(lang), lang);
		m_phonemizerCategoryCombo->setToolTip(tr("Phonemizer language category"));
		const int jaIdx = m_phonemizerCategoryCombo->findData(QStringLiteral("JA"));
		if (jaIdx >= 0)
			m_phonemizerCategoryCombo->setCurrentIndex(jaIdx);
	}
	layout->addWidget(m_phonemizerCategoryCombo);
	connect(m_phonemizerCategoryCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			[this](int) {
				if (m_phonemizerCategoryCombo)
					repopulatePhonemizerCombo(
							m_phonemizerCategoryCombo->currentData().toString());
			});

	m_phonemizerCombo = new CappedComboBox(this);
	capComboPopup(m_phonemizerCombo);
	m_phonemizerCombo->setToolTip(tr("How note lyrics are turned into oto aliases "
			"(the OpenUtau/UtauV track phonemizer for this language)"));
	connect(m_phonemizerCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			[this](int) {
				if (m_instrument && m_phonemizerCombo)
					m_instrument->setPhonemizer(m_phonemizerCombo->currentData().toInt());
			});
	layout->addWidget(m_phonemizerCombo);

	m_portamentoCheck = new QCheckBox(tr("Smooth note-to-note portamento"), this);
	m_portamentoCheck->setToolTip(tr("On: portamento glides smoothly across the note boundary "
		"(OpenUtau style). Off: legacy behavior, glide clipped at the note start."));
	m_portamentoCheck->setChecked(m_instrument && m_instrument->portamentoMode() == 1);
	connect(m_portamentoCheck, &QCheckBox::toggled, this, [this](bool on) {
		if (m_instrument)
			m_instrument->setPortamentoMode(on ? 1 : 0);
	});
	layout->addWidget(m_portamentoCheck);

	repopulatePhonemizerCombo(QStringLiteral("JA"));

	m_renderStatusLabel = new QLabel(tr("Render status: —"), this);
	m_renderStatusLabel->setWordWrap(true);
	layout->addWidget(m_renderStatusLabel);
	auto* statusTimer = new QTimer(this);
	connect(statusTimer, &QTimer::timeout, this, [this]() { refreshStatusOnly(); });
	statusTimer->start(1000);

	refresh();
}

void UtauInstrumentView::modelChanged()
{
	m_instrument = castModel<UtauInstrument>();
	if (m_instrument)
	{
		connect(m_instrument, &Model::dataChanged, this, &UtauInstrumentView::refresh,
				Qt::UniqueConnection);
		connect(m_instrument, &UtauInstrument::preRenderFinished, this,
				[this](int, bool) { refresh(); }, Qt::UniqueConnection);
		if (m_defaultLyricEdit)
			m_defaultLyricEdit->setText(m_instrument->defaultLyric());
		if (m_flagsEdit)
			m_flagsEdit->setText(m_instrument->resamplerFlags());
	}
	refresh();
}

void UtauInstrumentView::refreshStatusOnly()
{
	if (!m_instrument || !m_renderStatusLabel)
		return;
	const QString status = m_instrument->renderStatusText();
	const QString text = tr("Render status: %1").arg(status);
	if (m_renderStatusLabel->text() != text)
	{
		m_renderStatusLabel->setText(text);
		const QString color = status.contains(tr("Ready")) ? QStringLiteral("#2e7d32")
				: status.contains(tr("Rendering")) ? QStringLiteral("#b26a00")
				: QStringLiteral("#888888");
		m_renderStatusLabel->setStyleSheet(
				QStringLiteral("color: %1; font-weight: bold;").arg(color));
	}
}

void UtauInstrumentView::refresh()
{
	if (!m_instrument)
		return;
	refreshStatusOnly();
	if (m_portamentoCheck)
	{
		const QSignalBlocker blocker(m_portamentoCheck);
		m_portamentoCheck->setChecked(m_instrument->portamentoMode() == 1);
	}
	if (m_portraitLabel)
	{
		const QPixmap pm = m_instrument->instrumentPortrait();
		const qint64 key = pm.isNull() ? 0 : pm.cacheKey();
		if (key != m_lastPortraitKey)
		{
			m_lastPortraitKey = key;
			if (pm.isNull())
			{
				m_portraitLabel->clear();
				m_portraitLabel->setVisible(false);
				m_portraitLabel->setFixedHeight(0);
			}
			else
			{
				// Fixed height (hard constraint the track window's
				// forced resize cannot squeeze): pixmap scaled to
				// exactly that height, so it can never crop or
				// overflow onto the widgets below.
				const QPixmap scaled = pm.scaled(300, 170, Qt::KeepAspectRatio,
						Qt::SmoothTransformation);
				m_portraitLabel->setPixmap(scaled);
				m_portraitLabel->setFixedHeight(scaled.height());
				m_portraitLabel->setVisible(true);
			}
		}
	}
	if (m_instrument->bank().isLoaded())
	{
		m_bankLabel->setText(m_instrument->bank().name());
		m_infoLabel->setText(tr("%1 aliases\n%2")
				.arg(m_instrument->bank().aliasCount())
				.arg(m_instrument->bankFolder()));
	}
	else
	{
		m_bankLabel->setText(tr("No voicebank loaded"));
		m_infoLabel->setText(tr("Pick a voicebank above to sing piano-roll notes "
				"(set the library folder in Settings > Paths). Set per-note lyrics "
				"in the piano roll; notes without a lyric use the default lyric."));
	}

	if (m_engineCombo)
	{
		const QSignalBlocker blocker(m_engineCombo);
		m_engineCombo->setCurrentIndex(m_instrument->engineMode());
	}
	if (m_phonemizerCombo && m_phonemizerCategoryCombo)
	{
		// Sync category to the instrument phonemizer's language, then
		// the filtered list selection (repopulating only on change).
		QString lang = QStringLiteral("JA");
		for (const auto& e : UtauInstrument::phonemizerMenuEntries())
			if (e.code == m_instrument->phonemizer())
			{
				lang = e.language;
				break;
			}
		{
			const QSignalBlocker catBlocker(m_phonemizerCategoryCombo);
			const int catIdx = m_phonemizerCategoryCombo->findData(lang);
			if (catIdx >= 0)
				m_phonemizerCategoryCombo->setCurrentIndex(catIdx);
		}
		if (lang != m_phonemizerShownLang)
			repopulatePhonemizerCombo(lang);
		else
		{
			const QSignalBlocker blocker(m_phonemizerCombo);
			const int idx = m_phonemizerCombo->findData(m_instrument->phonemizer());
			if (idx >= 0)
				m_phonemizerCombo->setCurrentIndex(idx);
		}
	}
	refreshBankCombo();
	refreshResamplerCombo();
	const bool external = m_instrument->engineMode() == 2;
	if (m_externalLabel)
	{
		m_externalLabel->setEnabled(external);
		m_externalLabel->setText(m_instrument->externalResampler().isEmpty()
				? tr("No external resampler selected")
				: PathUtil::toAbsolute(m_instrument->externalResampler()));
	}
	if (m_flagsEdit)
		m_flagsEdit->setEnabled(external);
}

void UtauInstrumentView::repopulatePhonemizerCombo(const QString& language)
{
	if (!m_phonemizerCombo)
		return;
	m_phonemizerShownLang = language;
	const QSignalBlocker blocker(m_phonemizerCombo);
	m_phonemizerCombo->clear();
	for (const auto& e : UtauInstrument::phonemizerMenuEntries())
	{
		if (e.language != language)
			continue;
		const QString label = e.author.isEmpty()
				? QStringLiteral("[%1] %2").arg(e.tag, e.name)
				: QStringLiteral("[%1] %2 (Contributed by %3)")
						.arg(e.tag, e.name, e.author);
		m_phonemizerCombo->addItem(label, e.code);
	}
	int idx = m_instrument
			? m_phonemizerCombo->findData(m_instrument->phonemizer()) : -1;
	m_phonemizerCombo->setCurrentIndex(idx >= 0 ? idx : 0);
}

void UtauInstrumentView::refreshBankCombo()
{
	if (!m_bankCombo || !m_instrument)
		return;
	const QStringList roots = utauLibraryRoots(
			QStringLiteral("utau_singers_dir"), QStringLiteral("Singers"));
	const QString sig = roots.join(QLatin1Char('|'));
	if (sig != m_lastSingersDir)
	{
		m_lastSingersDir = sig;
		m_scannedBanks = scanVoicebanks(roots);
	}
	const QString current = m_instrument->bankFolder().isEmpty()
			? QString()
			: QDir::cleanPath(PathUtil::toAbsolute(m_instrument->bankFolder()));
	const QSignalBlocker blocker(m_bankCombo);
	m_bankCombo->clear();
	bool hasCurrent = false;
	for (const auto& e : m_scannedBanks)
	{
		if (QDir::cleanPath(e.second) == current)
			hasCurrent = true;
		m_bankCombo->addItem(e.first, e.second);
	}
	if (!current.isEmpty() && !hasCurrent)
	{
		QString display = m_instrument->bank().isLoaded()
				? m_instrument->bank().name()
				: QFileInfo(current).fileName();
		if (display.isEmpty())
			display = current;
		m_bankCombo->insertItem(0, display, current);
	}
	if (m_bankCombo->count() == 0)
		m_bankCombo->addItem(tr("(no voicebanks found - set the voicebanks "
				"directory in Settings > Paths)"), QString());
	const int idx = current.isEmpty() ? -1 : m_bankCombo->findData(current);
	if (idx >= 0)
		m_bankCombo->setCurrentIndex(idx);
	capComboPopup(m_bankCombo);
	m_bankCombo->setToolTip(current.isEmpty()
			? tr("Voicebanks found in the UTAU voicebanks directory "
					"(Settings > Paths). Pick one to load it.")
			: current);
}

void UtauInstrumentView::refreshResamplerCombo()
{
	if (!m_resamplerCombo || !m_instrument)
		return;
	const QStringList roots = utauLibraryRoots(
			QStringLiteral("utau_resamplers_dir"), QStringLiteral("Resamplers"));
	const QString sig = roots.join(QLatin1Char('|'));
	if (sig != m_lastResamplersDir)
	{
		m_lastResamplersDir = sig;
		m_scannedResamplers = scanResamplers(roots);
	}
	const QString current = m_instrument->externalResampler().isEmpty()
			? QString()
			: QDir::cleanPath(PathUtil::toAbsolute(m_instrument->externalResampler()));
	const QSignalBlocker blocker(m_resamplerCombo);
	m_resamplerCombo->clear();
	m_resamplerCombo->addItem(tr("(choose a resampler .exe)"), QString());
	bool hasCurrent = false;
	for (const auto& e : m_scannedResamplers)
	{
		if (QDir::cleanPath(e.second) == current)
			hasCurrent = true;
		m_resamplerCombo->addItem(e.first, e.second);
	}
	if (!current.isEmpty() && !hasCurrent)
		m_resamplerCombo->insertItem(1, QFileInfo(current).fileName(), current);
	const int idx = current.isEmpty() ? -1 : m_resamplerCombo->findData(current);
	m_resamplerCombo->setCurrentIndex(idx >= 0 ? idx : 0);
	capComboPopup(m_resamplerCombo);
	m_resamplerCombo->setToolTip(current.isEmpty()
			? tr("Resamplers found in the UTAU resamplers directory "
					"(Settings > Paths). Picking one selects it and switches "
					"the engine above to External resampler.")
			: current);
}

} // namespace gui

extern "C"
{

Q_DECL_EXPORT Plugin* lmms_plugin_main(Model* model, void*)
{
	return new UtauInstrument(static_cast<InstrumentTrack*>(model));
}

} // extern "C"

} // namespace lmms
