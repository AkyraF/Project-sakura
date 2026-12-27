/*
 * TrackGroupView.h - folder/group row for the song editor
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

#ifndef LMMS_GUI_TRACK_GROUP_VIEW_H
#define LMMS_GUI_TRACK_GROUP_VIEW_H

#include <QList>
#include <QMetaObject>
#include <QVector>
#include <QWidget>

#include "TrackContainer.h"

class QContextMenuEvent;
class QMouseEvent;
class QPainter;

namespace lmms::gui
{

class LcdSpinBox;
class TrackContainerView;

// A single custom painted row representing a track folder/group. When the
// group is expanded this is a compact 32px header above the child TrackViews.
// When collapsed it grows to a lightweight merged preview of all child clips
// and notes, without touching or merging the underlying track data.
class TrackGroupView : public QWidget
{
	Q_OBJECT
public:
	TrackGroupView(TrackContainerView* tcv, int groupId);
	~TrackGroupView() override = default;

	static constexpr int HeaderHeight = 32;
	static constexpr int CollapsedHeight = 88;

	int groupId() const
	{
		return m_groupId;
	}

public slots:
	void refresh();
	void invalidatePreview();
	void updatePosition();

protected:
	void paintEvent(QPaintEvent* pe) override;
	void mousePressEvent(QMouseEvent* me) override;
	void mouseReleaseEvent(QMouseEvent* me) override;
	void mouseDoubleClickEvent(QMouseEvent* me) override;
	void mouseMoveEvent(QMouseEvent* me) override;
	void leaveEvent(QEvent* e) override;
	void contextMenuEvent(QContextMenuEvent* cme) override;

private:
	int trackHeadWidth() const;
	QRect headerRect() const;
	void buildMembers(const TrackContainer::TrackGroup& group, QList<Track*>& members) const;
	void paintHeader(QPainter& p, const TrackContainer::TrackGroup& group,
			const QList<Track*>& members, int headWidth);
	void paintCollapsedPreview(QPainter& p, const QRect& contentRect,
			const QList<Track*>& members, const TrackContainer::TrackGroup& group);
	void syncMixerChannelFromMembers();
	void applyMixerChannelToMembers();
	void updateMixerChannelBoxGeometry();

	TrackContainerView* m_tcv;
	TrackContainer* m_tc;
	int m_groupId;
	// Editable mixer channel shared by the group's member tracks. Editing it
	// applies the value to every member track that has a mixer channel.
	IntModel m_mixerChannelModel;
	LcdSpinBox* m_mixerChannelBox = nullptr;
	bool m_syncingMixerChannel = false;
	bool m_applyingMixerChannel = false;
	QVector<QMetaObject::Connection> m_memberMixerConnections;
	int m_lastPositionTicks = -1;
	bool m_headerPressed = false;
	QPoint m_pressPos;
	bool m_hoverHeader = false;
	bool m_collapsedCache = false;
	mutable bool m_previewCacheDirty = true;
	mutable bool m_cachedHasNotes = false;
	mutable int m_cachedMinKey = 127;
	mutable int m_cachedMaxKey = 0;
};

} // namespace lmms::gui

#endif // LMMS_GUI_TRACK_GROUP_VIEW_H
