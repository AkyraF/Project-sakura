/*
 * TrackContainerView.cpp - view-component for TrackContainer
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

#include "TrackContainerView.h"


#include <QInputDialog>
#include <QLayout>
#include <QLineEdit>
#include <QScrollBar>
#include <QWheelEvent>

#include <algorithm>

#include "Clip.h"
#include "Track.h"
#include "TrackGroupView.h"
#include "TrackContainer.h"
#include "AudioEngine.h"
#include "DataFile.h"
#include "MainWindow.h"
#include "FileBrowser.h"
#include "ImportFilter.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "PatternTrack.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TrackView.h"
#include "GuiApplication.h"
#include "PluginFactory.h"

namespace lmms
{

using namespace std;


InstrumentLoaderThread::InstrumentLoaderThread( QObject *parent, InstrumentTrack *it, QString name ) :
	QThread( parent ),
	m_it( it ),
	m_name( name )
{
	m_containerThread = thread();
}




void InstrumentLoaderThread::run()
{
	Instrument *i = m_it->loadInstrument(m_name, nullptr,
										 true /*always DnD*/);
	QObject *parent = i->parent();
	i->setParent( 0 );
	i->moveToThread( m_containerThread );
	i->setParent( parent );
}

namespace gui
{

TrackContainerView::TrackContainerView( TrackContainer * _tc ) :
	QWidget(),
	ModelView( nullptr, this ),
	JournallingObject(),
	SerializingObjectHook(),
	m_currentPosition( 0, 0 ),
	m_tc( _tc ),
	m_trackViews(),
	m_scrollArea( new scrollArea( this ) ),
	m_ppb( DEFAULT_PIXELS_PER_BAR ),
	m_rubberBand( new RubberBand( m_scrollArea ) )
{
	m_tc->setHook( this );
	//keeps the direction of the widget, undepended on the locale
	setLayoutDirection( Qt::LeftToRight );

	// The main layout - by default it only contains the scroll area,
	// but SongEditor uses the layout to add a TimeLineWidget on top
	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing( 0 );
	layout->addWidget( m_scrollArea );

	// The widget that will contain all TrackViews
	auto scrollContent = new QWidget;
	m_scrollLayout = new QVBoxLayout( scrollContent );
	m_scrollLayout->setContentsMargins(0, 0, 0, 0);
	m_scrollLayout->setSpacing( 0 );
	m_scrollLayout->setSizeConstraint( QLayout::SetMinAndMaxSize );

	m_scrollArea->setWidget( scrollContent );
	m_scrollArea->setWidgetResizable(true);

	m_scrollArea->show();
	m_rubberBand->hide();
	m_rubberBand->setEnabled( false );

	setAcceptDrops( true );

	connect( Engine::getSong(), SIGNAL(timeSignatureChanged(int,int)),
						this, SLOT(realignTracks()));
	connect( m_tc, SIGNAL(trackAdded(lmms::Track*)),
			this, SLOT(createTrackView(lmms::Track*)),
			Qt::QueuedConnection );
	connect( m_tc, &TrackContainer::groupsChanged,
			this, &TrackContainerView::realignTracks );
}




TrackContainerView::~TrackContainerView()
{
	m_clearingAllTracks = true;
	while( !m_trackViews.empty() )
	{
		delete m_trackViews.takeLast();
	}
	for (TrackGroupView* groupView : m_groupViews)
	{
		m_scrollLayout->removeWidget(groupView);
		delete groupView;
	}
	m_groupViews.clear();
}





void TrackContainerView::saveSettings( QDomDocument & _doc,
							QDomElement & _this )
{
	MainWindow::saveWidgetState( this, _this );
}




void TrackContainerView::loadSettings( const QDomElement & _this )
{
	MainWindow::restoreWidgetState( this, _this );
}




TrackView * TrackContainerView::addTrackView( TrackView * _tv )
{
	m_trackViews.push_back( _tv );
	connect(this, &TrackContainerView::positionChanged,
		_tv->getTrackContentWidget(), &TrackContentWidget::changePosition);
	realignTracks();
	return( _tv );
}




void TrackContainerView::removeTrackView( TrackView * _tv )
{
	int index = m_trackViews.indexOf( _tv );
	if( index != -1 )
	{
		m_trackViews.removeAt( index );

		disconnect(_tv->getTrackContentWidget());
		m_scrollLayout->removeWidget( _tv );
		const bool wasSelected = m_selectedTrackViews.contains(_tv);
		m_selectedTrackViews.remove(_tv);
		(void)wasSelected;

		if (!m_clearingAllTracks)
		{
			realignTracks();
		}
		if (wasSelected)
		{
			emit trackSelectionChanged();
		}
		if( Engine::getSong() )
		{
			Engine::getSong()->setModified();
		}
	}
}




void TrackContainerView::moveTrackView( TrackView * trackView, int indexTo )
{
	if (trackView == nullptr)
	{
		return;
	}
	const int indexFrom = m_trackViews.indexOf(trackView);
	if (indexFrom < 0 || m_trackViews.isEmpty())
	{
		return;
	}
	// Can't move out of bounds
	indexTo = std::clamp(indexTo, 0, static_cast<int>(m_trackViews.size()) - 1);

	// Does not need to move to itself
	if ( indexFrom == indexTo ) { return; }

	// An ungrouped track flying over a folder passes the whole group as one
	// block instead of landing inside it (and never joins it by dragging).
	const Track* draggedTrack = trackView->getTrack();
	const int draggedGroup = draggedTrack != nullptr ? draggedTrack->groupId() : -1;
	if (m_tc->type() == TrackContainer::Type::Song && draggedGroup < 0)
	{
		auto groupAt = [this](int i) {
			if (i < 0 || i >= static_cast<int>(m_trackViews.size()))
			{
				return -1;
			}
			const Track* t = m_trackViews[i]->getTrack();
			return t != nullptr ? t->groupId() : -1;
		};
		const int targetGroup = groupAt(indexTo);
		if (targetGroup >= 0)
		{
			int first = indexTo;
			int last = indexTo;
			while (first > 0 && groupAt(first - 1) == targetGroup) { --first; }
			while (last + 1 < static_cast<int>(m_trackViews.size()) &&
					groupAt(last + 1) == targetGroup)
			{
				++last;
			}
			// Moving down: land after the block. Moving up: land before it.
			indexTo = indexFrom < indexTo ? last : first;
		}
	}

	PatternTrack::swapPatternTracks( trackView->getTrack(),
			m_trackViews[indexTo]->getTrack() );

	m_tc->moveTrack(trackView->getTrack(), indexTo);

	realignTracks();
}

void TrackContainerView::moveTrackViewPastGroup( TrackView * trackView, int groupId, bool before )
{
	if (trackView == nullptr || trackView->getTrack() == nullptr)
	{
		return;
	}
	if (trackView->getTrack()->groupId() == groupId)
	{
		return;
	}
	int first = -1;
	int last = -1;
	for (int i = 0; i < static_cast<int>(m_trackViews.size()); ++i)
	{
		const Track* t = m_trackViews[i]->getTrack();
		if (t != nullptr && t->groupId() == groupId)
		{
			if (first < 0) { first = i; }
			last = i;
		}
	}
	if (first < 0)
	{
		return;
	}
	moveTrackView(trackView, before ? first : last);
}




void TrackContainerView::moveTrackViewUp( TrackView * trackView )
{
	int index = m_trackViews.indexOf( trackView );

	moveTrackView( trackView, index - 1 );
}




void TrackContainerView::moveTrackViewDown( TrackView * trackView )
{
	int index = m_trackViews.indexOf( trackView );

	moveTrackView( trackView, index + 1 );
}

void TrackContainerView::scrollToTrackView( TrackView * _tv )
{
	if (!m_trackViews.contains(_tv))
	{
		qWarning("TrackContainerView::scrollToTrackView: TrackView is not owned by this");
		return;
	}
	QWidget* target = _tv;
	if (_tv->isHidden())
	{
		const int groupId = _tv->getTrack() != nullptr ? _tv->getTrack()->groupId() : -1;
		if (auto* groupView = m_groupViews.value(groupId, nullptr))
		{
			target = groupView;
		}
	}
	int currentScrollTop = m_scrollArea->verticalScrollBar()->value();
	int scrollAreaHeight = m_scrollArea->size().height();
	int trackViewTop = target->pos().y();
	int trackViewBottom = trackViewTop + target->size().height();

	// displayed_location = widget_location - currentScrollTop
	// want to make sure that the widget top has displayed location > 0,
	// and widget bottom < scrollAreaHeight
	// trackViewTop - scrollY > 0 && trackViewBottom - scrollY < scrollAreaHeight
	// therefore scrollY < trackViewTop && scrollY > trackViewBottom - scrollAreaHeight
	int newScroll = std::max( trackViewBottom-scrollAreaHeight, std::min(currentScrollTop, trackViewTop) );
	m_scrollArea->verticalScrollBar()->setValue(newScroll);
}




TrackView* TrackContainerView::trackViewForTrack(const Track* track) const
{
	for (TrackView* trackView : m_trackViews)
	{
		if (trackView->getTrack() == track)
		{
			return trackView;
		}
	}
	return nullptr;
}




void TrackContainerView::syncGroupViews()
{
	if (m_clearingAllTracks)
	{
		return;
	}

	// Keep the TrackView list in model order (grouping/moving reorders tracks).
	if (m_tc->type() == TrackContainer::Type::Song)
	{
		QHash<const Track*, TrackView*> viewsByTrack;
		viewsByTrack.reserve(static_cast<int>(m_trackViews.size()));
		for (TrackView* view : m_trackViews)
		{
			if (view != nullptr && view->getTrack() != nullptr)
			{
				viewsByTrack.insert(view->getTrack(), view);
			}
		}
		QList<TrackView*> ordered;
		ordered.reserve(m_trackViews.size());
		QSet<TrackView*> added;
		for (Track* track : m_tc->tracks())
		{
			if (TrackView* view = viewsByTrack.value(track, nullptr))
			{
				if (!added.contains(view))
				{
					ordered.append(view);
					added.insert(view);
				}
			}
		}
		for (TrackView* view : m_trackViews)
		{
			if (!added.contains(view))
			{
				ordered.append(view);
				added.insert(view);
			}
		}
		if (ordered != m_trackViews)
		{
			m_trackViews = ordered;
		}
	}

	QSet<int> currentIds;
	if (m_tc->type() == TrackContainer::Type::Song)
	{
		for (const auto& group : m_tc->trackGroups())
		{
			currentIds.insert(group.id);
		}
	}

	bool groupSelectionChanged = false;
	for (auto it = m_groupViews.begin(); it != m_groupViews.end(); )
	{
		if (!currentIds.contains(it.key()))
		{
			const int removedId = it.key();
			TrackGroupView* groupView = it.value();
			m_scrollLayout->removeWidget(groupView);
			delete groupView;
			it = m_groupViews.erase(it);
			groupSelectionChanged |= m_selectedGroupIds.remove(removedId);
		}
		else
		{
			++it;
		}
	}

	for (const auto& group : m_tc->trackGroups())
	{
		if (!m_groupViews.contains(group.id))
		{
			auto* groupView = new TrackGroupView(this, group.id);
			m_groupViews.insert(group.id, groupView);
			connect(this, &TrackContainerView::positionChanged, groupView,
					[groupView](const TimePos&) { groupView->updatePosition(); });
		}
		m_groupViews.value(group.id)->refresh();
	}
	if (groupSelectionChanged)
	{
		emit trackSelectionChanged();
	}
}




void TrackContainerView::applyDisplayOrder()
{
	if (m_clearingAllTracks)
	{
		return;
	}

	QList<QWidget*> desired;
	QSet<int> addedGroups;
	QHash<const Track*, TrackView*> viewsByTrack;
	viewsByTrack.reserve(static_cast<int>(m_trackViews.size()));
	for (TrackView* view : m_trackViews)
	{
		if (view != nullptr && view->getTrack() != nullptr)
		{
			viewsByTrack.insert(view->getTrack(), view);
		}
	}
	if (m_tc->type() == TrackContainer::Type::Song)
	{
		for (Track* track : m_tc->tracks())
		{
			if (track == nullptr)
			{
				continue;
			}
			const int groupId = track->groupId();
			TrackGroupView* groupView = groupId >= 0 ? m_groupViews.value(groupId, nullptr) : nullptr;
			const TrackContainer::TrackGroup* group = groupId >= 0 ? m_tc->trackGroup(groupId) : nullptr;
			if (groupView != nullptr && group != nullptr)
			{
				if (!addedGroups.contains(groupId))
				{
					desired.append(groupView);
					addedGroups.insert(groupId);
				}
				if (group->collapsed)
				{
					continue;
				}
			}
			if (TrackView* trackView = viewsByTrack.value(track, nullptr))
			{
				desired.append(trackView);
			}
		}
	}
	else
	{
		for (TrackView* trackView : m_trackViews)
		{
			desired.append(trackView);
		}
	}

	// Only rebuild the layout when the order/contents actually changed. During
	// resizes and frequent realigns this avoids detaching and re-attaching
	// every track widget (important with 100+ tracks).
	bool sameOrder = m_scrollLayout->count() == desired.size();
	if (sameOrder)
	{
		for (int i = 0; i < desired.size(); ++i)
		{
			if (m_scrollLayout->itemAt(i)->widget() != desired.at(i))
			{
				sameOrder = false;
				break;
			}
		}
	}
	if (!sameOrder)
	{
		while (QLayoutItem* item = m_scrollLayout->takeAt(0))
		{
			delete item;
		}
		for (QWidget* widget : desired)
		{
			m_scrollLayout->addWidget(widget);
		}
	}

	QSet<QWidget*> desiredSet;
	desiredSet.reserve(desired.size());
	for (QWidget* widget : desired)
	{
		desiredSet.insert(widget);
	}

	for (TrackView* trackView : m_trackViews)
	{
		const bool shouldShow = desiredSet.contains(trackView);
		const bool isHidden = trackView->isHidden();
		if (shouldShow != !isHidden)
		{
			if (shouldShow)
			{
				trackView->getTrackContentWidget()->updateBackground();
				trackView->getTrackContentWidget()->changePosition();
				trackView->show();
			}
			else
			{
				trackView->hide();
			}
		}
	}
	for (TrackGroupView* groupView : m_groupViews)
	{
		const bool shouldShow = desiredSet.contains(groupView);
		const bool isHidden = groupView->isHidden();
		if (shouldShow != !isHidden)
		{
			groupView->setVisible(shouldShow);
		}
	}

	// Hide any widget which is still parented to the scroll content but no
	// longer part of the layout (defensive).
	QWidget* content = m_scrollArea->widget();
	if (content != nullptr)
	{
		const auto children = content->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly);
		for (QWidget* widget : children)
		{
			if (!desiredSet.contains(widget) && !widget->isHidden())
			{
				widget->hide();
			}
		}
	}

