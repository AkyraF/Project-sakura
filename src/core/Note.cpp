/*
 * Note.cpp - implementation of class note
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


#include <QDomElement>

#include <cmath>

#include "Note.h"
#include "DetuningHelper.h"

namespace lmms
{


Note::Note( const TimePos & length, const TimePos & pos,
		int key, volume_t volume, panning_t panning,
						std::shared_ptr<DetuningHelper> detuning ) :
	m_selected( false ),
	m_oldKey(std::clamp(key, 0, NumKeys)),
	m_oldPos( pos ),
	m_oldLength( length ),
	m_isPlaying( false ),
	m_key(std::clamp(key, 0, NumKeys)),
	m_volume(std::clamp(volume, MinVolume, MaxVolume)),
	m_panning(std::clamp(panning, PanningLeft, PanningRight)),
	m_length( length ),
	m_pos(pos),
	m_detuning(std::move(detuning))
{
}




Note::Note( const Note & note ) :
	SerializingObject( note ),
	m_selected( note.m_selected ),
	m_oldKey( note.m_oldKey ),
	m_oldPos( note.m_oldPos ),
	m_oldLength( note.m_oldLength ),
	m_isPlaying( note.m_isPlaying ),
	m_key( note.m_key),
	m_volume( note.m_volume ),
	m_panning( note.m_panning ),
	m_length( note.m_length ),
	m_pos( note.m_pos ),
	m_detuning(note.m_detuning),
	m_lyric(note.m_lyric),
	m_voiceColor(note.m_voiceColor),
	m_hasVoiceColor(note.m_hasVoiceColor),
	m_exprVel(note.m_exprVel),
	m_exprVol(note.m_exprVol),
	m_exprAtk(note.m_exprAtk),
	m_exprDec(note.m_exprDec),
	m_exprNorm(note.m_exprNorm),
	m_exprMod(note.m_exprMod),
	m_exprModp(note.m_exprModp),
	m_exprGen(note.m_exprGen),
	m_exprBre(note.m_exprBre),
	m_exprLpf(note.m_exprLpf),
	m_toneShift(note.m_toneShift),
	m_alternate(note.m_alternate),
	m_direct(note.m_direct),
	m_overrides{note.m_overrides[0], note.m_overrides[1], note.m_overrides[2]},
	m_vibLength(note.m_vibLength),
	m_vibPeriod(note.m_vibPeriod),
	m_vibDepth(note.m_vibDepth),
	m_vibIn(note.m_vibIn),
	m_vibOut(note.m_vibOut),
	m_vibShift(note.m_vibShift),
	m_vibDrift(note.m_vibDrift),
	m_vibVolLink(note.m_vibVolLink),
	m_pitchPoints(note.m_pitchPoints),
	m_pitchSnapFirst(note.m_pitchSnapFirst),
	m_tuningCents(note.m_tuningCents),
	m_type(note.m_type)
{
}

Note& Note::operator=(const Note& note)
{
	m_selected = note.m_selected;
	m_oldKey = note.m_oldKey;
	m_oldPos = note.m_oldPos;
	m_oldLength = note.m_oldLength;
	m_isPlaying = note.m_isPlaying;
	m_key = note.m_key;
	m_volume = note.m_volume;
	m_panning = note.m_panning;
	m_length = note.m_length;
	m_pos = note.m_pos;
	m_type = note.m_type;
	m_detuning = note.m_detuning;
	m_lyric = note.m_lyric;
	m_voiceColor = note.m_voiceColor;
	m_hasVoiceColor = note.m_hasVoiceColor;
	m_exprVel = note.m_exprVel;
	m_exprVol = note.m_exprVol;
	m_exprAtk = note.m_exprAtk;
	m_exprDec = note.m_exprDec;
	m_exprNorm = note.m_exprNorm;
	m_exprMod = note.m_exprMod;
	m_exprModp = note.m_exprModp;
	m_exprGen = note.m_exprGen;
	m_exprBre = note.m_exprBre;
	m_exprLpf = note.m_exprLpf;
	m_toneShift = note.m_toneShift;
	m_alternate = note.m_alternate;
	m_direct = note.m_direct;
	m_overrides[0] = note.m_overrides[0];
	m_overrides[1] = note.m_overrides[1];
	m_overrides[2] = note.m_overrides[2];
	m_vibLength = note.m_vibLength;
	m_vibPeriod = note.m_vibPeriod;
	m_vibDepth = note.m_vibDepth;
	m_vibIn = note.m_vibIn;
	m_vibOut = note.m_vibOut;
	m_vibShift = note.m_vibShift;
	m_vibDrift = note.m_vibDrift;
	m_vibVolLink = note.m_vibVolLink;
	m_pitchPoints = note.m_pitchPoints;
	m_pitchSnapFirst = note.m_pitchSnapFirst;
	m_tuningCents = note.m_tuningCents;

	return *this;
}


Note* Note::clone() const
{
	Note* newNote = new Note(*this);
	if (newNote->m_detuning != nullptr)
	{
		newNote->m_detuning = std::make_shared<DetuningHelper>(*newNote->m_detuning);
	}
	return newNote;
}



Note::~Note()
{
}




void Note::setLength( const TimePos & length )
{
	m_length = length;
}




void Note::setPos( const TimePos & pos )
{
	m_pos = pos;
}




void Note::setKey( const int key )
{
	const int k = std::clamp(key, 0, NumKeys - 1);
	m_key = k;
}




void Note::setVolume( volume_t volume )
{
	const volume_t v = std::clamp(volume, MinVolume, MaxVolume);
	m_volume = v;
}




void Note::setPanning( panning_t panning )
{
	const panning_t p = std::clamp(panning, PanningLeft, PanningRight);
	m_panning = p;
}




TimePos Note::quantized( const TimePos & m, const int qGrid )
{
	float p = ( (float) m / qGrid );
	if( p - floorf( p ) < 0.5f )
	{
		return static_cast<int>( p ) * qGrid;
	}
	return static_cast<int>( p + 1 ) * qGrid;
}




void Note::quantizeLength( const int qGrid )
{
	setLength( quantized( length(), qGrid ) );
	if( length() == 0 )
	{
		setLength( qGrid );
	}
}




void Note::quantizePos( const int qGrid )
{
	setPos( quantized( pos(), qGrid ) );
}




void Note::saveSettings( QDomDocument & doc, QDomElement & parent )
{
	parent.setAttribute( "key", m_key );
	parent.setAttribute( "vol", m_volume );
	parent.setAttribute( "pan", m_panning );
	parent.setAttribute( "len", m_length );
	parent.setAttribute( "pos", m_pos );
	parent.setAttribute("type", static_cast<int>(m_type));
	if( !m_lyric.isEmpty() )
	{
		parent.setAttribute( "lyric", m_lyric );
	}
	if( m_hasVoiceColor )
	{
		// Written even when empty: voicecolor="" means an explicit
		// default color, distinct from inheriting the track default.
		parent.setAttribute( "voicecolor", m_voiceColor );
	}
	if( m_exprVel >= 0 ) parent.setAttribute( "expvel", m_exprVel );
	if( m_exprVol >= 0 ) parent.setAttribute( "expvol", m_exprVol );
	if( m_exprAtk >= 0 ) parent.setAttribute( "expatk", m_exprAtk );
	if( m_exprDec >= 0 ) parent.setAttribute( "expdec", m_exprDec );
	if( m_exprNorm >= 0 ) parent.setAttribute( "expnorm", m_exprNorm );
	if( m_exprMod != 0 ) parent.setAttribute( "expmod", m_exprMod );
	if( m_exprModp != 0 ) parent.setAttribute( "expmodp", m_exprModp );
	if( m_exprGen != 0 ) parent.setAttribute( "expgen", m_exprGen );
	if( m_exprBre != 0 ) parent.setAttribute( "expbre", m_exprBre );
	if( m_exprLpf != 0 ) parent.setAttribute( "explpf", m_exprLpf );
	if( m_toneShift != 0 ) parent.setAttribute( "toneshift", m_toneShift );
	if( m_alternate != 0 ) parent.setAttribute( "alt", m_alternate );
	if( m_direct ) parent.setAttribute( "direct", "1" );
	for( int oi = 0; oi < 3; ++oi )
	{
		const auto& ovr = m_overrides[oi];
		const QString suf = oi == 0 ? QString() : QString::number(oi);
		if( !ovr.alias.isEmpty() ) parent.setAttribute( "ovralias" + suf, ovr.alias );
		if( ovr.offsetTicks != 0 ) parent.setAttribute( "ovroff" + suf, ovr.offsetTicks );
		if( ovr.preutterDelta != 0 ) parent.setAttribute( "ovrpre" + suf, ovr.preutterDelta );
		if( ovr.overlapDelta != 0 ) parent.setAttribute( "ovrover" + suf, ovr.overlapDelta );
		if( ovr.attackDelta != 0 ) parent.setAttribute( "ovratk" + suf, ovr.attackDelta );
		if( ovr.releaseDelta != 0 ) parent.setAttribute( "ovrrel" + suf, ovr.releaseDelta );
	}
	if( m_tuningCents != 0 ) parent.setAttribute( "tuning", m_tuningCents );
	if( !m_pitchPoints.isEmpty() )
	{
		QStringList pts;
		pts.reserve(m_pitchPoints.size());
		for( const auto& p : m_pitchPoints )
		{
			pts.append( QStringLiteral("%1,%2,%3").arg(p.xMs, 0, 'f', 2)
					.arg(p.y, 0, 'f', 2).arg(QChar(p.shape)) );
		}
		parent.setAttribute( "pitchpoints", pts.join(QLatin1Char(';')) );
		if( !m_pitchSnapFirst )
		{
			parent.setAttribute( "pitchsnap", "0" );
		}
	}
	if( m_vibLength > 0 )
	{
		parent.setAttribute( "viblen", m_vibLength );
		parent.setAttribute( "vibper", m_vibPeriod );
		parent.setAttribute( "vibdep", m_vibDepth );
		parent.setAttribute( "vibin", m_vibIn );
		parent.setAttribute( "vibout", m_vibOut );
		parent.setAttribute( "vibshift", m_vibShift );
		parent.setAttribute( "vibdrift", m_vibDrift );
		parent.setAttribute( "vibvol", m_vibVolLink );
	}

	if( m_detuning && m_length )
	{
		m_detuning->saveSettings( doc, parent );
	}
}




void Note::loadSettings( const QDomElement & _this )
{
	const int oldKey = _this.attribute( "tone" ).toInt() + _this.attribute( "oct" ).toInt() * KeysPerOctave;
	m_key = std::max(oldKey, _this.attribute("key").toInt());
	m_volume = _this.attribute( "vol" ).toInt();
	m_panning = _this.attribute( "pan" ).toInt();
	m_length = _this.attribute( "len" ).toInt();
	m_pos = _this.attribute( "pos" ).toInt();
	// Default m_type value is 0, which corresponds to RegularNote
	static_assert(0 == static_cast<int>(Type::Regular));
	m_type = static_cast<Type>(_this.attribute("type", "0").toInt());
	m_lyric = _this.attribute("lyric");
	m_hasVoiceColor = _this.hasAttribute("voicecolor");
	m_voiceColor = _this.attribute("voicecolor");
	m_exprVel = _this.hasAttribute("expvel") ? _this.attribute("expvel").toFloat() : -1;
	m_exprVol = _this.hasAttribute("expvol") ? _this.attribute("expvol").toFloat() : -1;
	m_exprAtk = _this.hasAttribute("expatk") ? _this.attribute("expatk").toFloat() : -1;
	m_exprDec = _this.hasAttribute("expdec") ? _this.attribute("expdec").toFloat() : -1;
	m_exprNorm = _this.hasAttribute("expnorm") ? _this.attribute("expnorm").toFloat() : -1;
	m_exprMod = _this.attribute("expmod", "0").toFloat();
	m_exprModp = _this.attribute("expmodp", "0").toFloat();
	m_exprGen = _this.attribute("expgen", "0").toInt();
	m_exprBre = _this.attribute("expbre", "0").toInt();
	m_exprLpf = _this.attribute("explpf", "0").toInt();
	m_toneShift = _this.attribute("toneshift", "0").toInt();
	m_alternate = _this.attribute("alt", "0").toInt();
	m_direct = _this.attribute("direct", "0").toInt() != 0;
	for( int oi = 0; oi < 3; ++oi )
	{
		const QString suf = oi == 0 ? QString() : QString::number(oi);
		auto& ovr = m_overrides[oi];
		ovr.alias = _this.attribute("ovralias" + suf);
		ovr.offsetTicks = _this.attribute("ovroff" + suf, "0").toFloat();
		ovr.preutterDelta = _this.attribute("ovrpre" + suf, "0").toFloat();
		ovr.overlapDelta = _this.attribute("ovrover" + suf, "0").toFloat();
		ovr.attackDelta = _this.attribute("ovratk" + suf, "0").toFloat();
		ovr.releaseDelta = _this.attribute("ovrrel" + suf, "0").toFloat();
	}
	m_vibLength = _this.attribute("viblen", "0").toFloat();
	m_vibPeriod = _this.attribute("vibper", "175").toFloat();
	m_vibDepth = _this.attribute("vibdep", "25").toFloat();
	m_vibIn = _this.attribute("vibin", "10").toFloat();
	m_vibOut = _this.attribute("vibout", "10").toFloat();
	m_vibShift = _this.attribute("vibshift", "0").toFloat();
	m_vibDrift = _this.attribute("vibdrift", "0").toFloat();
	m_vibVolLink = _this.attribute("vibvol", "0").toFloat();
	m_tuningCents = _this.attribute("tuning", "0").toFloat();
	m_pitchPoints.clear();
	m_pitchSnapFirst = _this.attribute("pitchsnap", "1").toInt() != 0;
	{
		const QString pts = _this.attribute("pitchpoints");
		if( !pts.isEmpty() )
		{
			for( const auto& part : pts.split(QLatin1Char(';')) )
			{
				const QStringList fields = part.split(QLatin1Char(','));
				if( fields.size() != 3 )
				{
					continue;
				}
				PitchPoint p;
				p.xMs = fields[0].toFloat();
				p.y = fields[1].toFloat();
				p.shape = fields[2].isEmpty() ? 'l' : fields[2].at(0).toLatin1();
				m_pitchPoints.push_back(p);
			}
		}
	}

	if( _this.hasChildNodes() )
	{
		createDetuning();
		m_detuning->loadSettings( _this );
	}
}


AutomationClip* Note::parameterCurve(ParameterType paramType)
{
	switch (paramType)
	{
	// TODO: In the future, more per-note parameters which can be automated are planned. Perhaps velocity, panning, and/or some other plugin-specific parameter.
	case ParameterType::Detuning:
		if (detuning() != nullptr)
		{
			return detuning()->automationClip();
		}
	default:
		return nullptr;
	}
}


void Note::createDetuning()
{
	if( m_detuning == nullptr )
	{
		m_detuning = std::make_shared<DetuningHelper>();
		(void) m_detuning->automationClip();
		m_detuning->setRange( -MaxDetuning, MaxDetuning, 0.5f );
		m_detuning->automationClip()->setProgressionType( AutomationClip::ProgressionType::Linear );
	}
}




bool Note::hasDetuningInfo() const
{
	return m_detuning && m_detuning->hasAutomation();
}



bool Note::withinRange(int tickStart, int tickEnd) const
{
	return pos().getTicks() >= tickStart && pos().getTicks() <= tickEnd
		&& length().getTicks() != 0;
}




/*! \brief Get the start/end/bottom/top positions of notes in a vector
 *
 *  Returns no value if there are no notes
 */
std::optional<NoteBounds> boundsForNotes(const NoteVector& notes)
{
	if (notes.empty()) { return std::nullopt; }

	TimePos start = notes.front()->pos();
	TimePos end = start;
	int lower = notes.front()->key();
	int upper = lower;

	for (const Note* note: notes)
	{
		// TODO should we assume that NoteVector is always sorted correctly,
		// so first() always has the lowest time position?
		start = std::min(start, note->pos());
		end = std::max(end, note->endPos());
		lower = std::min(lower, note->key());
		upper = std::max(upper, note->key());
	}

	return NoteBounds{start, end, lower, upper};
}


} // namespace lmms
