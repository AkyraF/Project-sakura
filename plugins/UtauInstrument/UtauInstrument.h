/*
 * UtauInstrument.h - native UTAU voicebank instrument for LMMS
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

#ifndef LMMS_UTAU_INSTRUMENT_H
#define LMMS_UTAU_INSTRUMENT_H

#include <QMap>
#include <QMutex>
#include <QPair>
#include <QVector>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "Instrument.h"
#include "InstrumentView.h"
#include "PathUtil.h"
#include "Sample.h"
#include "UtauVoicebank.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QProgressDialog;
class QPushButton;
class QTimer;

namespace lmms
{

namespace gui
{
class UtauInstrumentView;
}

// Phrase-buffered UTAU instrument, modeled on OpenUtau's render engine:
// a snapshot of the track's notes is turned into phoneme phrases
// (VCV alias selection + UPhoneme.ValidateOverlap/ValidateEnvelope
// timing), rendered in the background (Worldline PhraseSynth for the
// built-in engine; per-phoneme slices overlap-added with envelopes for
// external/simple engines), cached by content hash, and mixed by
// play() at the song position. Unrendered regions are silent until
// their phrase is ready (like OpenUtau). Live MIDI input is not
// rendered in this version.
class UtauInstrument : public Instrument
{
	Q_OBJECT
public:
	UtauInstrument(InstrumentTrack* instrumentTrack);
	~UtauInstrument() override;

	void play(SampleFrame* workingBuffer) override;
	bool handleMidiEvent(const MidiEvent& event, const TimePos& time, f_cnt_t offset = 0) override;
	float desiredReleaseTimeMs() const override { return 90.f; }

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& element) override;
	QString nodeName() const override;

	gui::PluginView* instantiateView(QWidget* parent) override;

	UtauVoicebank& bank() { return m_bank; }
	const QString& bankFolder() const { return m_bankFolder; }
	const QString& defaultLyric() const { return m_defaultLyric; }
	void setDefaultLyric(const QString& lyric);

	// Resampler engine: 0 = built-in Worldline, 1 = simple playback,
	// 2 = external resampler executable.
	int engineMode() const { return m_engineMode; }
	void setEngineMode(int mode) { m_engineMode = mode; }
	int portamentoMode() const { return m_portamentoMode; }
	void setPortamentoMode(int mode);
	const QString& externalResampler() const { return m_externalResampler; }
	void setExternalResampler(const QString& path) { m_externalResampler = path; }
	const QString& resamplerFlags() const { return m_resamplerFlags; }
	void setResamplerFlags(const QString& flags) { m_resamplerFlags = flags; }

	// Phonemizer menu codes mirror the UtauV/OpenUtau phonemizer
	// registry (see phonemizerMenuEntries): legacy codes 0 = JA VCV,
	// 1 = JA presamp (VCV & CVVC), 2 = JA CVVC, 3 = direct lyric
	// (internal/fallback, not in the menu), 4 = EN-JA Hybrid, all
	// other UtauV entries >= 10. Each code maps to an alias-selection
	// strategy (VCV/Presamp/CVVC/Direct/EN-JA hybrid).
	struct PhonemizerMenuEntry
	{
		int code = 0;
		QString name;
		QString tag;
		QString author;
		QString language;
	};
	static QVector<PhonemizerMenuEntry> phonemizerMenuEntries();
	static int phonemizerStrategyForCode(int code);
	static int phonemizerCodeForName(const QString& nameOrType);
	int phonemizer() const { return m_phonemizer; }
	void setPhonemizer(int phonemizer);

	// Voice colors (Instrument interface)
	QStringList supportedVoiceColors() const override;
	QString defaultVoiceColor() const override { return m_defaultColor; }
	void setDefaultVoiceColor(const QString& color) override;
	QString renderStatusText() const override;
	QPixmap instrumentPortrait() const override;
	double instrumentPortraitOpacity() const override { return m_portraitOpacity; }
	QPixmap instrumentPortraitTall() const override;
	int instrumentPortraitHeight() const override { return m_portraitHeight; }
	const QVector<PhonemeInfo>& phonemeTimeline() const override;
	QString bankFolderPath() const override { return PathUtil::toAbsolute(m_bankFolder); }
	const QMap<double, double>& partCurvePoints(const QString& abbr) const override
	{
		// GUI-thread callers only (paint/hit-test/editing); the map
		// object is stable (curve entries are never erased), so a
		// reference avoids copying dense curves (48k+ points) per frame.
		static const QMap<double, double> empty;
		const auto it = m_partCurves.constFind(abbr);
		return it == m_partCurves.constEnd() ? empty : it.value();
	}
	void setPartCurvePoint(const QString& abbr, double tick, double value) override;
	void setPartCurvePoints(const QString& abbr, const QMap<double, double>& pts) override;
	double pitchDeviationAt(double absTick) const override { return pitdCentsAt(absTick); }
	void previewVoicebankNote(int midiKey, const QString& lyric,
			const QString& voiceColor, int velocity, bool sustainLoop = false,
			int toneShift = 0) override;
	void stopVoicebankPreview() override;
	bool glideVoicebankPreview(int midiKey) override;
	void onClipMoved(Clip* clip, int deltaTicks) override;
	void onClipDragEnded(Clip* clip) override;

public slots:
	// Called from the GUI thread (file dialog, loadSettings, importers
	// via QMetaObject).
	bool loadBank(const QString& folder);
	void setEngineModeSlot(int mode) { setEngineMode(mode); }
	void setExternalResamplerSlot(const QString& path) { setExternalResampler(path); }
	void setDefaultLyricSlot(const QString& lyric) { setDefaultLyric(lyric); }
	void setPhonemizerSlot(int phonemizer) { setPhonemizer(phonemizer); }
	bool setPhonemizerByNameSlot(const QString& nameOrType)
	{
		const int code = phonemizerCodeForName(nameOrType);
		if (code < 0)
			return false;
		setPhonemizer(code);
		return true;
	}
	void setDefaultVoiceColorSlot(const QString& color) { setDefaultVoiceColor(color); }
	// Import part expression curves (genc/brec/tenc/voic) as
	// "tick:value,tick:value" in absolute LMMS ticks.
	void setPartCurveSlot(const QString& abbr, const QString& points);
signals:
	void preRenderFinished(int rendered, bool cancelled);

private:
	struct SnapNote
	{
		QString lyric;
		QString color; // explicit per-note voice color ("" = explicit default)
		bool hasColor = false; // false = inherit instrument default color
		int pitch = 60;
		int velocity = 100; // LMMS note volume; default for exprVel
		// OpenUtau phoneme expressions (-1 = unset)
		float exprVel = -1, exprVol = -1, exprAtk = -1, exprDec = -1;
		float exprNorm = -1, exprMod = 0, exprModp = 0;
		int exprGen = 0, exprBre = 0, exprLpf = 0;
		int toneShift = 0, alternate = 0;
		bool direct = false;
		QString ovrAlias[3];
		float ovrOffsetTicks[3] = {};
		float ovrPreutterDelta[3] = {};
		float ovrOverlapDelta[3] = {};
		float ovrAttackDelta[3] = {};
		float ovrReleaseDelta[3] = {};
		float vibLength = 0, vibPeriod = 175, vibDepth = 25;
		float vibIn = 10, vibOut = 10, vibShift = 0, vibDrift = 0, vibVolLink = 0;
		double startMs = 0;
		double endMs = 0;
		std::vector<int> detuneCents; // sampled every 5 ms from note start
		double bendStartMs = 0; // ms offset of detuneCents[0] rel. note start (<= 0)
	};
	struct PhrasePhone
	{
		UtauOtoEntry entry;
		bool transition = false;
		int tone = 60;
		int velocity = 100; // effective VEL (con_vel / stretch source)
		float volume = 100; // effective VOL
		float atk = 100, dec = 0; // effective ATK/DEC (envelope Y)
		float modulation = 0; // effective MOD (0..100)
		float modp = 0; // effective MOD+ (0..100)
		int flagG = 0, flagP = 86, flagB = 0, flagH = 0;
		bool direct = false;
		bool crossfade = true; // OU UPhoneme.crossfade (NotClossfade consonants)
		bool isPreC = false, isTrailingVc = false;
		bool noNotes = false; // inserted phone: must not re-add group notes in Pass 2
		int phoneIndex = 0; // phoneme-lane override index within the note group
		float atkDelta = 0, relDelta = 0;
		const Note* sourceNote = nullptr;
		double positionMs = 0; // note start (absolute)
		double endMs = 0; // note end (absolute)
		double preutterMs = 0;
		double overlapMs = 0;
		double tailIntrudeMs = 0;
		double tailOverlapMs = 0;
		bool overlapped = false;
		double durationMs = 0; // until next phone position (or note end)
		double envelope[5][2] = {}; // ValidateEnvelope points (x rel. positionMs, gain %)
	};
	struct Phrase
	{
		double startMs = 0; // first phone pos - leading
		double endMs = 0;
		double leadingMs = 0;
		double tempo = 120.0;
		double startTick = 0; // LMMS tick corresponding to startMs
		double msPerTick = 10.0; // local tick duration at phrase tempo
		QVector<PhrasePhone> phones;
		QVector<SnapNote> notes;
		QString hashKey;
	};
	struct PhraseAudio
	{
		std::vector<SampleFrame> samples; // engine rate, from startMs
		double startMs = 0;
	};
	struct Snapshot
	{
		QVector<Phrase> phrases;
		QVector<PhonemeInfo> phonemes;
		QString hash;
	};

	// Phonemizer alias selection for one note (prev/next context passed
	// in by the snapshot builder; phonemizer selects the test strategy).
	static bool selectEntryFor(const UtauVoicebank& bank, const QString& lyric,
			int midiPitch, const QString& prevLyric, const QString& nextLyric,
			int posTick, int prevEndTick, int phonemizer, const QString& wantedColor,
			int alternate, const QString& overrideAlias,
			UtauOtoEntry& entry, QString& matchedTest);
	// Piecewise tempo map for tick<->ms conversion in snapshots.
	// Built from the song tempo automation clip when present
	// (Discrete = step segments like a USTX tempo map; Linear =
	// trapezoids), else one constant segment at the base tempo.
	struct TempoMap
	{
		QVector<double> segTicks;
		QVector<double> segBpms;
		QVector<double> segMs; // ms at each segment start tick
		double ticksPerQuarter = 48;
		bool isLinear = false;
		double bpmAt(double tick) const;
		double tickToMs(double tick) const;
		double msToTick(double ms) const;
		double msPerUstTickAt(double tick) const
		{ return 60000.0 / bpmAt(tick) / 480.0; }
	};
	static TempoMap buildTempoMap(double ticksPerQuarter);
	TempoMap tempoMapForSnapshot(double ticksPerQuarter) const;

	// Legacy effective strategy (0 VCV / 1 Presamp / 2 CVVC / 3 Direct)
	// for a lyric under the current phonemizer code; the EN-JA hybrid
	// resolves per lyric (Japanese -> VCV, otherwise -> CVVC/VCCV).
	int effectivePhonemizerFor(const QString& lyric) const;
	double pitchCentsAt(const Phrase& phrase, double absMs) const;
	double modPlusCentsAt(const Phrase& phrase, double absMs) const;
	std::shared_ptr<PhraseAudio> renderPhrase(const Phrase& phrase);
	std::shared_ptr<PhraseAudio> renderPhraseWorldline(const Phrase& phrase);
	std::shared_ptr<PhraseAudio> renderPhraseConcat(const Phrase& phrase);
	bool renderPhoneExternal(const PhrasePhone& phone, const Phrase& phrase,
			std::vector<SampleFrame>& sliceOut);
	bool renderPhoneSimple(const PhrasePhone& phone, std::vector<SampleFrame>& sliceOut,
			size_t* loopStartOut = nullptr, size_t* loopEndOut = nullptr);
	std::vector<SampleFrame> toEngineStereo(const std::vector<double>& mono, int fs) const;
	std::vector<int> buildPitchBend(const Note* note, double durationMs,
			int noteStartTick, const TempoMap& tempoMap,
			double prevAdjTone, bool prevContiguous, double* bendStartOut,
			double smoothStartMs = 0.0, double smoothLandMs = 0.0) const;
	double pitdCentsAt(double absTick) const;
	double songPosMs() const;
	// False when the track is muted (LMMS mutes non-solo tracks when a
	// track is soloed, so this covers solo too): muted tracks are not
	// snapshotted or rendered at all.
	bool isTrackAudible() const;
	void refreshSnapshot();
	void workerLoop();
	void insertPhraseCache(const QString& key, std::shared_ptr<PhraseAudio> audio);
	void clearPhraseCache();

	UtauVoicebank m_bank;
	QString m_bankFolder;
	QString m_defaultLyric = QStringLiteral("a");
	int m_engineMode = 0;
	int m_portamentoMode = 0; // 0 legacy clip-at-note, 1 smooth boundary glide
	QString m_externalResampler;
	QString m_resamplerFlags;
	int m_phonemizer = 0;
	QString m_defaultColor;
	// Part curves by expression abbr: absolute LMMS tick -> value.
	QMap<QString, QMap<double, double>> m_partCurves;

	// Character portrait from the voicebank (GUI-thread pixmap cache).
	QString m_portraitPath;
	QString m_portraitTallPath;
	int m_portraitHeight = 0;
	double m_portraitOpacity = 1.0;
	mutable QPixmap m_portraitCache;
	mutable QString m_portraitCachePath;
	mutable QPixmap m_portraitTallCache;
	mutable QString m_portraitTallCachePath;

	// Snapshot + phrase cache (snapshot swapped on GUI thread)
	mutable std::mutex m_snapshotMutex;
	std::mutex m_buildMutex; // serializes refreshSnapshot (export thread vs GUI debounce)
	QVector<PhonemeInfo> m_phonemeTimeline; // guarded by m_snapshotMutex
	std::shared_ptr<const Snapshot> m_snapshot;
	std::atomic<uint64_t> m_snapshotVersion{0};
	uint64_t m_queuedVersion = 0; // guarded by m_workerMutex
	std::atomic<bool> m_forceRender{false};
	mutable std::mutex m_cacheMutex;
	QMap<QString, std::shared_ptr<PhraseAudio>> m_phraseCache;
	size_t m_phraseCacheBytes = 0; // guarded by m_cacheMutex
	QVector<QString> m_phraseCacheOrder; // insertion order, FIFO eviction

	// Background render worker
	std::thread m_workerThread;
	std::mutex m_workerMutex;
	std::condition_variable m_workerCv;
	std::atomic<bool> m_workerStop{false};

	// Direct voicebank preview voice (editor click/hold): a single
	// monophonic slice played immediately from the bank, mixed in
	// play() even while the song is paused. Built on the GUI thread,
	// played on the audio thread; pos/gain are audio-thread only
	// after the voice is published under m_previewMutex.
	struct PreviewVoice
	{
		std::shared_ptr<const std::vector<SampleFrame>> samples;
		std::atomic<bool> releasing{false};
		double posFrames = 0;
		float gain = 1.0f;
		int baseKey = 60;
		std::atomic<double> targetCents{0.0};
		double currentCents = 0.0; // audio-thread only (smoothed)
		// Oto length extension: when looping, [loopStart, loopEnd) is
		// the steady region (consonant point -> cutoff) repeated while
		// held; otherwise the slice plays once to loopEnd (natural end).
		bool loop = false;
		size_t loopStart = 0;
		size_t loopEnd = 0;
	};
	struct PreviewSlice
	{
		std::shared_ptr<const std::vector<SampleFrame>> samples;
		size_t loopStart = 0;
		size_t loopEnd = 0;
	};
	std::mutex m_previewMutex;
	std::shared_ptr<PreviewVoice> m_previewVoice;
	QMap<QString, PreviewSlice> m_previewCache;
	QString m_lastPreviewLyric;
	std::chrono::steady_clock::time_point m_lastPreviewTime{};
	struct PreviewJob
	{
		int midiKey = 60;
		UtauOtoEntry entry;
		QString lyric;
		QString cacheKey;
		int vel100 = 100;
		int vel127 = 100;
		uint64_t generation = 0;
		std::shared_ptr<PreviewVoice> expectedVoice;
	};
	std::thread m_previewThread;
	std::mutex m_previewWorkMutex;
	std::condition_variable m_previewWorkCv;
	bool m_previewWorkStop = false; // guarded by m_previewWorkMutex
	bool m_hasPendingPreviewJob = false; // guarded by m_previewWorkMutex
	PreviewJob m_pendingPreviewJob; // guarded by m_previewWorkMutex
	std::atomic<uint64_t> m_previewGeneration{0};
	void mixPreviewVoice(SampleFrame* workingBuffer, f_cnt_t frames);
	std::shared_ptr<const std::vector<SampleFrame>> bakePreviewSlice(
			const UtauOtoEntry& entry, int midiKey, const QString& lyric,
			const QString& cacheKey, int vel100, int vel127);
	void publishPreviewVoice(const PreviewSlice& sliceInfo, int baseKey);
	void enqueuePreviewBake(int midiKey, const UtauOtoEntry& entry, const QString& lyric,
			int vel100, int vel127, const QString& cacheKey,
			const std::shared_ptr<PreviewVoice>& expectedVoice);
	void previewBakeLoop();

	// Playback state (audio thread only)
	double m_outputPosMs = 0;
	bool m_outputInit = false;

	QTimer* m_snapshotTimer = nullptr;
	QTimer* m_clipMoveTimer = nullptr; // coalesced forced rebuild after clip moves

	// Snapshot rebuild debounce (drag data floods hash changes).
	uint64_t m_pendingHash = 0;
	bool m_pendingHashValid = false;
	std::chrono::steady_clock::time_point m_pendingHashSince{};
	std::atomic<bool> m_forceSnapshotRebuild{false};
	std::chrono::steady_clock::time_point m_lastSnapshotBuildTime{};
	// Cached tempo map for snapshot building (signature-guarded).
	mutable std::mutex m_tempoCacheMutex;
	mutable TempoMap m_cachedTempoMap;
	mutable uint64_t m_cachedTempoSig = 0;
	mutable bool m_cachedTempoValid = false;

	friend class gui::UtauInstrumentView;
};

namespace gui
{

class UtauInstrumentView : public InstrumentView
{
	Q_OBJECT
public:
	UtauInstrumentView(Instrument* instrument, QWidget* parent);
	~UtauInstrumentView() override = default;

	QSize sizeHint() const override { return QSize(440, 560); }
	QSize minimumSizeHint() const override { return sizeHint(); }

protected slots:
	void refresh();
	void refreshStatusOnly();

private:
	std::chrono::steady_clock::time_point m_lastPianoPreviewTime{};
	int m_lastPianoPreviewKey = -1;

protected:
	void modelChanged() override;

private:
	UtauInstrument* m_instrument = nullptr;
	QLabel* m_bankLabel = nullptr;
	QLabel* m_infoLabel = nullptr;
	QLabel* m_renderStatusLabel = nullptr;
	QLabel* m_portraitLabel = nullptr;
	qint64 m_lastPortraitKey = 0;
	QLineEdit* m_defaultLyricEdit = nullptr;
	QComboBox* m_engineCombo = nullptr;
	QCheckBox* m_portamentoCheck = nullptr;
	QComboBox* m_phonemizerCombo = nullptr;
	QComboBox* m_phonemizerCategoryCombo = nullptr;
	QString m_phonemizerShownLang;
	void repopulatePhonemizerCombo(const QString& language);
	QComboBox* m_bankCombo = nullptr;
	QComboBox* m_resamplerCombo = nullptr;
	QString m_lastSingersDir = QStringLiteral("\x01");
	QString m_lastResamplersDir = QStringLiteral("\x01");
	QVector<QPair<QString, QString>> m_scannedBanks;
	QVector<QPair<QString, QString>> m_scannedResamplers;
	void refreshBankCombo();
	void refreshResamplerCombo();
	QLabel* m_externalLabel = nullptr;
	QLineEdit* m_flagsEdit = nullptr;
};

} // namespace gui
} // namespace lmms

#endif // LMMS_UTAU_INSTRUMENT_H
