/*
 * GenesisInstrument.cpp - Sega Genesis chip instrument (YM2612 FM + SN76489 PSG)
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

#include "GenesisInstrument.h"

#include <cmath>

#include <QComboBox>
#include <QDomDocument>
#include <QDomElement>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>

#include "InstrumentTrack.h"
#include "Knob.h"
#include "NotePlayHandle.h"
#include "SampleFrame.h"
#include "embed.h"
#include "plugin_export.h"
#include "volume.h"

namespace lmms
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT genesisinstrument_plugin_descriptor =
{
	LMMS_STRINGIFY( PLUGIN_NAME ),
	"Sega Genesis Chip",
	QT_TRANSLATE_NOOP( "PluginBrowser",
			"YM2612 FM (6ch/4op) + SN76489 PSG chip instrument with CHIP and uncapped SUPERNOVA modes" ),
	"LMMS VST3 fork contributors",
	0x0100,
	Plugin::Type::Instrument,
	new PluginPixmapLoader( "logo" ),
	nullptr,
	nullptr,
} ;

} // extern "C"

namespace
{

// 1024-entry sine table for CHIP mode (phase-truncated, no interpolation)
const float * chipSineTable()
{
	static const auto table = [] {
		std::array<float, 1024> t{};
		for (int i = 0; i < 1024; ++i)
		{
			t[i] = static_cast<float>(std::sin(2.0 * 3.14159265358979323846 * i / 1024.0));
		}
		return t;
	}();
	return table.data();
}

const float kChipMultiples[] = {0.5f, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

float quantizeMultiple(float ratio)
{
	float best = kChipMultiples[0];
	float bestDiff = std::abs(ratio - best);
	for (float m : kChipMultiples)
	{
		const float d = std::abs(ratio - m);
		if (d < bestDiff)
		{
			bestDiff = d;
			best = m;
		}
	}
	return best;
}

} // namespace

static const int kEgInc[] = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 1, 1, 0, 1, 0, 1, 1, 1, 0, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 1, 1, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 1, 2, 2, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 4, 2, 2, 2, 4, 2, 4, 2, 4, 2, 4, 2, 4, 2, 4, 4, 4, 2, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 8, 4, 8, 4, 8, 4, 8, 4, 8, 4, 8, 4, 8, 4, 8, 8, 8, 4, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 8, 16, 16, 16, 16, 16, 16, 16, 16, 0, 0, 0, 0, 0, 0, 0, 0};
static const int kEgRateSelect[] = {144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 144, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 0, 8, 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128, 128};
static const int kEgRateShift[] = {11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 11, 10, 10, 10, 10, 9, 9, 9, 9, 8, 8, 8, 8, 7, 7, 7, 7, 6, 6, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 3, 3, 3, 3, 2, 2, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const int kSlIndex[] = {0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 992};

namespace
{

// Longest audible release tail; NotePlayHandle keeps a released voice alive
// for desiredReleaseTimeMs(), so both envelope models finish inside this cap.
constexpr double kChannelReleaseCapSec = 3.8;

// One 10-bit EG attenuation step = 96 / 1024 = 0.09375 dB; convert to a
// natural-log amplitude factor (exp(-vol * kEgAttnToNeper)).
constexpr double kEgAttnToNeper = 0.09375 * 2.302585092994046 / 20.0;
// Full attenuation (vol = 1023) in nepers and linear amplitude (~-96 dB).
constexpr double kEgFullAttenNeper = 1023.0 * kEgAttnToNeper;
constexpr double kEgMinGain = 1.62e-5;

// YM2612 LFO: 8 speeds (Hz), 4 AM depths (dB), 8 PM depths (cents).
const double kLfoHz[8] = {3.86, 5.41, 5.87, 6.22, 6.72, 9.47, 52.08, 83.33};
const double kLfoAmsDb[4] = {0.0, 1.4, 5.9, 11.8};
const double kLfoPmsCents[8] = {0.0, 3.4, 6.7, 10.0, 14.0, 20.0, 40.0, 80.0};

// GX/MAME envelope-rate index helpers (shared by createVoice and
// desiredReleaseTimeMs).
int egRateIndex(int rate, int ksr)
{
	return std::min(rate <= 0 ? 0 : 32 + (rate << 1) + ksr, 127);
}

int egReleaseIndex(int rrModel, int ksr)
{
	const int rr4 = std::clamp(static_cast<int>(std::lround((rrModel - 1) / 2.0)), 0, 15);
	return std::min(34 + (rr4 << 2) + ksr, 127);
}

// Seconds for the CHIP integer EG to release from full volume (0) to full
// attenuation (1023) at rate index idx; 1e9 when it takes longer than the cap.
double chipReleaseSeconds(int idx)
{
	static const auto table = [] {
		std::array<double, 128> out{};
		const uint32_t maxTicks = static_cast<uint32_t>(
				std::ceil(kChannelReleaseCapSec * 17767.0)) + 64;
		for (int i = 0; i < 128; ++i)
		{
			const int sel = kEgRateSelect[i];
			const int sh = kEgRateShift[i];
			int vol = 0;
			uint32_t tick = 0;
			while (vol < 1023 && tick < maxTicks)
			{
				++tick;
				if (sh == 0 || (tick & ((1u << sh) - 1u)) == 0)
				{
					vol += kEgInc[sel + static_cast<int>((tick >> sh) & 7u)];
				}
			}
			out[i] = vol >= 1023 ? static_cast<double>(tick) / 17767.0 : 1e9;
		}
		return out;
	}();
	return table[std::clamp(idx, 0, 127)];
}

// Average attenuation increment per EG tick for a rate index (for the
// uncapped mode's envelope timing, so CHIP and SUPERNOVA agree).
double egRatePerTick(int idx)
{
	idx = std::clamp(idx, 0, 127);
	const int sel = kEgRateSelect[idx];
	const int sh = kEgRateShift[idx];
	int sum = 0;
	for (int b = 0; b < 8; ++b)
	{
		sum += kEgInc[sel + b];
	}
	return (sum / 8.0) / static_cast<double>(1u << sh);
}

} // namespace

GenesisInstrument::GenesisInstrument(InstrumentTrack * track) :
	Instrument(track, &genesisinstrument_plugin_descriptor),
	m_quality(0, 0, 1, this, tr("Quality mode")),
	m_channelMode(0, 0, 2, this, tr("Channel mode")),
	m_algorithm(4.f, 0.f, 7.f, 1.f, this, tr("FM algorithm")),
	m_feedback(1.f, 0.f, 7.f, 1.f, this, tr("FM feedback")),
	m_lfoSpeed(0.f, 0.f, 7.f, 1.f, this, tr("LFO speed")),
	m_lfoAms(0.f, 0.f, 3.f, 1.f, this, tr("LFO AMS depth")),
	m_lfoPms(0.f, 0.f, 7.f, 1.f, this, tr("LFO PMS depth")),
	m_tl{{FloatModel(55.f, 0.f, 127.f, 1.f, this, tr("OP1 total level")),
	      FloatModel(18.f, 0.f, 127.f, 1.f, this, tr("OP2 total level")),
	      FloatModel(70.f, 0.f, 127.f, 1.f, this, tr("OP3 total level")),
	      FloatModel(8.f, 0.f, 127.f, 1.f, this, tr("OP4 total level"))}},
	m_ratio{{FloatModel(1.f, 0.5f, 16.f, 0.5f, this, tr("OP1 ratio")),
	         FloatModel(1.f, 0.5f, 16.f, 0.5f, this, tr("OP2 ratio")),
	         FloatModel(1.f, 0.5f, 16.f, 0.5f, this, tr("OP3 ratio")),
	         FloatModel(1.f, 0.5f, 16.f, 0.5f, this, tr("OP4 ratio"))}},
	m_detune{{FloatModel(0.f, -3.f, 3.f, 1.f, this, tr("OP1 detune")),
	          FloatModel(0.f, -3.f, 3.f, 1.f, this, tr("OP2 detune")),
	          FloatModel(0.f, -3.f, 3.f, 1.f, this, tr("OP3 detune")),
	          FloatModel(0.f, -3.f, 3.f, 1.f, this, tr("OP4 detune"))}},
	m_env{{{FloatModel(31.f, 0.f, 31.f, 1.f, this, tr("OP1 attack")),
	        FloatModel(20.f, 0.f, 31.f, 1.f, this, tr("OP1 decay")),
	        FloatModel(3.f, 0.f, 15.f, 1.f, this, tr("OP1 sustain level")),
	        FloatModel(16.f, 0.f, 31.f, 1.f, this, tr("OP1 release"))},
	       {FloatModel(31.f, 0.f, 31.f, 1.f, this, tr("OP2 attack")),
	        FloatModel(24.f, 0.f, 31.f, 1.f, this, tr("OP2 decay")),
	        FloatModel(0.f, 0.f, 15.f, 1.f, this, tr("OP2 sustain level")),
	        FloatModel(18.f, 0.f, 31.f, 1.f, this, tr("OP2 release"))},
	       {FloatModel(31.f, 0.f, 31.f, 1.f, this, tr("OP3 attack")),
	        FloatModel(16.f, 0.f, 31.f, 1.f, this, tr("OP3 decay")),
	        FloatModel(8.f, 0.f, 15.f, 1.f, this, tr("OP3 sustain level")),
	        FloatModel(16.f, 0.f, 31.f, 1.f, this, tr("OP3 release"))},
	       {FloatModel(31.f, 0.f, 31.f, 1.f, this, tr("OP4 attack")),
	        FloatModel(26.f, 0.f, 31.f, 1.f, this, tr("OP4 decay")),
	        FloatModel(0.f, 0.f, 15.f, 1.f, this, tr("OP4 sustain level")),
	        FloatModel(18.f, 0.f, 31.f, 1.f, this, tr("OP4 release"))}}},
	m_rs{{FloatModel(0.f, 0.f, 3.f, 1.f, this, tr("OP1 rate scale")),
	      FloatModel(0.f, 0.f, 3.f, 1.f, this, tr("OP2 rate scale")),
	      FloatModel(0.f, 0.f, 3.f, 1.f, this, tr("OP3 rate scale")),
	      FloatModel(0.f, 0.f, 3.f, 1.f, this, tr("OP4 rate scale"))}},
	m_d2r{{FloatModel(0.f, 0.f, 31.f, 1.f, this, tr("OP1 decay2")),
	       FloatModel(0.f, 0.f, 31.f, 1.f, this, tr("OP2 decay2")),
	       FloatModel(0.f, 0.f, 31.f, 1.f, this, tr("OP3 decay2")),
	       FloatModel(0.f, 0.f, 31.f, 1.f, this, tr("OP4 decay2"))}},
	m_psgSquareLevel(0.7f, 0.f, 1.f, 0.01f, this, tr("PSG square level")),
	m_psgNoiseLevel(0.5f, 0.f, 1.f, 0.01f, this, tr("PSG noise level")),
	m_noiseMode(0, 0, 1, this, tr("PSG noise type")),
	m_masterVolume(0.9f, 0.f, 4.f, 0.01f, this, tr("Master volume")),
	m_masterTune(0.f, -100.f, 100.f, 1.f, this, tr("Master tune")),
	m_preset(5, 0, 180, this, tr("Patch preset"))
{
	m_fmSlots.fill(nullptr);
	m_psgSlots.fill(nullptr);
}

double GenesisInstrument::tlToGain(int tl)
{
	// YM2612 total level: 0.75 dB per step, 127 steps ~ 95 dB range
	return std::pow(10.0, -0.75 * std::clamp(tl, 0, 127) / 20.0);
}

double GenesisInstrument::sineValue(double phaseCycles, bool supernova)
{
	const double frac = phaseCycles - std::floor(phaseCycles);
	if (supernova)
	{
		return std::sin(frac * 2.0 * 3.14159265358979323846);
	}
	const int index = static_cast<int>(frac * 1024.0) & 1023;
	return chipSineTable()[index];
}

GenesisInstrument::Voice * GenesisInstrument::createVoice(NotePlayHandle * note)
{
	auto * voice = new GenesisInstrument::Voice;
	voice->seq = m_nextSeq++;
	const bool supernova = m_quality.value() == 1;
	voice->supernatural = supernova;

	const double tuneFactor = std::pow(2.0, m_masterTune.value() / 1200.0);
	voice->freq = note->frequency() * tuneFactor;
	// LMMS applies note volume (0..200%, 100 = full) and panning to the
	// rendered note buffer after playNote(), so the instrument itself
	// stays at unity; only CHIP PSG needs a compensation factor below.
	voice->gain = 1.0;
	voice->key = note->key();
	{
		const int speedIdx = std::clamp(static_cast<int>(std::lround(m_lfoSpeed.value())), 0, 7);
		const int amsIdx = std::clamp(static_cast<int>(std::lround(m_lfoAms.value())), 0, 3);
		const int pmsIdx = std::clamp(static_cast<int>(std::lround(m_lfoPms.value())), 0, 7);
		voice->lfoFreq = kLfoHz[speedIdx];
		voice->lfoAmsDb = kLfoAmsDb[amsIdx];
		voice->lfoPmsCents = kLfoPmsCents[pmsIdx];
	}

	const int fmCap = supernova ? 24 : 6;
	const int psgCap = supernova ? 16 : 4;
	const int squareCap = supernova ? 12 : 3;

	auto slotFree = [](const GenesisInstrument::Voice * slot) {
		return !slot || slot->done || slot->stolen;
	};

	int fmFree = -1;
	for (int i = 0; i < fmCap; ++i)
	{
		if (slotFree(m_fmSlots[i]))
		{
			fmFree = i;
			break;
		}
	}
	int psgFree = -1;
	for (int i = 0; i < psgCap; ++i)
	{
		if (slotFree(m_psgSlots[i]))
		{
			psgFree = i;
			break;
		}
	}

	// Voice stealing: release tails are cut before any held note, and
	// within a group the oldest note goes first.
	auto stealOldest = [](GenesisInstrument::Voice *const *list, int cap) {
		int best = -1;
		uint64_t bestSeq = ~uint64_t{0};
		bool bestReleasing = false;
		for (int i = 0; i < cap; ++i)
		{
			GenesisInstrument::Voice *v = list[i];
			if (!v)
			{
				continue;
			}
			const bool releasing = v->released || v->done;
			if (best < 0 || (releasing && !bestReleasing) ||
					(releasing == bestReleasing && v->seq < bestSeq))
			{
				best = i;
				bestSeq = v->seq;
				bestReleasing = releasing;
			}
		}
		if (best >= 0 && list[best])
		{
			list[best]->stolen = true;
			list[best]->slot = -1;
		}
		return std::max(best, 0);
	};
	auto stealOldestFm = [this, fmCap, &stealOldest]() {
		return stealOldest(m_fmSlots.data(), fmCap);
	};
	auto stealOldestPsg = [this, psgCap, &stealOldest]() {
		return stealOldest(m_psgSlots.data(), psgCap);
	};

	const int channelMode = m_channelMode.value();

	bool usePsg = false;
	if (channelMode == 2)
	{
		usePsg = true;
	}
	else if (channelMode == 0 && fmFree < 0 && psgFree >= 0)
	{
		usePsg = true; // Auto: spill into PSG before stealing an FM channel
	}

	if (usePsg)
	{
		const int slot = psgFree >= 0 ? psgFree : stealOldestPsg();
		voice->psg = true;
		voice->slot = slot;
		m_psgSlots[slot] = voice;
		voice->pan = ((slot % 6) - 2.5) * 0.10;
		const double sqLevel = m_psgSquareLevel.value();
		const double nzLevel = m_psgNoiseLevel.value();
		if (channelMode == 2)
		{
			// PSG-only: the Square/Noise level knobs select (and mix) the
			// tone and noise generators of every note, so noise presets
			// (Square level 0) actually voice the noise channel.
			voice->squareOn = sqLevel > 0.0005;
			voice->noiseOn = nzLevel > 0.0005;
		}
		else
		{
			// Auto / FM-only spill: hardware PSG layout - the first three
			// spill voices use the tone generators, the fourth the noise one.
			voice->squareOn = slot < squareCap && sqLevel > 0.0005;
			voice->noiseOn = slot >= squareCap && nzLevel > 0.0005;
		}

		if (supernova)
		{
			voice->psgFreq = voice->freq;
		}
		else
		{
			// SN76489: tone = clock / (32 * count), count 1..1023.
			const double clockHz = 3579545.0;
			int count = static_cast<int>(std::lround(clockHz / (32.0 * std::max(voice->freq, 1.0))));
			count = std::clamp(count, 1, 1023);
			voice->psgFreq = clockHz / (32.0 * count);
		}
		// Noise shift clock at 16x the note frequency: periodic noise (one
		// high bit circulating a 16-bit LFSR) then sounds at the played
		// note (clock / 16), and white noise brightness tracks the key;
		// at A4 the shift rate is ~7 kHz, the SN76489's /512 rate.
		voice->noiseClockFreq = std::clamp(voice->psgFreq * 16.0, 20.0, 200000.0);
		voice->noiseReg = 0x8000;
		if (!supernova)
		{
			// CHIP: 2 dB-step volume quantization from note velocity
			static const float kPsgVol[16] = {1.f, 0.7943f, 0.6309f, 0.5012f, 0.3981f, 0.3162f,
			                                  0.2512f, 0.1995f, 0.1585f, 0.1259f, 0.1f, 0.0794f,
			                                  0.0631f, 0.0501f, 0.0398f, 0.f};
			// PSG has no gain above 0 dB: quantize note volume to the
			// 2 dB volume ladder (steps 0..14, 15 = silence). LMMS still
			// multiplies the buffer by the raw note volume afterwards, so
			// divide that back out to land on the quantized ladder level.
			const double raw = std::clamp(static_cast<double>(note->getVolume()) / DefaultVolume, 0.0, 2.0);
			if (raw <= 1e-4)
			{
				voice->gain = 0.0;
			}
			else
			{
				const double g = std::min(raw, 1.0);
				const int att = std::clamp(static_cast<int>(std::lround(-10.0 * std::log10(g))), 0, 15);
				voice->gain = kPsgVol[att] / raw;
			}
		}
	}
	else
	{
		const int slot = fmFree >= 0 ? fmFree : stealOldestFm();
		voice->slot = slot;
		m_fmSlots[slot] = voice;
		voice->pan = ((slot % 6) - 2.5) * 0.12;
		voice->algorithm = m_algorithm.value();
		voice->feedback = m_feedback.value();
		// Fixed channel gain (the console mixes six channels through a 9-bit
		// DAC): operator TL stays a real level control instead of being
		// normalized away per patch, so the Level knobs work as expected.
		voice->outNorm = 0.35;

		// Key-scaled envelopes (higher notes move faster, like KSR). The
		// SUPERNOVA mode uses the same rate tables/timing as CHIP expressed
		// as analog exponential segments, so presets match between modes.
		for (int op = 0; op < 4; ++op)
		{
			float ratio = m_ratio[op].value();
			if (!supernova)
			{
				ratio = quantizeMultiple(ratio);
			}
			const double detuneCents = m_detune[op].value() * (supernova ? 25.0 : 6.8);
			voice->opMul[op] = ratio * std::pow(2.0, detuneCents / 1200.0);
			voice->opFreq[op] = voice->freq * voice->opMul[op];
			voice->tlGain[op] = tlToGain(static_cast<int>(std::lround(m_tl[op].value())));
			const int arRaw = std::clamp(static_cast<int>(std::lround(m_env[op][0].value())), 0, 31);
			const int drRaw = std::clamp(static_cast<int>(std::lround(m_env[op][1].value())), 0, 31);
			const int rrRaw = std::clamp(static_cast<int>(std::lround(m_env[op][3].value())), 0, 31);
			const int sl = std::clamp(static_cast<int>(std::lround(m_env[op][2].value())), 0, 15);
			const int slIdx = kSlIndex[sl];
			// Same 10-bit attenuation ladder as the CHIP EG (SL 0-14 = 3 dB
			// steps, SL 15 = 93 dB) so both modes share sustain levels.
			voice->susGain[op] = std::pow(10.0, -slIdx * 0.09375 / 20.0);

			static const int kFnum[12] = {617, 653, 692, 733, 777, 823, 872, 924, 979, 1037, 1099, 1164};
			const int relKey = std::clamp(voice->key - 36, 0, 127);
			const int kc = std::min(relKey / 12, 7) * 4 + ((kFnum[relKey % 12] >> 8) & 3);
			const int rsOp = std::clamp(static_cast<int>(std::lround(m_rs[op].value())), 0, 3);
			const int ksr = kc >> (3 - rsOp);
			const int arIdx = egRateIndex(arRaw, ksr);
			const int drIdx = egRateIndex(drRaw, ksr);
			const int d2Idx = egRateIndex(std::clamp(static_cast<int>(std::lround(m_d2r[op].value())), 0, 31), ksr);
			int rrIdx = egReleaseIndex(rrRaw, ksr);
			// Release tails stay inside the release cap: low RR (or RR 0 in
			// chip-origin presets) can otherwise take tens of seconds and get
			// truncated by the note handle.
			while (rrIdx < 127 && chipReleaseSeconds(rrIdx) > kChannelReleaseCapSec)
			{
				++rrIdx;
			}

			if (supernova)
			{
				// Continuous analog counterparts of the CHIP integer EG,
				// derived from the same attenuation values:
				//  attack:  vol(t) = 1024 * exp(-t / tau) - 1,
				//           amplitude = exp(-k * vol), tau = 16 / (inc * 17767)
				//  decay:   attenuation grows linearly -> exponential amplitude
				//           with time constant 1 / (k * inc * 17767), ending
				//           at the sustain attenuation (not an RC approach)
				//  release: full 1023-step attenuation after chipReleaseSeconds()
				//  sustain: same secondary decay (D2R) rate as CHIP
				const double incA = egRatePerTick(arIdx);
				const double incD = egRatePerTick(drIdx);
				const double incD2 = egRatePerTick(d2Idx);
				voice->envTime[op] = 0.0;
				if (arIdx >= 94)
				{
					// GX: maximum attack rate bypasses the attack phase.
					voice->envLevel[op] = 1.0;
					voice->envStage[op] = slIdx == 0 ? 2 : 1;
				}
				voice->attSec[op] = (arRaw <= 0 || incA <= 0.0) ? 1e9 : 16.0 / (incA * 17767.0);
				voice->decSec[op] = (drRaw <= 0 || incD <= 0.0) ? 1e9
						: 1.0 / (kEgAttnToNeper * incD * 17767.0);
				voice->d2rSec[op] = incD2 <= 0.0 ? 1e9
						: 1.0 / (kEgAttnToNeper * incD2 * 17767.0);
				voice->relSec[op] = chipReleaseSeconds(rrIdx);
			}
			else
			{
				// CHIP integer-EG tables/state. SUPERNOVA uses the analog
				// envelope state (envLevel/envStage start at attack 0).
				voice->egSelAr[op] = kEgRateSelect[arIdx];
				voice->egShiftAr[op] = kEgRateShift[arIdx];
				voice->egSelDr[op] = kEgRateSelect[drIdx];
				voice->egShiftDr[op] = kEgRateShift[drIdx];
				voice->egSelD2[op] = kEgRateSelect[d2Idx];
				voice->egShiftD2[op] = kEgRateShift[d2Idx];
				voice->egSelRr[op] = kEgRateSelect[rrIdx];
				voice->egShiftRr[op] = kEgRateShift[rrIdx];
				voice->slIdx[op] = slIdx;
				voice->egVol[op] = 1023;
				voice->envGainChip[op] = 0.0;
				if (arIdx >= 94)
				{
					// GX: attack blocked at max rate -> jump to decay/sustain
					voice->egVol[op] = 0;
					voice->envStage[op] = voice->slIdx[op] == 0 ? 2 : 1;
					voice->envGainChip[op] = 1.0;
				}
			}
		}
	}
	return voice;
}

void GenesisInstrument::freeVoice(GenesisInstrument::Voice * voice)
{
	if (!voice || voice->slot < 0)
	{
		return;
	}
	if (voice->psg)
	{
		if (voice->slot < static_cast<int>(m_psgSlots.size()) && m_psgSlots[voice->slot] == voice)
		{
			m_psgSlots[voice->slot] = nullptr;
		}
	}
	else if (voice->slot < static_cast<int>(m_fmSlots.size()) && m_fmSlots[voice->slot] == voice)
	{
		m_fmSlots[voice->slot] = nullptr;
	}
}

void GenesisInstrument::stepEnvelopes(GenesisInstrument::Voice * voice, double dt, bool supernova)
{
	const auto step = [voice](double h) {
		for (int op = 0; op < 4; ++op)
		{
			double & level = voice->envLevel[op];
			int & stage = voice->envStage[op];
			const double sustain = voice->susGain[op];
			switch (stage)
			{
			case 0: // attack (mirrors the CHIP attenuation curve)
			{
				voice->envTime[op] += h;
				const double vol = 1024.0 * std::exp(-voice->envTime[op] / voice->attSec[op]) - 1.0;
				if (vol <= 0.0)
				{
					level = 1.0;
					stage = sustain >= 0.999 ? 2 : 1;
				}
				else
				{
					level = std::exp(-kEgAttnToNeper * vol);
				}
				break;
			}
			case 1: // decay to sustain
				level *= std::exp(-h / voice->decSec[op]);
				if (level <= sustain)
				{
					level = sustain;
					stage = 2;
				}
				break;
			case 2: // sustain: secondary decay (D2R), same as CHIP
				if (voice->d2rSec[op] < 1e8)
				{
					level *= std::exp(-h / voice->d2rSec[op]);
					if (level < kEgMinGain)
					{
						level = kEgMinGain;
					}
				}
				break;
			case 3: // release; relSec is the full tail to -96 dB (1023 steps)
				level *= std::exp(-kEgFullAttenNeper * h / voice->relSec[op]);
				if (level <= kEgMinGain)
				{
					level = 0.0;
					stage = 4;
				}
				break;
			default:
				break;
			}
		}
	};

	if (supernova)
	{
		step(dt);
	}
	else
	{
	// CHIP mode: integer envelope generator (GX/MAME model). vol is an
	// attenuation index 0..1023 (0 = loudest); ticks at Fs/3 of the
	// 53.3 kHz internal rate (~17.8 kHz), rate-selected increments.
	voice->egAcc += dt * 17767.0;
	int guard = 0;
	while (voice->egAcc >= 1.0 && guard < 16)
	{
		voice->egAcc -= 1.0;
		++guard;
		++voice->egTick;
		const uint32_t tc = voice->egTick;
		for (int op = 0; op < 4; ++op)
		{
			int & vol = voice->egVol[op];
			int & stage = voice->envStage[op];
			const int oldVol = vol;
			auto tickHit = [tc](int sh) { return sh == 0 || (tc & ((1u << sh) - 1)) == 0; };
			auto incOf = [tc](int sel, int sh) { return kEgInc[sel + static_cast<int>((tc >> sh) & 7u)]; };
			switch (stage)
			{
			case 0: // attack: exponential approach to 0 attenuation
				if (tickHit(voice->egShiftAr[op]))
				{
					vol += (~vol * incOf(voice->egSelAr[op], voice->egShiftAr[op])) >> 4;
					if (vol <= 0)
					{
						vol = 0;
						stage = voice->slIdx[op] == 0 ? 2 : 1;
					}
				}
				break;
			case 1: // decay to sustain level
				if (tickHit(voice->egShiftDr[op]))
				{
					vol += incOf(voice->egSelDr[op], voice->egShiftDr[op]);
					if (vol >= voice->slIdx[op])
					{
						vol = voice->slIdx[op];
						stage = 2;
					}
				}
				break;
			case 2: // sustain: secondary decay (D2R), usually holds
				if (tickHit(voice->egShiftD2[op]))
				{
					vol += incOf(voice->egSelD2[op], voice->egShiftD2[op]);
					if (vol > 1023)
					{
						vol = 1023;
					}
				}
				break;
			case 3: // release
				if (tickHit(voice->egShiftRr[op]))
				{
					vol += incOf(voice->egSelRr[op], voice->egShiftRr[op]);
					if (vol >= 1023)
					{
						vol = 1023;
						stage = 4;
					}
				}
				break;
			default:
				break;
			}
			if (vol != oldVol)
			{
				voice->envGainChip[op] = std::pow(10.0, -vol * 0.09375 / 20.0);
			}
		}
	}
	if (guard == 16)
	{
		voice->egAcc = 0.0;
	}
	}

	if (voice->released)
	{
		bool allOff = true;
		for (int op = 0; op < 4; ++op)
		{
			if (voice->envStage[op] != 4)
			{
				allOff = false;
				break;
			}
		}
		voice->done = allOff;
	}
}

double GenesisInstrument::opOutput(GenesisInstrument::Voice * voice, int op, double modCycles, bool supernova)
{
	const double envGain = supernova ? std::clamp(voice->envLevel[op], 0.0, 1.0)
	                             : voice->envGainChip[op];
	double out = sineValue(voice->phase[op] + modCycles, supernova) * voice->tlGain[op] * envGain;
	if (!supernova)
	{
		// Discrete-DAC ladder masking (GX op_mask): low 5 bits cleared
		// on carrier outputs per algorithm (DX OP1..OP4 order).
		static const bool kMask[8][4] = {
			{false, false, false, true},  {false, false, false, true},
			{false, false, false, true},  {false, false, false, true},
			{false, true, false, true},   {false, true, true, true},
			{false, true, true, true},    {true, true, true, true}};
		if (kMask[voice->algorithm][op])
		{
			// GX clears the low 5 bits of the two's-complement 14-bit
			// carrier output, which truncates toward zero for both signs.
			const double step = 32.0 / 8191.0;
			out = std::trunc(out / step) * step;
		}
	}
	return out;
}

double GenesisInstrument::renderFmSample(GenesisInstrument::Voice * voice, double dt, bool supernova)
{
	if (voice->done)
	{
		return 0.0;
	}
	stepEnvelopes(voice, dt, supernova);
	voice->lfoPhase += voice->lfoFreq * dt;
	if (voice->lfoPhase >= 1.0)
	{
		voice->lfoPhase -= std::floor(voice->lfoPhase);
	}
	// CHIP LFO is a 128-step triangle wave (GX/Kega); SUPERNOVA a sine.
	const double lfoPh = supernova ? voice->lfoPhase
		: std::floor(voice->lfoPhase * 128.0) / 128.0;
	const double lfoSine = supernova ? sineValue(lfoPh, true)
		: (lfoPh < 0.5 ? (lfoPh * 4.0 - 1.0) : (3.0 - lfoPh * 4.0));
	const double lfoFreqMul = std::pow(2.0, voice->lfoPmsCents * lfoSine / 1200.0);

	// YM2612 modulation scaling: a full-scale operator output (14-bit signed,
	// ~+-8170) feeds a carrier at opout>>1 in 10-bit phase units (1024 = one
	// cycle), i.e. about 4 cycles at full scale. Feedback uses the same
	// 14-bit scale: (prev1 + prev2) >> (10 - fb), off at fb 0.
	constexpr double kModCycles = 4.0;
	const double fbMod = voice->feedback > 0
		? (voice->fbPrev + voice->fbPrev2) * std::pow(2.0, voice->feedback - 7)
		: 0.0;
	const double o1 = opOutput(voice, 0, fbMod, supernova);
	double o2 = 0.0, o3 = 0.0, o4 = 0.0, out = 0.0;

	// Routing follows the YM2612 algorithm table (ymfm/MAME output_4op):
	// operators are OP1..OP4; OP4 is the final carrier in algorithms 0-3.
	switch (voice->algorithm)
	{
	case 0: // O1 -> O2 -> O3 -> O4 (out O4)
		o2 = opOutput(voice, 1, o1 * kModCycles, supernova);
		o3 = opOutput(voice, 2, o2 * kModCycles, supernova);
		o4 = opOutput(voice, 3, o3 * kModCycles, supernova);
		out = o4;
		break;
	case 1: // (O1 + O2) -> O3 -> O4 (out O4)
		o2 = opOutput(voice, 1, 0.0, supernova);
		o3 = opOutput(voice, 2, (o1 + o2) * kModCycles, supernova);
		o4 = opOutput(voice, 3, o3 * kModCycles, supernova);
		out = o4;
		break;
	case 2: // (O2 -> O3) + O1 -> O4 (out O4)
		o2 = opOutput(voice, 1, 0.0, supernova);
		o3 = opOutput(voice, 2, o2 * kModCycles, supernova);
		o4 = opOutput(voice, 3, (o1 + o3) * kModCycles, supernova);
		out = o4;
		break;
	case 3: // (O1 -> O2) + O3 -> O4 (out O4)
		o2 = opOutput(voice, 1, o1 * kModCycles, supernova);
		o3 = opOutput(voice, 2, 0.0, supernova);
		o4 = opOutput(voice, 3, (o2 + o3) * kModCycles, supernova);
		out = o4;
		break;
	case 4: // (O1 -> O2) + (O3 -> O4) (out O2 + O4)
		o2 = opOutput(voice, 1, o1 * kModCycles, supernova);
		o3 = opOutput(voice, 2, 0.0, supernova);
		o4 = opOutput(voice, 3, o3 * kModCycles, supernova);
		out = o2 + o4;
		break;
	case 5: // O1 -> O2, O1 -> O3, O1 -> O4 (out O2 + O3 + O4)
		o2 = opOutput(voice, 1, o1 * kModCycles, supernova);
		o3 = opOutput(voice, 2, o1 * kModCycles, supernova);
		o4 = opOutput(voice, 3, o1 * kModCycles, supernova);
		out = o2 + o3 + o4;
		break;
	case 6: // (O1 -> O2) + O3 + O4 (out O2 + O3 + O4)
		o2 = opOutput(voice, 1, o1 * kModCycles, supernova);
		o3 = opOutput(voice, 2, 0.0, supernova);
		o4 = opOutput(voice, 3, 0.0, supernova);
		out = o2 + o3 + o4;
		break;
	default: // 7: O1 + O2 + O3 + O4 summed (additive)
		o2 = opOutput(voice, 1, 0.0, supernova);
		o3 = opOutput(voice, 2, 0.0, supernova);
		o4 = opOutput(voice, 3, 0.0, supernova);
		out = o1 + o2 + o3 + o4;
		break;
	}

	voice->fbPrev2 = voice->fbPrev;
	voice->fbPrev = o1;
	for (int op = 0; op < 4; ++op)
	{
		voice->phase[op] += voice->opFreq[op] * dt * lfoFreqMul;
		if (voice->phase[op] >= 1.0)
		{
			voice->phase[op] -= std::floor(voice->phase[op]);
		}
	}

	// The YM2612 clamps each channel's summed carriers to 14-bit full
	// scale before the DAC output; SUPERNOVA is uncapped.
	if (!supernova)
	{
		out = std::clamp(out, -1.0, 1.0);
	}
	double sample = out * voice->outNorm;
	// LFO amplitude modulation (both modes; depth 0 = off)
	sample *= std::pow(10.0, -voice->lfoAmsDb * (0.5 - 0.5 * lfoSine) / 20.0);
	return sample;
}

double GenesisInstrument::renderPsgSample(GenesisInstrument::Voice * voice, double dt, bool supernova)
{
	if (voice->done)
	{
		return 0.0;
	}
	double out = 0.0;
	if (voice->squareOn)
	{
		voice->psgPhase += voice->psgFreq * dt;
		if (voice->psgPhase >= 1.0)
		{
			voice->psgPhase -= std::floor(voice->psgPhase);
		}
		out += (voice->psgPhase < 0.5 ? 1.0 : -1.0) * m_psgSquareLevel.value();
	}
	if (voice->noiseOn)
	{
		voice->noisePhase += voice->noiseClockFreq * dt;
		while (voice->noisePhase >= 1.0)
		{
			voice->noisePhase -= 1.0;
			uint32_t r = voice->noiseReg;
			bool fb;
			if (m_noiseMode.value() == 0)
			{
				// Genesis white noise: parity of bits 0 and 3 (16-bit LFSR)
				uint32_t v = r & 0x0009u;
				v ^= v >> 8;
				v ^= v >> 4;
				v ^= v >> 2;
				v ^= v >> 1;
				fb = (v & 1u) != 0;
			}
			else
			{
				fb = (r & 1u) != 0;
			}
			voice->noiseReg = (r >> 1) | (fb ? 0x8000u : 0u);
		}
		const bool bit = (voice->noiseReg & 1u) != 0;
		if (m_noiseMode.value() == 0)
		{
			out += (bit ? 1.0 : -1.0) * m_psgNoiseLevel.value();
		}
		else
		{
			// "Periodic" noise on the Sega PSG is a 1/16 duty pulse (the
			// 16-bit LFSR only feeds back bit 0). Center it on zero as the
			// console's AC-coupled output would, instead of carrying a
			// -0.875 DC mean.
			out += (bit ? 1.875 : -0.125) * m_psgNoiseLevel.value();
		}
	}

	// Click-free gate (the real PSG keys instantly; we soften only the edges)
	if (voice->released)
	{
		voice->gateEnv = std::max(0.0, voice->gateEnv - dt * 100.0);
		if (voice->gateEnv <= 0.0)
		{
			voice->done = true;
			return 0.0;
		}
	}
	else
	{
		voice->gateEnv = std::min(1.0, voice->gateEnv + dt * 200.0);
	}

	double sample = out * voice->gateEnv * 0.5;
	if (!supernova)
	{
		// CHIP mode: the SN76489 is an analog mixer; its volume ladder
		// is already applied, so only the output range is bounded.
		sample = std::clamp(sample, -1.0, 1.0);
	}
	return sample;
}

void GenesisInstrument::refreshLiveFm(GenesisInstrument::Voice * voice)
{
	// Knob edits act on held notes, as register writes do on the YM2612.
	voice->algorithm = std::clamp(static_cast<int>(std::lround(m_algorithm.value())), 0, 7);
	voice->feedback = std::clamp(static_cast<int>(std::lround(m_feedback.value())), 0, 7);
	for (int op = 0; op < 4; ++op)
	{
		double ratio = m_ratio[op].value();
		if (!voice->supernatural)
		{
			ratio = quantizeMultiple(static_cast<float>(ratio));
		}
		const double detuneCents = m_detune[op].value() * (voice->supernatural ? 25.0 : 6.8);
		voice->opMul[op] = ratio * std::pow(2.0, detuneCents / 1200.0);
		voice->tlGain[op] = tlToGain(static_cast<int>(std::lround(m_tl[op].value())));
	}
	const int speedIdx = std::clamp(static_cast<int>(std::lround(m_lfoSpeed.value())), 0, 7);
	const int amsIdx = std::clamp(static_cast<int>(std::lround(m_lfoAms.value())), 0, 3);
	const int pmsIdx = std::clamp(static_cast<int>(std::lround(m_lfoPms.value())), 0, 7);
	voice->lfoFreq = kLfoHz[speedIdx];
	voice->lfoAmsDb = kLfoAmsDb[amsIdx];
	voice->lfoPmsCents = kLfoPmsCents[pmsIdx];
}

void GenesisInstrument::retuneVoice(GenesisInstrument::Voice * voice, double baseFreq)
{
	const bool freqChanged = std::abs(baseFreq - voice->freq) > 1e-7 * std::max(voice->freq, 1.0);
	voice->freq = baseFreq;
	if (voice->psg)
	{
		if (!freqChanged)
		{
			return;
		}
		if (voice->supernatural)
		{
			voice->psgFreq = baseFreq;
		}
		else
		{
			const double clockHz = 3579545.0;
			int count = static_cast<int>(std::lround(clockHz / (32.0 * std::max(baseFreq, 1.0))));
			count = std::clamp(count, 1, 1023);
			voice->psgFreq = clockHz / (32.0 * count);
		}
		voice->noiseClockFreq = std::clamp(voice->psgFreq * 16.0, 20.0, 200000.0);
	}
	else
	{
		for (int op = 0; op < 4; ++op)
		{
			voice->opFreq[op] = baseFreq * voice->opMul[op];
		}
	}
}

double GenesisInstrument::renderVoice(GenesisInstrument::Voice * voice, double dt)
{
	return voice->psg ? renderPsgSample(voice, dt, voice->supernatural)
	                  : renderFmSample(voice, dt, voice->supernatural);
}

void GenesisInstrument::playNote(NotePlayHandle * note, SampleFrame * workingBuffer)
{
	if (!note->m_pluginData)
	{
		note->m_pluginData = createVoice(note);
	}
	auto * voice = static_cast<GenesisInstrument::Voice *>(note->m_pluginData);
	if (voice->stolen || voice->done)
	{
		return;
	}

	// Follow live pitch changes (pitch wheel, master pitch, microtuner,
	// track detune), the live master tune knob and live FM knobs.
	if (!voice->psg)
	{
		refreshLiveFm(voice);
	}
	retuneVoice(voice, static_cast<double>(note->frequency()) *
			std::pow(2.0, m_masterTune.value() / 1200.0));

	if (note->isReleased() && !voice->released)
	{
		voice->released = true;
		if (!voice->psg)
		{
			for (int op = 0; op < 4; ++op)
			{
				if (voice->envStage[op] < 3)
				{
					voice->envStage[op] = 3;
				}
			}
		}
	}

	const f_cnt_t frames = note->framesLeftForCurrentPeriod();
	const f_cnt_t offset = note->noteOffset();
	const double sampleRate = getSampleRate();
	// SUPERNOVA renders 4x oversampled and averages back down (uncapped mode)
	const int subSteps = voice->supernatural ? 4 : 1;
	const double dt = 1.0 / (sampleRate * subSteps);
	const double master = m_masterVolume.value();
	const double panL = voice->pan < 0 ? 1.0 : 1.0 - voice->pan * 0.4;
	const double panR = voice->pan > 0 ? 1.0 : 1.0 + voice->pan * 0.4;
	const double gain = voice->gain * master;

	for (f_cnt_t frame = offset; frame < frames + offset; ++frame)
	{
		double sample = 0.0;
		if (!voice->supernatural && !voice->psg)
		{
			// CHIP FM: render at the chip's internal rate (YM2612 clock
			// 7.670454 MHz / 144 = 53.267 kHz) and linearly interpolate to
			// the host rate (Kega Fusion SuperHQ-style processing).
			constexpr double kChipRate = 53267.0;
			if (!voice->chipInit)
			{
				voice->chipCur = renderVoice(voice, 1.0 / kChipRate);
				voice->chipPrev = voice->chipCur;
				voice->chipFrac = 0.0;
				voice->chipInit = true;
			}
			voice->chipFrac += kChipRate / sampleRate;
			while (voice->chipFrac >= 1.0)
			{
				voice->chipFrac -= 1.0;
				voice->chipPrev = voice->chipCur;
				voice->chipCur = renderVoice(voice, 1.0 / kChipRate);
			}
			sample = (voice->chipPrev + (voice->chipCur - voice->chipPrev) * voice->chipFrac) * gain;
		}
		else
		{
			for (int sub = 0; sub < subSteps; ++sub)
			{
				sample += renderVoice(voice, dt);
			}
			sample = sample / subSteps * gain;
		}
		workingBuffer[frame] += SampleFrame(static_cast<sample_t>(sample * panL),
		                                    static_cast<sample_t>(sample * panR));
	}
}

void GenesisInstrument::deleteNotePluginData(NotePlayHandle * note)
{
	auto * voice = static_cast<GenesisInstrument::Voice *>(note->m_pluginData);
	freeVoice(voice);
	delete voice;
}

float GenesisInstrument::desiredReleaseTimeMs() const
{
	if (m_channelMode.value() == 2)
	{
		// PSG-only patches end with the 10 ms gate fade.
		return 35.f;
	}
	double seconds = 0.02;
	for (int op = 0; op < 4; ++op)
	{
		const int rrRaw = std::clamp(static_cast<int>(std::lround(m_env[op][3].value())), 0, 31);
		// Worst case is the lowest key scale (ksr = 0); higher notes release
		// faster, and createVoice shortens anything above the cap. Both quality
		// modes use the same table-derived release timing.
		int rrIdx = egReleaseIndex(rrRaw, 0);
		while (rrIdx < 127 && chipReleaseSeconds(rrIdx) > kChannelReleaseCapSec)
		{
			++rrIdx;
		}
		const double tail = chipReleaseSeconds(rrIdx);
		seconds = std::max(seconds, tail + 0.01);
	}
	return static_cast<float>(std::clamp(seconds * 1000.0, 20.0, 3990.0));
}

void GenesisInstrument::saveSettings(QDomDocument & doc, QDomElement & element)
{
	element.setAttribute("version", "1");
	m_quality.saveSettings(doc, element, "quality");
	m_channelMode.saveSettings(doc, element, "channelMode");
	m_algorithm.saveSettings(doc, element, "algorithm");
	m_feedback.saveSettings(doc, element, "feedback");
	m_lfoSpeed.saveSettings(doc, element, "lfoSpeed");
	m_lfoAms.saveSettings(doc, element, "lfoAms");
	m_lfoPms.saveSettings(doc, element, "lfoPms");
	m_preset.saveSettings(doc, element, "preset");
	for (int i = 0; i < 4; ++i)
	{
		m_tl[i].saveSettings(doc, element, QStringLiteral("tl%1").arg(i));
		m_ratio[i].saveSettings(doc, element, QStringLiteral("ratio%1").arg(i));
		m_detune[i].saveSettings(doc, element, QStringLiteral("detune%1").arg(i));
		const char * names[4] = {"ar", "dr", "sl", "rr"};
		for (int j = 0; j < 4; ++j)
		{
			m_env[i][j].saveSettings(doc, element, QStringLiteral("env%1%2").arg(i).arg(names[j]));
		}
	}
	m_psgSquareLevel.saveSettings(doc, element, "psgSquare");
	m_psgNoiseLevel.saveSettings(doc, element, "psgNoise");
	m_noiseMode.saveSettings(doc, element, "noiseMode");
	for (int i = 0; i < 4; ++i)
	{
		m_rs[i].saveSettings(doc, element, QStringLiteral("rs%1").arg(i));
		m_d2r[i].saveSettings(doc, element, QStringLiteral("d2r%1").arg(i));
	}
	m_masterVolume.saveSettings(doc, element, "masterVolume");
	m_masterTune.saveSettings(doc, element, "masterTune");
}

void GenesisInstrument::loadSettings(const QDomElement & element)
{
	m_quality.loadSettings(element, "quality");
	m_channelMode.loadSettings(element, "channelMode");
	m_algorithm.loadSettings(element, "algorithm");
	m_feedback.loadSettings(element, "feedback");
	m_lfoSpeed.loadSettings(element, "lfoSpeed");
	m_lfoAms.loadSettings(element, "lfoAms");
	m_lfoPms.loadSettings(element, "lfoPms");
	m_preset.loadSettings(element, "preset");
	for (int i = 0; i < 4; ++i)
	{
		m_tl[i].loadSettings(element, QStringLiteral("tl%1").arg(i));
		m_ratio[i].loadSettings(element, QStringLiteral("ratio%1").arg(i));
		m_detune[i].loadSettings(element, QStringLiteral("detune%1").arg(i));
		const char * names[4] = {"ar", "dr", "sl", "rr"};
		for (int j = 0; j < 4; ++j)
		{
			m_env[i][j].loadSettings(element, QStringLiteral("env%1%2").arg(i).arg(names[j]));
		}
	}
	m_psgSquareLevel.loadSettings(element, "psgSquare");
	m_psgNoiseLevel.loadSettings(element, "psgNoise");
	m_noiseMode.loadSettings(element, "noiseMode");
	for (int i = 0; i < 4; ++i)
	{
		m_rs[i].loadSettings(element, QStringLiteral("rs%1").arg(i));
		m_d2r[i].loadSettings(element, QStringLiteral("d2r%1").arg(i));
	}
	m_masterVolume.loadSettings(element, "masterVolume");
	m_masterTune.loadSettings(element, "masterTune");
}

QString GenesisInstrument::nodeName() const
{
	return genesisinstrument_plugin_descriptor.name;
}

gui::PluginView * GenesisInstrument::instantiateView(QWidget * parent)
{
	return new gui::GenesisInstrumentView(this, parent);
}

namespace gui
{

namespace
{

struct Preset
{
	const char * name;
	int algorithm;
	int feedback;
	int tl[4];
	float ratio[4];
	int detune[4];
	int env[4][4]; // AR, DR, SL, RR per operator
	int channelMode = 0; // 0 auto, 1 FM only, 2 PSG only
	float psgSquare = 0.f;
	float psgNoise = 0.f;
	int lfoSpeed = 0;
	int lfoAms = 0;
	int lfoPms = 0;
	int rs[4] = {0, 0, 0, 0};
	int d2r[4] = {0, 0, 0, 0};
};

const Preset kPresets[] = {
	{"Custom", 4, 1, {55, 18, 70, 8}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 20, 3, 16}, {31, 24, 0, 18}, {31, 16, 8, 16}, {31, 26, 0, 18}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Acoustic Piano", 2, 2, {38, 16, 55, 7}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 16, 9, 12}, {31, 20, 7, 14}, {31, 13, 13, 12}, {31, 22, 5, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Bright Piano", 2, 3, {35, 15, 50, 5}, {1, 1, 1, 1}, {0, 0, 1, 0},
	 {{31, 14, 8, 12}, {31, 18, 6, 14}, {31, 12, 12, 12}, {31, 20, 4, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Rock Piano", 2, 4, {28, 12, 40, 3}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 16, 7, 12}, {31, 20, 6, 14}, {31, 15, 11, 12}, {31, 24, 4, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Honky-tonk Piano", 2, 2, {30, 20, 38, 15}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{31, 15, 9, 12}, {31, 18, 8, 14}, {31, 14, 12, 12}, {31, 18, 8, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Electric FM Piano 1", 4, 1, {55, 18, 70, 8}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 20, 3, 16}, {31, 24, 0, 18}, {31, 16, 8, 16}, {31, 26, 0, 18}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Electric FM Piano 2", 5, 2, {48, 22, 62, 10}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 18, 4, 16}, {31, 22, 1, 18}, {31, 15, 9, 16}, {31, 24, 1, 18}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Harpsichord", 2, 3, {30, 25, 50, 12}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 20, 9, 10}, {31, 22, 10, 10}, {31, 18, 12, 10}, {31, 24, 9, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Clavinet", 0, 4, {28, 15, 35, 6}, {1, 2, 1, 2}, {0, 0, 0, 0},
	 {{31, 18, 8, 10}, {31, 20, 8, 10}, {31, 18, 9, 10}, {31, 22, 7, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Celesta", 3, 5, {16, 26, 36, 8}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 11, 10, 24}, {31, 13, 11, 24}, {31, 11, 12, 24}, {31, 15, 9, 26}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Glockenspiel", 3, 6, {12, 20, 30, 6}, {1, 3, 4, 6}, {0, 0, 0, 0},
	 {{31, 10, 11, 24}, {31, 12, 12, 24}, {31, 10, 12, 24}, {31, 13, 11, 26}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Music Box", 0, 7, {14, 24, 34, 6}, {1, 2, 3.5, 1}, {0, 1, 0, 0},
	 {{31, 12, 10, 20}, {31, 11, 11, 20}, {31, 14, 12, 20}, {31, 10, 9, 22}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Vibraphone", 6, 1, {55, 35, 60, 20}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{31, 10, 12, 8}, {31, 12, 12, 8}, {31, 10, 13, 8}, {31, 14, 10, 8}},
	 0, 0.0f, 0.0f, 2, 2, 0},
	{"Marimba", 2, 3, {35, 25, 45, 10}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 18, 10, 12}, {31, 20, 12, 12}, {31, 16, 12, 12}, {31, 22, 8, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Xylophone", 6, 4, {25, 35, 45, 18}, {1, 3, 4, 8}, {0, 0, 0, 0},
	 {{31, 14, 12, 6}, {31, 16, 13, 6}, {31, 14, 13, 6}, {31, 18, 12, 6}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"T. Bell Synth", 0, 7, {12, 20, 30, 5}, {1, 2.5, 4, 6}, {0, 1, 0, 0},
	 {{31, 9, 11, 22}, {31, 11, 12, 22}, {31, 10, 12, 22}, {31, 13, 10, 24}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Dulcimer / Santur", 2, 3, {32, 24, 42, 12}, {1, 2, 3, 5}, {0, 0, 0, 0},
	 {{31, 12, 11, 8}, {31, 14, 12, 8}, {31, 12, 12, 8}, {31, 16, 10, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Ristar Organ", 6, 0, {42, 12, 48, 14}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 28, 0, 12}, {31, 28, 0, 12}, {31, 28, 0, 12}, {31, 28, 0, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Percussive Organ", 6, 0, {40, 10, 45, 12}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 28, 0, 11}, {31, 30, 0, 11}, {31, 28, 0, 11}, {31, 30, 0, 11}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Rock Organ", 6, 2, {35, 8, 40, 8}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{31, 28, 0, 10}, {31, 28, 0, 10}, {31, 28, 0, 10}, {31, 28, 0, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Church Organ", 7, 0, {45, 20, 50, 25}, {1, 1, 2, 1}, {0, 0, 1, 0},
	 {{24, 28, 0, 16}, {24, 28, 0, 16}, {24, 28, 0, 16}, {24, 28, 0, 16}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Reed Organ", 7, 0, {40, 18, 45, 16}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{26, 28, 0, 14}, {26, 28, 0, 14}, {26, 28, 0, 14}, {26, 28, 0, 14}},
	 0, 0.0f, 0.0f, 1, 1, 1},
	{"Accordion", 7, 1, {35, 15, 40, 12}, {1, 1, 1, 1}, {0, 2, 0, -2},
	 {{24, 28, 0, 12}, {24, 28, 0, 12}, {24, 28, 0, 12}, {24, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 2, 1},
	{"Harmonica", 3, 6, {22, 10, 28, 4}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 1, 2},
	{"Bandoneon", 7, 0, {38, 20, 42, 18}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{22, 28, 0, 16}, {22, 28, 0, 16}, {22, 28, 0, 16}, {22, 28, 0, 16}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Guitar (Nylon)", 3, 2, {38, 28, 48, 14}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 16, 10, 12}, {31, 18, 11, 12}, {31, 15, 12, 12}, {31, 20, 9, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Guitar (Steel)", 2, 4, {32, 22, 42, 10}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 14, 10, 10}, {31, 16, 11, 10}, {31, 13, 12, 10}, {31, 18, 9, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Guitar (Jazz)", 2, 2, {40, 30, 50, 16}, {1, 1, 2, 3}, {0, 0, 0, 0},
	 {{31, 18, 8, 14}, {31, 20, 9, 14}, {31, 17, 10, 14}, {31, 22, 7, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Guitar (Clean)", 2, 3, {35, 25, 45, 10}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 16, 9, 12}, {31, 18, 10, 12}, {31, 15, 11, 12}, {31, 20, 8, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Guitar (Muted)", 2, 5, {30, 22, 40, 12}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 22, 13, 8}, {31, 24, 13, 8}, {31, 20, 14, 8}, {31, 26, 13, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Guitar (Overdriven)", 0, 7, {18, 8, 25, 2}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 28, 0, 10}, {31, 28, 0, 10}, {31, 28, 0, 10}, {31, 28, 0, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Guitar (Distortion)", 0, 7, {12, 5, 18, 0}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{31, 28, 0, 8}, {31, 28, 0, 8}, {31, 28, 0, 8}, {31, 28, 0, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Guitar (Harmonics)", 0, 4, {50, 30, 127, 15}, {1, 4, 1, 2}, {0, 0, 0, 0},
	 {{31, 12, 11, 8}, {31, 14, 12, 8}, {31, 31, 0, 8}, {31, 16, 10, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Acoustic Bass", 2, 4, {28, 12, 38, 4}, {1, 1, 1, 2}, {0, 0, 0, 0},
	 {{31, 20, 5, 14}, {31, 22, 4, 14}, {31, 20, 7, 14}, {31, 24, 3, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Fingered Bass", 2, 5, {25, 8, 35, 0}, {1, 1, 1, 2}, {0, 0, 0, 0},
	 {{31, 24, 0, 15}, {31, 26, 0, 15}, {31, 24, 0, 15}, {31, 28, 0, 15}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Picked Bass", 2, 6, {20, 6, 28, 0}, {1, 1, 1, 2}, {0, 0, 0, 0},
	 {{31, 18, 4, 10}, {31, 20, 3, 10}, {31, 18, 6, 10}, {31, 22, 2, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Fretless Bass", 3, 3, {30, 14, 40, 6}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 22, 1, 18}, {31, 24, 0, 18}, {31, 22, 3, 18}, {31, 26, 0, 18}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Slap Bass 1", 0, 7, {15, 5, 25, 0}, {1, 1, 2, 3}, {0, 1, 0, 0},
	 {{31, 20, 7, 8}, {31, 22, 6, 8}, {31, 18, 9, 8}, {31, 24, 5, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Slap Bass 2", 0, 7, {15, 5, 25, 0}, {1, 1, 2, 3}, {0, 1, 0, 0},
	 {{31, 20, 7, 8}, {31, 22, 6, 8}, {31, 18, 9, 8}, {31, 24, 5, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Synth Bass 1", 2, 6, {20, 10, 25, 2}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 28, 0, 16}, {31, 28, 0, 16}, {31, 28, 0, 16}, {31, 28, 0, 16}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Synth Bass 2", 2, 7, {15, 8, 20, 0}, {1, 1, 1, 1}, {0, -1, 0, 1},
	 {{31, 28, 0, 14}, {31, 28, 0, 14}, {31, 28, 0, 14}, {31, 28, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Violin", 3, 4, {30, 15, 35, 5}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{24, 28, 0, 14}, {24, 28, 0, 14}, {24, 28, 0, 14}, {24, 28, 0, 14}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Viola", 3, 4, {32, 16, 38, 6}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{22, 28, 0, 14}, {22, 28, 0, 14}, {22, 28, 0, 14}, {22, 28, 0, 14}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Cello", 3, 4, {28, 14, 32, 4}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{22, 28, 0, 16}, {22, 28, 0, 16}, {22, 28, 0, 16}, {22, 28, 0, 16}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Contrabass", 3, 4, {25, 12, 30, 3}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{22, 26, 0, 18}, {22, 26, 0, 18}, {22, 26, 0, 18}, {22, 26, 0, 18}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Tremolo Strings", 7, 0, {55, 28, 50, 22}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{20, 28, 0, 14}, {20, 28, 0, 14}, {20, 28, 0, 14}, {20, 28, 0, 14}},
	 0, 0.0f, 0.0f, 2, 2, 1},
	{"Pizzicato Strings", 0, 3, {35, 20, 40, 10}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 16, 11, 10}, {31, 18, 11, 10}, {31, 16, 12, 10}, {31, 20, 10, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Harp", 1, 2, {45, 25, 50, 12}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 8, 13, 6}, {31, 10, 13, 6}, {31, 8, 14, 6}, {31, 12, 12, 6}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Timpani", 2, 4, {30, 20, 35, 5}, {1, 1.5, 2, 3}, {0, 0, 0, 0},
	 {{31, 14, 8, 10}, {31, 16, 9, 10}, {31, 14, 9, 10}, {31, 18, 7, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"String Essemble", 7, 0, {60, 30, 55, 25}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{18, 26, 0, 14}, {18, 26, 0, 14}, {18, 26, 0, 14}, {18, 26, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Slow Strings", 3, 2, {60, 32, 58, 28}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{12, 26, 0, 18}, {12, 26, 0, 18}, {12, 26, 0, 18}, {12, 26, 0, 18}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Synth Strings", 7, 0, {60, 30, 55, 25}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{18, 26, 0, 14}, {18, 26, 0, 14}, {18, 26, 0, 14}, {18, 26, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Synth Strings 2", 3, 3, {28, 16, 34, 8}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{20, 28, 0, 14}, {20, 28, 0, 14}, {20, 28, 0, 14}, {20, 28, 0, 14}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Choir Aahs", 4, 0, {85, 25, 90, 20}, {1, 1, 1, 1}, {0, 1, 0, 1},
	 {{16, 24, 0, 12}, {16, 24, 0, 12}, {16, 24, 0, 12}, {16, 24, 0, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Voice Oohs", 4, 0, {80, 28, 85, 24}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{14, 26, 0, 16}, {14, 26, 0, 16}, {14, 26, 0, 16}, {14, 26, 0, 16}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Synth Voices", 4, 0, {85, 25, 90, 20}, {1, 1, 1, 1}, {0, 1, 0, 1},
	 {{16, 24, 0, 12}, {16, 24, 0, 12}, {16, 24, 0, 12}, {16, 24, 0, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Orchestra Hit", 3, 7, {18, 10, 22, 3}, {1, 1, 2, 3}, {0, 0, 0, 0},
	 {{31, 18, 8, 8}, {31, 20, 7, 8}, {31, 18, 9, 8}, {31, 22, 6, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Trumpet", 5, 7, {25, 10, 30, 2}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Trombone", 5, 7, {24, 12, 28, 4}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{26, 28, 0, 14}, {26, 28, 0, 14}, {26, 28, 0, 14}, {26, 28, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Tuba", 5, 7, {22, 10, 26, 3}, {1, 1, 1, 0.5}, {0, 0, 0, 0},
	 {{24, 28, 0, 16}, {24, 28, 0, 16}, {24, 28, 0, 16}, {24, 28, 0, 16}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Muted Trumpet", 5, 3, {30, 16, 36, 8}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{28, 26, 0, 12}, {28, 26, 0, 12}, {28, 26, 0, 12}, {28, 26, 0, 12}},
	 0, 0.0f, 0.0f, 0, 0, 1},
	{"French Horn", 5, 4, {26, 12, 30, 5}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{22, 28, 0, 16}, {22, 28, 0, 16}, {22, 28, 0, 16}, {22, 28, 0, 16}},
	 0, 0.0f, 0.0f, 0, 0, 1},
	{"Brass 1", 5, 7, {25, 10, 30, 2}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Synth Brass 1", 5, 7, {25, 10, 30, 2}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Synth Brass 2", 5, 7, {25, 10, 30, 2}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Soprano Sax", 3, 6, {25, 12, 30, 4}, {1, 1, 1, 2}, {0, 0, 0, 0},
	 {{26, 28, 0, 12}, {26, 28, 0, 12}, {26, 28, 0, 12}, {26, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 1, 2},
	{"Alto Sax", 3, 6, {24, 12, 28, 4}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{26, 28, 0, 12}, {26, 28, 0, 12}, {26, 28, 0, 12}, {26, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 1, 2},
	{"Tenor Sax", 3, 6, {23, 11, 27, 4}, {1, 1, 1, 2}, {0, 0, 0, 0},
	 {{24, 28, 0, 12}, {24, 28, 0, 12}, {24, 28, 0, 12}, {24, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 1, 2},
	{"Baritone Sax", 3, 6, {22, 11, 26, 3}, {1, 1, 1, 0.5}, {0, 0, 0, 0},
	 {{24, 28, 0, 12}, {24, 28, 0, 12}, {24, 28, 0, 12}, {24, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 1, 2},
	{"Oboe", 2, 3, {30, 16, 36, 8}, {1, 3, 1, 2}, {0, 0, 0, 0},
	 {{25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"English Horn", 2, 3, {32, 18, 38, 10}, {1, 3, 1, 1}, {0, 0, 0, 0},
	 {{25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Bassoon", 2, 3, {28, 14, 34, 6}, {1, 2, 1, 2}, {0, 0, 0, 0},
	 {{25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 0, 1},
	{"Clarinet", 2, 3, {40, 20, 127, 8}, {1, 3, 1, 1}, {0, 0, 0, 0},
	 {{25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}, {25, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 0, 1},
	{"Piccolo", 4, 0, {127, 127, 127, 12}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{20, 28, 0, 16}, {20, 28, 0, 16}, {20, 28, 0, 16}, {20, 28, 0, 16}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Flute", 4, 0, {127, 10, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{20, 28, 0, 16}, {20, 28, 0, 16}, {20, 28, 0, 16}, {20, 28, 0, 16}},
	 0, 0.0f, 0.0f, 1, 0, 3},
	{"Recorder", 4, 0, {127, 12, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{22, 28, 0, 14}, {22, 28, 0, 14}, {22, 28, 0, 14}, {22, 28, 0, 14}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Pan Flute", 4, 0, {127, 12, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 1},
	 {{20, 28, 0, 16}, {20, 28, 0, 16}, {20, 28, 0, 16}, {20, 28, 0, 16}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Bottle Blow", 4, 0, {127, 10, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{18, 28, 0, 18}, {18, 28, 0, 18}, {18, 28, 0, 18}, {18, 28, 0, 18}},
	 0, 0.0f, 0.0f, 2, 0, 3},
	{"Shakuhachi", 4, 0, {90, 127, 127, 14}, {1, 1, 1, 1}, {0, 0, 1, 0},
	 {{18, 28, 0, 16}, {18, 28, 0, 16}, {18, 28, 0, 16}, {18, 28, 0, 16}},
	 0, 0.0f, 0.0f, 1, 0, 3},
	{"Whistle", 4, 0, {127, 127, 127, 10}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{16, 28, 0, 20}, {16, 28, 0, 20}, {16, 28, 0, 20}, {16, 28, 0, 20}},
	 0, 0.0f, 0.0f, 2, 0, 4},
	{"Ocarina", 4, 0, {127, 12, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{18, 28, 0, 16}, {18, 28, 0, 16}, {18, 28, 0, 16}, {18, 28, 0, 16}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Square Wave", 4, 0, {127, 127, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}},
	 2, 0.9f, 0.0f, 0, 0, 0},
	{"Saw Wave", 0, 7, {20, 10, 25, 3}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{31, 28, 0, 12}, {31, 28, 0, 12}, {31, 28, 0, 12}, {31, 28, 0, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Calliope", 7, 0, {58, 30, 55, 24}, {1, 1, 1, 1}, {0, 2, 0, -1},
	 {{28, 28, 0, 12}, {28, 28, 0, 12}, {28, 28, 0, 12}, {28, 28, 0, 12}},
	 0, 0.0f, 0.0f, 1, 1, 1},
	{"Chiffer Lead", 4, 0, {60, 127, 127, 12}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 22, 6, 10}, {31, 31, 0, 10}, {31, 31, 0, 10}, {31, 26, 4, 10}},
	 0, 0.0f, 0.0f, 1, 0, 3},
	{"Charang", 0, 7, {20, 10, 25, 3}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{31, 28, 0, 12}, {31, 28, 0, 12}, {31, 28, 0, 12}, {31, 28, 0, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Voice Lead", 4, 0, {85, 25, 90, 20}, {1, 1, 1, 1}, {0, 1, 0, 1},
	 {{16, 24, 0, 12}, {16, 24, 0, 12}, {16, 24, 0, 12}, {16, 24, 0, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"The Fifth Saw Lead", 0, 7, {20, 10, 25, 3}, {1, 1, 1.5, 1}, {0, 0, 0, 0},
	 {{31, 28, 0, 12}, {31, 28, 0, 12}, {31, 28, 0, 12}, {31, 28, 0, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Bass & Lead", 2, 6, {20, 10, 25, 2}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 28, 0, 16}, {31, 28, 0, 16}, {31, 28, 0, 16}, {31, 28, 0, 16}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Fantasia (New Age)", 7, 0, {58, 30, 55, 24}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{10, 26, 0, 20}, {10, 26, 0, 20}, {10, 26, 0, 20}, {10, 26, 0, 20}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Warm Pad", 7, 0, {65, 35, 60, 30}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{12, 26, 0, 20}, {12, 26, 0, 20}, {12, 26, 0, 20}, {12, 26, 0, 20}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Polysynth", 0, 3, {28, 16, 34, 8}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{20, 28, 0, 14}, {20, 28, 0, 14}, {20, 28, 0, 14}, {20, 28, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Space Voice", 4, 0, {70, 40, 127, 28}, {1, 1, 1, 1}, {0, 1, 0, 1},
	 {{14, 26, 0, 18}, {14, 26, 0, 18}, {14, 26, 0, 18}, {14, 26, 0, 18}},
	 0, 0.0f, 0.0f, 0, 2, 2},
	{"Bowed Pad", 0, 2, {32, 18, 38, 10}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{10, 28, 0, 20}, {10, 28, 0, 20}, {10, 28, 0, 20}, {10, 28, 0, 20}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Metal Pad", 2, 6, {30, 22, 38, 12}, {1, 2, 3, 4.5}, {0, 1, 0, -1},
	 {{16, 24, 0, 14}, {16, 24, 0, 14}, {16, 24, 0, 14}, {16, 24, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Halo Pad", 7, 0, {58, 30, 55, 24}, {1, 1, 2, 3}, {0, 1, 0, -1},
	 {{12, 26, 0, 22}, {12, 26, 0, 22}, {12, 26, 0, 22}, {12, 26, 0, 22}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Sweep Pad", 2, 5, {32, 20, 40, 10}, {1, 2, 3, 4}, {0, 1, 0, -1},
	 {{8, 16, 4, 16}, {8, 18, 5, 16}, {8, 16, 4, 16}, {8, 20, 3, 16}},
	 0, 0.0f, 0.0f, 2, 1, 3},
	{"Ice Rain", 0, 6, {14, 24, 34, 8}, {1, 2.5, 4, 6}, {0, 0, 0, 0},
	 {{31, 10, 11, 20}, {31, 12, 12, 20}, {31, 10, 12, 20}, {31, 13, 11, 22}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Soundtrack", 7, 0, {58, 30, 55, 24}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Crystal", 0, 6, {16, 26, 36, 8}, {1, 3, 4.5, 6}, {0, 0, 0, 0},
	 {{31, 10, 11, 20}, {31, 12, 12, 20}, {31, 11, 12, 20}, {31, 14, 11, 22}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Atmosphere", 7, 0, {58, 30, 55, 24}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Brightness", 7, 0, {58, 30, 55, 24}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Goblins", 7, 0, {58, 30, 55, 24}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Echo Drops", 0, 6, {14, 24, 34, 8}, {1, 2, 3, 5}, {0, 0, 0, 0},
	 {{31, 11, 10, 20}, {31, 13, 11, 20}, {31, 11, 12, 20}, {31, 15, 10, 22}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Star Theme", 7, 0, {58, 30, 55, 24}, {1, 1, 1, 1}, {0, 1, 0, -1},
	 {{14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}, {14, 26, 0, 20}},
	 0, 0.0f, 0.0f, 0, 1, 1},
	{"Sitar", 0, 7, {20, 30, 40, 8}, {1, 2, 3, 4}, {0, 1, 0, 0},
	 {{31, 18, 6, 10}, {31, 16, 7, 10}, {31, 18, 6, 10}, {31, 20, 5, 10}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Banjo", 2, 4, {28, 22, 38, 12}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 20, 10, 8}, {31, 22, 11, 8}, {31, 18, 12, 8}, {31, 24, 10, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Shamisen", 2, 5, {25, 20, 35, 10}, {1, 2, 3, 5}, {0, 0, 0, 0},
	 {{31, 18, 9, 8}, {31, 20, 10, 8}, {31, 16, 11, 8}, {31, 22, 9, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Koto", 2, 3, {32, 24, 42, 12}, {1, 2, 3, 5}, {0, 0, 0, 0},
	 {{31, 12, 11, 8}, {31, 14, 12, 8}, {31, 12, 12, 8}, {31, 16, 10, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Kalimba", 0, 5, {18, 26, 36, 8}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 12, 10, 20}, {31, 14, 11, 20}, {31, 12, 11, 20}, {31, 16, 10, 22}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Bagpipe", 3, 5, {20, 10, 25, 3}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{28, 28, 0, 10}, {28, 28, 0, 10}, {28, 28, 0, 10}, {28, 28, 0, 10}},
	 0, 0.0f, 0.0f, 0, 0, 1},
	{"Fiddle", 3, 4, {30, 15, 35, 5}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{24, 28, 0, 14}, {24, 28, 0, 14}, {24, 28, 0, 14}, {24, 28, 0, 14}},
	 0, 0.0f, 0.0f, 1, 0, 2},
	{"Shennai", 5, 7, {25, 10, 30, 2}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}, {28, 28, 0, 14}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Tinkle Bell", 0, 6, {12, 20, 30, 6}, {1, 4, 6, 8}, {0, 0, 0, 0},
	 {{31, 10, 11, 22}, {31, 12, 12, 22}, {31, 10, 12, 22}, {31, 13, 11, 24}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Agogo", 0, 5, {35, 25, 40, 10}, {1, 2.5, 4, 6}, {0, 0, 0, 0},
	 {{31, 12, 10, 8}, {31, 14, 11, 8}, {31, 12, 11, 8}, {31, 16, 9, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Steel Drums", 0, 5, {35, 25, 40, 10}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 12, 10, 8}, {31, 14, 11, 8}, {31, 12, 11, 8}, {31, 16, 9, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Woodblock", 3, 6, {10, 10, 15, 0}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{31, 24, 14, 20}, {31, 24, 14, 20}, {31, 26, 15, 20}, {31, 26, 15, 20}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Taiko Drum", 7, 0, {127, 127, 127, 2}, {1, 1, 1, 0.5}, {0, 0, 0, 0},
	 {{31, 14, 11, 8}, {31, 14, 11, 8}, {31, 14, 11, 8}, {31, 16, 10, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Melodic Tom", 4, 5, {25, 18, 32, 8}, {1, 1.5, 2, 3}, {0, 0, 0, 0},
	 {{31, 14, 9, 8}, {31, 16, 10, 8}, {31, 14, 10, 8}, {31, 18, 8, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Synth Drum", 2, 6, {20, 15, 25, 5}, {1, 1.5, 2, 3}, {0, 0, 0, 0},
	 {{31, 16, 8, 8}, {31, 18, 9, 8}, {31, 16, 9, 8}, {31, 20, 7, 8}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Reversed Cymbal", 0, 7, {30, 40, 50, 10}, {1, 2, 3, 4}, {0, 0, 0, 0},
	 {{8, 8, 13, 4}, {8, 10, 13, 4}, {8, 8, 14, 4}, {8, 12, 13, 4}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"PSG Noise", 4, 0, {127, 127, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}},
	 2, 0.0f, 0.95f, 0, 0, 0},
	{"Breath Noise", 4, 0, {127, 127, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}},
	 2, 0.0f, 0.5f, 0, 0, 0},
	{"Seashore", 4, 0, {127, 127, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}},
	 2, 0.0f, 0.5f, 0, 0, 0},
	{"Bird", 7, 0, {127, 127, 127, 14}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 18, 5, 20}, {31, 18, 5, 20}, {31, 18, 5, 20}, {31, 18, 5, 20}},
	 0, 0.0f, 0.0f, 3, 0, 4},
	{"Telephone", 0, 7, {30, 45, 60, 5}, {1, 2, 3.5, 1}, {0, 1, 0, 0},
	 {{31, 12, 12, 6}, {31, 10, 13, 6}, {31, 14, 14, 6}, {31, 8, 10, 8}},
	 0, 0.0f, 0.0f, 5, 3, 0},
	{"Helicopter", 4, 0, {127, 127, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}},
	 2, 0.5f, 0.8f, 0, 0, 0},
	{"Audience Applausing", 4, 0, {127, 127, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}},
	 2, 0.0f, 0.95f, 0, 0, 0},
	{"Gun Shot", 4, 0, {127, 127, 127, 127}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}, {31, 31, 0, 31}},
	 2, 0.0f, 0.95f, 0, 0, 0},
	{"MD Star Light Chime", 4, 6, {35, 16, 41, 23}, {3, 1, 14, 4}, {3, 0, -3, -3},
	 {{27, 4, 15, 31}, {31, 7, 15, 31}, {31, 7, 14, 31}, {31, 8, 15, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {1, 2, 1, 0}, {0, 0, 0, 0}},
	{"Additive Chime A", 7, 0, {20, 35, 25, 40}, {1, 2, 3, 4}, {0, 1, 0, 0},
	 {{31, 11, 11, 24}, {31, 12, 12, 24}, {31, 11, 11, 24}, {31, 12, 12, 24}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Additive Chime B", 7, 0, {35, 20, 40, 25}, {1, 3, 4, 6}, {0, 0, 1, 0},
	 {{31, 12, 12, 24}, {31, 13, 12, 24}, {31, 11, 11, 24}, {31, 13, 11, 24}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Chimes A", 3, 6, {14, 24, 34, 8}, {1, 2, 4, 5}, {0, 0, 0, 0},
	 {{31, 11, 10, 26}, {31, 13, 11, 26}, {31, 12, 12, 26}, {31, 16, 9, 28}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Chimes B", 3, 6, {12, 22, 32, 7}, {1, 2.5, 4, 6}, {0, 1, 0, 0},
	 {{31, 12, 10, 26}, {31, 14, 11, 26}, {31, 12, 12, 26}, {31, 17, 9, 28}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Sonic 3 Chime", 0, 7, {12, 22, 32, 6}, {1, 1, 1, 2}, {0, 0, 0, 0},
	 {{31, 10, 8, 26}, {31, 12, 10, 26}, {31, 14, 11, 26}, {31, 16, 7, 28}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Sand Hell Chime", 0, 7, {16, 26, 36, 12}, {1, 2, 3, 4}, {0, 2, 0, -1},
	 {{31, 15, 8, 16}, {31, 17, 9, 16}, {31, 15, 9, 16}, {31, 19, 7, 18}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"They Came Chime", 0, 6, {13, 23, 33, 8}, {1, 2.5, 5, 7}, {0, -1, 0, 1},
	 {{31, 11, 10, 20}, {31, 13, 11, 20}, {31, 11, 11, 20}, {31, 15, 10, 22}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Chimes 1", 3, 6, {13, 23, 32, 7}, {1, 2, 3, 5}, {0, 0, 0, 0},
	 {{31, 10, 10, 26}, {31, 12, 11, 26}, {31, 11, 12, 26}, {31, 15, 9, 28}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Chimes 2", 0, 7, {10, 20, 30, 5}, {1, 3, 4, 7}, {0, 0, 0, 0},
	 {{31, 9, 9, 26}, {31, 11, 10, 26}, {31, 10, 11, 26}, {31, 14, 8, 28}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Chimes 3", 7, 0, {18, 32, 24, 38}, {1, 2, 4, 6}, {0, 0, 0, 0},
	 {{31, 12, 10, 22}, {31, 14, 11, 22}, {31, 12, 10, 22}, {31, 14, 11, 22}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Chimes 5", 3, 6, {15, 25, 35, 10}, {1, 2, 4, 6}, {0, 1, 0, -1},
	 {{31, 13, 9, 22}, {31, 15, 10, 22}, {31, 13, 10, 22}, {31, 17, 8, 24}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Tinkle Bell-1", 0, 6, {12, 20, 30, 6}, {1, 4, 6, 8}, {0, 0, 0, 0},
	 {{31, 10, 11, 24}, {31, 12, 12, 24}, {31, 10, 12, 24}, {31, 13, 11, 26}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"MD ShootinStar Piano", 2, 4, {32, 14, 48, 6}, {1, 1, 1, 1}, {0, 0, 1, 0},
	 {{31, 12, 9, 10}, {31, 16, 7, 12}, {31, 11, 13, 10}, {31, 18, 5, 12}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"Star Light Zone DAC", 0, 7, {8, 20, 28, 5}, {1, 1, 1, 1}, {0, 1, 0, 0},
	 {{31, 11, 7, 26}, {31, 13, 9, 26}, {31, 15, 10, 26}, {31, 17, 5, 28}},
	 0, 0.0f, 0.0f, 0, 0, 0},
	{"S1 GHZ V0", 0, 1, {36, 45, 19, 0}, {10, 0.5, 0.5, 0.5}, {0, -3, 3, 0},
	 {{31, 18, 2, 31}, {31, 14, 2, 31}, {31, 10, 2, 31}, {31, 10, 2, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 1, 1}, {0, 4, 4, 3}},
	{"S1 GHZ V1", 0, 4, {25, 55, 19, 0}, {6, 5, 0.5, 1}, {3, 3, 3, 3},
	 {{31, 7, 2, 1}, {31, 6, 1, 1}, {31, 9, 1, 1}, {31, 6, 15, 17}},
	 0, 0.0f, 0.0f, 0, 0, 0, {3, 3, 2, 2}, {7, 6, 6, 8}},
	{"S1 GHZ V2", 6, 6, {24, 0, 0, 0}, {15, 1, 1, 1}, {0, 0, 0, 0},
	 {{31, 18, 15, 31}, {31, 17, 0, 31}, {31, 14, 1, 31}, {31, 0, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 10, 7, 9}},
	{"S1 GHZ V3", 5, 7, {26, 0, 0, 0}, {1, 2, 2, 2}, {0, 0, 0, 0},
	 {{20, 8, 1, 31}, {14, 5, 1, 31}, {12, 2, 1, 31}, {14, 5, 1, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 2, 0}, {0, 13, 13, 13}},
	{"S1 GHZ V4", 4, 5, {22, 0, 23, 0}, {2, 8, 4, 4}, {-3, -3, 3, 3},
	 {{31, 0, 0, 31}, {18, 10, 1, 31}, {31, 0, 0, 31}, {18, 10, 1, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 0, 0, 0}},
	{"S1 GHZ V5", 4, 5, {22, 0, 23, 0}, {4, 4, 4, 4}, {-3, -3, 3, 3},
	 {{31, 0, 0, 31}, {18, 0, 3, 31}, {31, 0, 0, 31}, {31, 0, 3, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 1, 0, 1}},
	{"S1 GHZ V6", 4, 0, {35, 0, 35, 0}, {2, 2, 2, 2}, {-3, 0, 3, 3},
	 {{18, 0, 0, 31}, {18, 8, 1, 31}, {18, 0, 0, 31}, {18, 8, 1, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 8, 0, 8}},
	{"S1 GHZ V7", 5, 7, {28, 0, 0, 0}, {1, 2, 2, 2}, {0, 0, 0, 0},
	 {{16, 7, 2, 1}, {16, 8, 1, 15}, {16, 8, 1, 15}, {16, 8, 1, 15}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 1, 1, 1}, {1, 0, 0, 0}},
	{"S1 GHZ V8", 4, 5, {22, 0, 23, 0}, {4, 4, 4, 4}, {-3, -3, 3, 3},
	 {{31, 0, 0, 1}, {18, 7, 3, 17}, {31, 0, 0, 1}, {31, 7, 3, 17}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 7, 0, 7}},
	{"S1 LZ V0", 1, 6, {23, 50, 20, 0}, {4, 5, 0.5, 1}, {3, 3, 3, 3},
	 {{31, 12, 2, 31}, {31, 7, 1, 31}, {31, 12, 1, 31}, {31, 9, 2, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {3, 3, 2, 2}, {7, 7, 7, 8}},
	{"S1 LZ V1", 0, 3, {44, 34, 20, 0}, {7, 0.5, 0.5, 1}, {3, 3, 3, 3},
	 {{30, 13, 11, 31}, {28, 6, 11, 31}, {28, 4, 3, 31}, {28, 1, 2, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 3, 0, 2}, {8, 10, 3, 5}},
	{"S1 LZ V2", 2, 7, {24, 40, 39, 0}, {1, 7, 1, 1}, {0, 0, 0, 0},
	 {{14, 14, 1, 31}, {14, 14, 15, 31}, {13, 14, 1, 31}, {19, 3, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 2, 2, 1}, {0, 0, 0, 0}},
	{"S1 LZ V3", 5, 7, {26, 18, 39, 0}, {1, 2, 2, 2}, {0, 0, 0, 0},
	 {{20, 8, 1, 31}, {14, 5, 1, 31}, {12, 2, 1, 31}, {14, 5, 1, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 2, 0}, {0, 0, 0, 0}},
	{"S1 LZ V4", 4, 7, {26, 0, 22, 0}, {1, 2, 0.5, 0.5}, {3, -1, -1, 3},
	 {{18, 8, 1, 31}, {19, 0, 0, 31}, {18, 8, 1, 31}, {19, 0, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {1, 1, 1, 1}, {4, 0, 4, 0}},
	{"S1 MZ V0", 2, 4, {30, 24, 38, 1}, {10, 3, 5, 1}, {0, 1, 0, 1},
	 {{3, 0, 1, 31}, {18, 19, 1, 31}, {18, 19, 0, 31}, {17, 0, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {3, 2, 2, 1}},
	{"S1 MZ V1", 2, 7, {33, 71, 49, 0}, {1, 12, 4, 1}, {-2, 3, 1, 3},
	 {{28, 4, 1, 31}, {27, 9, 0, 31}, {28, 4, 0, 31}, {26, 3, 10, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 3, 2, 3}, {3, 1, 3, 0}},
	{"S1 MZ V2", 2, 7, {24, 40, 39, 0}, {1, 7, 1, 1}, {0, 0, 0, 0},
	 {{14, 14, 1, 31}, {14, 14, 15, 31}, {13, 14, 1, 31}, {19, 3, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 2, 2, 1}, {0, 0, 0, 0}},
	{"S1 MZ V3", 3, 4, {36, 38, 22, 0}, {12, 2, 0.5, 0.5}, {-3, 3, 0, 0},
	 {{31, 4, 1, 31}, {24, 11, 1, 31}, {28, 4, 11, 31}, {31, 4, 11, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {1, 1, 3, 3}, {6, 12, 8, 8}},
	{"S1 MZ V4", 2, 0, {45, 45, 47, 0}, {12, 2, 5, 1}, {3, 3, -1, -1},
	 {{31, 15, 5, 31}, {24, 17, 0, 31}, {31, 14, 6, 31}, {31, 17, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 2, 0, 2}, {14, 5, 8, 5}},
	{"S1 SLZ Bass", 2, 7, {33, 71, 49, 0}, {1, 12, 4, 1}, {-2, 3, 1, 3},
	 {{28, 4, 1, 31}, {27, 9, 0, 31}, {28, 4, 0, 31}, {26, 3, 10, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 3, 2, 3}, {3, 1, 3, 0}},
	{"S1 SLZ Pad", 4, 0, {35, 0, 35, 0}, {2, 2, 2, 2}, {-3, 0, 3, 3},
	 {{31, 0, 0, 1}, {31, 0, 0, 15}, {31, 0, 0, 1}, {31, 0, 0, 15}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 0, 0, 0}},
	{"S1 SLZ Echo Lead", 2, 7, {24, 40, 39, 0}, {1, 7, 1, 1}, {0, 0, 0, 0},
	 {{14, 14, 1, 31}, {14, 14, 15, 31}, {13, 14, 1, 31}, {19, 3, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 2, 2, 1}, {0, 0, 0, 0}},
	{"S1 SLZ Lead", 4, 7, {30, 0, 30, 0}, {8, 4, 6, 3}, {3, -3, -3, 3},
	 {{16, 2, 2, 31}, {16, 7, 2, 31}, {16, 4, 2, 31}, {16, 7, 2, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {3, 9, 3, 9}},
	{"S1 SLZ Stab", 4, 6, {21, 5, 2, 10}, {6, 4, 15, 14}, {0, 0, 0, 0},
	 {{31, 0, 0, 31}, {31, 0, 0, 31}, {31, 11, 15, 31}, {31, 11, 15, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 0, 5, 8}},
	{"S1 SYZ V0", 4, 7, {26, 0, 22, 0}, {1, 2, 0.5, 0.5}, {3, -1, -1, 3},
	 {{18, 8, 1, 1}, {19, 0, 0, 15}, {18, 8, 1, 1}, {19, 0, 0, 15}},
	 0, 0.0f, 0.0f, 0, 0, 0, {1, 1, 1, 1}, {4, 0, 4, 0}},
	{"S1 SYZ V1", 0, 3, {50, 34, 20, 0}, {7, 0.5, 0.5, 1}, {3, 3, 3, 3},
	 {{30, 13, 11, 31}, {28, 6, 11, 31}, {28, 4, 3, 31}, {28, 1, 2, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 3, 0, 2}, {8, 10, 3, 5}},
	{"S1 SYZ V2", 5, 7, {23, 13, 12, 12}, {1, 2, 2, 2}, {0, 0, 0, 0},
	 {{31, 7, 1, 31}, {16, 31, 0, 31}, {16, 31, 0, 31}, {16, 31, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 0, 0, 0}},
	{"S1 SYZ V3", 4, 5, {22, 0, 23, 0}, {4, 4, 4, 4}, {-3, -3, 3, 3},
	 {{31, 0, 0, 31}, {31, 0, 3, 31}, {31, 0, 0, 31}, {31, 0, 3, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 1, 0, 1}},
	{"S1 SYZ V4", 4, 0, {35, 0, 35, 0}, {7, 2, 7, 9}, {3, -3, -3, 0},
	 {{31, 7, 1, 1}, {31, 10, 0, 15}, {31, 7, 1, 1}, {31, 13, 0, 15}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 0, 0, 0}},
	{"S1 SYZ V5", 2, 7, {24, 34, 24, 0}, {1, 1, 1, 2}, {0, 0, 0, 0},
	 {{13, 9, 5, 31}, {7, 0, 0, 31}, {7, 0, 0, 31}, {18, 3, 2, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 0, 0, 1}, {1, 2, 2, 0}},
	{"S1 SBZ V0", 0, 1, {36, 45, 19, 0}, {10, 0.5, 0.5, 0.5}, {0, -3, 3, 0},
	 {{31, 18, 2, 31}, {31, 14, 2, 31}, {31, 10, 2, 31}, {31, 10, 2, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 1, 1}, {0, 4, 4, 3}},
	{"S1 SBZ V1", 4, 5, {22, 0, 23, 0}, {4, 4, 4, 4}, {-3, -3, 3, 3},
	 {{31, 0, 0, 1}, {18, 4, 0, 17}, {31, 0, 0, 1}, {31, 4, 0, 17}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 9, 0, 9}},
	{"S1 SBZ V2", 5, 7, {26, 18, 39, 0}, {1, 2, 2, 2}, {0, 0, 0, 0},
	 {{20, 8, 1, 31}, {14, 5, 1, 31}, {12, 2, 1, 31}, {14, 5, 1, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 2, 0}, {0, 8, 8, 8}},
	{"S1 SBZ V3", 1, 5, {39, 39, 46, 0}, {6, 4, 1, 1}, {3, -3, -3, 3},
	 {{4, 18, 5, 31}, {4, 14, 6, 31}, {5, 31, 0, 31}, {29, 31, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {4, 6, 3, 1}},
	{"S1 SBZ V4", 5, 7, {27, 0, 0, 27}, {1, 1, 1, 1}, {0, 0, 0, 0},
	 {{14, 8, 1, 31}, {18, 8, 1, 31}, {20, 14, 1, 31}, {12, 3, 1, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 1, 0, 1}, {0, 0, 0, 0}},
	{"S1 SBZ V5", 0, 6, {20, 60, 20, 0}, {0.5, 0.5, 0.5, 0.5}, {3, 3, 3, 3},
	 {{30, 14, 11, 31}, {24, 10, 11, 31}, {28, 4, 11, 31}, {28, 5, 11, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {2, 3, 3, 3}, {8, 8, 8, 8}},
	{"S1 SBZ V6", 5, 7, {23, 13, 12, 12}, {1, 2, 0.5, 1}, {0, 0, 0, 0},
	 {{31, 7, 1, 31}, {14, 31, 0, 31}, {14, 31, 0, 31}, {14, 31, 0, 31}},
	 0, 0.0f, 0.0f, 0, 0, 0, {0, 0, 0, 0}, {0, 0, 0, 0}},
};

Knob * makeKnob(GenesisInstrumentView * view, Model * model, const QString & hint)
{
	auto * knob = new Knob(KnobType::Dark28, view);
	knob->setHintText(hint, "");
	knob->setModel(model);
	return knob;
}

} // namespace

GenesisInstrumentView::GenesisInstrumentView(Instrument * instrument, QWidget * parent) :
	InstrumentView(instrument, parent),
	m_synth(static_cast<GenesisInstrument *>(instrument))
{
	setStyleSheet(QStringLiteral("background: qlineargradient(x1:0, y1:0, x2:0, y2:1, "
		"stop:0 #1b2735, stop:1 #10161f);"));
	auto * layout = new QVBoxLayout(this);

	auto * title = new QLabel(tr("Sega Genesis Chip — YM2612 FM + SN76489 PSG"), this);
	title->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 14px; color: #7fd4ff;"));
	layout->addWidget(title);

	auto * modeRow = new QHBoxLayout;
	modeRow->addWidget(new QLabel(tr("Mode:"), this));
	m_qualityCombo = new QComboBox(this);
	m_qualityCombo->addItem(tr("CHIP (authentic limits)"));
	m_qualityCombo->addItem(tr("SUPERNOVA (uncapped)"));
	m_qualityCombo->setToolTip(tr("CHIP: quantized DAC/envelopes/tables, 6 FM + 4 PSG voices. "
		"SUPERNOVA: oversampled full-precision rendering, extended ratios/detune, "
		"uncapped polyphony."));
	connect(m_qualityCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
		if (!m_syncing)
		{
			m_synth->m_quality.setValue(index);
		}
	});
	modeRow->addWidget(m_qualityCombo);

	modeRow->addWidget(new QLabel(tr("Channels:"), this));
	m_channelCombo = new QComboBox(this);
	m_channelCombo->addItem(tr("Auto (FM then PSG)"));
	m_channelCombo->addItem(tr("FM only"));
	m_channelCombo->addItem(tr("PSG only"));
	connect(m_channelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
		if (!m_syncing)
		{
			m_synth->m_channelMode.setValue(index);
		}
	});
	modeRow->addWidget(m_channelCombo);
	layout->addLayout(modeRow);

	auto * presetRow = new QHBoxLayout;
	presetRow->addWidget(new QLabel(tr("Patch preset:"), this));
	m_presetCombo = new QComboBox(this);
	for (const auto & preset : kPresets)
	{
		m_presetCombo->addItem(tr(preset.name));
	}
	connect(m_presetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
		if (!m_syncing)
		{
			applyPreset(index);
		}
	});
	// Re-selecting the already-current preset emits no
	// currentIndexChanged; activated fires on every user pick so
	// the preset values are always (re)applied when clicked.
	connect(m_presetCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
		applyPreset(index);
	});
	presetRow->addWidget(m_presetCombo);
	layout->addLayout(presetRow);

	auto * fmLabel = new QLabel(tr("YM2612 FM"), this);
	fmLabel->setStyleSheet(QStringLiteral("font-weight: bold; color: #3bb1ef;"));
	layout->addWidget(fmLabel);

	auto * fmRow = new QHBoxLayout;
	fmRow->addWidget(makeKnob(this, &m_synth->m_algorithm, tr("Algorithm (0-7): operator routing")));
	fmRow->addWidget(new QLabel(tr("Algorithm"), this));
	fmRow->addWidget(makeKnob(this, &m_synth->m_feedback, tr("Feedback (0-7)")));
	fmRow->addWidget(new QLabel(tr("Feedback"), this));
	m_algLabel = new QLabel(this);
	m_algLabel->setStyleSheet(QStringLiteral("color: #8fd3ff;"));
	fmRow->addWidget(m_algLabel);
	fmRow->addStretch();
	layout->addLayout(fmRow);
	connect(&m_synth->m_algorithm, &Model::dataChanged, this, [this]() { syncCombos(); });

	auto * lfoRow = new QHBoxLayout;
	lfoRow->addWidget(makeKnob(this, &m_synth->m_lfoSpeed, tr("LFO speed (0-7)")));
	lfoRow->addWidget(new QLabel(tr("LFO Speed"), this));
	lfoRow->addWidget(makeKnob(this, &m_synth->m_lfoAms, tr("LFO AMS depth (0-3)")));
	lfoRow->addWidget(new QLabel(tr("AMS"), this));
	lfoRow->addWidget(makeKnob(this, &m_synth->m_lfoPms, tr("LFO PMS depth (0-7)")));
	lfoRow->addWidget(new QLabel(tr("PMS"), this));
	lfoRow->addStretch();
	layout->addLayout(lfoRow);

	auto * grid = new QGridLayout;
	const char * opNames[4] = {"OP1", "OP2", "OP3", "OP4"};
	for (int op = 0; op < 4; ++op)
	{
		auto * opLabel = new QLabel(tr(opNames[op]), this);
		opLabel->setStyleSheet(QStringLiteral("font-weight: bold;"));
		grid->addWidget(opLabel, 0, op + 1, Qt::AlignCenter);
	}
	struct RowDef { const char * label; int kind; };
	// kind: 0 TL, 1 Ratio, 2 Detune, 3 AR, 4 DR, 5 SL, 6 RR, 7 RS, 8 D2R
	const RowDef rows[9] = {{"Level (TL)", 0}, {"Ratio", 1}, {"Detune", 2},
	                        {"Attack", 3}, {"Decay", 4}, {"Sustain", 5}, {"Release", 6},
	                        {"Rate scaling", 7}, {"Sustain decay", 8}};
	for (int r = 0; r < 9; ++r)
	{
		grid->addWidget(new QLabel(tr(rows[r].label), this), r + 1, 0);
		for (int op = 0; op < 4; ++op)
		{
			Model * model = nullptr;
			switch (rows[r].kind)
			{
			case 0: model = &m_synth->m_tl[op]; break;
			case 1: model = &m_synth->m_ratio[op]; break;
			case 2: model = &m_synth->m_detune[op]; break;
			case 7: model = &m_synth->m_rs[op]; break;
			case 8: model = &m_synth->m_d2r[op]; break;
			default: model = &m_synth->m_env[op][rows[r].kind - 3]; break;
			}
			grid->addWidget(makeKnob(this, model, QStringLiteral("%1 %2").arg(tr(opNames[op]), tr(rows[r].label))), r + 1, op + 1);
		}
	}
	layout->addLayout(grid);

	auto * psgLabel = new QLabel(tr("SN76489 PSG"), this);
	psgLabel->setStyleSheet(QStringLiteral("font-weight: bold; color: #c4a6ff;"));
	layout->addWidget(psgLabel);

	auto * psgRow = new QHBoxLayout;
	psgRow->addWidget(makeKnob(this, &m_synth->m_psgSquareLevel, tr("Square level")));
	psgRow->addWidget(new QLabel(tr("Square"), this));
	psgRow->addWidget(makeKnob(this, &m_synth->m_psgNoiseLevel, tr("Noise level")));
	psgRow->addWidget(new QLabel(tr("Noise"), this));
	m_noiseCombo = new QComboBox(this);
	m_noiseCombo->addItem(tr("White"));
	m_noiseCombo->addItem(tr("Periodic"));
	m_noiseCombo->setToolTip(tr("White: 16-bit LFSR noise (Sega taps 0+3); brightness tracks the key. "
		"Periodic: 1/16-duty pulse pitched at the played note."));
	connect(m_noiseCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
		if (!m_syncing)
		{
			m_synth->m_noiseMode.setValue(index);
		}
	});
	psgRow->addWidget(m_noiseCombo);
	psgRow->addWidget(makeKnob(this, &m_synth->m_masterVolume, tr("Master volume")));
	psgRow->addWidget(new QLabel(tr("Volume"), this));
	psgRow->addWidget(makeKnob(this, &m_synth->m_masterTune, tr("Master tune (cents)")));
	psgRow->addWidget(new QLabel(tr("Tune"), this));
	psgRow->addStretch();
	layout->addLayout(psgRow);

	syncCombos();
}

void GenesisInstrumentView::syncCombos()
{
	m_syncing = true;
	if (m_qualityCombo)
	{
		m_qualityCombo->setCurrentIndex(std::clamp(m_synth->m_quality.value(), 0, 1));
	}
	if (m_channelCombo)
	{
		m_channelCombo->setCurrentIndex(std::clamp(m_synth->m_channelMode.value(), 0, 2));
	}
	if (m_noiseCombo)
	{
		m_noiseCombo->setCurrentIndex(std::clamp(m_synth->m_noiseMode.value(), 0, 1));
	}
	if (m_presetCombo)
	{
		m_presetCombo->setCurrentIndex(std::clamp(m_synth->m_preset.value(), 0, static_cast<int>(std::size(kPresets)) - 1));
	}
	if (m_algLabel)
	{
		// Operator routing diagrams (OP1..OP4) matching renderFmSample().
		static const char * kRoutes[8] = {
			"1→2→3→4", "(1+2)→3→4", "(2→3)+1→4", "(1→2)+3→4",
			"(1→2)+(3→4)", "1→2,3,4", "(1→2)+3+4", "1+2+3+4"};
		const int alg = std::clamp(static_cast<int>(std::lround(m_synth->m_algorithm.value())), 0, 7);
		m_algLabel->setText(tr("Route: %1").arg(QString::fromUtf8(kRoutes[alg])));
	}
	m_syncing = false;
}

void GenesisInstrumentView::modelChanged()
{
	syncCombos();
}

void GenesisInstrumentView::applyPreset(int index)
{
	if (index < 0 || index >= static_cast<int>(std::size(kPresets)))
	{
		return;
	}
	m_synth->m_preset.setValue(index);
	if (index == 0)
	{
		// "Custom": keep the current patch, just label it as custom.
		return;
	}
	const Preset & preset = kPresets[index];
	m_synth->m_algorithm.setValue(preset.algorithm);
	m_synth->m_feedback.setValue(preset.feedback);
	m_synth->m_channelMode.setValue(preset.channelMode);
	{
		// PSG-only patches carry their source mix; FM patches restore the
		// default PSG spill levels instead of inheriting a previous PSG
		// preset's mix.
		const bool psgOnly = preset.channelMode == 2;
		m_synth->m_psgSquareLevel.setValue(psgOnly ? preset.psgSquare : 0.7f);
		m_synth->m_psgNoiseLevel.setValue(psgOnly ? preset.psgNoise : 0.5f);
	}
	m_synth->m_lfoSpeed.setValue(preset.lfoSpeed);
	m_synth->m_lfoAms.setValue(preset.lfoAms);
	m_synth->m_lfoPms.setValue(preset.lfoPms);
	for (int op = 0; op < 4; ++op)
	{
		m_synth->m_rs[op].setValue(preset.rs[op]);
		m_synth->m_d2r[op].setValue(preset.d2r[op]);
	}
	for (int op = 0; op < 4; ++op)
	{
		m_synth->m_tl[op].setValue(preset.tl[op]);
		m_synth->m_ratio[op].setValue(preset.ratio[op]);
		m_synth->m_detune[op].setValue(preset.detune[op]);
		for (int j = 0; j < 4; ++j)
		{
			m_synth->m_env[op][j].setValue(preset.env[op][j]);
		}
	}
}

} // namespace gui

extern "C"
{

// necessary for getting instance out of shared lib
PLUGIN_EXPORT Plugin * lmms_plugin_main( Model * m, void * )
{
	return( new GenesisInstrument( static_cast<InstrumentTrack *>( m ) ) );
}

} // extern "C"

} // namespace lmms
