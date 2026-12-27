/*
 * TrackContainer.cpp - implementation of base class for all trackcontainers
 *                      like Song-Editor, Pattern Editor...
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


#include <QCoreApplication>
#include <QProgressDialog>
#include <QDomElement>
#include <QSet>
#include <QWriteLocker>

#include <algorithm>

#include "AutomationClip.h"
#include "embed.h"
#include "TrackContainer.h"
#include "PatternClip.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "Song.h"

#include "GuiApplication.h"
#include "MainWindow.h"
#include "TextFloat.h"

namespace lmms
{


TrackContainer::TrackContainer() :
	Model( nullptr ),
	JournallingObject(),
	m_tracksMutex(),
	m_tracks()
{
}




TrackContainer::~TrackContainer()
{
	clearAllTracks();
}




void TrackContainer::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	_this.setTagName( classNodeName() );
	_this.setAttribute( "type", nodeName() );

	// save settings of each track
	m_tracksMutex.lockForRead();
	for (const auto& track : m_tracks)
	{
		track->saveState(_doc, _this);
	}
	// Save group metadata after the tracks. Tracks reference their group via
	// their "group" attribute.
	for (const auto& group : m_trackGroups)
	{
		if (group.id < 0)
		{
			continue;
		}
		QDomElement groupElement = _doc.createElement("trackgroup");
		groupElement.setAttribute("id", group.id);
		groupElement.setAttribute("name", group.name);
		groupElement.setAttribute("collapsed", group.collapsed ? 1 : 0);
		_this.appendChild(groupElement);
	}
	m_tracksMutex.unlock();
}




void TrackContainer::loadSettings( const QDomElement & _this )
{
	bool journalRestore = _this.parentNode().nodeName() == "journaldata";
	if( journalRestore )
	{
		clearAllTracks();
	}

	static QProgressDialog * pd = nullptr;
	bool was_null = ( pd == nullptr );
	if (!journalRestore && gui::getGUI() != nullptr)
	{
		if( pd == nullptr )
		{
			pd = new QProgressDialog( tr( "Loading project..." ),
						tr( "Cancel" ), 0,
						Engine::getSong()->getLoadingTrackCount(),
						gui::getGUI()->mainWindow());
			pd->setWindowModality( Qt::ApplicationModal );
			pd->setWindowTitle( tr( "Please wait..." ) );
			pd->show();
		}
	}

	std::vector<TrackGroup> loadedGroups;
	m_trackGroups.clear();
	m_nextGroupId = 1;
	for (Track* track : m_tracks)
	{
		if (track != nullptr)
		{
			track->m_groupId = -1;
		}
	}

	QDomNode node = _this.firstChild();
	while( !node.isNull() )
	{
		if (node.isElement() && node.nodeName() == "trackgroup")
		{
			TrackGroup group;
			group.id = node.toElement().attribute("id", "-1").toInt();
			group.name = node.toElement().attribute("name");
			group.collapsed = node.toElement().attribute("collapsed", "0").toInt() != 0;
			if (group.id >= 0)
			{
				if (group.name.trimmed().isEmpty())
				{
					group.name = tr("Group %1").arg(group.id);
				}
				loadedGroups.push_back(group);
			}
			node = node.nextSibling();
			continue;
		}
		if( pd != nullptr )
		{
			pd->setValue( pd->value() + 1 );
			QCoreApplication::instance()->processEvents(
						QEventLoop::AllEvents, 100 );
			if( pd->wasCanceled() )
			{
				if (gui::getGUI() != nullptr)
				{
					gui::TextFloat::displayMessage( tr( "Loading cancelled" ),
					tr( "Project loading was cancelled." ),
					embed::getIconPixmap( "project_file", 24, 24 ),
					2000 );
				}
				Engine::getSong()->loadingCancelled();
				break;
			}
		}

		if( node.isElement() &&
			!node.toElement().attribute( "metadata" ).toInt() )
		{
			QString trackName = node.toElement().hasAttribute( "name" ) ?
						node.toElement().attribute( "name" ) :
						node.firstChild().toElement().attribute( "name" );
			if( pd != nullptr )
			{
				pd->setLabelText( tr("Loading Track %1 (%2/Total %3)").arg( trackName ).
						  arg( pd->value() + 1 ).arg( Engine::getSong()->getLoadingTrackCount() ) );
			}
			Track::create( node.toElement(), this );
		}
		node = node.nextSibling();
	}

	m_trackGroups = loadedGroups;
	normalizeTrackGroups();
	if (!m_trackGroups.empty())
	{
		emit groupsChanged();
	}

	if( pd != nullptr )
	{
		if( was_null )
		{
			delete pd;
			pd = nullptr;
		}
	}
}




int TrackContainer::countTracks( Track::Type _tt ) const
{
	int cnt = 0;
	m_tracksMutex.lockForRead();
	for (const auto& track : m_tracks)
	{
		if (track->type() == _tt || _tt == Track::Type::Count)
		{
			++cnt;
		}
	}
	m_tracksMutex.unlock();
	return( cnt );
}




void TrackContainer::addTrack( Track * _track )
{
	if( _track->type() != Track::Type::HiddenAutomation )
	{
		_track->lock();
		m_tracksMutex.lockForWrite();
		m_tracks.push_back( _track );
		m_tracksMutex.unlock();
		_track->unlock();
		emit trackAdded( _track );
	}
}




void TrackContainer::removeTrack( Track * _track )
{
	// need a read locker to ensure that m_tracks doesn't change after reading index.
	//   After checking that index != -1, we need to upgrade the lock to a write locker before changing m_tracks.
	//   But since Qt offers no function to promote a read lock to a write lock, we must start with the write locker.
	QWriteLocker lockTracksAccess(&m_tracksMutex);
	auto it = std::find(m_tracks.begin(), m_tracks.end(), _track);
	if (it != m_tracks.end())
	{
		// If the track is solo, all other tracks are muted. Change this before removing the solo track:
		if (_track->isSolo()) {
			_track->setSolo(false);
		}
		const int groupId = _track->m_groupId;
		m_tracks.erase(it);
		lockTracksAccess.unlock();

		bool groupChanged = false;
		if (groupId >= 0)
		{
			groupChanged = cleanupGroup(groupId);
			groupChanged |= normalizeTrackGroups();
		}

		if( Engine::getSong() )
		{
			Engine::getSong()->setModified();
		}
		emit trackRemoved();
		if (groupChanged)
		{
			emit groupsChanged();
		}
	}
}

void TrackContainer::moveTrack(Track* track, int indexTo)
{
	auto it = std::find(m_tracks.begin(), m_tracks.end(), track);
	if (it == m_tracks.end())
	{
		return;
	}
	const int oldIndex = static_cast<int>(it - m_tracks.begin());
	indexTo = std::clamp(indexTo, 0, static_cast<int>(m_tracks.size()) - 1);
	if (oldIndex == indexTo)
	{
		return;
	}

	const int oldGroupId = track->m_groupId;
	m_tracks.erase(it);
	// indexTo is a final list position in 0..N-1; after erasing, inserting at
	// indexTo still lands there (including the end of the list).
	indexTo = std::clamp(indexTo, 0, static_cast<int>(m_tracks.size()));
	m_tracks.insert(m_tracks.begin() + indexTo, track);

	bool membershipChanged = false;
	if (m_TrackContainerType == Type::Song)
	{
		Track* prev = indexTo > 0 ? m_tracks[indexTo - 1] : nullptr;
		Track* next = indexTo + 1 < static_cast<int>(m_tracks.size()) ? m_tracks[indexTo + 1] : nullptr;

		// Dragging never adds a track to a group. A grouped track that is
		// still next to its own group stays in it; everything else stays
		// ungrouped. Groups behave as one block while dragging, so an
		// ungrouped track cannot land between two members.
		int newGroupId = -1;
		if (oldGroupId >= 0 && trackGroup(oldGroupId) != nullptr &&
				((prev != nullptr && prev->m_groupId == oldGroupId) ||
				 (next != nullptr && next->m_groupId == oldGroupId)))
		{
			newGroupId = oldGroupId;
		}

		if (newGroupId != oldGroupId)
		{
			track->m_groupId = newGroupId;
			membershipChanged = true;
		}
		if (oldGroupId >= 0 && oldGroupId != newGroupId)
		{
			membershipChanged |= cleanupGroup(oldGroupId);
		}
		membershipChanged |= normalizeTrackGroups();
	}

	emit trackMoved();
	if (membershipChanged)
	{
		emit groupsChanged();
	}
}

const TrackContainer::TrackGroup* TrackContainer::trackGroup(int id) const
{
	const auto it = std::find_if(m_trackGroups.begin(), m_trackGroups.end(),
			[id](const TrackGroup& group) { return group.id == id; });
	return it != m_trackGroups.end() ? &(*it) : nullptr;
}

TrackContainer::TrackGroup* TrackContainer::trackGroup(int id)
{
	const auto it = std::find_if(m_trackGroups.begin(), m_trackGroups.end(),
			[id](const TrackGroup& group) { return group.id == id; });
	return it != m_trackGroups.end() ? &(*it) : nullptr;
}

bool TrackContainer::isTrackInCollapsedGroup(const Track* track) const
{
	if (track == nullptr || track->m_groupId < 0)
	{
		return false;
	}
	const TrackGroup* group = trackGroup(track->m_groupId);
	return group != nullptr && group->collapsed;
}

bool TrackContainer::cleanupGroup(int groupId)
{
	if (groupId < 0)
	{
		return false;
	}
	int memberCount = 0;
	for (Track* track : m_tracks)
	{
		if (track != nullptr && track->m_groupId == groupId)
		{
			++memberCount;
		}
	}
	if (memberCount >= 2)
	{
		return false;
	}
	bool changed = false;
	for (Track* track : m_tracks)
	{
		if (track != nullptr && track->m_groupId == groupId)
		{
			track->m_groupId = -1;
			changed = true;
		}
	}
	const auto oldSize = m_trackGroups.size();
	m_trackGroups.erase(std::remove_if(m_trackGroups.begin(), m_trackGroups.end(),
			[groupId](const TrackGroup& group) { return group.id == groupId; }),
			m_trackGroups.end());
	return changed || m_trackGroups.size() != oldSize;
}

bool TrackContainer::normalizeTrackGroups()
{
	bool changed = false;

	// Remove invalid / duplicate group entries.
	QSet<int> seenIds;
	std::vector<TrackGroup> validGroups;
	for (const auto& group : m_trackGroups)
	{
		if (group.id < 0 || seenIds.contains(group.id))
		{
			changed = true;
			continue;
		}
		seenIds.insert(group.id);
		validGroups.push_back(group);
	}
	if (validGroups.size() != m_trackGroups.size())
	{
		m_trackGroups.swap(validGroups);
	}

	// A group must have at least two members which are contiguous in the track list.
	for (auto it = m_trackGroups.begin(); it != m_trackGroups.end(); )
	{
		std::vector<int> positions;
		for (int i = 0; i < static_cast<int>(m_tracks.size()); ++i)
		{
			if (m_tracks[i] != nullptr && m_tracks[i]->m_groupId == it->id)
			{
				positions.push_back(i);
			}
		}
		bool valid = positions.size() >= 2;
		if (valid)
		{
			for (std::size_t i = 1; i < positions.size(); ++i)
			{
				if (positions[i] != positions[i - 1] + 1)
				{
					valid = false;
					break;
				}
			}
		}
		if (!valid)
		{
			for (int pos : positions)
			{
				m_tracks[pos]->m_groupId = -1;
			}
			it = m_trackGroups.erase(it);
			changed = true;
		}
		else
		{
			++it;
		}
	}

	// Clear dangling group references.
	QSet<int> remainingIds;
	for (const auto& group : m_trackGroups)
	{
		remainingIds.insert(group.id);
	}
	for (Track* track : m_tracks)
	{
		if (track != nullptr && track->m_groupId >= 0 && !remainingIds.contains(track->m_groupId))
		{
			track->m_groupId = -1;
			changed = true;
		}
	}

	int maxId = 0;
	for (const auto& group : m_trackGroups)
	{
		maxId = std::max(maxId, group.id);
	}
	if (m_nextGroupId <= maxId)
	{
		m_nextGroupId = maxId + 1;
	}
	return changed;
}

int TrackContainer::createTrackGroup(const TrackList& selectedTracks, const QString& name, bool collapsed)
{
	if (m_TrackContainerType != Type::Song)
	{
		return -1;
	}

	// Collect unique selected tracks in their current order.
	TrackList members;
	for (Track* track : m_tracks)
	{
		if (track != nullptr &&
				std::find(selectedTracks.begin(), selectedTracks.end(), track) != selectedTracks.end() &&
				std::find(members.begin(), members.end(), track) == members.end())
		{
			members.push_back(track);
		}
	}
	if (members.size() < 2)
	{
		return -1;
	}

	// Position of the first selected track and removal of all members.
	std::size_t firstIndex = m_tracks.size();
	for (std::size_t i = 0; i < m_tracks.size(); ++i)
	{
		if (std::find(members.begin(), members.end(), m_tracks[i]) != members.end())
		{
			firstIndex = i;
			break;
		}
	}
	std::size_t insertIndex = 0;
	for (std::size_t i = 0; i < firstIndex; ++i)
	{
		if (std::find(members.begin(), members.end(), m_tracks[i]) == members.end())
		{
			++insertIndex;
		}
	}

	std::vector<int> oldGroupIds;
	for (Track* track : members)
	{
		if (track->m_groupId >= 0 &&
				std::find(oldGroupIds.begin(), oldGroupIds.end(), track->m_groupId) == oldGroupIds.end())
		{
			oldGroupIds.push_back(track->m_groupId);
		}
	}
	// Detach from old groups.
	for (Track* track : members)
	{
		track->m_groupId = -1;
	}

	TrackList remaining;
	remaining.reserve(m_tracks.size() - members.size());
	for (Track* track : m_tracks)
	{
		if (std::find(members.begin(), members.end(), track) == members.end())
		{
			remaining.push_back(track);
		}
	}
	remaining.insert(remaining.begin() + static_cast<std::ptrdiff_t>(insertIndex), members.begin(), members.end());
	m_tracks.swap(remaining);

	for (int oldId : oldGroupIds)
	{
		cleanupGroup(oldId);
	}

	int id = m_nextGroupId++;
	while (trackGroup(id) != nullptr)
	{
		id = m_nextGroupId++;
	}
	TrackGroup group;
	group.id = id;
	group.name = name.trimmed().isEmpty() ? tr("Group %1").arg(id) : name.trimmed();
	group.collapsed = collapsed;
	m_trackGroups.push_back(group);
	for (Track* track : members)
	{
		track->m_groupId = id;
	}
	normalizeTrackGroups();

	if (Engine::getSong() != nullptr)
	{
		Engine::getSong()->setModified();
	}
	emit groupsChanged();
	emit trackMoved();
	return id;
}

bool TrackContainer::addTrackToGroup(Track* track, int groupId)
{
	if (m_TrackContainerType != Type::Song || track == nullptr || trackGroup(groupId) == nullptr)
	{
		return false;
	}
	if (track->m_groupId == groupId)
	{
		return true;
	}
	const auto it = std::find(m_tracks.begin(), m_tracks.end(), track);
	if (it == m_tracks.end())
	{
		return false;
	}
	const int index = static_cast<int>(it - m_tracks.begin());
	Track* prev = index > 0 ? m_tracks[index - 1] : nullptr;
	Track* next = index + 1 < static_cast<int>(m_tracks.size()) ? m_tracks[index + 1] : nullptr;
	const bool adjacent = (prev != nullptr && prev->m_groupId == groupId) ||
			(next != nullptr && next->m_groupId == groupId);
	if (!adjacent)
	{
		return false;
	}

	const int oldGroupId = track->m_groupId;
	track->m_groupId = groupId;
	if (oldGroupId >= 0)
	{
		// Removing the track from its previous group (e.g. if it was
		// temporarily pulled into another group while being moved).
		cleanupGroup(oldGroupId);
	}
	normalizeTrackGroups();
	if (Engine::getSong() != nullptr)
	{
		Engine::getSong()->setModified();
	}
	emit groupsChanged();
	return track->m_groupId == groupId;
}

bool TrackContainer::addTracksToGroup(const TrackList& selectedTracks, int groupId)
{
	if (m_TrackContainerType != Type::Song || trackGroup(groupId) == nullptr)
	{
		return false;
	}

	// Collect the selected tracks in their current order, skipping tracks
	// that are already in this group.
	TrackList toAdd;
	for (Track* track : m_tracks)
	{
		if (track == nullptr || track->m_groupId == groupId)
		{
			continue;
		}
		if (std::find(selectedTracks.begin(), selectedTracks.end(), track) != selectedTracks.end() &&
				std::find(toAdd.begin(), toAdd.end(), track) == toAdd.end())
		{
			toAdd.push_back(track);
		}
	}
	if (toAdd.empty())
	{
		return false;
	}

	std::vector<int> oldGroupIds;
	for (Track* track : toAdd)
	{
		if (track->m_groupId >= 0 &&
				std::find(oldGroupIds.begin(), oldGroupIds.end(), track->m_groupId) == oldGroupIds.end())
		{
			oldGroupIds.push_back(track->m_groupId);
		}
	}

	// Insert right after the target group's last member, skipping the moved
	// tracks when computing the insertion position in the remaining list.
	int insertionAfter = -1;
	for (int i = 0; i < static_cast<int>(m_tracks.size()); ++i)
	{
		if (m_tracks[i] != nullptr && m_tracks[i]->m_groupId == groupId)
		{
			insertionAfter = i;
		}
	}
	if (insertionAfter < 0)
	{
		return false;
	}
	int insertPos = 0;
	for (int i = 0; i <= insertionAfter; ++i)
	{
		if (std::find(toAdd.begin(), toAdd.end(), m_tracks[i]) == toAdd.end())
		{
			++insertPos;
		}
	}

	TrackList remaining;
	remaining.reserve(m_tracks.size() - toAdd.size());
	for (Track* track : m_tracks)
	{
		if (std::find(toAdd.begin(), toAdd.end(), track) == toAdd.end())
		{
			remaining.push_back(track);
		}
	}
	remaining.insert(remaining.begin() + insertPos, toAdd.begin(), toAdd.end());
	m_tracks.swap(remaining);

	for (Track* track : toAdd)
	{
		track->m_groupId = groupId;
	}
	for (int oldId : oldGroupIds)
	{
		cleanupGroup(oldId);
	}
	normalizeTrackGroups();

	if (Engine::getSong() != nullptr)
	{
		Engine::getSong()->setModified();
	}
	emit groupsChanged();
	emit trackMoved();
	return true;
}

void TrackContainer::ungroupTracks(int groupId)
{
	if (trackGroup(groupId) == nullptr)
	{
		return;
	}
	for (Track* track : m_tracks)
	{
		if (track != nullptr && track->m_groupId == groupId)
		{
			track->m_groupId = -1;
		}
	}
	m_trackGroups.erase(std::remove_if(m_trackGroups.begin(), m_trackGroups.end(),
			[groupId](const TrackGroup& group) { return group.id == groupId; }),
			m_trackGroups.end());
	if (Engine::getSong() != nullptr)
	{
		Engine::getSong()->setModified();
	}
	emit groupsChanged();
}

void TrackContainer::setTrackGroupCollapsed(int groupId, bool collapsed)
{
	TrackGroup* group = trackGroup(groupId);
	if (group == nullptr || group->collapsed == collapsed)
	{
		return;
	}
	group->collapsed = collapsed;
	if (Engine::getSong() != nullptr)
	{
		Engine::getSong()->setModified();
	}
	emit groupsChanged();
}

void TrackContainer::setTrackGroupName(int groupId, const QString& name)
{
	TrackGroup* group = trackGroup(groupId);
	if (group == nullptr)
	{
		return;
	}
	const QString trimmed = name.trimmed();
	if (trimmed.isEmpty() || group->name == trimmed)
	{
		return;
	}
	group->name = trimmed;
	if (Engine::getSong() != nullptr)
	{
		Engine::getSong()->setModified();
	}
	emit groupsChanged();
}



void TrackContainer::updateAfterTrackAdd()
{
}




void TrackContainer::clearAllTracks()
{
	for (Track* track : m_tracks)
	{
		if (track != nullptr)
		{
			track->m_groupId = -1;
		}
	}
	m_trackGroups.clear();
	m_nextGroupId = 1;

	//m_tracksMutex.lockForWrite();
	while (!m_tracks.empty())
	{
		delete m_tracks.front();
	}
	//m_tracksMutex.unlock();
}




bool TrackContainer::isEmpty() const
{
	for (const auto& track : m_tracks)
	{
		if (!track->getClips().empty())
		{
			return false;
		}
	}
	return true;
}



AutomatedValueMap TrackContainer::automatedValuesAt(TimePos time, int clipNum) const
{
	return automatedValuesFromTracks(tracks(), time, clipNum);
}


AutomatedValueMap TrackContainer::automatedValuesFromTracks(const TrackList &tracks, TimePos time, int clipNum)
{
	Track::clipVector clips;

	for (Track* track: tracks)
	{
		if (track->isMuted()) {
			continue;
		}

		switch(track->type())
		{
		case Track::Type::Automation:
		case Track::Type::HiddenAutomation:
		case Track::Type::Pattern:
			if (clipNum < 0) {
				track->getClipsInRange(clips, 0, time);
			} else {
				Q_ASSERT(track->numOfClips() > clipNum);
				clips.push_back(track->getClip(clipNum));
			}
		default:
			break;
		}
	}

	AutomatedValueMap valueMap;

	Q_ASSERT(std::is_sorted(clips.begin(), clips.end(), Clip::comparePosition));

	for(Clip* clip : clips)
	{
		if (clip->isMuted() || clip->startPosition() > time) {
			continue;
		}

		if (auto* p = dynamic_cast<AutomationClip *>(clip))
		{
			if (! p->hasAutomation()) {
				continue;
			}
			TimePos relTime = time - p->startPosition() - p->startTimeOffset();
			if (!p->isInPattern()) {
				relTime = std::min(static_cast<int>(relTime), p->length() - p->startTimeOffset());
			}
			float value = p->valueAt(relTime);

			for (AutomatableModel* model : p->objects())
			{
				valueMap[model] = value;
			}
		}
		else if (auto* pattern = dynamic_cast<PatternClip*>(clip))
		{
			auto patIndex = dynamic_cast<class PatternTrack*>(pattern->getTrack())->patternIndex();
			auto patStore = Engine::patternStore();

			TimePos patTime = time - clip->startPosition();
			patTime = std::min(patTime, clip->length());
			patTime = patTime % (patStore->lengthOfPattern(patIndex) * TimePos::ticksPerBar());

			auto patValues = patStore->automatedValuesAt(patTime, patIndex);
			for (auto it=patValues.begin(); it != patValues.end(); it++)
			{
				// override old values, pattern track with the highest index takes precedence
				valueMap[it.key()] = it.value();
			}
		}
		else
		{
			continue;
		}
	}

	return valueMap;
};


} // namespace lmms
