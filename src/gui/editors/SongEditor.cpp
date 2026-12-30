/*
 * SongEditor.cpp - basic window for song-editing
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

#include "SongEditor.h"

#include <cmath>

#include <QAction>
#include <QComboBox>
#include <QHash>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QMdiArea>
#include <QPainter>
#include <QPixmap>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimeLine>
#include <QTimer>

#include "ActionGroup.h"
#include "AudioDevice.h"
#include "AudioEngine.h"
#include "AutomatableSlider.h"
#include "ClipView.h"
#include "ComboBox.h"
#include "ConfigManager.h"
#include "CPULoadWidget.h"
#include "DeprecationHelper.h"
#include "embed.h"
#include "GuiApplication.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "LcdSpinBox.h"
#include "MainWindow.h"
#include "MeterDialog.h"
#include "Oscilloscope.h"
#include "PianoRoll.h"
#include "PositionLine.h"
#include "SubWindow.h"
#include "TextFloat.h"
#include "TimeDisplayWidget.h"
#include "TimeLineWidget.h"
#include "TrackView.h"

namespace lmms::gui
{

namespace
{

constexpr int MIN_PIXELS_PER_BAR = 4;
constexpr int MAX_PIXELS_PER_BAR = 4096;
constexpr int ZOOM_STEPS = 200;

constexpr std::array SNAP_SIZES{8.f, 4.f, 2.f, 1.f, 1/2.f, 1/4.f, 1/8.f, 1/16.f, 1/32.f, 1/64.f};
constexpr std::array PROPORTIONAL_SNAP_SIZES{64.f, 32.f, 16.f, 8.f, 4.f, 2.f, 1.f, 1/2.f, 1/4.f, 1/8.f, 1/16.f, 1/32.f, 1/64.f};

}



class SongPortraitOverlay : public QWidget
{
public:
	explicit SongPortraitOverlay(SongEditor* editor) : QWidget(editor), m_editor(editor)
	{
		setAttribute(Qt::WA_TransparentForMouseEvents, true);
		setAttribute(Qt::WA_NoSystemBackground, true);
		setAttribute(Qt::WA_TranslucentBackground, true);
		setFocusPolicy(Qt::NoFocus);
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		if (m_editor == nullptr)
		{
			return;
		}
		QPainter p(this);
		m_editor->paintTrackRollPortrait(p);
	}

private:
	SongEditor* m_editor;
};


SongEditor::SongEditor( Song * song ) :
	TrackContainerView( song ),
	m_song( song ),
	m_zoomingModel(new IntModel(calculateZoomSliderValue(DEFAULT_PIXELS_PER_BAR), 0, ZOOM_STEPS, nullptr, tr("Zoom"))),
	m_snappingModel(new ComboBoxModel()),
	m_proportionalSnap( false ),
	m_scrollBack( false ),
	m_smoothScroll( ConfigManager::inst()->value( "ui", "smoothscroll" ).toInt() ),
	m_mode(EditMode::Draw),
	m_origin(),
	m_scrollPos(),
	m_mousePos(),
	m_rubberBandStartTrackview(0),
	m_rubberbandStartTimePos(0),
	m_rubberbandPixelsPerBar(DEFAULT_PIXELS_PER_BAR),
	m_trackHeadWidth(ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt()==1
					 ? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT + TRACK_OP_WIDTH_COMPACT
					 : DEFAULT_SETTINGS_WIDGET_WIDTH + TRACK_OP_WIDTH),
	m_selectRegion(false)
{
	// Set up timeline
	m_timeLine = new TimeLineWidget(m_trackHeadWidth, 32, pixelsPerBar(),
		m_song->getTimeline(Song::PlayMode::Song),
		m_currentPosition, this
	);
	connect(this, &TrackContainerView::positionChanged, m_timeLine, qOverload<>(&QWidget::update));
	// Drive playhead/autoscroll from a display-refresh deadline timer
	// (with wall-clock extrapolation in updatePositionLine) instead of
	// per-audio-period positionChanged signals, which quantize the
	// playhead to audio-period boundaries and judder against vsync.
	// Seeks still update immediately via positionJumped.
	connect(m_timeLine->timeline(), &Timeline::positionJumped, this, &SongEditor::updatePosition);
	// Driven by MainWindow's vsync-paced periodicUpdate (see
	// MainWindow::startVSyncThread) so playhead/scroll updates are
	// phase-locked to presentation instead of a free-running timer.
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, [this]() {
		if (m_zoomDirty)
		{
			m_zoomDirty = false;
			applyZoom(m_pendingZoomPpb);
		}
		if (Engine::getSong()->isPlaying())
		{
			updatePosition();
			m_timeLine->update();
		}
	});
	connect( m_timeLine, SIGNAL(regionSelectedFromPixels(int,int)),
			this, SLOT(selectRegionFromPixels(int,int)));
	connect( m_timeLine, SIGNAL(selectionFinished()),
			 this, SLOT(stopRubberBand()));

	// when tracks realign, adjust height of position line
	connect(this, &TrackContainerView::tracksRealigned, this, &SongEditor::updatePositionLine);

	m_positionLine = new PositionLine(this, Song::PlayMode::Song);
	static_cast<QVBoxLayout *>( layout() )->insertWidget( 1, m_timeLine );

	connect( m_song, SIGNAL(playbackStateChanged()),
			 m_positionLine, SLOT(update()));
	// Clear the sub-tick continuous-scroll offset when playback stops
	// so clips/background settle back onto exact tick positions.
	connect( m_song, &Song::playbackStateChanged, this, [this]() {
		if (!m_song->isPlaying())
		{
			setContinuousScrollFracPx(0);
			for (auto* tv : trackViews())
			{
				tv->getTrackContentWidget()->changePosition(m_currentPosition);
			}
		}
	});

	// When zoom changes, update position line
	// But we must convert pixels per bar to a zoom factor where 1.0 is 100%
	connect(this, &SongEditor::pixelsPerBarChanged, m_positionLine,
		[this]() {
			m_positionLine->zoomChange(pixelsPerBar() / float(DEFAULT_PIXELS_PER_BAR));
			updatePositionLine();
		});

	// Ensure loop markers snap to same increments as clips. Zoom & proportional
	// snap changes are handled in zoomingChanged() and toggleProportionalSnap()
	connect(m_snappingModel, &ComboBoxModel::dataChanged,
		[this]() { m_timeLine->setSnapSize(getSnapSize()); });


	// add some essential widgets to global tool-bar
	QWidget * tb = getGUI()->mainWindow()->toolBar();

	getGUI()->mainWindow()->addSpacingToToolBar( 40 );

	m_tempoSpinBox = new LcdSpinBox( 3, tb, tr( "Tempo" ) );
	m_tempoSpinBox->setModel( &m_song->m_tempoModel );
	m_tempoSpinBox->setLabel( tr( "TEMPO" ) );
	m_tempoSpinBox->setToolTip(tr("Tempo in BPM"));

	int tempoSpinBoxCol = getGUI()->mainWindow()->addWidgetToToolBar( m_tempoSpinBox, 0 );

	getGUI()->mainWindow()->addWidgetToToolBar( new TimeDisplayWidget, 1, tempoSpinBoxCol );

	getGUI()->mainWindow()->addSpacingToToolBar( 10 );

	m_timeSigDisplay = new MeterDialog( this, true );
	m_timeSigDisplay->setModel( &m_song->m_timeSigModel );
	getGUI()->mainWindow()->addWidgetToToolBar( m_timeSigDisplay );

	getGUI()->mainWindow()->addSpacingToToolBar( 10 );

	auto master_vol_lbl = new QLabel(tb);
	master_vol_lbl->setPixmap( embed::getIconPixmap( "master_volume" ) );

	m_masterVolumeSlider = new AutomatableSlider( tb,
							tr( "Master volume" ) );
	m_masterVolumeSlider->setModel( &m_song->m_masterVolumeModel );
	m_masterVolumeSlider->setOrientation( Qt::Vertical );
	m_masterVolumeSlider->setPageStep( 1 );
	m_masterVolumeSlider->setTickPosition( QSlider::TicksLeft );
	m_masterVolumeSlider->setFixedSize( 26, 60 );
	m_masterVolumeSlider->setTickInterval( 50 );
	m_masterVolumeSlider->setToolTip(tr("Master volume"));

	connect( m_masterVolumeSlider, SIGNAL(logicValueChanged(int)), this,
			SLOT(setMasterVolume(int)));
	connect( m_masterVolumeSlider, SIGNAL(sliderPressed()), this,
			SLOT(showMasterVolumeFloat()));
	connect( m_masterVolumeSlider, SIGNAL(logicSliderMoved(int)), this,
			SLOT(updateMasterVolumeFloat(int)));
	connect( m_masterVolumeSlider, SIGNAL(sliderReleased()), this,
			SLOT(hideMasterVolumeFloat()));

	m_mvsStatus = new TextFloat;
	m_mvsStatus->setTitle(tr("Master volume"));
	m_mvsStatus->setPixmap(embed::getIconPixmap("master_volume"));

	getGUI()->mainWindow()->addWidgetToToolBar( master_vol_lbl );
	getGUI()->mainWindow()->addWidgetToToolBar( m_masterVolumeSlider );


	getGUI()->mainWindow()->addSpacingToToolBar( 10 );

	auto master_pitch_lbl = new QLabel(tb);
	master_pitch_lbl->setPixmap( embed::getIconPixmap( "master_pitch" ) );
	master_pitch_lbl->setFixedHeight( 64 );

	m_masterPitchSlider = new AutomatableSlider( tb, tr( "Global transposition" ) );
	m_masterPitchSlider->setModel( &m_song->m_masterPitchModel );
	m_masterPitchSlider->setOrientation( Qt::Vertical );
	m_masterPitchSlider->setPageStep( 1 );
	m_masterPitchSlider->setTickPosition( QSlider::TicksLeft );
	m_masterPitchSlider->setFixedSize( 26, 60 );
	m_masterPitchSlider->setTickInterval( 12 );
	m_masterPitchSlider->setToolTip(tr("Global transposition"));
	connect( m_masterPitchSlider, SIGNAL(logicValueChanged(int)), this,
			SLOT(setMasterPitch(int)));
	connect( m_masterPitchSlider, SIGNAL(sliderPressed()), this,
			SLOT(showMasterPitchFloat()));
	connect( m_masterPitchSlider, SIGNAL(logicSliderMoved(int)), this,
			SLOT(updateMasterPitchFloat(int)));
	connect( m_masterPitchSlider, SIGNAL(sliderReleased()), this,
			SLOT(hideMasterPitchFloat()));

	m_mpsStatus = new TextFloat;
	m_mpsStatus->setTitle( tr( "Global transposition" ) );
	m_mpsStatus->setPixmap( embed::getIconPixmap( "master_pitch" ) );

	getGUI()->mainWindow()->addWidgetToToolBar( master_pitch_lbl );
	getGUI()->mainWindow()->addWidgetToToolBar( m_masterPitchSlider );

	getGUI()->mainWindow()->addSpacingToToolBar( 10 );

	// create widget for oscilloscope- and cpu-load-widget
	auto vc_w = new QWidget(tb);
	auto vcw_layout = new QVBoxLayout(vc_w);
	vcw_layout->setContentsMargins(0, 0, 0, 0);
	vcw_layout->setSpacing( 0 );

	vcw_layout->addStretch();
	vcw_layout->addWidget( new Oscilloscope( vc_w ) );

	vcw_layout->addWidget( new CPULoadWidget( vc_w ) );
	vcw_layout->addStretch();

	getGUI()->mainWindow()->addWidgetToToolBar( vc_w );

	static_cast<QVBoxLayout *>( layout() )->insertWidget( 0, m_timeLine );

	m_leftRightScroll = new QScrollBar( Qt::Horizontal, this );
	m_leftRightScroll->setMinimum(0);
	m_leftRightScroll->setMaximum(0);
	m_leftRightScroll->setSingleStep(1);
	m_leftRightScroll->setPageStep(20 * TimePos::ticksPerBar());
	static_cast<QVBoxLayout *>( layout() )->addWidget( m_leftRightScroll );
	connect( m_leftRightScroll, SIGNAL(valueChanged(int)),
					this, SLOT(scrolled(int)));
	connect( m_song, SIGNAL(lengthChanged(int)),
			this, SLOT(updateScrollBar(int)));
	connect(m_leftRightScroll, SIGNAL(valueChanged(int)),this, SLOT(updateRubberband()));
	connect(contentWidget()->verticalScrollBar(), SIGNAL(valueChanged(int)),this, SLOT(updateRubberband()));
	connect(m_timeLine, SIGNAL(selectionFinished()), this, SLOT(stopSelectRegion()));


	// Set up zooming model
	m_zoomingModel->setParent(this);
	m_zoomingModel->setJournalling(false);
	connect(m_zoomingModel, SIGNAL(dataChanged()), this, SLOT(zoomingChanged()));
	m_zoomingModel->setInitValue(ConfigManager::inst()->value("ui","songeditorzoom",QString::number(calculateZoomSliderValue(DEFAULT_PIXELS_PER_BAR))).toInt());


	// Set up snapping model
	m_snappingModel->setParent(this);
	for (float bars : SNAP_SIZES)
	{
		if (bars > 1.0f)
		{
			m_snappingModel->addItem(QString("%1 Bars").arg(bars));
		}
		else if (bars == 1.0f)
		{
			m_snappingModel->addItem( "1 Bar" );
		}
		else
		{
			m_snappingModel->addItem(QString("1/%1 Bar").arg(1 / bars));
		}
	}
	m_snappingModel->setInitValue(ConfigManager::inst()->value("ui", "songeditorsnap", QString::number(m_snappingModel->findText( "1/4 Bar" ))).toInt());

	m_portraitOverlay = new SongPortraitOverlay(this);
	m_portraitOverlay->hide();
	contentWidget()->installEventFilter(this);
	contentWidget()->viewport()->installEventFilter(this);
	QTimer::singleShot(0, this, [this]() {
		updatePortraitOverlayGeometry();
		if (m_portraitOverlay != nullptr)
		{
			m_portraitOverlay->show();
		}
	});

	setFocusPolicy( Qt::StrongFocus );
	setFocus();
}

SongEditor::~SongEditor()
{
	ConfigManager::inst()->setValue("ui", "songeditorzoom", QString::number(m_zoomingModel->value()));
	ConfigManager::inst()->setValue("ui", "songeditorsnap", QString::number(m_snappingModel->value()));
}


void SongEditor::invalidatePortrait()
{
	m_portraitScaled = QPixmap();
	m_portraitScaledTargetH = -1;
	if (m_portraitOverlay != nullptr)
	{
		m_portraitOverlay->update();
	}
}


void SongEditor::refreshPortraitSource()
{
	if (m_portraitInstrumentConn)
	{
		disconnect(m_portraitInstrumentConn);
		m_portraitInstrumentConn = QMetaObject::Connection();
	}
	m_portraitSource = QPixmap();
	m_portraitOpacity = 0.0;
	m_portraitTargetHeight = 0;
	if (m_portraitTrack == nullptr)
	{
		invalidatePortrait();
		return;
	}
	Instrument* instrument = m_portraitTrack->instrument();
	if (instrument == nullptr)
	{
		invalidatePortrait();
		return;
	}
	// Re-fetch the pixmap when the instrument/bank changes (loadBank emits
	// dataChanged) so the overlay follows voicebank switches live.
	m_portraitInstrumentConn = connect(instrument, &Model::dataChanged, this, [this]() {
		if (m_portraitTrack == nullptr)
		{
			return;
		}
		Instrument* inst = m_portraitTrack->instrument();
		if (inst == nullptr)
		{
			return;
		}
		QPixmap pm = inst->instrumentPortraitTall();
		if (pm.isNull())
		{
			pm = inst->instrumentPortrait();
		}
		if (pm.cacheKey() != m_portraitSource.cacheKey())
		{
			refreshPortraitSource();
			invalidatePortrait();
		}
	});
	QPixmap pm = instrument->instrumentPortraitTall();
	if (pm.isNull())
	{
		pm = instrument->instrumentPortrait();
	}
	if (!pm.isNull())
	{
		m_portraitSource = pm;
		m_portraitOpacity = std::clamp(instrument->instrumentPortraitOpacity(), 0.0, 1.0);
		m_portraitTargetHeight = instrument->instrumentPortraitHeight();
	}
	invalidatePortrait();
}


void SongEditor::setPortraitTrack(InstrumentTrack* track)
{
	if (m_portraitTrack == track)
	{
		refreshPortraitSource();
		return;
	}
	if (m_portraitTrackConn)
	{
		disconnect(m_portraitTrackConn);
		m_portraitTrackConn = QMetaObject::Connection();
	}
	m_portraitTrack = track;
	if (track != nullptr)
	{
		m_portraitTrackConn = connect(track, &InstrumentTrack::instrumentChanged,
				this, &SongEditor::refreshPortraitSource);
		connect(track, &QObject::destroyed, this, [this]() {
			m_portraitTrack = nullptr;
			m_portraitTrackConn = QMetaObject::Connection();
			refreshPortraitSource();
		});
	}
	refreshPortraitSource();
}


void SongEditor::updatePortraitOverlayGeometry()
{
	if (m_portraitOverlay == nullptr)
	{
		return;
	}
	QWidget* viewport = contentWidget()->viewport();
	if (viewport == nullptr)
	{
		return;
	}
	const QRect r(viewport->mapTo(this, QPoint(0, 0)), viewport->size());
	if (m_portraitOverlay->geometry() != r)
	{
		m_portraitOverlay->setGeometry(r);
	}
	m_portraitOverlay->raise();
}


bool SongEditor::eventFilter(QObject* watched, QEvent* event)
{
	QWidget* viewport = contentWidget() != nullptr ? contentWidget()->viewport() : nullptr;
	if ((watched == viewport || watched == contentWidget()) &&
			(event->type() == QEvent::Resize || event->type() == QEvent::Move ||
			 event->type() == QEvent::Show))
	{
		updatePortraitOverlayGeometry();
	}
	return TrackContainerView::eventFilter(watched, event);
}


void SongEditor::paintTrackRollPortrait(QPainter& p) const
{
	if (m_portraitSource.isNull() || m_portraitOpacity <= 0.0 || m_portraitOverlay == nullptr)
	{
		return;
	}
	const int viewW = m_portraitOverlay->width();
	const int viewH = m_portraitOverlay->height();
	if (viewW <= 4 || viewH <= 4)
	{
		return;
	}
	// Sit the portrait two default track rows below the top of the roll.
	const int y = DEFAULT_TRACK_HEIGHT * 2;
	int targetH = m_portraitTargetHeight > 0
			? m_portraitTargetHeight
			: std::min(m_portraitSource.height(), 800);
	targetH = std::min(targetH, std::max(1, viewH - y));
	if (targetH <= 0)
	{
		return;
	}
	if (m_portraitScaled.isNull() || m_portraitScaledTargetH != targetH)
	{
		const int targetW = std::max(1, static_cast<int>(std::lround(
				static_cast<double>(m_portraitSource.width()) * targetH /
				std::max(1, m_portraitSource.height()))));
		m_portraitScaled = m_portraitSource.scaled(targetW, targetH,
				Qt::KeepAspectRatio, Qt::SmoothTransformation);
		m_portraitScaledTargetH = targetH;
	}
	if (m_portraitScaled.isNull())
	{
		return;
	}
	const int scaledW = m_portraitScaled.width();
	const int scaledH = m_portraitScaled.height();
	// Same anchoring as the UTAU piano roll: top-right of the track roll
	// with a 100 px margin on the right. Drawn as a translucent overlay
	// above the clips so the full character stays visible.
	const int x = std::max(0, viewW - scaledW - 100);
	p.save();
	p.setOpacity(m_portraitOpacity);
	p.drawPixmap(x, y, m_portraitScaled);
	p.restore();
}


void SongEditor::saveSettings( QDomDocument& doc, QDomElement& element )
{
	MainWindow::saveWidgetState( parentWidget(), element );
}

void SongEditor::loadSettings( const QDomElement& element )
{
	MainWindow::restoreWidgetState(parentWidget(), element);
}




/*! \brief Return grid size as number of bars */
float SongEditor::getSnapSize() const
{
	float snapSize = SNAP_SIZES[m_snappingModel->value()];

	// If proportional snap is on, we snap to finer values when zoomed in
	if (m_proportionalSnap)
	{
		// Finds the closest available snap size
		const float optimalSize = snapSize * DEFAULT_PIXELS_PER_BAR / pixelsPerBar();
		return *std::min_element(PROPORTIONAL_SNAP_SIZES.begin(), PROPORTIONAL_SNAP_SIZES.end(), [optimalSize](float a, float b)
		{
			return std::abs(a - optimalSize) < std::abs(b - optimalSize);
		});
	}

	return snapSize;
}

