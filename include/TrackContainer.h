/*
 * TrackContainer.h - base-class for all track-containers like Song-Editor,
 *                    Pattern Editor...
 *
 * Copyright (c) 2004-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef LMMS_TRACK_CONTAINER_H
#define LMMS_TRACK_CONTAINER_H

#include <QReadWriteLock>

#include "Track.h"
#include "JournallingObject.h"

namespace lmms
{

class AutomationClip;
class InstrumentTrack;

namespace gui
{

class TrackContainerView;

}


class LMMS_EXPORT TrackContainer : public Model, public JournallingObject
{
	Q_OBJECT
public:
	using TrackList = std::vector<Track*>;

	struct TrackGroup
	{
		int id = -1;
		QString name;
		bool collapsed = false;
	};

	enum class Type
	{
		Pattern,
		Song
	} ;

	TrackContainer();
	~TrackContainer() override;

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;

	void loadSettings( const QDomElement & _this ) override;

	int countTracks( Track::Type _tt = Track::Type::Count ) const;


	void addTrack( Track * _track );
	void removeTrack( Track * _track );
	void moveTrack(Track* track, int indexTo);

	virtual void updateAfterTrackAdd();

	void clearAllTracks();

	const TrackList & tracks() const
	{
		return m_tracks;
	}

	bool isEmpty() const;

	// Track folders / groups (Song containers only). Grouped tracks are kept
	// contiguous in m_tracks; the group metadata stores name and fold state.
	const std::vector<TrackGroup>& trackGroups() const
	{
		return m_trackGroups;
	}
	const TrackGroup* trackGroup(int id) const;
	TrackGroup* trackGroup(int id);
	bool isTrackInCollapsedGroup(const Track* track) const;

	// Moves the selected tracks together (preserving their relative order,
	// starting at the topmost selected track) and puts them into a new group.
	// Returns the new group id or -1 on failure.
	int createTrackGroup(const TrackList& tracks, const QString& name = QString(), bool collapsed = true);
	// Adds an existing (ungrouped) track to a group when it is adjacent to a
	// member so the group stays contiguous. Used e.g. when cloning a grouped
	// track. Returns true if the track ends up in the group.
	bool addTrackToGroup(Track* track, int groupId);
	// Moves the given tracks into an existing group, placing them right
	// after the group's current members and keeping every group contiguous.
	bool addTracksToGroup(const TrackList& tracks, int groupId);
	void ungroupTracks(int groupId);
	void setTrackGroupCollapsed(int groupId, bool collapsed);
	void setTrackGroupName(int groupId, const QString& name);

	static const QString classNodeName()
	{
		return "trackcontainer";
	}

	inline void setType( Type newType )
	{
		m_TrackContainerType = newType;
	}

	inline Type type() const
	{
		return m_TrackContainerType;
	}

	virtual AutomatedValueMap automatedValuesAt(TimePos time, int clipNum = -1) const;

signals:
	void trackAdded( lmms::Track * _track );
	void trackRemoved();
	void trackMoved();
	void groupsChanged();

protected:
	static AutomatedValueMap automatedValuesFromTracks(const TrackList &tracks, TimePos timeStart, int clipNum = -1);

	mutable QReadWriteLock m_tracksMutex;

private:
	bool cleanupGroup(int groupId);
	bool normalizeTrackGroups();

	TrackList m_tracks;
	std::vector<TrackGroup> m_trackGroups;
	int m_nextGroupId = 1;

	Type m_TrackContainerType;


	friend class gui::TrackContainerView;
	friend class Track;

} ;

} // namespace lmms

#endif // LMMS_TRACK_CONTAINER_H
