/*
 * GenesisInstrument.h - Sega Genesis chip instrument (YM2612 FM + SN76489 PSG)
 *
 * Copyright (c) 2026 Utams Sakura contributors
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.
 */

#ifndef GENESIS_INSTRUMENT_H
#define GENESIS_INSTRUMENT_H

#include <array>
#include <cstdint>

#include "AutomatableModel.h"
#include "Instrument.h"
#include "InstrumentView.h"

class QComboBox;
class QLabel;

namespace lmms
{

namespace gui
{
class GenesisInstrumentView;
}

class GenesisInstrument : public Instrument
{
	Q_OBJECT
	friend class gui::GenesisInstrumentView;

public:
	GenesisInstrument(InstrumentTrack * track);
	~GenesisInstrument() override = default;

	void playNote(NotePlayHandle * note, SampleFrame * workingBuffer) override;
	void deleteNotePluginData(NotePlayHandle * note) override;

	void saveSettings(QDomDocument & doc, QDomElement & element) override;
	void loadSettings(const QDomElement & element) override;
	QString nodeName() const override;

	float desiredReleaseTimeMs() const override;

	gui::PluginView * instantiateView(QWidget * parent) override;

	// 0 = CHIP (authentic YM2612/SN76489 limits), 1 = SUPERNOVA (uncapped)
	IntModel m_quality;
	// 0 = Auto (FM channels first, then PSG), 1 = FM only, 2 = PSG only
	IntModel m_channelMode;
	FloatModel m_algorithm; // 0..7
	FloatModel m_feedback;  // 0..7
	FloatModel m_lfoSpeed;  // 0..7 (YM2612 LFO speed register)
	FloatModel m_lfoAms;    // 0..3 (amplitude modulation depth)
	FloatModel m_lfoPms;    // 0..7 (pitch modulation depth)

	std::array<FloatModel, 4> m_tl;      // total level 0..127 per operator
	std::array<FloatModel, 4> m_ratio; // operator frequency multiple
	std::array<FloatModel, 4> m_detune;  // -3..3 per operator
	// Per-operator envelope: [AR, DR, SL, RR]
	std::array<std::array<FloatModel, 4>, 4> m_env;
	std::array<FloatModel, 4> m_rs;  // rate scaling 0..3 (envelope key scale)
	std::array<FloatModel, 4> m_d2r; // secondary/sustain decay rate 0..31

	FloatModel m_psgSquareLevel; // 0..1
	FloatModel m_psgNoiseLevel;  // 0..1
	IntModel m_noiseMode;        // 0 = white noise, 1 = periodic noise
	FloatModel m_masterVolume;   // 0..2
	FloatModel m_masterTune;     // cents, -100..100
	IntModel m_preset;           // last applied preset index (saved only)

	struct Voice
	{
		bool psg = false;
		bool squareOn = true; // PSG tone source active
		bool noiseOn = false; // PSG noise LFSR source active
		int slot = -1;
		bool supernatural = false; // SUPERNOVA rendering for this voice
		double freq = 440.0;
		double gain = 1.0;
		double pan = 0.0;
		bool released = false;
		bool stolen = false;
		bool done = false;
		uint64_t seq = 0;

		// FM state (operators 0..3 = OP1..OP4)
		double phase[4] = {0, 0, 0, 0};
		double fbPrev = 0.0;
		double fbPrev2 = 0.0;
		double opFreq[4] = {0, 0, 0, 0};
		double opMul[4] = {1, 1, 1, 1};
		double tlGain[4] = {0, 0, 0, 0};
		double envLevel[4] = {0, 0, 0, 0};
		int envStage[4] = {0, 0, 0, 0}; // 0 attack, 1 decay, 2 sustain, 3 release, 4 off
		double attSec[4] = {0, 0, 0, 0};
		double decSec[4] = {0, 0, 0, 0};
		double d2rSec[4] = {0, 0, 0, 0};
		double relSec[4] = {0, 0, 0, 0};
		double envTime[4] = {0, 0, 0, 0};
		double susGain[4] = {0, 0, 0, 0};
		double egAcc = 0.0;
		int algorithm = 0;
		int feedback = 0;
		double outNorm = 0.35;
		// CHIP-mode internal-rate (53.333 kHz) interpolation state
		double chipPrev = 0.0;
		double chipCur = 0.0;
		double chipFrac = 0.0;
		bool chipInit = false;
		// CHIP-mode integer envelope state (GX model)
		int egVol[4] = {1023, 1023, 1023, 1023};
		int egSelAr[4] = {0, 0, 0, 0};
		int egShiftAr[4] = {0, 0, 0, 0};
		int egSelDr[4] = {0, 0, 0, 0};
		int egShiftDr[4] = {0, 0, 0, 0};
		int egSelD2[4] = {0, 0, 0, 0};
		int egShiftD2[4] = {0, 0, 0, 0};
		int egSelRr[4] = {0, 0, 0, 0};
		int egShiftRr[4] = {0, 0, 0, 0};
		int slIdx[4] = {0, 0, 0, 0};
		double envGainChip[4] = {0, 0, 0, 0};
		uint32_t egTick = 0;
		double lfoPhase = 0.0;
		double lfoFreq = 0.0;
		double lfoAmsDb = 0.0;
		double lfoPmsCents = 0.0;
		int key = 60;

		// PSG state
		double psgPhase = 0.0;
		double psgFreq = 440.0;
		uint32_t noiseReg = 1;
		double noisePhase = 0.0;
		double noiseClockFreq = 1000.0;
		double gateEnv = 0.0; // click-free fade in/out
	};

private:
	Voice * createVoice(NotePlayHandle * note);
	void freeVoice(Voice * voice);
	double renderVoice(Voice * voice, double dt);
	void retuneVoice(Voice * voice, double baseFreq);
	void refreshLiveFm(Voice * voice);
	double renderFmSample(Voice * voice, double dt, bool supernova);
	double renderPsgSample(Voice * voice, double dt, bool supernova);
	void stepEnvelopes(Voice * voice, double dt, bool supernova);
	double opOutput(Voice * voice, int op, double modCycles, bool supernova);

	static double tlToGain(int tl);
	static double sineValue(double phaseCycles, bool supernova);

	std::array<Voice *, 24> m_fmSlots{};
	std::array<Voice *, 16> m_psgSlots{};
	uint64_t m_nextSeq = 1;
};

namespace gui
{

class GenesisInstrumentView : public InstrumentView
{
	Q_OBJECT

public:
	GenesisInstrumentView(Instrument * instrument, QWidget * parent);
	~GenesisInstrumentView() override = default;

protected:
	void modelChanged() override;

private:
	void applyPreset(int index);
	void syncCombos();

	GenesisInstrument * m_synth;
	QComboBox * m_qualityCombo;
	QComboBox * m_channelCombo;
	QComboBox * m_noiseCombo;
	QComboBox * m_presetCombo;
	QLabel * m_algLabel = nullptr;
	bool m_syncing = false;
};

} // namespace gui

} // namespace lmms

#endif