QString SongEditor::getSnapSizeString() const
{
	float bars = getSnapSize();

	if (bars < 1)
	{
		return QString(tr("1/%1 Bar")).arg(round(1 / bars));
	}
	else if (bars >= 2)
	{
		return QString(tr("%1 Bars")).arg(bars);
	}
	else
	{
		return QString("1 Bar");
	}
}

void SongEditor::scrolled( int new_pos )
{
	if (!m_song->isPlaying())
	{
		setContinuousScrollFracPx(0);
	}
	update();
	emit positionChanged(m_currentPosition = TimePos(new_pos));
	updatePositionLine();
}




void SongEditor::selectRegionFromPixels(int xStart, int xEnd)
{
	if (!m_selectRegion)
	{
		m_selectRegion = true;

		//deselect all clips
		for (auto &it : findChildren<selectableObject *>()) { it->setSelected(false); }

		rubberBand()->setEnabled(true);
		rubberBand()->show();

		//we save the position of scrollbars, mouse position and zooming level
		m_origin = QPoint(xStart, 0);
		m_scrollPos = QPoint(m_leftRightScroll->value(), contentWidget()->verticalScrollBar()->value());
		m_rubberbandPixelsPerBar = pixelsPerBar();

		//calculate the song position where the mouse was clicked
		m_rubberbandStartTimePos = TimePos((xStart - m_trackHeadWidth)
											/ pixelsPerBar() * TimePos::ticksPerBar())
											+ m_currentPosition;
		m_rubberBandStartTrackview = 0;
	}
	//the current mouse position within the borders of song editor
	m_mousePos = QPoint(qMax(m_trackHeadWidth, qMin(xEnd, width()))
						, std::numeric_limits<int>::max());
	updateRubberband();
}




