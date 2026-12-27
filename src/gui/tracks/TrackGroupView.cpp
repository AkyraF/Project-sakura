/*
 * TrackGroupView.cpp - folder/group row for the song editor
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

#include "TrackGroupView.h"

#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QVector>

#include <algorithm>
#include <cmath>

#include "Clip.h"
#include "ConfigManager.h"
#include "embed.h"
#include "Engine.h"
#include "LcdSpinBox.h"
#include "MidiClip.h"
#include "Mixer.h"
#include "Song.h"
#include "TimePos.h"
#include "Track.h"
#include "TrackContainerView.h"
#include "TrackContentWidget.h"
#include "TrackView.h"

namespace lmms::gui
{

namespace
{

struct PreviewClip
{
	Clip* clip = nullptr;
	Track* track = nullptr;
	MidiClip* midi = nullptr;
	double x0 = 0.0;
	double x1 = 0.0;
	QColor color;
	bool muted = false;
};

constexpr int c_accentWidth = 4;

QColor defaultClipColor(const Clip* clip)
{
	const QString type = clip->nodeName();
	if (type == "midiclip") { return QColor("#2174a0"); }
	if (type == "patternclip") { return QColor("#20bdb2"); }
	if (type == "automationclip") { return QColor("#663de1"); }
	if (type == "sampleclip") { return QColor("#3a5c78"); }
	return QColor("#2f6f96");
}

QColor mutedClipColor(const QColor& base)
{
	return QColor::fromHsv(base.hsvHue(), base.hsvSaturation() / 4, base.value());
}

} // namespace


TrackGroupView::TrackGroupView(TrackContainerView* tcv, int groupId) :
	QWidget(tcv->contentWidget()->widget()),
	m_tcv(tcv),
	m_tc(tcv->model()),
	m_groupId(groupId),
	m_mixerChannelModel(0, 0, 0, nullptr, tr("Mixer channel"), true)
{
	setObjectName(QStringLiteral("TrackGroupView"));
	setAttribute(Qt::WA_OpaquePaintEvent, true);
	setMouseTracking(true);
	setFocusPolicy(Qt::NoFocus);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	setFixedHeight(CollapsedHeight);
	setCursor(Qt::ArrowCursor);

	// Proxy model shown by the group's mixer-channel LCD box. Editing it
	// forwards the value to every member track. The proxy itself does not
	// hold project state, so it never creates standalone undo steps.
	m_mixerChannelModel.setJournalling(false);
	if (Engine::mixer() != nullptr)
	{
		m_mixerChannelModel.setRange(0, std::max(0, Engine::mixer()->numChannels() - 1), 1);
	}
	m_mixerChannelBox = new LcdSpinBox(2, this, tr("Mixer channel"));
	m_mixerChannelBox->setModel(&m_mixerChannelModel);
	m_mixerChannelBox->setToolTip(tr("Mixer channel for all tracks in this group"));
	m_mixerChannelBox->show();
	connect(&m_mixerChannelModel, &IntModel::dataChanged, this, [this]() {
		applyMixerChannelToMembers();
	});
}


void TrackGroupView::refresh()
{
	const auto* group = m_tc->trackGroup(m_groupId);
	if (group == nullptr)
	{
		return;
	}
	const bool collapsed = group->collapsed;
	int count = 0;
	for (Track* track : m_tc->tracks())
	{
		if (track != nullptr && track->groupId() == m_groupId)
		{
			++count;
		}
	}
	const int wantedHeight = collapsed ? CollapsedHeight : HeaderHeight;
	if (height() != wantedHeight || minimumHeight() != wantedHeight || maximumHeight() != wantedHeight)
	{
		setFixedHeight(wantedHeight);
	}
	m_collapsedCache = collapsed;
	m_previewCacheDirty = true;

	// Watch each member track's mixer-channel model so the group box shows
	// the shared value (or updates when a member is changed individually).
	for (const QMetaObject::Connection& connection : m_memberMixerConnections)
	{
		disconnect(connection);
	}
	m_memberMixerConnections.clear();
	for (Track* track : m_tc->tracks())
	{
		if (track == nullptr || track->groupId() != m_groupId)
		{
			continue;
		}
		if (IntModel* channelModel = track->mixerChannelModel())
		{
			m_memberMixerConnections.append(connect(channelModel, &Model::dataChanged,
					this, [this]() { syncMixerChannelFromMembers(); }));
		}
	}
	syncMixerChannelFromMembers();
	updateMixerChannelBoxGeometry();
	setToolTip(tr("%1 — %2 tracks\nClick the header to %3, right-click for options.")
			.arg(group->name)
			.arg(count)
			.arg(collapsed ? tr("expand") : tr("collapse")));
	update();
}


void TrackGroupView::syncMixerChannelFromMembers()
{
	if (m_mixerChannelBox == nullptr)
	{
		return;
	}
	bool any = false;
	bool mixed = false;
	int firstValue = 0;
	int channelCount = 0;
	for (Track* track : m_tc->tracks())
	{
		if (track == nullptr || track->groupId() != m_groupId)
		{
			continue;
		}
		IntModel* channelModel = track->mixerChannelModel();
		if (channelModel == nullptr)
		{
			continue;
		}
		++channelCount;
		if (!any)
		{
			firstValue = channelModel->value();
			any = true;
		}
		else if (channelModel->value() != firstValue)
		{
			mixed = true;
		}
	}
	if (Engine::mixer() != nullptr)
	{
		const int maxChannel = std::max(0, Engine::mixer()->numChannels() - 1);
		if (m_mixerChannelModel.maxValue() != maxChannel)
		{
			m_mixerChannelModel.setRange(0, maxChannel, 1);
		}
	}
	m_syncingMixerChannel = true;
	if (any && m_mixerChannelModel.value() != firstValue)
	{
		m_mixerChannelModel.setValue(firstValue);
	}
	m_syncingMixerChannel = false;
	m_mixerChannelBox->setEnabled(channelCount > 0);
	if (channelCount == 0)
	{
		m_mixerChannelBox->setToolTip(tr("This group has no tracks with a mixer channel."));
	}
	else if (mixed)
	{
		m_mixerChannelBox->setToolTip(tr("The tracks in this group use different mixer channels "
				"(showing channel %1). Set a value to assign all %2 tracks to the same mixer channel.")
				.arg(firstValue).arg(channelCount));
	}
	else
	{
		m_mixerChannelBox->setToolTip(tr("Mixer channel for all %1 tracks in this group. "
				"Click, drag or double-click to edit.").arg(channelCount));
	}
	m_mixerChannelBox->update();
}


void TrackGroupView::applyMixerChannelToMembers()
{
	if (m_syncingMixerChannel || m_applyingMixerChannel)
	{
		return;
	}
	m_applyingMixerChannel = true;
	const int channel = m_mixerChannelModel.value();
	bool changed = false;
	for (Track* track : m_tc->tracks())
	{
		if (track == nullptr || track->groupId() != m_groupId)
		{
			continue;
		}
		IntModel* channelModel = track->mixerChannelModel();
		if (channelModel == nullptr || channelModel->value() == channel)
		{
			continue;
		}
		// Keep the group edit atomic: suppress the member model's own
		// per-change journal spam while routing it to the new channel.
		const bool wasJournalling = channelModel->testAndSetJournalling(false);
		channelModel->setValue(channel);
		channelModel->setJournalling(wasJournalling);
		changed = true;
	}
	if (changed && Engine::getSong() != nullptr)
	{
		Engine::getSong()->setModified();
	}
	m_applyingMixerChannel = false;
	syncMixerChannelFromMembers();
}


void TrackGroupView::updateMixerChannelBoxGeometry()
{
	if (m_mixerChannelBox == nullptr)
	{
		return;
	}
	const bool compact = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1;
	const int boxX = TRACK_OP_WIDTH + (compact ? 32 : 160);
	const int boxW = std::max(36, m_mixerChannelBox->width());
	const int boxH = m_mixerChannelBox->height();
	const int boxY = m_collapsedCache ? 5 : std::max(0, (height() - boxH) / 2);
	m_mixerChannelBox->setGeometry(boxX, boxY, boxW, boxH);
	m_mixerChannelBox->raise();
}


void TrackGroupView::invalidatePreview()
{
	m_previewCacheDirty = true;
	if (!isHidden())
	{
		update();
	}
}


void TrackGroupView::updatePosition()
{
	if (!m_collapsedCache || isHidden())
	{
		return;
	}
	const int ticks = m_tcv->currentPosition().getTicks();
	if (ticks == m_lastPositionTicks)
	{
		return;
	}
	m_lastPositionTicks = ticks;
	update();
}


int TrackGroupView::trackHeadWidth() const
{
	const bool compact = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1;
	return compact ? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT + TRACK_OP_WIDTH_COMPACT
			: DEFAULT_SETTINGS_WIDGET_WIDTH + TRACK_OP_WIDTH;
}


QRect TrackGroupView::headerRect() const
{
	return QRect(0, 0, trackHeadWidth(), height());
}


void TrackGroupView::buildMembers(const TrackContainer::TrackGroup& group, QList<Track*>& members) const
{
	Q_UNUSED(group)
	members.clear();
	for (Track* track : m_tc->tracks())
	{
		if (track != nullptr && track->groupId() == m_groupId)
		{
			members.append(track);
		}
	}
}


void TrackGroupView::paintEvent(QPaintEvent* pe)
{
	Q_UNUSED(pe)
	QPainter p(this);
	const auto* group = m_tc->trackGroup(m_groupId);
	if (group == nullptr)
	{
		return;
	}

	QList<Track*> members;
	buildMembers(*group, members);

	const int headWidth = trackHeadWidth();
	p.fillRect(rect(), QColor("#142130"));

	if (headWidth < width())
	{
		const QRect contentRect(headWidth, 0, width() - headWidth, height());
		if (group->collapsed)
		{
			paintCollapsedPreview(p, contentRect, members, *group);
		}
		else
		{
			p.fillRect(contentRect, QColor("#0f1b28"));
		}
	}

	paintHeader(p, *group, members, headWidth);

	// Horizontal separator
	p.setPen(QColor("#273a4c"));
	p.drawLine(0, height() - 1, width(), height() - 1);
}


void TrackGroupView::paintHeader(QPainter& p, const TrackContainer::TrackGroup& group,
		const QList<Track*>& members, int headWidth)
{
	const QRect header(0, 0, headWidth, height());
	const bool collapsed = group.collapsed;
	const bool hovered = m_hoverHeader || m_headerPressed;

	QLinearGradient bg(0, 0, 0, height());
	if (hovered)
	{
		bg.setColorAt(0, QColor("#203850"));
		bg.setColorAt(1, QColor("#172b3e"));
	}
	else
	{
		bg.setColorAt(0, QColor("#1a2d40"));
		bg.setColorAt(1, QColor("#122030"));
	}
	p.fillRect(header, bg);

	const bool selected = m_tcv->isGroupSelected(m_groupId);
	if (selected)
	{
		p.fillRect(header, QColor(59, 177, 239, 38));
	}

	// Representative accent color: first member with an explicit color, or
	// the blue brand accent.
	QColor accent("#3bb1ef");
	for (Track* track : members)
	{
		if (track != nullptr && track->color().has_value())
		{
			accent = *track->color();
			break;
		}
	}
	p.fillRect(QRect(0, 0, c_accentWidth, height()), accent);

	// Disclosure arrow
	const int arrowX = 11;
	const int arrowY = collapsed ? 23 : height() / 2;
	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);
	QPolygonF arrow;
	if (collapsed)
	{
		arrow << QPointF(arrowX, arrowY - 5) << QPointF(arrowX + 7, arrowY)
			  << QPointF(arrowX, arrowY + 5);
	}
	else
	{
		arrow << QPointF(arrowX - 5, arrowY - 3) << QPointF(arrowX + 5, arrowY - 3)
			  << QPointF(arrowX, arrowY + 4);
	}
	p.setPen(Qt::NoPen);
	p.setBrush(hovered ? QColor("#bfe7ff") : QColor("#8fc6e8"));
	p.drawPolygon(arrow);
	p.restore();

	// Folder icon
	const QPixmap folderPixmap = embed::getIconPixmap(collapsed ? "folder" : "folder_opened", 22, 22);
	const int iconX = 27;
	const int iconY = collapsed ? 12 : (height() - 22) / 2;
	if (!folderPixmap.isNull())
	{
		p.drawPixmap(iconX, iconY, folderPixmap);
	}

	const int textX = 56;
	const int boxX = (m_mixerChannelBox != nullptr && m_mixerChannelBox->isVisible())
			? m_mixerChannelBox->x() : headWidth;
	const int textRightLimit = std::min(headWidth - 10, boxX - 8);
	const int textWidth = std::max(10, textRightLimit - textX);
	const QString countText = members.size() == 1
			? tr("1 track")
			: tr("%1 tracks").arg(members.size());

	QFont titleFont = font();
	titleFont.setBold(true);
	if (titleFont.pointSizeF() > 0)
	{
		titleFont.setPointSizeF(titleFont.pointSizeF() + 0.5);
	}
	else
	{
		titleFont.setPixelSize(std::max(11, titleFont.pixelSize()));
	}
	const QFontMetrics titleMetrics(titleFont);

	QColor titleColor = hovered ? QColor("#f2f9ff") : QColor("#dcebf8");

	if (collapsed)
	{
		p.setFont(titleFont);
		p.setPen(titleColor);
		const QString title = titleMetrics.elidedText(group.name, Qt::ElideRight, textWidth);
		p.drawText(QRect(textX, 10, textWidth, 20), Qt::AlignLeft | Qt::AlignVCenter, title);

		QFont subFont = font();
		if (subFont.pointSizeF() > 0)
		{
			subFont.setPointSizeF(std::max(7.0, subFont.pointSizeF() - 0.5));
		}
		else
		{
			subFont.setPixelSize(std::max(9, subFont.pixelSize() - 2));
		}
		p.setFont(subFont);
		p.setPen(QColor("#8fb4d0"));
		const QString subtitle = tr("%1 · click to expand").arg(countText);
		p.drawText(QRect(textX, 31, textWidth, 16), Qt::AlignLeft | Qt::AlignVCenter,
				QFontMetrics(subFont).elidedText(subtitle, Qt::ElideRight, textWidth));

		// Small color chips for the member tracks
		const int chipY = 58;
		const int chipSize = 10;
		const int chipStep = chipSize + 4;
		const int maxChips = std::max(0, (textWidth + 4) / chipStep);
		int shown = 0;
		for (Track* track : members)
		{
			if (shown >= maxChips || shown >= 10)
			{
				break;
			}
			QColor chip = track->color().value_or(QColor("#2f6f96"));
			chip.setAlpha(track->isMuted() ? 90 : 230);
			p.setPen(Qt::NoPen);
			p.setBrush(chip);
			p.drawRoundedRect(QRectF(textX + shown * chipStep, chipY, chipSize, chipSize), 2.0, 2.0);
			++shown;
		}
		if (members.size() > shown)
		{
			p.setFont(subFont);
			p.setPen(QColor("#8fb4d0"));
			p.drawText(QRect(textX + shown * chipStep, chipY - 2, 40, chipSize + 4),
					Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("+%1").arg(members.size() - shown));
		}
	}
	else
	{
		const QFontMetrics countMetrics(font());
		const int countWidth = countMetrics.horizontalAdvance(countText) + 8;
		const int nameWidth = std::max(24, textWidth - countWidth);
		p.setFont(titleFont);
		p.setPen(titleColor);
		p.drawText(QRect(textX, 0, nameWidth, height()), Qt::AlignLeft | Qt::AlignVCenter,
				titleMetrics.elidedText(group.name, Qt::ElideRight, nameWidth));
		p.setFont(font());
		p.setPen(QColor("#8fb4d0"));
		p.drawText(QRect(textX + nameWidth, 0, countWidth, height()),
				Qt::AlignRight | Qt::AlignVCenter, countText);
	}

	// Right separator
	p.setPen(QColor("#273a4c"));
	p.drawLine(headWidth - 1, 0, headWidth - 1, height());

	if (selected)
	{
		p.setPen(QPen(QColor("#69cdfa"), 2));
		p.setBrush(Qt::NoBrush);
		p.drawRect(header.adjusted(1, 1, -2, -2));
	}
}


void TrackGroupView::paintCollapsedPreview(QPainter& p, const QRect& contentRect,
		const QList<Track*>& members, const TrackContainer::TrackGroup& group)
{
	Q_UNUSED(group)
	if (contentRect.width() <= 0 || members.isEmpty())
	{
		return;
	}

	// Theme colors, taken from a child TrackContentWidget so the preview
	// matches the song editor background.
	QColor cDarker("#0d1722");
	QColor cLighter("#101c29");
	QColor cCoarse("#243a4d");
	QColor cFine("#172838");
	QColor cHorizontal("#273a4c");
	QColor cMuted("#2c3745");
	for (TrackView* tv : m_tcv->trackViews())
	{
		if (tv != nullptr && tv->getTrack() == members.first())
		{
			const TrackContentWidget* tcw = tv->getTrackContentWidget();
			cDarker = tcw->darkerColor().color();
			cLighter = tcw->lighterColor().color();
			cCoarse = tcw->coarseGridColor().color();
			cFine = tcw->fineGridColor().color();
			cHorizontal = tcw->horizontalColor().color();
			break;
		}
	}

	const double ticksPerBar = static_cast<double>(TimePos::ticksPerBar());
	const int currentTick = m_tcv->currentPosition().getTicks();
	const double ppb = std::max(1.0, static_cast<double>(m_tcv->pixelsPerBar()));

	p.save();
	p.setClipRect(contentRect);
	p.setRenderHint(QPainter::Antialiasing, false);

	// Timeline background (4 bar shading + bar lines), aligned with clips.
	const double firstBar = std::floor(currentTick / ticksPerBar);
	const double firstBarX = contentRect.left() + (firstBar * ticksPerBar - currentTick) * ppb / ticksPerBar;
	const int barCount = static_cast<int>((contentRect.right() - firstBarX) / ppb) + 3;
	for (int i = -1; i <= barCount; ++i)
	{
		const double barIndex = firstBar + i;
		const double x0 = firstBarX + i * ppb;
		const bool shaded = (static_cast<qint64>(std::floor(barIndex / 4.0)) % 2) != 0;
		p.fillRect(QRectF(x0, contentRect.top(), ppb + 1.0, contentRect.height()),
				shaded ? cLighter : cDarker);
	}
	for (int i = -1; i <= barCount; ++i)
	{
		const double x0 = std::round(firstBarX + i * ppb);
		p.setPen(QPen(cCoarse, 1));
		p.drawLine(QPointF(x0, contentRect.top()), QPointF(x0, contentRect.bottom()));
		if (ppb >= 48.0)
		{
			p.setPen(QPen(cFine, 1));
			for (int j = 1; j < 4; ++j)
			{
				const double fx = std::round(x0 + j * ppb / 4.0);
				p.drawLine(QPointF(fx, contentRect.top()), QPointF(fx, contentRect.bottom()));
			}
		}
	}

	// The merged note key range is cached and only recomputed when clips or
	// notes change, so repainting while scrolling stays cheap.
	if (m_previewCacheDirty)
	{
		m_cachedHasNotes = false;
		m_cachedMinKey = 127;
		m_cachedMaxKey = 0;
		for (Track* track : members)
		{
			if (track == nullptr)
			{
				continue;
			}
			for (Clip* clip : track->getClips())
			{
				auto* midi = dynamic_cast<MidiClip*>(clip);
				if (midi == nullptr)
				{
					continue;
				}
				for (Note* note : midi->notes())
				{
					if (note == nullptr)
					{
						continue;
					}
					const int key = std::clamp(note->key(), 0, 127);
					m_cachedMinKey = std::min(m_cachedMinKey, key);
					m_cachedMaxKey = std::max(m_cachedMaxKey, key);
					m_cachedHasNotes = true;
				}
			}
		}
		m_previewCacheDirty = false;
	}

	// Collect visible clips.
	QVector<PreviewClip> clips;

	const double viewLeft = contentRect.left();
	const double viewRight = contentRect.right() + 1.0;

	for (Track* track : members)
	{
		if (track == nullptr)
		{
			continue;
		}
		for (Clip* clip : track->getClips())
		{
			if (clip == nullptr)
			{
				continue;
			}
			auto* midi = dynamic_cast<MidiClip*>(clip);

			const double startTick = static_cast<double>(clip->startPosition().getTicks());
			const double lengthTicks = static_cast<double>(clip->length().getTicks());
			if (lengthTicks <= 0.0)
			{
				continue;
			}
			const double x0 = contentRect.left() + (startTick - currentTick) * ppb / ticksPerBar;
			const double x1 = x0 + lengthTicks * ppb / ticksPerBar;
			if (x1 < viewLeft - 2.0 || x0 > viewRight + 2.0)
			{
				continue;
			}

			PreviewClip pc;
			pc.clip = clip;
			pc.track = track;
			pc.midi = midi;
			pc.x0 = x0;
			pc.x1 = x1;
			const bool customColor = clip->color().has_value() || track->color().has_value();
			QColor base = clip->color().value_or(track->color().value_or(defaultClipColor(clip)));
			pc.muted = track->isMuted() || clip->isMuted();
			if (pc.muted)
			{
				base = customColor ? mutedClipColor(base) : cMuted;
			}
			pc.color = base;
			clips.append(pc);
		}
	}

	// Clip backgrounds. Semi-transparent so overlapping clips from several
	// child tracks read as one merged clip area.
	const double clipTop = contentRect.top() + 4.0;
	const double clipHeight = contentRect.height() - 8.0;
	for (const PreviewClip& pc : clips)
	{
		QColor fill = pc.color;
		fill.setAlpha(pc.muted ? 55 : 120);
		QColor border = pc.color.lighter(pc.muted ? 110 : 145);
		border.setAlpha(pc.muted ? 90 : 190);

		QRectF r(pc.x0, clipTop, std::max(2.0, pc.x1 - pc.x0), clipHeight);
		p.setPen(QPen(border, 1));
		p.setBrush(fill);
		p.drawRoundedRect(r, 3.0, 3.0);

		QColor highlight(255, 255, 255, pc.muted ? 22 : 48);
		p.fillRect(QRectF(r.left() + 2.0, r.top() + 1.0, std::max(0.0, r.width() - 4.0), 2.0), highlight);
	}

	// Merged notes preview: notes from all MIDI clips are drawn on one shared
	// pitch scale, on top of the clip blocks.
	if (m_cachedHasNotes && m_cachedMaxKey >= m_cachedMinKey)
	{
		int minKey = m_cachedMinKey;
		const int maxKey = m_cachedMaxKey;
		const int span = maxKey - minKey + 1;
		const int keyRange = std::max(12, span);
		const int pad = keyRange - span;
		minKey -= pad / 2;

		const double noteAreaTop = contentRect.top() + 6.0;
		const double noteAreaBottom = contentRect.bottom() - 5.0;
		const double noteAreaHeight = std::max(1.0, noteAreaBottom - noteAreaTop);
		const double rowHeight = noteAreaHeight / static_cast<double>(keyRange);
		const double noteHeight = std::max(1.5, rowHeight - 0.6);

		p.setRenderHint(QPainter::Antialiasing, false);
		for (const PreviewClip& pc : clips)
		{
			if (pc.midi == nullptr)
			{
				continue;
			}
			if (pc.x1 < viewLeft - 2.0 || pc.x0 > viewRight + 2.0)
			{
				continue;
			}
			const double clipOffsetTicks = static_cast<double>(pc.midi->startTimeOffset().getTicks());
			const double clipStartTicks = static_cast<double>(pc.clip->startPosition().getTicks());
			const QColor noteColor = pc.muted ? QColor(150, 162, 174, 150) : QColor(235, 246, 255, 235);
			for (Note* note : pc.midi->notes())
			{
				if (note == nullptr)
				{
					continue;
				}
				const double noteStartTick = clipStartTicks + clipOffsetTicks
						+ static_cast<double>(note->pos().getTicks());
				const double nx = contentRect.left() + (noteStartTick - currentTick) * ppb / ticksPerBar;
				const double nw = std::max(2.0, static_cast<double>(note->length().getTicks()) * ppb / ticksPerBar);
				if (nx + nw < viewLeft - 1.0 || nx > viewRight + 1.0)
				{
					continue;
				}
				const int key = std::clamp(note->key(), 0, 127);
				const double ny = noteAreaBottom - (key - minKey + 1) * rowHeight + (rowHeight - noteHeight) / 2.0;
				QRectF nr(nx, ny, nw, noteHeight);
				nr = nr.intersected(QRectF(viewLeft, noteAreaTop - 1.0, viewRight - viewLeft, noteAreaHeight + 2.0));
				if (nr.width() < 0.5 || nr.height() < 0.5)
				{
					continue;
				}
				p.fillRect(nr, noteColor);
			}
		}
	}

	p.restore();

	// Bottom/horizontal separators in the content area
	p.setPen(QPen(cHorizontal, 1));
	p.drawLine(contentRect.left(), contentRect.bottom(), contentRect.right(), contentRect.bottom());
}


void TrackGroupView::mousePressEvent(QMouseEvent* me)
{
	const bool ctrl = me->modifiers() & Qt::ControlModifier;
	if (me->button() == Qt::LeftButton && ctrl && headerRect().contains(me->pos()))
	{
		// Ctrl+click selects the folder itself so tracks selected afterwards
		// can be added to this group with "Group selected tracks".
		m_tcv->toggleGroupSelection(m_groupId);
		m_headerPressed = false;
		update();
		me->accept();
		return;
	}
	if (me->button() == Qt::LeftButton && !ctrl)
	{
		m_tcv->clearSelection();
	}
	if (me->button() == Qt::LeftButton && headerRect().contains(me->pos()))
	{
		m_headerPressed = true;
		m_pressPos = me->pos();
		update();
		me->accept();
		return;
	}
	QWidget::mousePressEvent(me);
}


void TrackGroupView::mouseReleaseEvent(QMouseEvent* me)
{
	if (me->button() == Qt::LeftButton && m_headerPressed)
	{
		m_headerPressed = false;
		if (headerRect().contains(me->pos()))
		{
			m_tcv->toggleTrackGroup(m_groupId);
		}
		update();
		me->accept();
		return;
	}
	QWidget::mouseReleaseEvent(me);
}


void TrackGroupView::mouseDoubleClickEvent(QMouseEvent* me)
{
	if (me->button() == Qt::LeftButton && headerRect().contains(me->pos()))
	{
		// A single click already toggles on release; just consume the double
		// click so it does not toggle a second time.
		me->accept();
		return;
	}
	QWidget::mouseDoubleClickEvent(me);
}


void TrackGroupView::mouseMoveEvent(QMouseEvent* me)
{
	const bool overHeader = headerRect().contains(me->pos());
	if (overHeader != m_hoverHeader)
	{
		m_hoverHeader = overHeader;
		setCursor(overHeader ? Qt::PointingHandCursor : Qt::ArrowCursor);
		update();
	}
	QWidget::mouseMoveEvent(me);
}


void TrackGroupView::leaveEvent(QEvent* e)
{
	if (m_hoverHeader)
	{
		m_hoverHeader = false;
		setCursor(Qt::ArrowCursor);
		update();
	}
	QWidget::leaveEvent(e);
}


void TrackGroupView::contextMenuEvent(QContextMenuEvent* cme)
{
	const auto* group = m_tc->trackGroup(m_groupId);
	if (group == nullptr)
	{
		QWidget::contextMenuEvent(cme);
		return;
	}
	QMenu menu(this);
	menu.addAction(embed::getIconPixmap(group->collapsed ? "open_branch" : "closed_branch"),
			group->collapsed ? tr("Expand group") : tr("Collapse group"),
			[this]() { m_tcv->toggleTrackGroup(m_groupId); });
	menu.addAction(embed::getIconPixmap("edit_rename"), tr("Rename group..."),
			[this]() { m_tcv->renameTrackGroup(m_groupId); });
	menu.addSeparator();
	menu.addAction(embed::getIconPixmap("cancel"), tr("Ungroup"),
			[this]() { m_tcv->ungroupTracks(m_groupId); });
	menu.exec(cme->globalPos());
	cme->accept();
}

} // namespace lmms::gui
