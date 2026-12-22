/*
 * Vst3RegionClip.cpp - movable timing region for VST3 instrument plug-ins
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

#include "Vst3RegionClip.h"

#include <QDomDocument>

#include <algorithm>

#include "InstrumentTrack.h"
#include "TimePos.h"
#include "Vst3RegionClipView.h"

namespace lmms
{

Vst3RegionClip::Vst3RegionClip(InstrumentTrack* instrumentTrack) :
	MidiClip(instrumentTrack)
{
	setAutoResize(false);
}

Vst3RegionClip::Vst3RegionClip(const Vst3RegionClip& other) :
	MidiClip(other),
	m_previewPeaks(other.m_previewPeaks),
	m_previewTicks(other.m_previewTicks),
	m_previewMaxPeak(other.m_previewMaxPeak)
{
	setAutoResize(false);
}

void Vst3RegionClip::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	parent.setAttribute("pos", startPosition().getTicks());
	parent.setAttribute("len", length().getTicks());
	parent.setAttribute("muted", isMuted() ? 1 : 0);
	parent.setAttribute("name", name());
	parent.setAttribute("autoresize", getAutoResize() ? 1 : 0);
	if (color().has_value())
	{
		parent.setAttribute("color", color()->name(QColor::HexArgb));
	}

	QByteArray raw;
	raw.resize(m_previewPeaks.size());
	for (int i = 0; i < m_previewPeaks.size(); ++i)
	{
		raw[i] = static_cast<char>(std::clamp(qRound(m_previewPeaks[i] * 255.f), 0, 255));
	}
	if (!raw.isEmpty())
	{
		parent.setAttribute("vst3peaks", QString::fromLatin1(raw.toBase64()));
	}
	parent.setAttribute("vst3previewticks", QString::number(m_previewTicks));
}

void Vst3RegionClip::loadSettings(const QDomElement& element)
{
	setAutoResize(false);
	setName(element.attribute("name"));
	if (element.hasAttribute("color"))
	{
		setColor(QColor(element.attribute("color")));
	}
	if (element.attribute("pos").toInt() >= 0)
	{
		Clip::movePosition(TimePos(element.attribute("pos").toInt()));
	}
	if (static_cast<bool>(element.attribute("muted").toInt()) != isMuted())
	{
		toggleMute();
	}
	int len = element.attribute("len").toInt();
	if (len <= 0)
	{
		len = TimePos::ticksPerBar() * 4;
	}
	changeLength(TimePos(len));
	setAutoResize(element.attribute("autoresize", "0").toInt() != 0);

	m_previewPeaks.clear();
	m_previewMaxPeak = 0.f;
	m_previewTicks = 0;
	const QByteArray raw = QByteArray::fromBase64(element.attribute("vst3peaks").toLatin1());
	if (!raw.isEmpty())
	{
		m_previewPeaks.resize(raw.size());
		for (int i = 0; i < raw.size(); ++i)
		{
			const float peak = static_cast<unsigned char>(raw[i]) / 255.f;
			m_previewPeaks[i] = peak;
			m_previewMaxPeak = std::max(m_previewMaxPeak, peak);
		}
		m_previewTicks = element.attribute("vst3previewticks").toInt();
		if (m_previewTicks <= 0)
		{
			clearRegionPreview();
		}
	}
	emit dataChanged();
}

gui::ClipView* Vst3RegionClip::createView(gui::TrackView* tv)
{
	return new gui::Vst3RegionClipView(this, tv);
}

void Vst3RegionClip::setRegionPreview(const QVector<float>& peaks, tick_t previewTicks)
{
	m_previewPeaks = peaks;
	m_previewTicks = previewTicks;
	m_previewMaxPeak = 0.f;
	for (float p : m_previewPeaks)
	{
		m_previewMaxPeak = std::max(m_previewMaxPeak, p);
	}
	emit dataChanged();
}

void Vst3RegionClip::clearRegionPreview()
{
	m_previewPeaks.clear();
	m_previewTicks = 0;
	m_previewMaxPeak = 0.f;
	emit dataChanged();
}

} // namespace lmms