void SongEditor::stopSelectRegion()
{
	m_selectRegion = false;
}




void SongEditor::updateRubberband()
{
	if (rubberBandActive())
	{
		int originX = m_origin.x();

		//take care of the zooming
		if (m_rubberbandPixelsPerBar != pixelsPerBar())
		{
			originX = m_trackHeadWidth + (originX - m_trackHeadWidth) * pixelsPerBar() / m_rubberbandPixelsPerBar;
		}

		//take care of the scrollbar position
		int hs = (m_leftRightScroll->value() - m_scrollPos.x()) * pixelsPerBar() / TimePos::ticksPerBar();
		int vs = contentWidget()->verticalScrollBar()->value() - m_scrollPos.y();

		//the adjusted origin point
		QPoint origin = QPoint(qMax(originX - hs, m_trackHeadWidth), m_origin.y() - vs);

		//paint the rubber band rect
		rubberBand()->setGeometry(QRect(origin,
										contentWidget()->mapFromParent(QPoint(m_mousePos.x(), m_mousePos.y()))
										).normalized());

		//the index of the TrackView the mouse is hover
		int rubberBandTrackview = trackIndexFromSelectionPoint(m_mousePos.y());

		//the time position the mouse is hover
		TimePos rubberbandTimePos = TimePos((qMin(m_mousePos.x(), width()) - m_trackHeadWidth)
											  / pixelsPerBar() * TimePos::ticksPerBar())
											  + m_currentPosition;

		//are clips in the rect of selection?
		for (auto &it : findChildren<selectableObject *>())
		{
			auto clip = dynamic_cast<ClipView*>(it);
			if (clip)
			{
				const bool hiddenInCollapsedGroup = clip->getTrackView() != nullptr &&
						clip->getTrackView()->isHidden();
				auto indexOfTrackView = trackViews().indexOf(clip->getTrackView());
				bool isBeetweenRubberbandViews = !hiddenInCollapsedGroup &&
											  indexOfTrackView >= qMin(m_rubberBandStartTrackview, rubberBandTrackview)
											  && indexOfTrackView <= qMax(m_rubberBandStartTrackview, rubberBandTrackview);
				bool isBeetweenRubberbandTimePos = clip->getClip()->endPosition() >= qMin(m_rubberbandStartTimePos, rubberbandTimePos)
											  && clip->getClip()->startPosition() <= qMax(m_rubberbandStartTimePos, rubberbandTimePos);
				it->setSelected(isBeetweenRubberbandViews && isBeetweenRubberbandTimePos);
			}
		}
	}
}