	if (!sameOrder)
	{
		m_scrollLayout->activate();
	}
}




void TrackContainerView::realignTracks()
{
	if (m_clearingAllTracks)
	{
		return;
	}
	syncGroupViews();
	applyDisplayOrder();

	for (TrackView* trackView : m_trackViews)
	{
		if (!trackView->isHidden())
		{
			trackView->update();
		}
	}
	for (TrackGroupView* groupView : m_groupViews)
	{
		groupView->update();
	}

	emit tracksRealigned();
}




void TrackContainerView::watchClip(Clip* clip)
{
	if (clip == nullptr)
	{
		return;
	}
	connect(clip, &Model::dataChanged, this, &TrackContainerView::refreshGroupViews);
	connect(clip, &Clip::positionChanged, this, &TrackContainerView::refreshGroupViews);
	connect(clip, &Clip::lengthChanged, this, &TrackContainerView::refreshGroupViews);
	connect(clip, &Clip::colorChanged, this, &TrackContainerView::refreshGroupViews);
	connect(clip, &Clip::destroyedClip, this, &TrackContainerView::refreshGroupViews);
}




void TrackContainerView::watchTrack(Track* track)
{
	if (track == nullptr || m_tc->type() != TrackContainer::Type::Song)
	{
		return;
	}
	if (m_watchedTracks.contains(track))
	{
		return;
	}
	m_watchedTracks.insert(track);
	connect(track, &Track::destroyedTrack, this, [this, track]() { m_watchedTracks.remove(track); });
	connect(track, &Track::colorChanged, this, &TrackContainerView::refreshGroupViews);
	connect(track, &Track::nameChanged, this, &TrackContainerView::refreshGroupViews);
	if (track->getMutedModel() != nullptr)
	{
		connect(track->getMutedModel(), &Model::dataChanged, this, &TrackContainerView::refreshGroupViews);
	}
	connect(track, &Track::clipAdded, this, [this](Clip* clip) {
		watchClip(clip);
		refreshGroupViews();
	});
	for (Clip* clip : track->getClips())
	{
		watchClip(clip);
	}
}




