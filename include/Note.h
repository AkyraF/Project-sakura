/*
 * Note.h - declaration of class note which contains all information about a
 *          note + definitions of several constants and enums
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef LMMS_NOTE_H
#define LMMS_NOTE_H

#include <QVector>

#include <memory>
#include <optional>
#include <vector>

#include "volume.h"
#include "panning.h"
#include "SerializingObject.h"
#include "TimePos.h"


namespace lmms
{


class DetuningHelper;
class AutomationClip;


enum class Key : int
{
	C = 0,
	Cis = 1, Des = 1,
	D = 2,
	Dis = 3, Es = 3,
	E = 4, Fes = 4,
	F = 5,
	Fis = 6, Ges = 6,
	G = 7,
	Gis = 8, As = 8,
	A = 9,
	Ais = 10, B = 10,
	H = 11
} ;


enum class Octave : int
{
	Octave_m1,	// MIDI standard starts at C-1
	Octave_0,
	Octave_1,
	Octave_2,
	Octave_3,
	Octave_4,
	Octave_5,
	Octave_6,
	Octave_7,
	Octave_8,
	Octave_9,	// incomplete octave, MIDI only goes up to G9
};

const int FirstOctave = -1;
const int KeysPerOctave = 12;

constexpr inline auto operator+(Octave octave, Key key) -> int
{
	return static_cast<int>(octave) * KeysPerOctave + static_cast<int>(key);
}

constexpr auto DefaultOctave = Octave::Octave_4;
const int DefaultKey = DefaultOctave + Key::A;
//! Number of physical keys, limited to MIDI range (valid for both MIDI 1.0 and 2.0)
const int NumKeys = 128;

const int DefaultMiddleKey = Octave::Octave_4 + Key::C;
const int DefaultBaseKey = Octave::Octave_4 + Key::A;
const float DefaultBaseFreq = 440.f;

const float MaxDetuning = 5 * 12.0f;



class LMMS_EXPORT Note : public SerializingObject
{
public:
	Note( const TimePos & length = TimePos( 0 ),
		const TimePos & pos = TimePos( 0 ),
		int key = DefaultKey,
		volume_t volume = DefaultVolume,
		panning_t panning = DefaultPanning,
		std::shared_ptr<DetuningHelper> detuning = nullptr);
	Note( const Note & note );
	~Note() override;

	Note& operator=(const Note& note);

	//! Performs a deep copy and returns an owning raw pointer
	Note* clone() const;

	// Note types
	enum class Type
	{
		Regular = 0,
		Step
	};

	Type type() const { return m_type; }
	inline void setType(Type t) { m_type = t; }

	//! Types of per-note automation. Currently only detuning/pitch bending is supported.
	enum class ParameterType
	{
		Detuning = 0
	};
	AutomationClip* parameterCurve(ParameterType paramType);

	// used by GUI
	inline void setSelected( const bool selected ) { m_selected = selected; }
	inline void setOldKey( const int oldKey ) { m_oldKey = oldKey; }
	inline void setOldPos( const TimePos & oldPos ) { m_oldPos = oldPos; }

	inline void setOldLength( const TimePos & oldLength )
	{
		m_oldLength = oldLength;
	}
	inline void setIsPlaying( const bool isPlaying )
	{
		m_isPlaying = isPlaying;
	}


	void setLength( const TimePos & length );
	void setPos( const TimePos & pos );
	void setKey( const int key );
	virtual void setVolume( volume_t volume );
	virtual void setPanning( panning_t panning );
	void quantizeLength( const int qGrid );
	void quantizePos( const int qGrid );

	static inline bool lessThan( const Note * lhs, const Note * rhs )
	{
		// function to compare two notes - must be called explicitly when
		// using qSort
		if( (int)( *lhs ).pos() < (int)( *rhs ).pos() )
		{
			return true;
		}
		else if( (int)( *lhs ).pos() > (int)( *rhs ).pos() )
		{
			return false;
		}
		return ( (int)( *lhs ).key() > (int)( *rhs ).key() );
	}

	inline bool selected() const
	{
		return m_selected;
	}

	inline int oldKey() const
	{
		return m_oldKey;
	}

	inline TimePos oldPos() const
	{
		return m_oldPos;
	}

	inline TimePos oldLength() const
	{
		return m_oldLength;
	}

	inline bool isPlaying() const
	{
		return m_isPlaying;
	}

	inline TimePos endPos() const
	{
		const int l = length();
		return pos() + l;
	}

	inline const TimePos & length() const
	{
		return m_length;
	}

	inline const TimePos & pos() const
	{
		return m_pos;
	}

	inline TimePos pos( TimePos basePos ) const
	{
		const int bp = basePos;
		return m_pos - bp;
	}

	inline int key() const
	{
		return m_key;
	}

	inline volume_t getVolume() const
	{
		return m_volume;
	}

	int midiVelocity( int midiBaseVelocity ) const
	{
		return std::min(MidiMaxVelocity, getVolume() * midiBaseVelocity / DefaultVolume);
	}

	inline panning_t getPanning() const
	{
		return m_panning;
	}

	static QString classNodeName()
	{
		return "note";
	}

	inline QString nodeName() const override
	{
		return classNodeName();
	}

	static TimePos quantized( const TimePos & m, const int qGrid );

	const std::shared_ptr<DetuningHelper>& detuning() const { return m_detuning; }

	//! Optional per-note lyric/text (e.g. UTAU singing synthesis).
	//! Empty for notes that don't carry text; serialized only when set.
	const QString& lyric() const { return m_lyric; }
	void setLyric(const QString& lyric) { m_lyric = lyric; }

	//! Optional per-note voice color (e.g. UTAU voice colors).
	//! hasVoiceColor() distinguishes an explicit color (including the
	//! explicit default color "") from "inherit the instrument/track
	//! default" (no explicit color set).
	const QString& voiceColor() const { return m_voiceColor; }
	void setVoiceColor(const QString& color) { m_voiceColor = color; m_hasVoiceColor = true; }
	void clearVoiceColor() { m_voiceColor.clear(); m_hasVoiceColor = false; }
	bool hasVoiceColor() const { return m_hasVoiceColor; }

	//! Optional per-note singing-synthesis expressions (OpenUtau
	//! phoneme expressions VEL/VOL/ATK/DEC/GEN/BRE/LPF/NORM/MOD/SHFT/
	//! ALT/DIR). Sentinel -1 (floats) = unset, instrument defaults
	//! apply. Zero-valued ints coincide with the defaults, so they
	//! need no sentinel. Serialized only when non-default.
	float exprVel() const { return m_exprVel; }
	void setExprVel(float v) { m_exprVel = v; }
	float exprVol() const { return m_exprVol; }
	void setExprVol(float v) { m_exprVol = v; }
	float exprAtk() const { return m_exprAtk; }
	void setExprAtk(float v) { m_exprAtk = v; }
	float exprDec() const { return m_exprDec; }
	void setExprDec(float v) { m_exprDec = v; }
	float exprNorm() const { return m_exprNorm; }
	void setExprNorm(float v) { m_exprNorm = v; }
	float exprMod() const { return m_exprMod; }
	void setExprMod(float v) { m_exprMod = v; }
	float exprModp() const { return m_exprModp; }
	void setExprModp(float v) { m_exprModp = v; }
	int exprGen() const { return m_exprGen; }
	void setExprGen(int v) { m_exprGen = v; }
	int exprBre() const { return m_exprBre; }
	void setExprBre(int v) { m_exprBre = v; }
	int exprLpf() const { return m_exprLpf; }
	void setExprLpf(int v) { m_exprLpf = v; }
	int toneShift() const { return m_toneShift; }
	void setToneShift(int v) { m_toneShift = v; }
	int alternate() const { return m_alternate; }
	void setAlternate(int v) { m_alternate = v; }
	bool direct() const { return m_direct; }
	void setDirect(bool v) { m_direct = v; }

	//! Phoneme overrides (OpenUtau phoneme_overrides), per phoneme
	//! index: 0 = main, 1 = trailing VC, 2 = preC. Forced alias,
	//! position offset in USTX ticks (480/quarter), and
	//! preutter/overlap/attack/release deltas in milliseconds.
	//! Empty alias + zero deltas = no override for that index.
	struct PhonemeOverride
	{
		QString alias;
		float offsetTicks = 0;
		float preutterDelta = 0;
		float overlapDelta = 0;
		float attackDelta = 0;
		float releaseDelta = 0;
		bool operator==(const PhonemeOverride& o) const
		{
			return alias == o.alias && offsetTicks == o.offsetTicks &&
					preutterDelta == o.preutterDelta && overlapDelta == o.overlapDelta &&
					attackDelta == o.attackDelta && releaseDelta == o.releaseDelta;
		}
	};
	const PhonemeOverride& phonemeOverride(int index) const
	{
		static const PhonemeOverride empty;
		return (index >= 0 && index < 3) ? m_overrides[index] : empty;
	}
	PhonemeOverride& phonemeOverride(int index)
	{
		static PhonemeOverride empty;
		return (index >= 0 && index < 3) ? m_overrides[index] : empty;
	}
	// Index-0 convenience accessors (main phoneme).
	const QString& phonemeOverrideAlias() const { return m_overrides[0].alias; }
	void setPhonemeOverrideAlias(const QString& a) { m_overrides[0].alias = a; }
	float overrideOffsetTicks() const { return m_overrides[0].offsetTicks; }
	void setOverrideOffsetTicks(float v) { m_overrides[0].offsetTicks = v; }
	float overridePreutterDelta() const { return m_overrides[0].preutterDelta; }
	void setOverridePreutterDelta(float v) { m_overrides[0].preutterDelta = v; }
	float overrideOverlapDelta() const { return m_overrides[0].overlapDelta; }
	void setOverrideOverlapDelta(float v) { m_overrides[0].overlapDelta = v; }
	float overrideAttackDelta() const { return m_overrides[0].attackDelta; }
	void setOverrideAttackDelta(float v) { m_overrides[0].attackDelta = v; }
	float overrideReleaseDelta() const { return m_overrides[0].releaseDelta; }
	void setOverrideReleaseDelta(float v) { m_overrides[0].releaseDelta = v; }

	//! Per-note vibrato (OpenUtau UVibrato). Length 0 = off (default,
	//! nothing serialized). Period/depth in ms/cents; in/out/shift/
	//! volLink in percent; drift in percent. Applied by singing
	//! engines on top of the note's detuning curve.
	float vibLength() const { return m_vibLength; }
	void setVibLength(float v) { m_vibLength = v; }
	float vibPeriod() const { return m_vibPeriod; }
	void setVibPeriod(float v) { m_vibPeriod = v; }
	float vibDepth() const { return m_vibDepth; }
	void setVibDepth(float v) { m_vibDepth = v; }
	float vibIn() const { return m_vibIn; }
	void setVibIn(float v) { m_vibIn = v; }
	float vibOut() const { return m_vibOut; }
	void setVibOut(float v) { m_vibOut = v; }
	float vibShift() const { return m_vibShift; }
	void setVibShift(float v) { m_vibShift = v; }
	float vibDrift() const { return m_vibDrift; }
	void setVibDrift(float v) { m_vibDrift = v; }
	float vibVolLink() const { return m_vibVolLink; }
	void setVibVolLink(float v) { m_vibVolLink = v; }

	//! Pitch points (OpenUtau UPitch): x in ms relative to note start,
	//! y in 0.1-semitone units relative to the adjusted tone, shape
	//! per point ('l' linear, 'i' sine-in, 'o' sine-out, 's' sine
	//! in-out, 'p' spline). Evaluated by singing engines at render
	//! time (not baked), edited on the notes in the piano roll.
	struct PitchPoint
	{
		float xMs = 0;
		float y = 0; // 0.1 semitones
		char shape = 'l';
		bool operator==(const PitchPoint& o) const
		{ return xMs == o.xMs && y == o.y && shape == o.shape; }
	};
	const QVector<PitchPoint>& pitchPoints() const { return m_pitchPoints; }
	QVector<PitchPoint>& pitchPoints() { return m_pitchPoints; }
	void setPitchPoints(const QVector<PitchPoint>& pts) { m_pitchPoints = pts; }
	bool pitchSnapFirst() const { return m_pitchSnapFirst; }
	void setPitchSnapFirst(bool v) { m_pitchSnapFirst = v; }
	float tuningCents() const { return m_tuningCents; }
	void setTuningCents(float v) { m_tuningCents = v; }

	bool hasDetuningInfo() const;
	bool withinRange(int tickStart, int tickEnd) const;

	void createDetuning();


protected:
	void saveSettings( QDomDocument & doc, QDomElement & parent ) override;
	void loadSettings( const QDomElement & _this ) override;


private:
	// for piano roll editing
	bool m_selected;
	int m_oldKey;
	TimePos m_oldPos;
	TimePos m_oldLength;
	bool m_isPlaying;

	int m_key;
	volume_t m_volume;
	panning_t m_panning;
	TimePos m_length;
	TimePos m_pos;
	std::shared_ptr<DetuningHelper> m_detuning;
	QString m_lyric;
	QString m_voiceColor;
	bool m_hasVoiceColor = false;
	float m_exprVel = -1;
	float m_exprVol = -1;
	float m_exprAtk = -1;
	float m_exprDec = -1;
	float m_exprNorm = -1;
	float m_exprMod = 0;
	float m_exprModp = 0;
	int m_exprGen = 0;
	int m_exprBre = 0;
	int m_exprLpf = 0;
	int m_toneShift = 0;
	int m_alternate = 0;
	bool m_direct = false;
	PhonemeOverride m_overrides[3];
	float m_vibLength = 0;
	float m_vibPeriod = 175;
	float m_vibDepth = 25;
	float m_vibIn = 10;
	float m_vibOut = 10;
	float m_vibShift = 0;
	float m_vibDrift = 0;
	float m_vibVolLink = 0;
	QVector<PitchPoint> m_pitchPoints;
	bool m_pitchSnapFirst = true;
	float m_tuningCents = 0;

	Type m_type = Type::Regular;
};

using NoteVector = std::vector<Note*>;

struct NoteBounds
{
	TimePos start;
	TimePos end;
	int lowest;
	int highest;
};


std::optional<NoteBounds> boundsForNotes(const NoteVector& notes);


} // namespace lmms

#endif // LMMS_NOTE_H