void SongEditor::setEditMode( EditMode mode )
{
	m_mode = mode;
}

void SongEditor::setEditModeDraw()
{
	setEditMode(EditMode::Draw);
}

void SongEditor::setEditModeKnife()
{
	setEditMode(EditMode::Knife);
}

void SongEditor::setEditModeSelect()
{
	setEditMode(EditMode::Select);
}

void SongEditor::toggleProportionalSnap()
{
	m_proportionalSnap = !m_proportionalSnap;
	m_timeLine->setSnapSize(getSnapSize());

	emit proportionalSnapChanged();
}




void SongEditor::keyPressEvent( QKeyEvent * ke )
{
	bool isShiftPressed = ke->modifiers() & Qt::ShiftModifier;
	if( isShiftPressed &&
						( ke->key() == Qt::Key_Insert || ke->key() == Qt::Key_Enter || ke->key() == Qt::Key_Return ) )
	{
		m_song->insertBar();
	}
	else if( isShiftPressed &&
						( ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace ) )
	{
		m_song->removeBar();
	}
	else if( ke->key() == Qt::Key_Left )
	{
		tick_t t = m_song->getPlayPos(Song::PlayMode::Song).getTicks() - TimePos::ticksPerBar();
		if( t >= 0 )
		{
			m_song->setPlayPos( t, Song::PlayMode::Song );
			if (!m_song->isPlaying()) { m_song->setPlayPos(t, Song::PlayMode::None); }
		}
	}
	else if( ke->key() == Qt::Key_Right )
	{
		tick_t t = m_song->getPlayPos(Song::PlayMode::Song).getTicks() + TimePos::ticksPerBar();
		if( t < MaxSongLength )
		{
			m_song->setPlayPos( t, Song::PlayMode::Song );
			if (!m_song->isPlaying()) { m_song->setPlayPos(t, Song::PlayMode::None); }
		}
	}
	else if( ke->key() == Qt::Key_Home )
	{
		m_song->setPlayPos( 0, Song::PlayMode::Song );
		if (!m_song->isPlaying()) { m_song->setPlayPos(0, Song::PlayMode::None); }
	}
	else if( ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace )
	{
		QVector<selectableObject *> so = selectedObjects();
		for (const auto& selectedClip : so)
		{
			auto clipv = dynamic_cast<ClipView*>(selectedClip);
			clipv->remove();
		}
	}
	else if( ke->key() == Qt::Key_A && ke->modifiers() & Qt::ControlModifier )
	{
		selectAllClips( !isShiftPressed );
	}
	else if( ke->key() == Qt::Key_Escape )
	{
		selectAllClips( false );
	}
	else if (ke->key() == Qt::Key_0 && ke->modifiers() & Qt::ControlModifier)
	{
		m_zoomingModel->reset();
	}
	else
	{
		QWidget::keyPressEvent(ke);
	}
}



void SongEditor::adjustLeftRightScoll(int value)
{
	m_leftRightScroll->setValue(m_leftRightScroll->value()
						- value * DEFAULT_PIXELS_PER_BAR / pixelsPerBar());
}