void TrackContainerView::refreshGroupViews()
{
	for (TrackGroupView* groupView : m_groupViews)
	{
		groupView->invalidatePreview();
	}
}




TrackView * TrackContainerView::createTrackView( Track * _t )
{
	//m_tc->addJournalCheckPoint();

	// Avoid duplicating track views
	for (const auto& trackView : m_trackViews)
	{
		if (trackView->getTrack() == _t) { return trackView; }
	}

	TrackView* view = _t->createView( this );
	watchTrack(_t);
	return view;
}




void TrackContainerView::deleteTrackView( TrackView * _tv )
{
	//m_tc->addJournalCheckPoint();
	if (_tv == nullptr)
	{
		return;
	}

	Track * t = _tv->getTrack();
	removeTrackView( _tv );
	delete _tv;

	Engine::audioEngine()->requestChangeInModel();
	delete t;
	Engine::audioEngine()->doneChangeInModel();

	if (!m_clearingAllTracks)
	{
		realignTracks();
	}
}




const TrackView * TrackContainerView::trackViewAt( const int _y ) const
{
	const int abs_y = _y + m_scrollArea->verticalScrollBar()->value();
	for (TrackView* trackView : m_trackViews)
	{
		if (trackView->isHidden())
		{
			continue;
		}
		const int top = trackView->y();
		if (abs_y >= top && abs_y < top + trackView->height())
		{
			return trackView;
		}
	}
	return nullptr;
}



