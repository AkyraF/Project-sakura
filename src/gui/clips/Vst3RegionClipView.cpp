/*
 * Vst3RegionClipView.cpp - view for movable VST3 timing region clips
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

#include "Vst3RegionClipView.h"

#include <QMenu>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

#include "Instrument.h"
#include "InstrumentTrack.h"
#include "TimePos.h"
#include "TrackContainerView.h"
#include "TrackView.h"
#include "Vst3RegionClip.h"
#include "embed.h"

namespace lmms::gui
{

Vst3RegionClipView::Vst3RegionClipView(Vst3RegionClip* clip, TrackView* parent) :
	MidiClipView(clip, parent),
	m_regionClip(clip)
{
	setToolTip(tr("VST3 timing region: drag to move the plug-in performance. "
			"Double-click to open the plug-in editor; right-click to refresh the preview."));
}

void Vst3RegionClipView::update()
{
	setToolTip(tr("VST3 timing region: drag to move the plug-in performance. "
			"Double-click to open the plug-in editor; right-click to refresh the preview."));
	MidiClipView::update();
}

void Vst3RegionClipView::openPluginEditor()
{
	auto* track = m_regionClip ? m_regionClip->instrumentTrack() : nullptr;
	if (track && track->instrument() && track->instrument()->openPluginEditor())
	{
		return;
	}
}

void Vst3RegionClipView::refreshPreview()
{
	auto* track = m_regionClip ? m_regionClip->instrumentTrack() : nullptr;
	if (track && track->instrument())
	{
		track->instrument()->refreshRegionPreview();
	}
}

void Vst3RegionClipView::constructContextMenu(QMenu* cm)
{
	cm->addSeparator();
	cm->addAction(embed::getIconPixmap("piano"), tr("Open plug-in editor"),
			[this]() { openPluginEditor(); });
	cm->addAction(embed::getIconPixmap("reload"), tr("Refresh waveform preview"),
			[this]() { refreshPreview(); });
}

void Vst3RegionClipView::mouseDoubleClickEvent(QMouseEvent* me)
{
	if (m_trackView->trackContainerView()->knifeMode())
	{
		return;
	}
	if (me->button() != Qt::LeftButton)
	{
		me->ignore();
		return;
	}
	openPluginEditor();
}

void Vst3RegionClipView::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	const bool muted = m_regionClip->getTrack()->isMuted() || m_regionClip->isMuted();
	QColor baseColor = getColorForDisplay(palette().window().color());

	QLinearGradient gradientFill(0, 0, 0, height());
	gradientFill.setColorAt(1, baseColor.darker(300));
	gradientFill.setColorAt(0, baseColor);

	p.fillRect(rect(), QColor(0, 0, 0));
	if (gradient())
	{
		p.fillRect(rect(), gradientFill);
	}
	else
	{
		p.fillRect(rect(), baseColor);
	}

	const int border = BORDER_WIDTH;
	const int innerW = std::max(1, width() - 2 * border);
	const int innerH = std::max(1, height() - 2 * border);
	const int waveTop = border + 1;
	const int waveH = std::max(6, innerH - 2);
	const int midY = waveTop + waveH / 2;

	const tick_t clipTicks = std::max<tick_t>(1, m_regionClip->length().getTicks());
	const tick_t previewTicks = m_regionClip->previewTicks();
	const auto& peaks = m_regionClip->previewPeaks();

	if (!peaks.isEmpty() && previewTicks > 0)
	{
		QColor waveColor = baseColor.lighter(230);
		waveColor.setAlpha(muted ? 110 : 225);
		QPen pen(waveColor);
		pen.setWidth(1);
		p.setPen(pen);

		const int peakCount = peaks.size();
		const int endX = border + innerW;
		for (int x = border; x < endX; ++x)
		{
			const double clipFrac = static_cast<double>(x - border) / std::max(1, innerW - 1);
			const double tickInClip = clipFrac * static_cast<double>(clipTicks);
			if (tickInClip > static_cast<double>(previewTicks))
			{
				break;
			}
			const double peakFrac = tickInClip / static_cast<double>(previewTicks);
			const int idx = std::clamp(static_cast<int>(peakFrac * (peakCount - 1)), 0, peakCount - 1);
			const float pk = peaks[idx];
			if (pk <= 0.003f)
			{
				continue;
			}
			const int amp = std::max(1, static_cast<int>(std::lround(pk * (waveH / 2))));
			p.drawLine(x, midY - amp, x, midY + amp);
		}

		p.setPen(QColor(255, 255, 255, 45));
		p.drawLine(border, midY, border + innerW - 1, midY);
	}
	else
	{
		const bool couldRender = m_regionClip->getTrack() && m_regionClip->instrumentTrack() &&
				m_regionClip->instrumentTrack()->instrument() != nullptr;
		QFont hintFont = font();
		hintFont.setPointSize(std::max(7, hintFont.pointSize() - 1));
		p.setFont(hintFont);
		p.setPen(QColor(255, 255, 255, 150));
		const QString hint = couldRender
				? tr("No waveform yet — play the song once or right-click → Refresh waveform preview")
				: tr("VST3 region");
		p.drawText(rect().adjusted(border + 4, border + 4, -border - 4, -border - 4),
				Qt::AlignCenter | Qt::TextWordWrap, hint);
	}

	// Bar marks along the top/bottom edges.
	const double ppb = pixelsPerBar();
	if (ppb > 4.0)
	{
		p.setPen(baseColor.darker(200));
		const int lineSize = 3;
		for (double x = border; x < width() - border; x += ppb)
		{
			const int xi = static_cast<int>(std::lround(x));
			p.drawLine(xi, border, xi, border + lineSize);
			p.drawLine(xi, height() - border - lineSize, xi, height() - border);
		}
	}

	if (!m_regionClip->name().isEmpty())
	{
		paintTextLabel(m_regionClip->name(), p);
	}

	p.setPen(baseColor.lighter(130));
	p.drawRect(1, 1, width() - border - 1, height() - border - 1);
	p.setPen(baseColor.darker(300));
	p.drawRect(0, 0, width() - 1, height() - 1);

	if (m_regionClip->isMuted())
	{
		p.drawPixmap(border, height() - (14 + border), embed::getIconPixmap("muted", 14, 14));
	}
}

} // namespace lmms::gui