void SongEditor::wheelEvent( QWheelEvent * we )
{
	const auto posX = we->position().toPoint().x();
	if ((we->modifiers() & Qt::ControlModifier) && (posX > m_trackHeadWidth))
	{
		int x = posX - m_trackHeadWidth;
		// tick based on the mouse x-position where the scroll wheel was used
		int tick = x / pixelsPerBar() * TimePos::ticksPerBar();

		// move zoom slider (pixelsPerBar will change automatically)
		int step = we->modifiers() & Qt::ShiftModifier ? 1 : 5;
		// when Alt is pressed, wheelEvent returns delta for x coordinate (mimics horizontal mouse wheel)
		int direction = (we->angleDelta().y() + we->angleDelta().x()) > 0 ? 1 : -1;
		m_zoomingModel->incValue(step * direction);

		// scroll to zooming around cursor's tick
		int newTick = static_cast<int>(x / pixelsPerBar() * TimePos::ticksPerBar());
		m_leftRightScroll->setValue(m_leftRightScroll->value() + tick - newTick);

		// update timeline
		m_timeLine->setPixelsPerBar(pixelsPerBar());
		// and make sure, all Clip's are resized and relocated
		realignTracks();
	}

	// FIXME: Reconsider if determining orientation is necessary in Qt6.
	else if (std::abs(we->angleDelta().x()) > std::abs(we->angleDelta().y())) // scrolling is horizontal
	{
		adjustLeftRightScoll(we->angleDelta().x());
	}
	else if (we->modifiers() & Qt::ShiftModifier)
	{
		adjustLeftRightScoll(we->angleDelta().y());
	}
	else
	{
		we->ignore();
		return;
	}
	we->accept();
}




void SongEditor::mousePressEvent(QMouseEvent *me)
{
	const auto pos = position(me);
	
	if (allowRubberband())
	{
		//we save the position of scrollbars, mouse position and zooming level
		m_scrollPos = QPoint(m_leftRightScroll->value(), contentWidget()->verticalScrollBar()->value());
		m_origin = contentWidget()->mapFromParent(pos);
		m_rubberbandPixelsPerBar = pixelsPerBar();

		//paint the rubberband
		rubberBand()->setEnabled(true);
		rubberBand()->setGeometry(QRect(m_origin, QSize()));
		rubberBand()->show();

		//the trackView(index) and the time position where the mouse was clicked
		m_rubberBandStartTrackview = trackIndexFromSelectionPoint(pos.y());
		m_rubberbandStartTimePos = TimePos((pos.x() - m_trackHeadWidth)
											/ pixelsPerBar() * TimePos::ticksPerBar())
											+ m_currentPosition;
	}
	QWidget::mousePressEvent(me);
}




void SongEditor::mouseMoveEvent(QMouseEvent *me)
{
	m_mousePos = position(me);
	updateRubberband();
	QWidget::mouseMoveEvent(me);
}




void SongEditor::mouseReleaseEvent(QMouseEvent *me)
{
	rubberBand()->hide();
	rubberBand()->setEnabled(false);
	QWidget::mouseReleaseEvent(me);
}




void SongEditor::setMasterVolume( int new_val )
{
	updateMasterVolumeFloat( new_val );

	if (!m_mvsStatus->isVisible() && !m_song->m_loadingProject
					&& m_masterVolumeSlider->showStatus() )
	{
		m_mvsStatus->moveGlobal(m_masterVolumeSlider,
			QPoint( m_masterVolumeSlider->width() + 2, -2 ) );
		m_mvsStatus->setVisibilityTimeOut(1000);
	}
	Engine::audioEngine()->setMasterGain( new_val / 100.0f );
}




void SongEditor::showMasterVolumeFloat( void )
{
	m_mvsStatus->moveGlobal(m_masterVolumeSlider,
			QPoint( m_masterVolumeSlider->width() + 2, -2 ) );
	m_mvsStatus->show();
	updateMasterVolumeFloat( m_song->m_masterVolumeModel.value() );
}




void SongEditor::updateMasterVolumeFloat( int new_val )
{
	m_mvsStatus->setText(tr("Value: %1%").arg(new_val));
}




void SongEditor::hideMasterVolumeFloat( void )
{
	m_mvsStatus->hide();
}




void SongEditor::setMasterPitch( int new_val )
{
	updateMasterPitchFloat( new_val );
	if( m_mpsStatus->isVisible() == false && m_song->m_loadingProject == false
					&& m_masterPitchSlider->showStatus() )
	{
		m_mpsStatus->moveGlobal( m_masterPitchSlider,
			QPoint( m_masterPitchSlider->width() + 2, -2 ) );
		m_mpsStatus->setVisibilityTimeOut( 1000 );
	}
}




void SongEditor::showMasterPitchFloat( void )
{
	m_mpsStatus->moveGlobal( m_masterPitchSlider,
			QPoint( m_masterPitchSlider->width() + 2, -2 ) );
	m_mpsStatus->show();
	updateMasterPitchFloat( m_song->m_masterPitchModel.value() );
}




void SongEditor::updateMasterPitchFloat( int new_val )
{
	m_mpsStatus->setText( tr( "Value: %1 keys").arg( new_val ) );

}




void SongEditor::hideMasterPitchFloat( void )
{
	m_mpsStatus->hide();
}




void SongEditor::updateScrollBar(int len)
{
	m_leftRightScroll->setMaximum(len * TimePos::ticksPerBar());
}




static inline void animateScroll( QScrollBar *scrollBar, int newVal, bool smoothScroll )
{
	if( smoothScroll == false )
	{
		scrollBar->setValue( newVal );
	}
	else
	{
		// do smooth scroll animation using QTimeLine
		auto t = scrollBar->findChild<QTimeLine*>();
		if( t == nullptr )
		{
			t = new QTimeLine( 600, scrollBar );
			t->setFrameRange( scrollBar->value(), newVal );
			t->connect( t, SIGNAL(finished()), SLOT(deleteLater()));

			scrollBar->connect( t, SIGNAL(frameChanged(int)), SLOT(setValue(int)));

			t->start();
		}
		else
		{
			// smooth scrolling is still active, therefore just update the end frame
			t->setEndFrame( newVal );
		}
	}
}