int TrackContainerView::groupIdAtY( const int _y ) const
{
	const int abs_y = _y + m_scrollArea->verticalScrollBar()->value();
	for (auto it = m_groupViews.constBegin(); it != m_groupViews.constEnd(); ++it)
	{
		TrackGroupView* groupView = it.value();
		if (groupView == nullptr || groupView->isHidden())
		{
			continue;
		}
		const int top = groupView->y();
		if (abs_y >= top && abs_y < top + groupView->height())
		{
			return it.key();
		}
	}
	return -1;
}




bool TrackContainerView::allowRubberband() const
{
	return( false );
}




bool TrackContainerView::knifeMode() const
{
	return false;
}




void TrackContainerView::setPixelsPerBar( int ppb )
{
	m_ppb = ppb;

	// tell all visible TrackContentWidgets to update their background tile pixmap
	for (const auto& trackView : m_trackViews)
	{
		if (!trackView->isHidden())
		{
			trackView->getTrackContentWidget()->updateBackground();
		}
	}
	for (TrackGroupView* groupView : m_groupViews)
	{
		groupView->update();
	}
}




void TrackContainerView::clearAllTracks()
{
	m_clearingAllTracks = true;
	const bool hadSelection = !m_selectedTrackViews.isEmpty() || !m_selectedGroupIds.isEmpty();
	m_selectedTrackViews.clear();
	m_selectedGroupIds.clear();
	while( !m_trackViews.empty() )
	{
		TrackView * tv = m_trackViews.takeLast();
		Track * t = tv->getTrack();
		delete tv;
		delete t;
	}
	for (TrackGroupView* groupView : m_groupViews)
	{
		m_scrollLayout->removeWidget(groupView);
		delete groupView;
	}
	m_groupViews.clear();
	m_watchedTracks.clear();
	m_clearingAllTracks = false;
	if (hadSelection)
	{
		emit trackSelectionChanged();
	}
}