void SongEditor::updatePosition()
{
	const TimePos& t = m_timeLine->timeline()->pos();
	const bool compactTrackButtons = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt();
	const auto widgetWidth = compactTrackButtons ? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT : DEFAULT_SETTINGS_WIDGET_WIDTH;
	const auto trackOpWidth = compactTrackButtons ? TRACK_OP_WIDTH_COMPACT : TRACK_OP_WIDTH;

	if ((m_song->isPlaying() && m_song->m_playMode == Song::PlayMode::Song)
							|| m_scrollBack)
	{
		m_smoothScroll = ConfigManager::inst()->value( "ui", "smoothscroll" ).toInt();
		const int w = width() - widgetWidth
							- trackOpWidth
							- contentWidget()->verticalScrollBar()->width(); // width of right scrollbar
		
		if (m_timeLine->autoScroll() == TimeLineWidget::AutoScrollState::Stepped)
		{
			const auto nextPosition = m_currentPosition + w * TimePos::ticksPerBar() / pixelsPerBar();
			if (t > nextPosition || t < m_currentPosition)
			{
				setContinuousScrollFracPx(0);
				animateScroll(m_leftRightScroll, t.getTicks(), m_smoothScroll);
			}
		}
		else if (m_timeLine->autoScroll() == TimeLineWidget::AutoScrollState::Continuous)
		{
			// Target the extrapolated float playhead; the scrollbar
			// steps by whole ticks and the sub-tick remainder rides
			// as a pixel offset on clip/background positions (see
			// TrackContentWidget::setScrollFracPx), so content motion
			// glides at any zoom instead of stepping whole ticks.
			const double tickFloat = extrapolatedTickPosition(*m_timeLine->timeline(),
				m_song->isPlaying(), m_predictedTicks, m_lastPredictTime,
				m_predictInitialized, m_lastExactTick, m_lastExactChange,
				m_timelineAdvancing);
			const double target = std::max(0.0, tickFloat
				- static_cast<double>(w) * TimePos::ticksPerBar() / pixelsPerBar() / 2.0);
			const int scrollTick = static_cast<int>(std::lround(target));
			setContinuousScrollFracPx(static_cast<int>(std::lround(
				(target - scrollTick) * pixelsPerBar() / TimePos::ticksPerBar())));
			m_leftRightScroll->setValue(scrollTick);
		}
		else
		{
			setContinuousScrollFracPx(0);
		}
		m_scrollBack = false;
	}

	updatePositionLine();
}




void SongEditor::setContinuousScrollFracPx(int px)
{
	m_scrollFracPx = px;
	for (auto* tv : trackViews())
	{
		tv->getTrackContentWidget()->setScrollFracPx(px);
	}
	m_timeLine->setScrollShiftPx(0);
}



void SongEditor::updatePositionLine()
{
	const bool compactTrackButtons = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt();
	const auto widgetWidth = compactTrackButtons ? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT : DEFAULT_SETTINGS_WIDGET_WIDTH;
	const auto trackOpWidth = compactTrackButtons ? TRACK_OP_WIDTH_COMPACT : TRACK_OP_WIDTH;
	const double tickFloat = extrapolatedTickPosition(*m_timeLine->timeline(),
		m_song->isPlaying(), m_predictedTicks, m_lastPredictTime, m_predictInitialized,
		m_lastExactTick, m_lastExactChange, m_timelineAdvancing);
	const int x = m_timeLine->markerXf(tickFloat);
	// Ruler arrow follows this line exactly.
	m_timeLine->setExternalMarkerX(x);
	if( x >= trackOpWidth + widgetWidth -1 )
	{
		m_positionLine->show();
		m_positionLine->move( x-( m_positionLine->width() - 1 ), m_timeLine->height() );
	}
	else
	{
		m_positionLine->hide();
	}

	m_positionLine->setFixedHeight(totalHeightOfTracks());
}




//! Convert zoom slider's value to bar width in pixels
int SongEditor::calculatePixelsPerBar() const
{
	// What we need to raise 2 by to get MIN_PIXELS_PER_BAR and MAX_PIXELS_PER_BAR
	static const double minExp = std::log2(MIN_PIXELS_PER_BAR);
	static const double maxExp = std::log2(MAX_PIXELS_PER_BAR);
	static const double stepsInv = 1 / static_cast<double>(ZOOM_STEPS) * (maxExp - minExp);
	double exponent = m_zoomingModel->value() * stepsInv + minExp;

	double ppb = std::exp2(exponent);

	return static_cast<int>(std::round(ppb));
}




//! Convert bar width in pixels to zoom slider value
int SongEditor::calculateZoomSliderValue(int pixelsPerBar) const
{
	// What we need to raise 2 by to get MIN_PIXELS_PER_BAR and MAX_PIXELS_PER_BAR
	static const double minExp = std::log2(MIN_PIXELS_PER_BAR);
	static const double maxExp = std::log2(MAX_PIXELS_PER_BAR);
	double exponent = std::log2(pixelsPerBar);

	double sliderValue = (exponent - minExp) / (maxExp - minExp) * ZOOM_STEPS;

	return static_cast<int>(std::round(sliderValue));
}




void SongEditor::zoomingChanged()
{
	// Coalesce slider-drag steps: applying a zoom rebuilds every
	// track's background tile and realigns all clips, so doing it
	// per slider event judders badly. Application happens once
	// per vsync tick with the latest value (see ctor connection).
	m_pendingZoomPpb = calculatePixelsPerBar();
	m_zoomDirty = true;
}



void SongEditor::applyZoom(int ppb)
{
	setPixelsPerBar(ppb);

	m_timeLine->setPixelsPerBar(ppb);
	realignTracks();
	updateRubberband();
	m_timeLine->setSnapSize(getSnapSize());

	emit pixelsPerBarChanged(ppb);
}


void SongEditor::selectAllClips( bool select )
{
	QVector<selectableObject *> so = select ? rubberBand()->selectableObjects() : rubberBand()->selectedObjects();
	for( int i = 0; i < so.count(); ++i )
	{
		if (select)
		{
			// Clips in collapsed groups are not on screen; don't select them
			// invisibly.
			auto clip = dynamic_cast<ClipView*>(so.at(i));
			if (clip != nullptr && clip->getTrackView() != nullptr && clip->getTrackView()->isHidden())
			{
				continue;
			}
		}
		so.at(i)->setSelected( select );
	}
}




bool SongEditor::allowRubberband() const
{
	return m_mode == EditMode::Select;
}




bool SongEditor::knifeMode() const
{
	return m_mode == EditMode::Knife;
}




int SongEditor::trackIndexFromSelectionPoint(int yPos)
{
	const TrackView * tv = trackViewAt(yPos - m_timeLine->height());
	return tv ? indexOfTrackView(tv)
			  : yPos < m_timeLine->height() ? 0
											: trackViews().count();
}




int SongEditor::indexOfTrackView(const TrackView *tv)
{
	return static_cast<int>(std::distance(trackViews().begin(),
										  std::find(trackViews().begin(), trackViews().end(), tv)));
}




ComboBoxModel *SongEditor::snappingModel() const
{
	return m_snappingModel;
}




SongEditorWindow::SongEditorWindow(Song* song) :
	Editor(Engine::audioEngine()->audioDev()->supportsCapture(), false),
	m_editor(new SongEditor(song)),
	m_crtlAction( nullptr ),
	m_snapSizeLabel( new QLabel( m_toolBar ) )
{
	setWindowTitle( tr( "Song-Editor" ) );
	setWindowIcon( embed::getIconPixmap( "songeditor" ) );

	setCentralWidget(m_editor);
	setAcceptDrops(true);
	m_toolBar->setAcceptDrops(true);
	connect(m_toolBar, SIGNAL(dragEntered(QDragEnterEvent*)), m_editor, SLOT(dragEnterEvent(QDragEnterEvent*)));
	connect(m_toolBar, SIGNAL(dropped(QDropEvent*)), m_editor, SLOT(dropEvent(QDropEvent*)));

	// Set up buttons
	m_playAction->setToolTip(tr("Play song (Space)"));
	m_recordAction->setToolTip(tr("Record samples from Audio-device"));
	m_recordAccompanyAction->setToolTip(tr("Record samples from Audio-device while playing song or pattern track"));
	m_stopAction->setToolTip(tr( "Stop song (Space)" ));


	// Track actions
	DropToolBar *trackActionsToolBar = addDropToolBarToTop(tr("Track actions"));

	m_addPatternTrackAction = new QAction(embed::getIconPixmap("add_pattern_track"),
									 tr("Add pattern-track"), this);

	m_addSampleTrackAction = new QAction(embed::getIconPixmap("add_sample_track"),
										 tr("Add sample-track"), this);

	m_addAutomationTrackAction = new QAction(embed::getIconPixmap("add_automation"),
											 tr("Add automation-track"), this);

	connect(m_addPatternTrackAction, SIGNAL(triggered()), m_editor->m_song, SLOT(addPatternTrack()));
	connect(m_addSampleTrackAction, SIGNAL(triggered()), m_editor->m_song, SLOT(addSampleTrack()));
	connect(m_addAutomationTrackAction, SIGNAL(triggered()), m_editor->m_song, SLOT(addAutomationTrack()));

	m_groupSelectedTracksAction = new QAction(embed::getIconPixmap("add_folder"),
			tr("Group selected tracks"), this);
	m_groupSelectedTracksAction->setToolTip(tr("Group the selected tracks into a collapsible folder, or Ctrl+click a group header and the tracks to add to that group."));
	m_groupSelectedTracksAction->setEnabled(false);
	connect(m_groupSelectedTracksAction, &QAction::triggered,
			m_editor, &TrackContainerView::groupSelectedTracks);
	connect(m_editor, &TrackContainerView::trackSelectionChanged, this, [this]() {
		const int count = m_editor->selectedTrackCount();
		const int groupCount = m_editor->selectedGroupCount();
		m_groupSelectedTracksAction->setEnabled(m_editor->canGroupSelectedTracks());
		if (groupCount == 1 && count >= 1)
		{
			m_groupSelectedTracksAction->setToolTip(
					tr("Add the %1 selected track(s) to the selected folder.").arg(count));
		}
		else if (groupCount == 0 && count >= 2)
		{
			m_groupSelectedTracksAction->setToolTip(
					tr("Group the %1 selected tracks into a collapsible folder.").arg(count));
		}
		else
		{
			m_groupSelectedTracksAction->setToolTip(
					tr("Group the selected tracks into a collapsible folder, or Ctrl+click a group header and the tracks to add to that group."));
		}
	});

	trackActionsToolBar->addAction( m_addPatternTrackAction );
	trackActionsToolBar->addAction( m_addSampleTrackAction );
	trackActionsToolBar->addAction( m_addAutomationTrackAction );
	trackActionsToolBar->addSeparator();
	trackActionsToolBar->addAction( m_groupSelectedTracksAction );


	// Edit actions
	DropToolBar *editActionsToolBar = addDropToolBarToTop(tr("Edit actions"));

	m_editModeGroup = new ActionGroup(this);
	m_drawModeAction = m_editModeGroup->addAction(embed::getIconPixmap("edit_draw"), tr("Draw mode"));
	m_knifeModeAction = m_editModeGroup->addAction(embed::getIconPixmap("edit_knife"), tr("Knife mode (split clips)"));
	m_selectModeAction = m_editModeGroup->addAction(embed::getIconPixmap("edit_select"), tr("Edit mode (select and move)"));
	m_drawModeAction->setChecked(true);

	connect(m_drawModeAction, SIGNAL(triggered()), m_editor, SLOT(setEditModeDraw()));
	connect(m_knifeModeAction, SIGNAL(triggered()), m_editor, SLOT(setEditModeKnife()));
	connect(m_selectModeAction, SIGNAL(triggered()), m_editor, SLOT(setEditModeSelect()));

	editActionsToolBar->addAction( m_drawModeAction );
	editActionsToolBar->addAction( m_knifeModeAction );
	editActionsToolBar->addAction( m_selectModeAction );

	DropToolBar *timeLineToolBar = addDropToolBarToTop(tr("Timeline controls"));
	m_editor->m_timeLine->addToolButtons(timeLineToolBar);

	DropToolBar *insertActionsToolBar = addDropToolBarToTop(tr("Bar insert controls"));
	m_insertBarAction = new QAction(embed::getIconPixmap("insert_bar"), tr("Insert bar"), this);
	m_removeBarAction = new QAction(embed::getIconPixmap("remove_bar"), tr("Remove bar"), this);
	insertActionsToolBar->addAction( m_insertBarAction );
	insertActionsToolBar->addAction( m_removeBarAction );
	connect(m_insertBarAction, SIGNAL(triggered()), song, SLOT(insertBar()));
	connect(m_removeBarAction, SIGNAL(triggered()), song, SLOT(removeBar()));

	DropToolBar *zoomToolBar = addDropToolBarToTop(tr("Zoom controls"));

	auto zoom_lbl = new QLabel(m_toolBar);
	zoom_lbl->setPixmap( embed::getIconPixmap( "zoom" ) );

	// Set slider zoom
	m_zoomingSlider = new AutomatableSlider(m_toolBar, tr("Zoom"));
	m_zoomingSlider->setModel(m_editor->m_zoomingModel);
	m_zoomingSlider->setOrientation(Qt::Horizontal);
	m_zoomingSlider->setPageStep(1);
	m_zoomingSlider->setFocusPolicy(Qt::NoFocus);
	m_zoomingSlider->setFixedSize(100, 26);
	m_zoomingSlider->setToolTip(tr("Zoom"));
	m_zoomingSlider->setContextMenuPolicy(Qt::NoContextMenu);
	connect(m_editor->m_zoomingModel, SIGNAL(dataChanged()), this, SLOT(updateSnapLabel()));

	zoomToolBar->addWidget( zoom_lbl );
	zoomToolBar->addWidget(m_zoomingSlider);

	DropToolBar *snapToolBar = addDropToolBarToTop(tr("Snap controls"));
	auto snap_lbl = new QLabel(m_toolBar);
	snap_lbl->setPixmap( embed::getIconPixmap( "quantize" ) );

	//Set up quantization/snapping selector
	m_snappingComboBox = new ComboBox( m_toolBar );
	m_snappingComboBox->setFixedSize( 80, ComboBox::DEFAULT_HEIGHT );
	m_snappingComboBox->setModel(m_editor->m_snappingModel);
	m_snappingComboBox->setToolTip(tr("Clip snapping size"));
	connect(m_editor->snappingModel(), SIGNAL(dataChanged()), this, SLOT(updateSnapLabel()));

	m_setProportionalSnapAction = new QAction(embed::getIconPixmap("proportional_snap"),
											 tr("Toggle proportional snap on/off"), this);
	m_setProportionalSnapAction->setCheckable(true);
	m_setProportionalSnapAction->setChecked(false);
	connect(m_setProportionalSnapAction, SIGNAL(triggered()), m_editor, SLOT(toggleProportionalSnap()));
	connect(m_setProportionalSnapAction, SIGNAL(triggered()), this, SLOT(updateSnapLabel()));

	snapToolBar->addWidget( snap_lbl );
	snapToolBar->addWidget( m_snappingComboBox );
	snapToolBar->addSeparator();
	snapToolBar->addAction( m_setProportionalSnapAction );

	snapToolBar->addSeparator();
	snapToolBar->addWidget( m_snapSizeLabel );

	DropToolBar *portraitToolBar = addDropToolBarToTop(tr("Portrait overlay"));
	m_portraitCombo = new QComboBox(m_toolBar);
	m_portraitCombo->setFixedWidth(150);
	m_portraitCombo->setFocusPolicy(Qt::NoFocus);
	m_portraitCombo->setToolTip(tr("Show a voicebank portrait on the track roll. "
			"Pick an instrument track with a voicebank portrait, or Off."));
	portraitToolBar->addWidget(m_portraitCombo);
	connect(m_portraitCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
		InstrumentTrack* chosen = (index > 0 && index - 1 < m_portraitChoices.size())
				? m_portraitChoices.at(index - 1) : nullptr;
		if (m_editor != nullptr)
		{
			m_editor->setPortraitTrack(chosen);
		}
		ConfigManager::inst()->setValue("ui", "songeditorportrait",
				chosen != nullptr ? chosen->name() : QString());
	});
	rebuildPortraitChoices();
	connect(song, &Song::projectLoaded, this, [this]() {
		QTimer::singleShot(0, this, &SongEditorWindow::rebuildPortraitChoices);
	});
	connect(song, &TrackContainer::trackAdded, this, [this](Track*) {
		QTimer::singleShot(0, this, &SongEditorWindow::rebuildPortraitChoices);
	});
	connect(song, &TrackContainer::trackRemoved, this, [this]() {
		QTimer::singleShot(0, this, &SongEditorWindow::rebuildPortraitChoices);
	});

	connect(song, SIGNAL(projectLoaded()), this, SLOT(adjustUiAfterProjectLoad()));
	connect(this, SIGNAL(resized()), m_editor, SLOT(updatePositionLine()));
}