void TrackContainerView::dragEnterEvent( QDragEnterEvent * _dee )
{
	StringPairDrag::processDragEnterEvent( _dee,
		QString( "presetfile,pluginpresetfile,samplefile,instrument,"
				"importedproject,soundfontfile,patchfile,vstpluginfile,projectfile,"
				"track_%1,track_%2" ).
						arg( static_cast<int>(Track::Type::Instrument) ).
						arg( static_cast<int>(Track::Type::Sample) ) );
}




void TrackContainerView::stopRubberBand()
{
	m_rubberBand->hide();
	m_rubberBand->setEnabled( false );
}




void TrackContainerView::dropEvent( QDropEvent * _de )
{
	QString type = StringPairDrag::decodeKey( _de );
	QString value = StringPairDrag::decodeValue( _de );
	if( type == "instrument" )
	{
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		auto ilt = new InstrumentLoaderThread(this, it, value);
		ilt->start();
		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if( type == "samplefile" || type == "pluginpresetfile"
		|| type == "soundfontfile" || type == "vstpluginfile"
		|| type == "patchfile" )
	{
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		PluginFactory::PluginInfoAndKey piakn =
			getPluginFactory()->pluginSupportingExtension(FileItem::extension(value));
		Instrument * i = it->loadInstrument(piakn.info.name(), &piakn.key);
		i->loadFile( value );
		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if( type == "presetfile" )
	{
		DataFile dataFile( value );
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		it->loadPreset(dataFile.content().toElement());

		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if( type == "importedproject" )
	{
		ImportFilter::import( value, m_tc );
		_de->accept();
	}

	else if( type == "projectfile")
	{
		if( getGUI()->mainWindow()->mayChangeProject(true) )
		{
			Engine::getSong()->loadProject( value );
		}
		_de->accept();
	}

	else if( type.left( 6 ) == "track_" )
	{
		DataFile dataFile( value.toUtf8() );
		QDomElement trackElement = dataFile.content().firstChild().toElement();
		trackElement.removeAttribute("group");
		Track::create( trackElement, m_tc );
		_de->accept();
	}
}




RubberBand *TrackContainerView::rubberBand() const
{
	return m_rubberBand;
}




TrackContainerView::scrollArea::scrollArea( TrackContainerView * _parent ) :
	QScrollArea( _parent ),
	m_trackContainerView( _parent )
{
	setFrameStyle( QFrame::NoFrame );
	setHorizontalScrollBarPolicy( Qt::ScrollBarAlwaysOff );
}




void TrackContainerView::scrollArea::wheelEvent( QWheelEvent * _we )
{
	// always pass wheel-event to parent-widget (song-editor
	// pattern-editor etc.) because they might want to use it for zooming
	// or scrolling left/right if a modifier-key is pressed, otherwise
	// they do not accept it and we pass it up to QScrollArea
	m_trackContainerView->wheelEvent( _we );
	if( !_we->isAccepted() )
	{
		QScrollArea::wheelEvent( _we );
	}
}




unsigned int TrackContainerView::totalHeightOfTracks() const
{
	unsigned int heightSum = 0;
	for (TrackView* trackView : m_trackViews)
	{
		if (!trackView->isHidden())
		{
			heightSum += trackView->height();
		}
	}
	for (TrackGroupView* groupView : m_groupViews)
	{
		if (!groupView->isHidden())
		{
			heightSum += groupView->height();
		}
	}
	return heightSum;
}




bool TrackContainerView::isTrackSelected(const TrackView* tv) const
{
	return m_selectedTrackViews.contains(const_cast<TrackView*>(tv));
}




QList<TrackView*> TrackContainerView::selectedTrackViews() const
{
	QList<TrackView*> result;
	for (TrackView* trackView : m_trackViews)
	{
		if (m_selectedTrackViews.contains(trackView))
		{
			result.append(trackView);
		}
	}
	return result;
}




void TrackContainerView::setTrackSelected(TrackView* tv, bool selected)
{
	if (tv == nullptr)
	{
		return;
	}
	const bool isSelected = m_selectedTrackViews.contains(tv);
	if (isSelected == selected)
	{
		return;
	}
	if (selected)
	{
		m_selectedTrackViews.insert(tv);
	}
	else
	{
		m_selectedTrackViews.remove(tv);
	}
	tv->updateSelectionVisual();
	emit trackSelectionChanged();
}




void TrackContainerView::toggleTrackSelection(TrackView* tv)
{
	if (tv == nullptr)
	{
		return;
	}
	setTrackSelected(tv, !m_selectedTrackViews.contains(tv));
}




void TrackContainerView::clearTrackSelection()
{
	if (m_selectedTrackViews.isEmpty())
	{
		return;
	}
	const QList<TrackView*> selected = m_selectedTrackViews.values();
	m_selectedTrackViews.clear();
	for (TrackView* tv : selected)
	{
		if (tv != nullptr)
		{
			tv->updateSelectionVisual();
		}
	}
	emit trackSelectionChanged();
}




bool TrackContainerView::isGroupSelected(int groupId) const
{
	return m_selectedGroupIds.contains(groupId);
}




int TrackContainerView::selectedGroupId() const
{
	return m_selectedGroupIds.size() == 1 ? *m_selectedGroupIds.constBegin() : -1;
}




void TrackContainerView::setGroupSelected(int groupId, bool selected)
{
	if (m_tc == nullptr || m_tc->trackGroup(groupId) == nullptr)
	{
		return;
	}
	const bool wasSelected = m_selectedGroupIds.contains(groupId);
	if (wasSelected == selected)
	{
		return;
	}
	if (selected)
	{
		m_selectedGroupIds.insert(groupId);
	}
	else
	{
		m_selectedGroupIds.remove(groupId);
	}
	if (auto* groupView = m_groupViews.value(groupId, nullptr))
	{
		groupView->update();
	}
	emit trackSelectionChanged();
}




void TrackContainerView::toggleGroupSelection(int groupId)
{
	setGroupSelected(groupId, !m_selectedGroupIds.contains(groupId));
}




void TrackContainerView::clearGroupSelection()
{
	if (m_selectedGroupIds.isEmpty())
	{
		return;
	}
	const QSet<int> ids = m_selectedGroupIds;
	m_selectedGroupIds.clear();
	for (int id : ids)
	{
		if (auto* groupView = m_groupViews.value(id, nullptr))
		{
			groupView->update();
		}
	}
	emit trackSelectionChanged();
}




void TrackContainerView::clearSelection()
{
	clearTrackSelection();
	clearGroupSelection();
}




bool TrackContainerView::canGroupSelectedTracks() const
{
	if (m_tc == nullptr || m_tc->type() != TrackContainer::Type::Song)
	{
		return false;
	}
	if (m_selectedGroupIds.size() == 1)
	{
		return !m_selectedTrackViews.isEmpty();
	}
	if (m_selectedGroupIds.isEmpty())
	{
		return m_selectedTrackViews.size() >= 2;
	}
	return false;
}




void TrackContainerView::groupSelectedTracks()
{
	if (m_tc == nullptr || m_tc->type() != TrackContainer::Type::Song)
	{
		return;
	}
	// One folder selected plus tracks: add those tracks to that folder.
	if (m_selectedGroupIds.size() == 1)
	{
		const int groupId = *m_selectedGroupIds.constBegin();
		const QList<TrackView*> selected = selectedTrackViews();
		if (selected.isEmpty())
		{
			return;
		}
		TrackContainer::TrackList tracks;
		tracks.reserve(selected.size());
		for (TrackView* tv : selected)
		{
			if (tv != nullptr && tv->getTrack() != nullptr)
			{
				tracks.push_back(tv->getTrack());
			}
		}
		if (!tracks.empty() && m_tc->addTracksToGroup(tracks, groupId))
		{
			clearSelection();
			realignTracks();
		}
		return;
	}
	if (!m_selectedGroupIds.isEmpty())
	{
		return;
	}

	const QList<TrackView*> selected = selectedTrackViews();
	if (selected.size() < 2)
	{
		return;
	}
	TrackContainer::TrackList tracks;
	tracks.reserve(selected.size());
	for (TrackView* tv : selected)
	{
		if (tv != nullptr && tv->getTrack() != nullptr)
		{
			tracks.push_back(tv->getTrack());
		}
	}
	if (tracks.size() < 2)
	{
		return;
	}
	const int groupId = m_tc->createTrackGroup(tracks, QString(), true);
	if (groupId >= 0)
	{
		clearSelection();
		realignTracks();
	}
}




void TrackContainerView::toggleTrackGroup(int groupId)
{
	const TrackContainer::TrackGroup* group = m_tc->trackGroup(groupId);
	if (group == nullptr)
	{
		return;
	}
	m_tc->setTrackGroupCollapsed(groupId, !group->collapsed);
}




void TrackContainerView::setTrackGroupCollapsed(int groupId, bool collapsed)
{
	m_tc->setTrackGroupCollapsed(groupId, collapsed);
}




void TrackContainerView::ungroupTracks(int groupId)
{
	m_tc->ungroupTracks(groupId);
}




void TrackContainerView::renameTrackGroup(int groupId)
{
	const TrackContainer::TrackGroup* group = m_tc->trackGroup(groupId);
	if (group == nullptr)
	{
		return;
	}
	bool ok = false;
	const QString name = QInputDialog::getText(this, tr("Rename group"), tr("Group name:"),
			QLineEdit::Normal, group->name, &ok);
	if (ok && !name.trimmed().isEmpty())
	{
		m_tc->setTrackGroupName(groupId, name.trimmed());
	}
}

} // namespace gui


} // namespace lmms