QSize SongEditorWindow::sizeHint() const
{
	return {900, 300};
}

void SongEditorWindow::rebuildPortraitChoices()
{
	if (m_portraitCombo == nullptr || m_editor == nullptr)
	{
		return;
	}
	InstrumentTrack* current = m_editor->portraitTrack();
	const QString wantedName = ConfigManager::inst()->value("ui", "songeditorportrait");
	const QSignalBlocker blocker(m_portraitCombo);
	m_portraitCombo->clear();
	m_portraitChoices.clear();
	m_portraitCombo->addItem(tr("Portrait: Off"));
	QHash<QString, int> nameCounts;
	if (TrackContainer* tc = m_editor->model())
	{
		for (Track* track : tc->tracks())
		{
			auto* it = dynamic_cast<InstrumentTrack*>(track);
			if (it == nullptr || it->instrument() == nullptr)
			{
				continue;
			}
			connect(it, &InstrumentTrack::instrumentChanged, this,
					&SongEditorWindow::rebuildPortraitChoices, Qt::UniqueConnection);
			connect(it, &Track::nameChanged, this,
					&SongEditorWindow::rebuildPortraitChoices, Qt::UniqueConnection);
			Instrument* inst = it->instrument();
			connect(inst, &Model::dataChanged, this,
					&SongEditorWindow::rebuildPortraitChoices, Qt::UniqueConnection);
			QPixmap pm = inst->instrumentPortraitTall();
			if (pm.isNull())
			{
				pm = inst->instrumentPortrait();
			}
			if (pm.isNull())
			{
				continue;
			}
			QString label = it->name();
			const int count = ++nameCounts[label];
			if (count > 1)
			{
				label += QStringLiteral(" (%1)").arg(count);
			}
			QIcon icon(pm.scaled(22, 22, Qt::KeepAspectRatio, Qt::SmoothTransformation));
			m_portraitCombo->addItem(icon, label);
			m_portraitChoices.push_back(it);
		}
	}
	int select = 0;
	if (current != nullptr)
	{
		const int idx = m_portraitChoices.indexOf(current);
		if (idx >= 0)
		{
			select = idx + 1;
		}
	}
	else if (!wantedName.isEmpty())
	{
		for (int i = 0; i < m_portraitChoices.size(); ++i)
		{
			if (m_portraitChoices.at(i) != nullptr && m_portraitChoices.at(i)->name() == wantedName)
			{
				select = i + 1;
				break;
			}
		}
	}
	m_portraitCombo->setCurrentIndex(select);
	m_portraitCombo->setEnabled(!m_portraitChoices.isEmpty());
	InstrumentTrack* chosen = select > 0 ? m_portraitChoices.at(select - 1) : nullptr;
	// Always re-sync, including Off/null: after a project switch the old
	// track pointer is gone, so refresh must clear any cached portrait.
	m_editor->setPortraitTrack(chosen);
}


void SongEditorWindow::updateSnapLabel(){
	if (m_setProportionalSnapAction->isChecked())
	{
		m_snapSizeLabel->setText(QString("Snap: ") + m_editor->getSnapSizeString());
		m_snappingComboBox->setToolTip(tr("Base snapping size"));
	}
	else
	{
		m_snappingComboBox->setToolTip(tr("Clip snapping size"));
		m_snapSizeLabel->clear();
	}
}




void SongEditorWindow::syncEditMode(){
	m_editModeGroup->checkedAction()->trigger();
}




void SongEditorWindow::resizeEvent(QResizeEvent *event)
{
	emit resized();
}


void SongEditorWindow::changeEvent(QEvent *event)
{
	QWidget::changeEvent(event);
	if (event->type() == QEvent::WindowStateChange)
	{
		m_editor->realignTracks();
	}
}


void SongEditorWindow::play()
{
	emit playTriggered();
	if( Engine::getSong()->playMode() != Song::PlayMode::Song )
	{
		Engine::getSong()->playSong();
	}
	else
	{
		Engine::getSong()->togglePause();
	}
}


void SongEditorWindow::record()
{
	m_editor->m_song->record();
	m_editor->m_timeLine->setRecording(true);
	m_editor->m_positionLine->setRecording(true);
}




void SongEditorWindow::recordAccompany()
{
	m_editor->m_song->playAndRecord();
	m_editor->m_timeLine->setRecording(true);
	m_editor->m_positionLine->setRecording(true);
}




void SongEditorWindow::stop()
{
	m_editor->m_song->stop();
	getGUI()->pianoRoll()->stopRecording();
	m_editor->m_timeLine->setRecording(false);
	m_editor->m_positionLine->setRecording(false);
}




void SongEditorWindow::lostFocus()
{
	if( m_crtlAction )
	{
		m_crtlAction->setChecked( true );
		m_crtlAction->trigger();
	}
}




void SongEditorWindow::adjustUiAfterProjectLoad()
{
	// make sure to bring us to front as the song editor is the central
	// widget in a song and when just opening a song in order to listen to
	// it, it's very annoying to manually bring up the song editor each time
	getGUI()->mainWindow()->workspace()->setActiveSubWindow(
			qobject_cast<QMdiSubWindow *>( parentWidget() ) );
	connect( qobject_cast<SubWindow *>( parentWidget() ), SIGNAL(focusLost()), this, SLOT(lostFocus()));
	m_editor->scrolled(0);
}


} // namespace lmms::gui


