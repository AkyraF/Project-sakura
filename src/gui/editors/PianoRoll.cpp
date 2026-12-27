/*
 * PianoRoll.cpp - implementation of piano roll which is used for actual
 *                  writing of melodies
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2008 Andrew Kelley <superjoe30/at/gmail/dot/com>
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

#include "PianoRoll.h"

#include <QSet>

#include <QtMath>  // IWYU pragma: keep
#include <QApplication>
#include <QCheckBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPainterPath>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMargins>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QStyleOption>
#include <QToolButton>

#include <algorithm>
#include <cmath>
#include <utility>

#include "AutomationEditor.h"
#include "ActionGroup.h"
#include "Clipboard.h"
#include "ComboBox.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "DeprecationHelper.h"
#include "DetuningHelper.h"
#include "embed.h"
#include "GuiApplication.h"
#include "FontHelper.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "KeyboardShortcuts.h"
#include "lmms_math.h"
#include "MainWindow.h"
#include "MidiClip.h"
#include "PatternStore.h"
#include "PianoView.h"
#include "PositionLine.h"
#include "SimpleTextFloat.h"
#include "SongEditor.h"
#include "StepRecorderWidget.h"
#include "TextFloat.h"
#include "TimeLineWidget.h"
#include "FileDialog.h"


namespace lmms
{


using timeMap = AutomationClip::timeMap;


namespace gui
{

// some constants...
const int INITIAL_PIANOROLL_WIDTH = 970;
const int INITIAL_PIANOROLL_HEIGHT = 485;

const int SCROLLBAR_SIZE = 12;
const int PIANO_X = 0;

const int WHITE_KEY_WIDTH = 64;
const int BLACK_KEY_WIDTH = 41;

const int DEFAULT_KEY_LINE_HEIGHT = 12;
const int DEFAULT_CELL_WIDTH = 12;


const int NOTE_EDIT_RESIZE_BAR = 6;
const int NOTE_EDIT_MIN_HEIGHT = 50;
const int KEY_AREA_MIN_HEIGHT = DEFAULT_KEY_LINE_HEIGHT * 10;
const int PR_BOTTOM_MARGIN = SCROLLBAR_SIZE;
const int PR_TOP_MARGIN = 18;
const int PR_RIGHT_MARGIN = SCROLLBAR_SIZE;
// Width reserved at the right edge for the UTAU voice-color side panel.
const int UTAU_PANEL_WIDTH = 190;
// Height of the UTAU phoneme lane (labels + envelopes), below pitch lane.
const int PHONEME_LANE_HEIGHT = 56;

static Instrument* phonemeLaneInstrument(const PianoRoll* pr, const MidiClip* clip)
{
	Q_UNUSED(pr);
	if (!clip)
		return nullptr;
	if (auto* track = dynamic_cast<InstrumentTrack*>(clip->getTrack()))
		return track->instrument();
	return nullptr;
}

// --- UTAU pitch-lane evaluation helpers (mirror engine semantics) ----------
double pitchShapeInterp(char shape, double x0, double x1, double y0, double y1, double x)
{
	if (x1 - x0 < 0.001)
		return y1;
	const double t = (x - x0) / (x1 - x0);
	switch (shape)
	{
	case 'i': return y0 + (y1 - y0) * (1.0 - std::cos(t * 3.141592653589793 / 2));
	case 'o': return y0 + (y1 - y0) * std::sin(t * 3.141592653589793 / 2);
	case 'l': return y0 + (y1 - y0) * t;
	default: return y0 + (y1 - y0) * (1.0 - std::cos(t * 3.141592653589793)) / 2;
	}
}

// Pitch-point delta in cents (relative to adjusted tone) at relMs.
double evalPitchPointsCents(const Note* note, const Note* prev, double tMs, double durMs)
{
	struct EP { double xMs, yCents; char shape; };
	QVector<EP> pts;
	pts.reserve(note->pitchPoints().size());
	for (const auto& p : note->pitchPoints())
		pts.push_back({p.xMs, p.y * 10.0, p.shape});
	const int origCount = pts.size();
	const double currAdj = note->key() + note->tuningCents() / 100.0;
	if (!pts.isEmpty() && note->pitchSnapFirst())
	{
		const bool contiguous = prev && prev->endPos().getTicks() == note->pos().getTicks();
		const double prevAdj = prev ? prev->key() + prev->tuningCents() / 100.0 : currAdj;
		pts[0].yCents = contiguous ? (prevAdj - currAdj) * 100.0 : 0.0;
	}
	bool appendedEnd = false;
	if (!pts.isEmpty())
	{
		if (pts.first().xMs > 0)
			pts.prepend({0, pts.first().yCents, 'l'});
		if (pts.last().xMs < durMs)
		{
			pts.append({durMs, pts.last().yCents, 'l'});
			appendedEnd = true;
		}
	}
	if (pts.isEmpty())
		return 0;
	if (tMs <= pts.first().xMs)
		return pts.first().yCents;
	for (int i = 0; i + 1 < pts.size(); ++i)
	{
		if (tMs >= pts[i].xMs && tMs < pts[i + 1].xMs)
		{
			const bool rightAuto = appendedEnd && (i + 1 == pts.size() - 1);
			if (pts[i].shape == 'p' && origCount > 2 && !rightAuto &&
					pts[i].xMs != pts[i + 1].xMs)
			{
				const auto& p_1 = i > 0 ? pts[i - 1] : pts[i];
				const auto& p0 = pts[i];
				const auto& p1 = pts[i + 1];
				const auto& p2 = (i + 2 < pts.size()) ? pts[i + 2] : pts[i + 1];
				const double m0 = (p1.yCents - p_1.yCents) * (p1.xMs - p0.xMs) /
						std::max(1e-9, p1.xMs - p_1.xMs);
				const double m1 = (p2.yCents - p0.yCents) * (p1.xMs - p0.xMs) /
						std::max(1e-9, p2.xMs - p0.xMs);
				const double a = 2 * p0.yCents - 2 * p1.yCents + m0 + m1;
				const double b = -3 * p0.yCents + 3 * p1.yCents - 2 * m0 - m1;
				const double t = (tMs - p0.xMs) / (p1.xMs - p0.xMs);
				return ((a * t + b) * t + m0) * t + p0.yCents;
			}
			return pitchShapeInterp(pts[i].shape, pts[i].xMs, pts[i + 1].xMs,
					pts[i].yCents, pts[i + 1].yCents, tMs);
		}
	}
	return pts.last().yCents;
}

double evalVibratoCentsFor(const Note* note, double tMs, double durMs)
{
	const float length = note->vibLength();
	if (length <= 0 || durMs <= 0)
		return 0;
	const double nStart = 1.0 - length / 100.0;
	const double nIn = length / 100.0 * note->vibIn() / 100.0;
	const double nOut = length / 100.0 * note->vibOut() / 100.0;
	const double nPos = tMs / durMs;
	if (nPos < nStart)
		return 0;
	const double nPeriod = note->vibPeriod() / durMs;
	const double t = (nPos - nStart) / nPeriod + note->vibShift() / 100.0;
	double y = std::sin(2 * 3.141592653589793 * t) * note->vibDepth() +
			(note->vibDepth() / 100.0) * note->vibDrift();
	if (nPos < nStart + nIn)
		y *= (nPos - nStart) / nIn;
	else if (nPos > 1.0 - nOut)
		y *= (1.0 - nPos) / nOut;
	return y;
}


//! Width of area used for resizing (the grip at the end of a note)
constexpr int RESIZE_GRIP_WIDTH = 9;
//! The maximum fraction of the note width that the resize grip is allowed to take up
constexpr float RESIZE_GRIP_MAX_WIDTH_FRACTION = 0.25f;

// width of line for setting volume/panning of note
const int NOTE_EDIT_LINE_WIDTH = 3;

// key where to start
const int INITIAL_START_KEY = Octave::Octave_4 + Key::C;

// number of each note to provide in quantization and note lengths
const int NUM_EVEN_LENGTHS = 6;
const int NUM_TRIPLET_LENGTHS = 5;

// Radius of the automation node circles which appear when pitchbending a note
const int DETUNING_HANDLE_RADIUS = 3;

SimpleTextFloat * PianoRoll::s_textFloat = nullptr;

static std::array<QString, 12> s_noteStrings {
	"C", "C\u266F / D\u266D", "D", "D\u266F / E\u266D", "E", "F", "F\u266F / G\u266D", 
	"G", "G\u266F / A\u266D", "A", "A\u266F / B\u266D", "B"
};

static QString getNoteString(int key)
{
	return s_noteStrings[key % 12] + QString::number(static_cast<int>(FirstOctave + key / KeysPerOctave));
}

// used for drawing of piano
std::array<PianoRoll::KeyType, 12> PianoRoll::prKeyOrder
{
	KeyType::WhiteSmall, KeyType::Black, KeyType::WhiteBig, KeyType::Black,
	KeyType::WhiteSmall, KeyType::WhiteSmall, KeyType::Black, KeyType::WhiteBig,
	KeyType::Black, KeyType::WhiteBig, KeyType::Black, KeyType::WhiteSmall
} ;


const int DEFAULT_PR_PPB = DEFAULT_CELL_WIDTH * DefaultStepsPerBar;

const std::vector<float> PianoRoll::m_zoomLevels =
		{0.125f, 0.25f, 0.5f, 1.0f, 1.5f, 2.0f, 4.0f, 8.0f, 12.0f, 16.0f, 24.0f, 32.0f};

const std::vector<float> PianoRoll::m_zoomYLevels =
		{0.25f, 0.5f, 1.0f, 1.5f, 2.0f, 2.5f, 3.0f, 4.0f, 6.0f, 8.0f};


PianoRoll::PianoRoll() :
	m_noteEditMenu( nullptr ),
	m_semiToneMarkerMenu( nullptr ),
	m_zoomingModel(),
	m_zoomingYModel(),
	m_quantizeModel(),
	m_noteLenModel(),
	m_scaleModel(),
	m_chordModel(),
	m_midiClip( nullptr ),
	m_currentPosition(),
	m_recording( false ),
	m_doAutoQuantization(ConfigManager::inst()->value("midi", "autoquantize").toInt() != 0),
	m_currentNote( nullptr ),
	m_action( Action::None ),
	m_noteEditMode( NoteEditMode::Volume ),
	m_moveBoundaryLeft( 0 ),
	m_moveBoundaryTop( 0 ),
	m_moveBoundaryRight( 0 ),
	m_moveBoundaryBottom( 0 ),
	m_mouseDownKey( 0 ),
	m_mouseDownTick( 0 ),
	m_lastMouseX( 0 ),
	m_lastMouseY( 0 ),
	m_notesEditHeight( 100 ),
	m_userSetNotesEditHeight(100),
	m_ppb( DEFAULT_PR_PPB ),
	m_keyLineHeight(DEFAULT_KEY_LINE_HEIGHT),
	m_whiteKeySmallHeight(qFloor(m_keyLineHeight * 1.5)),
	m_whiteKeyBigHeight(m_keyLineHeight * 2),
	m_blackKeyHeight(m_keyLineHeight),
	m_lenOfNewNotes( TimePos( 0, DefaultTicksPerBar/4 ) ),
	m_lastNoteVolume( DefaultVolume ),
	m_lastNotePanning( DefaultPanning ),
	m_minResizeLen( 0 ),
	m_startKey( INITIAL_START_KEY ),
	m_lastKey( 0 ),
	m_editMode( EditMode::Draw ),
	m_ctrlMode( EditMode::Draw ),
	m_mouseDownRight( false ),
	m_scrollBack( false ),
	m_stepRecorderWidget(this, DEFAULT_PR_PPB, PR_TOP_MARGIN, PR_BOTTOM_MARGIN + m_notesEditHeight, WHITE_KEY_WIDTH, 0),
	m_stepRecorder(*this, m_stepRecorderWidget),
	m_barLineColor( 0, 0, 0 ),
	m_beatLineColor( 0, 0, 0 ),
	m_lineColor( 0, 0, 0 ),
	m_noteModeColor( 0, 0, 0 ),
	m_noteColor( 0, 0, 0 ),
	m_stepNoteColor(0, 0, 0),
	m_currentStepNoteColor(245, 3, 139),
	m_noteTextColor(0, 0, 0),
	m_ghostNoteColor( 0, 0, 0 ),
	m_ghostNoteTextColor( 0, 0, 0 ),
	m_barColor( 0, 0, 0 ),
	m_selectedNoteColor( 0, 0, 0 ),
	m_textColor( 0, 0, 0 ),
	m_textColorLight( 0, 0, 0 ),
	m_textShadow( 0, 0, 0 ),
	m_markedSemitoneColor( 0, 0, 0 ),
	m_knifeCutLineColor(0, 0, 0),
	m_noteOpacity( 255 ),
	m_ghostNoteOpacity( 255 ),
	m_noteBorders( true ),
	m_ghostNoteBorders( true ),
	m_backgroundShade( 0, 0, 0 ),
	m_outOfBoundsShade(0, 0, 0, 128),
	m_whiteKeyWidth(WHITE_KEY_WIDTH),
	m_blackKeyWidth(BLACK_KEY_WIDTH)
{
	// Full-canvas redraw each paintGL: preserve FBO between frames.
	setUpdateBehavior( QOpenGLWidget::PartialUpdate );
	// gui names of edit modes
	m_nemStr.push_back( tr( "Note Velocity" ) );
	m_nemStr.push_back( tr( "Note Panning" ) );
	m_nemStr.push_back( tr( "Pitch Deviation (PITD)" ) );
	m_nemStr.push_back( tr( "Gender (GEN)" ) );
	m_nemStr.push_back( tr( "Breath (BRE)" ) );
	m_nemStr.push_back( tr( "Tension (TEN)" ) );
	m_nemStr.push_back( tr( "Voicing (VOIC)" ) );

	m_noteEditMenu = new QMenu( this );
	m_noteEditMenu->clear();
	for (auto i = std::size_t{0}; i < m_nemStr.size(); ++i)
	{
		auto act = new QAction(m_nemStr.at(i), this);
		connect( act, &QAction::triggered, [this, i](){ changeNoteEditMode(i); } );
		m_noteEditMenu->addAction( act );
	}

	m_semiToneMarkerMenu = new QMenu( this );

	auto markSemitoneAction = new QAction(tr("Mark/unmark current semitone"), this);
	auto markAllOctaveSemitonesAction = new QAction(tr("Mark/unmark all corresponding octave semitones"), this);
	auto markScaleAction = new QAction(tr("Mark current scale"), this);
	auto markChordAction = new QAction(tr("Mark current chord"), this);
	auto unmarkAllAction = new QAction(tr("Unmark all"), this);
	auto copyAllNotesAction = new QAction(tr("Select all notes on this key"), this);

	connect( markSemitoneAction, &QAction::triggered, [this](){ markSemiTone(SemiToneMarkerAction::MarkCurrentSemiTone); });
	connect( markAllOctaveSemitonesAction, &QAction::triggered, [this](){ markSemiTone(SemiToneMarkerAction::MarkAllOctaveSemiTones); });
	connect( markScaleAction, &QAction::triggered, [this](){ markSemiTone(SemiToneMarkerAction::MarkCurrentScale); });
	connect( markChordAction, &QAction::triggered, [this](){ markSemiTone(SemiToneMarkerAction::MarkCurrentChord); });
	connect( unmarkAllAction, &QAction::triggered, [this](){ markSemiTone(SemiToneMarkerAction::UnmarkAll); });
	connect( copyAllNotesAction, &QAction::triggered, [this](){ markSemiTone(SemiToneMarkerAction::CopyAllNotesOnKey); });
	connect(ConfigManager::inst(), &ConfigManager::valueChanged,
		[this](QString const& cls, QString const& attribute, QString const& value)
		{
			if (!(cls == "midi" && attribute == "autoquantize"))
			{
				return;
			}
			this->m_doAutoQuantization = (value.toInt() != 0);
		});

	markScaleAction->setEnabled( false );
	markChordAction->setEnabled( false );

	connect( this, SIGNAL(semiToneMarkerMenuScaleSetEnabled(bool)), markScaleAction, SLOT(setEnabled(bool)));
	connect( this, SIGNAL(semiToneMarkerMenuChordSetEnabled(bool)), markChordAction, SLOT(setEnabled(bool)));

	m_semiToneMarkerMenu->addAction( markSemitoneAction );
	m_semiToneMarkerMenu->addAction( markAllOctaveSemitonesAction );
	m_semiToneMarkerMenu->addAction( markScaleAction );
	m_semiToneMarkerMenu->addAction( markChordAction );
	m_semiToneMarkerMenu->addAction( unmarkAllAction );
	m_semiToneMarkerMenu->addAction( copyAllNotesAction );

	// init text-float
	if( s_textFloat == nullptr )
	{
		s_textFloat = new SimpleTextFloat;
	}

	// add time-line
	m_timeLine = new TimeLineWidget(m_whiteKeyWidth, 0, m_ppb,
		Engine::getSong()->getTimeline(Song::PlayMode::MidiClip),
		m_currentPosition, this
	);
	// Drive playhead/autoscroll from a display-refresh timer reading
	// the latest timeline state (with sub-tick interpolation in
	// updatePositionLinePos) instead of per-audio-period signals,
	// which judder against vsync on high-refresh displays.
	// Driven by MainWindow's vsync-paced periodicUpdate (see
	// MainWindow::startVSyncThread) so playhead/scroll updates are
	// phase-locked to presentation instead of a free-running timer.
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, [this]() {
		if (m_zoomDirty)
		{
			m_zoomDirty = false;
			applyZoomChanged();
		}
		if (m_zoomYDirty)
		{
			m_zoomYDirty = false;
			applyZoomYChanged();
		}
		if (Engine::getSong()->isPlaying())
		{
			updatePosition();
			m_timeLine->update();
		}
	});

	// UTAU lyric strip: inline lyric editing for the current note,
	// visible only when the clip belongs to a UTAU instrument track.
	m_lyricLabel = new QLabel(tr("Lyric:"), this);
	m_lyricLabel->setVisible(false);
	m_lyricEdit = new QLineEdit(this);
	m_lyricEdit->setVisible(false);
	m_lyricEdit->setPlaceholderText(tr("e.g. あ, ka (Enter to apply)"));
	// Selected-note duration readout (UTAU mode), right of the lyric field.
	m_durationLabel = new QLabel(this);
	m_durationLabel->setVisible(false);
	m_durationLabel->setStyleSheet(QStringLiteral("font-weight: bold;"));
	m_durationLabel->setToolTip(tr("Selected note duration (USTX ticks at 480 ppq and milliseconds)"));

	// PITD lane tool buttons (visible in PitchDev mode): Select / Pen / Eraser.
	{
		auto makeToolBtn = [this](const QPixmap& icon, const QString& fallbackText) {
			auto* btn = new QPushButton(this);
			if (!icon.isNull())
			{
				btn->setIcon(QIcon(icon));
				btn->setIconSize(QSize(16, 16));
			}
			else
				btn->setText(fallbackText);
			btn->setCheckable(true);
			btn->setFixedSize(24, 22);
			btn->setVisible(false);
			return btn;
		};
		m_pitdSelectBtn = makeToolBtn(m_toolSelect, QStringLiteral("S"));
		m_pitdPenBtn = makeToolBtn(m_toolDraw, QStringLiteral("P"));
		m_pitdEraseBtn = makeToolBtn(m_toolErase, QStringLiteral("E"));
		m_pitdSelectBtn->setToolTip(tr("Select curve range (drag; Delete clears to default, Ctrl+C/X/V copy/cut/paste)"));
		m_pitdPenBtn->setToolTip(tr("Pen: draw curve (Shift = horizontal, Ctrl+Shift = vertical adjust)"));
		m_pitdEraseBtn->setToolTip(tr("Eraser: reset curve to its default along the path (right-drag always erases)"));
		connect(m_pitdSelectBtn, &QPushButton::clicked, this, [this]() { m_pitdTool = 0; });
		connect(m_pitdPenBtn, &QPushButton::clicked, this, [this]() { m_pitdTool = 1; });
		connect(m_pitdEraseBtn, &QPushButton::clicked, this, [this]() { m_pitdTool = 2; });
	}
	// Only treat the strip as edited when the user actually types/pastes
	// into it. Moving notes or changing the selection must never rewrite
	// (or clear) the lyrics of the notes. The target notes are snapshotted
	// at the first real edit so a later selection change cannot redirect it.
	connect(m_lyricEdit, &QLineEdit::textEdited, this, [this](const QString&) {
		if (m_lyricEditDirty)
			return;
		m_lyricEditDirty = true;
		m_lyricEditTargets.clear();
		if (!m_midiClip)
			return;
		Note* targetNote = panelTargetNote();
		if (!targetNote)
			return;
		const NoteVector selected = getSelectedNotes();
		if (targetNote->selected() && selected.size() > 1)
		{
			m_lyricEditTargets.reserve(static_cast<int>(selected.size()));
			for (Note* n : selected)
			{
				if (n != nullptr)
					m_lyricEditTargets.push_back(n);
			}
		}
		else
		{
			m_lyricEditTargets.push_back(targetNote);
		}
	});
	connect(m_lyricEdit, &QLineEdit::editingFinished, this, [this]() {
		if (!m_lyricEditDirty)
			return;
		const QString text = m_lyricEdit->text().trimmed();
		const QVector<Note*> targets = m_lyricEditTargets;
		m_lyricEditDirty = false;
		m_lyricEditTargets.clear();
		if (!m_midiClip || targets.isEmpty())
			return;
		if (text == m_lyricEditBaseline.trimmed())
			return;
		m_lyricEditBaseline = text;
		const NoteVector& notes = m_midiClip->notes();
		auto isLiveNote = [&notes](const Note* n) {
			return n != nullptr &&
					std::find(notes.begin(), notes.end(), n) != notes.end();
		};
		bool changed = false;
		for (Note* n : targets)
		{
			if (isLiveNote(n) && n->lyric() != text)
			{
				changed = true;
				break;
			}
		}
		if (!changed)
			return;
		m_midiClip->addJournalCheckPoint();
		for (Note* n : targets)
		{
			if (isLiveNote(n))
				n->setLyric(text);
		}
		update();
	});

	// UTAU side panel (voice colors), shown only for UTAU clips.
	m_utauPanel = new QWidget(this);
	{
		auto* panelLayout = new QVBoxLayout(m_utauPanel);
		panelLayout->setContentsMargins(6, 6, 6, 6);
		m_portraitLabel = new QLabel(m_utauPanel);
		m_portraitLabel->setAlignment(Qt::AlignCenter);
		m_portraitLabel->setVisible(false);
		panelLayout->addWidget(m_portraitLabel);
		panelLayout->addWidget(new QLabel(tr("Voice color"), m_utauPanel));
		m_noteColorCombo = new QComboBox(m_utauPanel);
		m_noteColorCombo->setToolTip(tr("Voice color for the selected note(s). "
				"“(inherit track default)” uses the track default color below."));
		panelLayout->addWidget(m_noteColorCombo);
		panelLayout->addWidget(new QLabel(tr("Track default color"), m_utauPanel));
		m_trackColorCombo = new QComboBox(m_utauPanel);
		m_trackColorCombo->setToolTip(tr("Voice color used by notes without an explicit color."));
		panelLayout->addWidget(m_trackColorCombo);
		m_noteColorInfo = new QLabel(m_utauPanel);
		m_noteColorInfo->setWordWrap(true);
		panelLayout->addWidget(m_noteColorInfo);
		// Prominent tone-shift (SHFT) control, mirrored with the
		// SHFT spin in the expressions scroll area below.
		panelLayout->addWidget(new QLabel(tr("Tone shift (semitones)"), m_utauPanel));
		m_toneShiftSpin = new QSpinBox(m_utauPanel);
		m_toneShiftSpin->setRange(-36, 36);
		m_toneShiftSpin->setValue(0);
		m_toneShiftSpin->setToolTip(tr("Tone shift for oto lookup (SHFT, semitones) "
				"for the selected note(s)."));
		panelLayout->addWidget(m_toneShiftSpin);
		connect(m_toneShiftSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
				[this](int v) {
					Note* targetNote = panelTargetNote();
					if (!m_midiClip || !targetNote)
						return;
					m_midiClip->addJournalCheckPoint();
					const NoteVector selected = getSelectedNotes();
					if (targetNote->selected() && selected.size() > 1)
					{
						for (Note* n : selected)
							n->setToneShift(v);
					}
					else
						targetNote->setToneShift(v);
					if (auto* exprSpin = m_exprSpins.value(QStringLiteral("shft")))
					{
						const QSignalBlocker blocker(exprSpin);
						exprSpin->setValue(v);
					}
					update();
				});
		m_renderStatusLabel = new QLabel(m_utauPanel);
		m_renderStatusLabel->setWordWrap(true);
		panelLayout->addWidget(m_renderStatusLabel);
		m_showPhonemeCheck = new QCheckBox(tr("Show phoneme lane"), m_utauPanel);
		m_showPhonemeLane = ConfigManager::inst()->value("ui", "utau_showphoneme", "1").toInt() != 0;
		m_showPhonemeCheck->setChecked(m_showPhonemeLane);
		connect(m_showPhonemeCheck, &QCheckBox::toggled, this, [this](bool on) {
			m_showPhonemeLane = on;
			ConfigManager::inst()->setValue("ui", "utau_showphoneme", on ? "1" : "0");
			update();
		});
		panelLayout->addWidget(m_showPhonemeCheck);
		// ShowPitch toggle lives in the toolbar (Shift+I); just load
		// the persisted state here.
		m_showPitch = ConfigManager::inst()->value("ui", "utau_showpitch", "1").toInt() != 0;

		// Per-note expressions + vibrato (OpenUtau note settings).
		auto* scroll = new QScrollArea(m_utauPanel);
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		auto* scrollWidget = new QWidget(scroll);
		auto* form = new QFormLayout(scrollWidget);
		form->setContentsMargins(0, 4, 0, 4);
		form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
		scroll->setWidget(scrollWidget);
		panelLayout->addWidget(scroll, 1);

		form->addRow(new QLabel(tr("<b>Expressions</b>"), scrollWidget));
		auto addSpin = [this, form, scrollWidget](
				QMap<QString, QSpinBox*>& map, const QString& key,
				const QString& label, int lo, int hi, int def,
				const QString& specialText, const QString& tip) {
			auto* spin = new QSpinBox(scrollWidget);
			spin->setRange(lo, hi);
			spin->setValue(def);
			if (!specialText.isEmpty())
				spin->setSpecialValueText(specialText);
			spin->setToolTip(tip);
			form->addRow(label, spin);
			map.insert(key, spin);
			connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this,
					[this, key](int v) {
						Note* targetNote = panelTargetNote();
						if (!m_midiClip || !targetNote)
							return;
						m_midiClip->addJournalCheckPoint();
						auto apply = [key, v](Note* n) {
							if (key == QStringLiteral("vel")) n->setExprVel((float)v);
							else if (key == QStringLiteral("vol")) n->setExprVol((float)v);
							else if (key == QStringLiteral("atk")) n->setExprAtk((float)v);
							else if (key == QStringLiteral("dec")) n->setExprDec((float)v);
							else if (key == QStringLiteral("norm")) n->setExprNorm((float)v);
							else if (key == QStringLiteral("mod")) n->setExprMod((float)v);
							else if (key == QStringLiteral("modp")) n->setExprModp((float)v);
							else if (key == QStringLiteral("gen")) n->setExprGen(v);
							else if (key == QStringLiteral("bre")) n->setExprBre(v);
							else if (key == QStringLiteral("lpf")) n->setExprLpf(v);
							else if (key == QStringLiteral("shft")) n->setToneShift(v);
							else if (key == QStringLiteral("alt")) n->setAlternate(v);
							else if (key == QStringLiteral("viblen")) n->setVibLength((float)v);
							else if (key == QStringLiteral("vibper")) n->setVibPeriod((float)v);
							else if (key == QStringLiteral("vibdep")) n->setVibDepth((float)v);
							else if (key == QStringLiteral("vibin")) n->setVibIn((float)v);
							else if (key == QStringLiteral("vibout")) n->setVibOut((float)v);
							else if (key == QStringLiteral("vibshift")) n->setVibShift((float)v);
							else if (key == QStringLiteral("vibdrift")) n->setVibDrift((float)v);
							else if (key == QStringLiteral("vibvol")) n->setVibVolLink((float)v);
						};
						const NoteVector selected = getSelectedNotes();
						if (targetNote->selected() && selected.size() > 1)
						{
							for (Note* n : selected)
								apply(n);
						}
						else
							apply(targetNote);
						if (key == QStringLiteral("shft") && m_toneShiftSpin &&
								!m_toneShiftSpin->hasFocus())
						{
							const QSignalBlocker blocker(m_toneShiftSpin);
							m_toneShiftSpin->setValue(v);
						}
						update();
					});
		};
		const QString autoTxt = tr("(auto)");
		addSpin(m_exprSpins, QStringLiteral("vel"), tr("VEL"), -1, 200, -1, autoTxt,
				tr("Consonant stretch + velocity. (auto) = LMMS note volume."));
		addSpin(m_exprSpins, QStringLiteral("vol"), tr("VOL"), -1, 200, -1, autoTxt,
				tr("Gain / envelope level. (auto) = 100."));
		addSpin(m_exprSpins, QStringLiteral("atk"), tr("ATK"), -1, 200, -1, autoTxt,
				tr("Envelope attack %. (auto) = 100."));
		addSpin(m_exprSpins, QStringLiteral("dec"), tr("DEC"), -1, 100, -1, autoTxt,
				tr("Envelope decay %. (auto) = 0."));
		addSpin(m_exprSpins, QStringLiteral("norm"), tr("NORM"), -1, 100, -1, autoTxt,
				tr("flag P (peak normalization). (auto) = 86."));
		addSpin(m_exprSpins, QStringLiteral("mod"), tr("MOD"), 0, 100, 0, QString(),
				tr("Modulation."));
		addSpin(m_exprSpins, QStringLiteral("modp"), tr("MOD+"), 0, 100, 0, QString(),
				tr("MOD+ tone-difference layer from the .frq file."));
		addSpin(m_exprSpins, QStringLiteral("gen"), tr("GEN"), -100, 100, 0, QString(),
				tr("flag g (gender/formant)."));
		addSpin(m_exprSpins, QStringLiteral("bre"), tr("BRE"), 0, 100, 0, QString(),
				tr("flag B (breath)."));
		addSpin(m_exprSpins, QStringLiteral("lpf"), tr("LPF"), 0, 100, 0, QString(),
				tr("flag H (low-pass)."));
		addSpin(m_exprSpins, QStringLiteral("shft"), tr("SHFT"), -36, 36, 0, QString(),
				tr("Tone shift for oto lookup (semitones)."));
		addSpin(m_exprSpins, QStringLiteral("alt"), tr("ALT"), 0, 16, 0, QString(),
				tr("Alternate take suffix (0 = none)."));
		m_directCheck = new QCheckBox(tr("DIR (direct/raw)"), scrollWidget);
		m_directCheck->setToolTip(tr("Play the raw oto slice instead of resynthesizing."));
		form->addRow(m_directCheck);
		connect(m_directCheck, &QCheckBox::toggled, this, [this](bool on) {
			Note* targetNote = panelTargetNote();
			if (!m_midiClip || !targetNote)
				return;
			m_midiClip->addJournalCheckPoint();
			auto apply = [on](Note* n) { n->setDirect(on); };
			const NoteVector selected = getSelectedNotes();
			if (targetNote->selected() && selected.size() > 1)
			{
				for (Note* n : selected)
					apply(n);
			}
			else
				apply(targetNote);
			update();
		});

		form->addRow(new QLabel(tr("<b>Vibrato</b>"), scrollWidget));
		addSpin(m_vibSpins, QStringLiteral("viblen"), tr("Length %"), 0, 100, 0, QString(),
				tr("Vibrato length as % of the note (0 = off)."));
		addSpin(m_vibSpins, QStringLiteral("vibper"), tr("Period ms"), 5, 500, 175, QString(),
				tr("Vibrato period in milliseconds."));
		addSpin(m_vibSpins, QStringLiteral("vibdep"), tr("Depth cent"), 5, 200, 25, QString(),
				tr("Vibrato depth in cents."));
		addSpin(m_vibSpins, QStringLiteral("vibin"), tr("In %"), 0, 100, 10, QString(),
				tr("Vibrato fade-in %."));
		addSpin(m_vibSpins, QStringLiteral("vibout"), tr("Out %"), 0, 100, 10, QString(),
				tr("Vibrato fade-out %."));
		addSpin(m_vibSpins, QStringLiteral("vibshift"), tr("Shift %"), 0, 100, 0, QString(),
				tr("Vibrato phase shift %."));
		addSpin(m_vibSpins, QStringLiteral("vibdrift"), tr("Drift %"), -100, 100, 0, QString(),
				tr("Vibrato center drift %."));
		addSpin(m_vibSpins, QStringLiteral("vibvol"), tr("VolLink %"), -100, 100, 0, QString(),
				tr("Vibrato volume linkage %."));

		auto* resetButton = new QPushButton(tr("Reset expressions + vibrato"), scrollWidget);
		resetButton->setToolTip(tr("Clear all expression and vibrato settings on the selected note(s)."));
		form->addRow(resetButton);
		connect(resetButton, &QPushButton::clicked, this, [this]() {
			Note* targetNote = panelTargetNote();
			if (!m_midiClip || !targetNote)
				return;
			m_midiClip->addJournalCheckPoint();
			auto apply = [](Note* n) {
				n->setExprVel(-1);
				n->setExprVol(-1);
				n->setExprAtk(-1);
				n->setExprDec(-1);
				n->setExprNorm(-1);
				n->setExprMod(0);
				n->setExprModp(0);
				n->setExprGen(0);
				n->setExprBre(0);
				n->setExprLpf(0);
				n->setToneShift(0);
				n->setAlternate(0);
				n->setDirect(false);
				n->setVibLength(0);
				n->setVibPeriod(175);
				n->setVibDepth(25);
				n->setVibIn(10);
				n->setVibOut(10);
				n->setVibShift(0);
				n->setVibDrift(0);
				n->setVibVolLink(0);
			};
			const NoteVector selected = getSelectedNotes();
			if (targetNote->selected() && selected.size() > 1)
			{
				for (Note* n : selected)
					apply(n);
			}
			else
				apply(targetNote);
			update();
		});
	}
	m_utauPanel->setAutoFillBackground(true);
	m_utauPanel->setStyleSheet(QStringLiteral("border-left: 1px solid palette(mid);"));
	m_utauPanel->setVisible(false);
	connect(m_noteColorCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			[this](int index) {
				Note* targetNote = panelTargetNote();
				if (!m_midiClip || !targetNote)
					return;
				m_midiClip->addJournalCheckPoint();
				// Index 0 is "(inherit track default)": clear the explicit
				// color. Any other entry (including "(default)") sets one.
				const NoteVector selected = getSelectedNotes();
				auto apply = [this, index](Note* n) {
					if (index == 0)
						n->clearVoiceColor();
					else
						n->setVoiceColor(m_noteColorCombo->currentData().toString());
				};
				if (targetNote->selected() && selected.size() > 1)
				{
					for (Note* n : selected)
						apply(n);
				}
				else
				{
					apply(targetNote);
				}
				update();
			});
	connect(m_trackColorCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
			[this](int) {
				if (!m_midiClip)
					return;
				if (auto* track = dynamic_cast<InstrumentTrack*>(m_midiClip->getTrack()))
				{
					if (auto* instrument = track->instrument())
						instrument->setDefaultVoiceColor(
								m_trackColorCombo->currentData().toString());
				}
			});

	// white position line follows timeline marker
	m_positionLine = new PositionLine(this, Song::PlayMode::MidiClip);

	connect(Engine::getSong(), &Song::playbackStateChanged, m_positionLine, qOverload<>(&QWidget::update));

	//update timeline when in step-recording mode
	connect( &m_stepRecorderWidget, SIGNAL( positionChanged( const lmms::TimePos& ) ),
			this, SLOT( updatePositionStepRecording( const lmms::TimePos& ) ) );

	// update timeline when in record-accompany mode
	connect(&Engine::getSong()->getTimeline(Song::PlayMode::Song), &Timeline::positionChanged, this, &PianoRoll::updatePositionAccompany);
	// TODO
/*	connect( engine::getSong()->getPlayPos( Song::PlayMode::Pattern ).m_timeLine,
				SIGNAL( positionChanged( const lmms::TimePos& ) ),
			this,
			SLOT( updatePositionAccompany( const lmms::TimePos& ) ) );*/

	removeSelection();

	// init scrollbars
	m_leftRightScroll = new QScrollBar( Qt::Horizontal, this );
	m_leftRightScroll->setSingleStep( 1 );
	connect( m_leftRightScroll, SIGNAL(valueChanged(int)), this,
						SLOT(horScrolled(int)));

	m_topBottomScroll = new QScrollBar( Qt::Vertical, this );
	m_topBottomScroll->setSingleStep( 1 );
	m_topBottomScroll->setPageStep( 20 );
	connect( m_topBottomScroll, SIGNAL(valueChanged(int)), this,
						SLOT(verScrolled(int)));

	// setup zooming-stuff
	for( float const & zoomLevel : m_zoomLevels )
	{
		m_zoomingModel.addItem(QString("%1%").arg(zoomLevel * 100));
	}
	m_zoomingModel.setInitValue(ConfigManager::inst()->value("ui", "pianorollzoom", QString::number(m_zoomingModel.findText("100%"))).toInt());
	zoomingChanged();
	connect( &m_zoomingModel, SIGNAL(dataChanged()),
					this, SLOT(zoomingChanged()));

	// zoom y
	for (float const & zoomLevel : m_zoomYLevels)
	{
		m_zoomingYModel.addItem(QString("%1%").arg(zoomLevel * 100));
	}
	m_zoomingYModel.setInitValue(ConfigManager::inst()->value("ui", "pianorollzoomvertical", QString::number(m_zoomingYModel.findText("100%"))).toInt());
	zoomingYChanged();
	connect(&m_zoomingYModel, SIGNAL(dataChanged()),
					this, SLOT(zoomingYChanged()));

	// Set up quantization model
	m_quantizeModel.addItem( tr( "Note lock" ) );
	for (auto q : Quantizations) {
		m_quantizeModel.addItem(QString("1/%1").arg(q));
	}
	m_quantizeModel.setInitValue(ConfigManager::inst()->value("ui", "pianorollquantization", QString::number(m_quantizeModel.findText("1/16"))).toInt());

	connect( &m_quantizeModel, SIGNAL(dataChanged()),
					this, SLOT(quantizeChanged()));

	// Set up note length model
	m_noteLenModel.addItem( tr( "Last note" ),
					std::make_unique<PixmapLoader>( "edit_draw" ) );
	const auto pixmaps = std::array<std::string, 11>{"whole", "half", "quarter", "eighth",
						"sixteenth", "thirtysecond", "triplethalf",
						"tripletquarter", "tripleteighth",
						"tripletsixteenth", "tripletthirtysecond"};

	for( int i = 0; i < NUM_EVEN_LENGTHS; ++i )
	{
		auto loader = std::make_unique<PixmapLoader>( "note_" + pixmaps[i] );
		m_noteLenModel.addItem( "1/" + QString::number( 1 << i ), std::move(loader) );
	}
	for( int i = 0; i < NUM_TRIPLET_LENGTHS; ++i )
	{
		auto loader = std::make_unique<PixmapLoader>( "note_" + pixmaps[i+NUM_EVEN_LENGTHS] );
		m_noteLenModel.addItem( "1/" + QString::number( (1 << i) * 3 ), std::move(loader) );
	}
	m_noteLenModel.setInitValue(ConfigManager::inst()->value("ui", "pianorollnotelength", "0").toInt());

	// Note length change can cause a redraw if Q is set to lock
	connect( &m_noteLenModel, SIGNAL(dataChanged()),
					this, SLOT(noteLengthChanged()));

	// Set up key selection dropdown
	m_keyModel.addItem(tr("No key"));
	// Use piano roll note strings for key dropdown
	for (const auto& noteString : s_noteStrings)
	{
		m_keyModel.addItem(noteString);
	}
	m_keyModel.setValue(0); // start with "No key"
	connect(&m_keyModel, &ComboBoxModel::dataChanged, this, &PianoRoll::keyChanged);

	// Set up scale model
	const InstrumentFunctionNoteStacking::ChordTable& chord_table =
			InstrumentFunctionNoteStacking::ChordTable::getInstance();

	m_scaleModel.addItem( tr("No scale") );
	for (const InstrumentFunctionNoteStacking::Chord& chord : chord_table.chords())
	{
		if( chord.isScale() )
		{
			m_scaleModel.addItem( chord.getName() );
		}
	}

	m_scaleModel.setValue( 0 );
	// connect scale change to key change so it auto-highlights with scale as well
	connect(&m_scaleModel, &ComboBoxModel::dataChanged, this, &PianoRoll::keyChanged);
	// change can update m_semiToneMarkerMenu
	connect( &m_scaleModel, SIGNAL(dataChanged()),
						this, SLOT(updateSemiToneMarkerMenu()));

	// Set up chord model
	m_chordModel.addItem( tr("No chord") );
	for (const InstrumentFunctionNoteStacking::Chord& chord : chord_table.chords())
	{
		if( ! chord.isScale() )
		{
			m_chordModel.addItem( chord.getName() );
		}
	}

	m_chordModel.setValue( 0 );

	// change can update m_semiToneMarkerMenu
	connect( &m_chordModel, SIGNAL(dataChanged()),
					this, SLOT(updateSemiToneMarkerMenu()));

	setFocusPolicy( Qt::StrongFocus );
	setFocus();
	setMouseTracking( true );

	connect( &m_scaleModel, SIGNAL(dataChanged()),
					this, SLOT(updateSemiToneMarkerMenu()));

	connect( Engine::getSong(), SIGNAL(timeSignatureChanged(int,int)),
						this, SLOT(update()));

	//connection for selection from timeline
	connect( m_timeLine, SIGNAL(regionSelectedFromPixels(int,int)),
			this, SLOT(selectRegionFromPixels(int,int)));

	// Set up snap model
	m_snapModel.addItem(tr("Nudge"));
	m_snapModel.addItem(tr("Snap"));
	m_snapModel.setInitValue(ConfigManager::inst()->value("ui", "pianorollsnap", "0").toInt());
	changeSnapMode();
	connect(&m_snapModel, SIGNAL(dataChanged()),
		this, SLOT(changeSnapMode()));

	m_stepRecorder.initialize();

	// trigger a redraw if keymap definitions change (different keys may become disabled)
	connect(Engine::getSong(), SIGNAL(keymapListChanged(int)), this, SLOT(update()));
}


PianoRoll::~PianoRoll()
{
	ConfigManager::inst()->setValue("ui", "pianorollzoom", QString::number(m_zoomingModel.value()));
	ConfigManager::inst()->setValue("ui", "pianorollzoomvertical", QString::number(m_zoomingYModel.value()));
	ConfigManager::inst()->setValue("ui", "pianorollquantization", QString::number(m_quantizeModel.value()));
	ConfigManager::inst()->setValue("ui", "pianorollnotelength", QString::number(m_noteLenModel.value()));
	ConfigManager::inst()->setValue("ui", "pianorollsnap", QString::number(m_snapModel.value()));
}


void PianoRoll::reset()
{
	m_lastNoteVolume = DefaultVolume;
	m_lastNotePanning = DefaultPanning;
	clearGhostClip();
}

void PianoRoll::showTextFloat(const QString &text, const QPoint &pos, int timeout)
{
	s_textFloat->setText( text );
	// show the float, offset slightly so as to not obscure anything
	s_textFloat->moveGlobal( this, pos + QPoint(4, 16) );
	s_textFloat->showWithTimeout(timeout);
}


void PianoRoll::showVolTextFloat(volume_t vol, const QPoint &pos, int timeout)
{
	//! \todo display velocity for MIDI-based instruments
	// possibly dBFS values too? not sure if it makes sense for note volumes...
	showTextFloat( tr("Velocity: %1%").arg( vol ), pos, timeout );
}


void PianoRoll::showPanTextFloat(panning_t pan, const QPoint &pos, int timeout)
{
	QString text;
	if( pan < 0 )
	{
		text = tr("Panning: %1% left").arg( qAbs( pan ) );
	}
	else if( pan > 0 )
	{
		text = tr("Panning: %1% right").arg( qAbs( pan ) );
	}
	else
	{
		text = tr("Panning: center");
	}
	showTextFloat( text, pos, timeout );
}



void PianoRoll::changeNoteEditMode( int i )
{
	m_noteEditMode = (NoteEditMode) i;
	repaint();
}


void PianoRoll::markSemiTone(SemiToneMarkerAction i, bool fromMenu)
{
	const int key = fromMenu
		? m_pianoKeySelected
		: m_keyModel.value() - 1;
	const InstrumentFunctionNoteStacking::Chord * chord = nullptr;

	// if "No key" is selected, key is -1, unmark all semitones
	// or if scale changed from toolbar to "No scale", unmark all semitones
	if (!fromMenu && (key < 0 || m_scaleModel.value() == 0)) { i = SemiToneMarkerAction::UnmarkAll; }

	switch(i)
	{
		case SemiToneMarkerAction::UnmarkAll:
			m_markedSemiTones.clear();
			break;
		case SemiToneMarkerAction::MarkCurrentSemiTone:
		{
			QList<int>::iterator it = std::find( m_markedSemiTones.begin(), m_markedSemiTones.end(), key );
			if( it != m_markedSemiTones.end() )
			{
				m_markedSemiTones.erase( it );
			}
			else
			{
				m_markedSemiTones.push_back( key );
			}
			break;
		}
		case SemiToneMarkerAction::MarkAllOctaveSemiTones:
		{
			QList<int> aok = getAllOctavesForKey(key);

			if ( m_markedSemiTones.contains(key) )
			{
				// lets erase all of the ones that match this by octave
				QList<int>::iterator i;
				for (int octave : aok)
				{
					i = std::find(m_markedSemiTones.begin(), m_markedSemiTones.end(), octave);
					if (i != m_markedSemiTones.end())
					{
						m_markedSemiTones.erase(i);
					}
				}
			}
			else
			{
				// we should add all of the ones that match this by octave
				m_markedSemiTones.append(aok);
			}

			break;
		}
		case SemiToneMarkerAction::MarkCurrentScale:
			chord = & InstrumentFunctionNoteStacking::ChordTable::getInstance()
					.getScaleByName( m_scaleModel.currentText() );
		case SemiToneMarkerAction::MarkCurrentChord:
		{
			if( ! chord )
			{
				chord = & InstrumentFunctionNoteStacking::ChordTable::getInstance()
						.getChordByName( m_chordModel.currentText() );
			}

			if( chord->isEmpty() )
			{
				break;
			}
			else if( chord->isScale() )
			{
				m_markedSemiTones.clear();
			}

			const int first = chord->isScale() ? 0 : key;
			const int last = chord->isScale() ? NumKeys : key + chord->last();
			const int cap = (chord->isScale() || chord->last() == 0) ? trackOctaveSize() : chord->last();

			for( int i = first; i <= last; i++ )
			{
			  if( chord->hasSemiTone( ( i + cap - ( key % cap ) ) % cap ) )
				{
					m_markedSemiTones.push_back( i );
				}
			}
			break;
		}
		case SemiToneMarkerAction::CopyAllNotesOnKey:
		{
			selectNotesOnKey();
			break;
		}
		default:
			;
	}

	std::sort( m_markedSemiTones.begin(), m_markedSemiTones.end(), std::greater<int>() );
	QList<int>::iterator new_end = std::unique( m_markedSemiTones.begin(), m_markedSemiTones.end() );
	m_markedSemiTones.erase( new_end, m_markedSemiTones.end() );
	// until we move the mouse the window won't update, force redraw
	update();
}


void PianoRoll::setGhostMidiClip( MidiClip* newMidiClip )
{
	if( newMidiClip != nullptr )
	{
		setGhostMidiClips( QVector<MidiClip*>{ newMidiClip } );
	}
	else
	{
		setGhostMidiClips( QVector<MidiClip*>() );
	}
}


void PianoRoll::setGhostMidiClips( const QVector<MidiClip*>& newMidiClips )
{
	// Copies the notes of one or more clips (normally several sections of
	// one reference track) into the ghost layer. Positions are stored in
	// absolute song ticks so paintEvent() can align them with the open clip.
	for( Note *note : m_ghostNotes )
	{
		delete note;
	}
	m_ghostNotes.clear();
	for( MidiClip* clip : newMidiClips )
	{
		if( clip == nullptr )
		{
			continue;
		}
		const int clipStart = clip->startPosition().getTicks() +
			clip->startTimeOffset().getTicks();
		for( Note *note : clip->notes() )
		{
			const int absPos = clipStart + note->pos().getTicks();
			auto new_note = new Note( note->length(), TimePos( absPos ), note->key() );
			m_ghostNotes.push_back( new_note );
		}
	}
	if( !m_ghostNotes.empty() )
	{
		emit ghostClipSet( true );
	}
	update();
}


void PianoRoll::loadGhostNotes( const QDomElement & de )
{
	// Load ghost notes from DOM element.
	for( Note *note : m_ghostNotes )
	{
		delete note;
	}
	m_ghostNotes.clear();
	if( de.isElement() )
	{
		// Current format stores absolute song ticks. Older files stored
		// clip-local ticks, optionally with a "start" attribute added by
		// an earlier version; convert those to absolute ticks on load.
		const bool absolute = de.hasAttribute( "absolute" );
		const int legacyStart = de.attribute( "start", "0" ).toInt();
		QDomNode node = de.firstChild();
		while( !node.isNull() )
		{
			auto n = new Note;
			n->restoreState( node.toElement() );
			n->setVolume(DefaultVolume);
			if( !absolute )
			{
				n->setPos( TimePos( n->pos().getTicks() + legacyStart ) );
			}
			m_ghostNotes.push_back( n );
			node = node.nextSibling();
		}
		emit ghostClipSet( true );
	}
}


void PianoRoll::clearGhostClip()
{
	setGhostMidiClip( nullptr );
	emit ghostClipSet( false );
	update();
}


void PianoRoll::glueNotes()
{
	if (hasValidMidiClip())
	{
		NoteVector selectedNotes = getSelectedNotes();
		if (selectedNotes.empty())
		{
			selectedNotes = m_midiClip->notes();
		}

		// Make undo possible
		m_midiClip->addJournalCheckPoint();

		// Sort notes on key and then pos.
		std::sort(selectedNotes.begin(), selectedNotes.end(),
			[](const Note * note, const Note * compareNote) -> bool
			{
				if (note->key() == compareNote->key())
				{
					return note->pos() < compareNote->pos();
				}
				return note->key() < compareNote->key();
			});

		QList<Note *> noteToRemove;

		NoteVector::iterator note = selectedNotes.begin();
		auto nextNote = note+1;
		NoteVector::iterator end = selectedNotes.end();

		while (note != end && nextNote != end)
		{
			// key and position match for glue. The notes are already
			// sorted so we don't need to test that nextNote is the same
			// position or next in sequence.
			if ((*note)->key() == (*nextNote)->key()
				&& (*nextNote)->pos() <= (*note)->pos()
				+ qMax(TimePos(0), (*note)->length()))
			{
				(*note)->setLength(qMax((*note)->length(),
					TimePos((*nextNote)->endPos() - (*note)->pos())));
				noteToRemove.push_back(*nextNote);
				++nextNote;
			}
			// key or position doesn't match
			else
			{
				note = nextNote;
				nextNote = note+1;
			}
		}

		// Remove old notes
		for (int i = 0; i < noteToRemove.count(); ++i)
		{
			m_midiClip->removeNote(noteToRemove[i]);
		}

		update();
	}
}

void PianoRoll::fitNoteLengths(bool fill)
{
	if (!hasValidMidiClip()) { return; }
	m_midiClip->addJournalCheckPoint();
	m_midiClip->rearrangeAllNotes();

	// Reference notes
	const NoteVector& refNotes = m_midiClip->notes();

	// Notes to edit
	NoteVector notes = getSelectedNotes();
	if (notes.empty())
	{
		notes = refNotes;
	}
	else if (!fill)
	{
		std::sort(notes.begin(), notes.end(), Note::lessThan);
	}
	if (fill)
	{
		std::sort(notes.begin(), notes.end(), [](Note* n1, Note* n2) { return n1->endPos() < n2->endPos(); });
	}

	int length;
	auto ref = refNotes.begin();
	for (Note* note : notes)
	{
		// Fast forward to next reference note
		while (ref != refNotes.end() && (fill ? (*ref)->pos() < note->endPos() : (*ref)->pos() <= note->pos()))
		{
			ref++;
		}
		if (ref == refNotes.end())
		{
			if (!fill) { break; }
			// Last notes stretch to end of last bar
			length = notes.back()->endPos().nextFullBar() * TimePos::ticksPerBar() - note->pos();
		}
		else
		{
			length = (*ref)->pos() - note->pos();
		}
		if (fill ? note->length() < length : note->length() > length)
		{
			note->setLength(length);
		}
	}

	update();
	getGUI()->songEditor()->update();
	Engine::getSong()->setModified();
}


void PianoRoll::constrainNoteLengths(bool constrainMax)
{
	if (!hasValidMidiClip()) { return; }
	m_midiClip->addJournalCheckPoint();

	const NoteVector selectedNotes = getSelectedNotes();
	const auto& notes = selectedNotes.empty() ? m_midiClip->notes() : selectedNotes;

	TimePos bound = m_lenOfNewNotes; // will be length of last note
	for (auto note : notes)
	{
		if (constrainMax ? note->length() > bound : note->length() < bound)
		{
			note->setLength(bound);
		}
	}

	update();
	getGUI()->songEditor()->update();
	Engine::getSong()->setModified();
}

void PianoRoll::reverseNotes()
{
	if (!hasValidMidiClip()) { return; }

	const NoteVector selectedNotes = getSelectedNotes();
	const auto& notes = selectedNotes.empty() ? m_midiClip->notes() : selectedNotes;

	m_midiClip->reverseNotes(notes);

	update();
	getGUI()->songEditor()->update();
	Engine::getSong()->setModified();
}


void PianoRoll::loadMarkedSemiTones(const QDomElement & de)
{
	// clear marked semitones to prevent leftover marks
	m_markedSemiTones.clear();
	if (de.isElement())
	{
		QDomNode node = de.firstChild();
		while (!node.isNull())
		{
			bool ok;
			int key = node.toElement().attribute(
				QString("key"), QString("-1")).toInt(&ok, 10);
			if (ok && key >= 0)
			{
				m_markedSemiTones.append(key);
			}
			node = node.nextSibling();
		}
	}
	// from markSemiTone, required otherwise marks will not show
	std::sort(m_markedSemiTones.begin(), m_markedSemiTones.end(), std::greater<int>());
	QList<int>::iterator new_end = std::unique(m_markedSemiTones.begin(), m_markedSemiTones.end());
	m_markedSemiTones.erase(new_end, m_markedSemiTones.end());
}


void PianoRoll::setCurrentMidiClip( MidiClip* newMidiClip, int focusLocalTick )
{
	if( hasValidMidiClip() )
	{
		m_midiClip->instrumentTrack()->pianoModel()->disconnect(this);
		m_midiClip->instrumentTrack()->firstKeyModel()->disconnect(this);
		m_midiClip->instrumentTrack()->lastKeyModel()->disconnect(this);
		m_midiClip->instrumentTrack()->microtuner()->keymapModel()->disconnect(this);
		m_midiClip->instrumentTrack()->microtuner()->keyRangeImportModel()->disconnect(this);
		m_midiClip->instrumentTrack()->disconnect( this );
		m_midiClip->disconnect(this);
	}

	// force the song-editor to stop playing if it played a MIDI clip before
	if (Engine::getSong()->playMode() == Song::PlayMode::MidiClip)
	{
		Engine::getSong()->playMidiClip( nullptr );
	}

	if(m_stepRecorder.isRecording())
	{
		m_stepRecorder.stop();
	}

	// set new data
	m_midiClip = newMidiClip;
	m_currentPosition = 0;
	m_currentNote = nullptr;
	m_startKey = INITIAL_START_KEY;

	// UTAU clips open with the bottom lane on PITD (velocity/panning
	// remain one right-click toggle away in the same lane).
	if (isUtauClip())
	{
		changeNoteEditMode(static_cast<int>(NoteEditMode::PitchDev));

		// Migrate pre-existing notes to the current pitch-point
		// system (OU CreateNote defaults): notes with no pitch data
		// get the default portamento pair (-40ms/+40ms, snap-first);
		// single-point notes get the missing counterpart. Idempotent:
		// notes with >= 2 points are untouched. Journaled per clip.
		if (auto* track = dynamic_cast<InstrumentTrack*>(m_midiClip->getTrack()))
		{
			Instrument* inst = track->instrument();
			auto hasDetuningData = [](const Note* n) {
				return n->detuning() && n->detuning()->automationClip() &&
						!n->detuning()->automationClip()->getTimeMap().isEmpty();
			};
			for (Clip* c : track->getClips())
			{
				auto* clip = dynamic_cast<MidiClip*>(c);
				if (!clip)
					continue;
				bool needsMigration = false;
				for (const Note* n : clip->notes())
					if (n->pitchPoints().size() < 2 || hasDetuningData(n))
					{
						needsMigration = true;
						break;
					}
				if (!needsMigration)
					continue;
				clip->addJournalCheckPoint();
				const int clipBaseTick = clip->startPosition().getTicks();
				for (Note* n : clip->notes())
				{
					// Old system -> new system: detuning automation
					// (baked pitch/vibrato/PITD from older imports)
					// becomes pitch points, then the detuning clip is
					// cleared so the bend draws/evaluates only as
					// pitch points (no double-count).
					if (hasDetuningData(n))
					{
						auto* dclip = n->detuning()->automationClip();
						if (n->pitchPoints().isEmpty())
						{
							const double msPerTickM = pitchMsPerTick();
							const double durMsM = std::max(0.0,
									(double)n->length().getTicks() * msPerTickM);
							QVector<QPair<double, double>> samples;
							for (auto it = dclip->getTimeMap().constBegin();
									it != dclip->getTimeMap().constEnd(); ++it)
							{
								const double xMs = it.key() * msPerTickM;
								double cents = it.value().getInValue() * 100.0;
								cents -= n->tuningCents();
								cents -= evalVibratoCentsFor(n,
										std::clamp(xMs, 0.0, durMsM), durMsM);
								if (inst)
									cents -= inst->pitchDeviationAt(
											clipBaseTick + n->pos().getTicks() + it.key());
								samples.push_back({xMs, cents});
							}
							// Ramer-Douglas-Peucker simplification
							// (tolerance 4 cents) over the dense
							// baked samples.
							QVector<QPair<double, double>> simplified;
							if (!samples.isEmpty())
							{
								QVector<char> keep(samples.size(), 0);
								keep.first() = 1;
								keep.last() = 1;
								QVector<QPair<int, int>> stack;
								stack.push_back({0, (int)samples.size() - 1});
								while (!stack.isEmpty())
								{
									const auto [a, b] = stack.takeLast();
									if (b <= a + 1)
										continue;
									double maxDist = 4.0;
									int maxIdx = -1;
									for (int i = a + 1; i < b; ++i)
									{
										const double span = samples[b].first - samples[a].first;
										const double tt = span > 0
												? (samples[i].first - samples[a].first) / span : 0;
										const double interp = samples[a].second +
												(samples[b].second - samples[a].second) * tt;
										const double dist = std::abs(samples[i].second - interp);
										if (dist > maxDist)
										{
											maxDist = dist;
											maxIdx = i;
										}
									}
									if (maxIdx > 0)
									{
										keep[maxIdx] = 1;
										stack.push_back({a, maxIdx});
										stack.push_back({maxIdx, b});
									}
								}
								for (int i = 0; i < samples.size(); ++i)
									if (keep[i])
										simplified.push_back(samples[i]);
							}
							QVector<Note::PitchPoint> pts;
							for (const auto& sp : simplified)
								pts.push_back({(float)sp.first,
										(float)(sp.second / 10.0), 's'});
							if (pts.size() >= 2)
							{
								n->setPitchPoints(pts);
								n->setPitchSnapFirst(false);
							}
						}
						dclip->clear();
					}
					if (n->pitchPoints().isEmpty())
					{
						n->setPitchPoints({
								{-40.0f, 0.0f, 's'}, {40.0f, 0.0f, 's'}});
						n->setPitchSnapFirst(true);
					}
					else if (n->pitchPoints().size() == 1)
					{
						auto pts = n->pitchPoints();
						const float x = pts.first().xMs;
						const Note::PitchPoint counterpart{
								x < 40.0f ? 40.0f : -40.0f, 0.0f, 's'};
						pts.push_back(counterpart);
						std::stable_sort(pts.begin(), pts.end(),
								[](const Note::PitchPoint& a, const Note::PitchPoint& b) {
									return a.xMs < b.xMs;
								});
						n->setPitchPoints(pts);
					}
				}
				clip->dataChanged();
			}
		}
	}

	m_stepRecorder.setCurrentMidiClip(newMidiClip);

	if( ! hasValidMidiClip() )
	{
		//resizeEvent( NULL );

		update();
		emit currentMidiClipChanged();
		return;
	}

	// Scroll horizontally to the start of the clip, minus a bar for aesthetics.
	m_leftRightScroll->setValue(std::max(0, -m_midiClip->startTimeOffset() - TimePos::ticksPerBar()));

	// determine the central key so that we can scroll to it
	int central_key = 0;
	int total_notes = 0;
	for( const Note *note : m_midiClip->notes() )
	{
		if( note->length() > 0 )
		{
			central_key += note->key();
			++total_notes;
		}
	}

	if (total_notes > 0)
	{
		central_key = central_key / total_notes - (NumKeys - m_totalKeysToScroll) / 2;
		m_startKey = qBound(0, central_key, NumKeys);
	}

	// Make sure the playhead position isn't out of the clip bounds.
	m_timeLine->timeline()->setTicks(std::clamp(
		m_timeLine->timeline()->ticks(),
		std::max(0, -m_midiClip->startTimeOffset()),
		m_midiClip->length() - m_midiClip->startTimeOffset()
	));

	// resizeEvent() does the rest for us (scrolling, range-checking
	// of start-notes and so on...)
	resizeEvent( nullptr );

	// Click-to-section: open scrolled to the clicked area of the clip
	// (passed from the song-editor double-click), playhead there and
	// vertically centered on the note at that tick.
	if (focusLocalTick >= 0)
	{
		const int focus = std::clamp(focusLocalTick, 0,
				std::max(0, (int)m_midiClip->length()));
		m_timeLine->timeline()->setTicks(std::clamp(focus,
				std::max(0, -m_midiClip->startTimeOffset()),
				std::max(0, (int)m_midiClip->length() - m_midiClip->startTimeOffset())));
		const int visibleTicks = std::max(1,
				(noteEditRight() - noteEditLeft()) * TimePos::ticksPerBar() / std::max(1, m_ppb));
		// The scrollbar range is normally set during paint; set it
		// explicitly first or setValue clamps against the previous
		// clip's (or a zero) maximum and the jump is lost. Assign
		// m_currentPosition directly too, in case the value is
		// unchanged and no scroll signal fires.
		m_leftRightScroll->setRange(0,
				std::max(0, (int)m_midiClip->length() - m_midiClip->startTimeOffset()));
		const int scrollTarget = std::max(0, focus - visibleTicks / 3);
		m_currentPosition = scrollTarget;
		m_leftRightScroll->setValue(scrollTarget);
		const Note* focusNote = nullptr;
		for (const Note* note : m_midiClip->notes())
		{
			if (note->length() > 0 && note->pos().getTicks() + note->length() > focus)
			{
				focusNote = note;
				break;
			}
		}
		if (!focusNote && !m_midiClip->notes().empty())
			focusNote = m_midiClip->notes().back();
		if (focusNote)
		{
			m_startKey = qBound(0,
					focusNote->key() - (NumKeys - m_totalKeysToScroll) / 2, NumKeys);
			m_topBottomScroll->setValue(m_totalKeysToScroll - m_startKey);
		}
		updatePositionLinePos();
		update();
	}

	// make sure to always get informed about the MIDI clip being destroyed
	connect( m_midiClip, SIGNAL(destroyedMidiClip(lmms::MidiClip*)), this, SLOT(hideMidiClip(lmms::MidiClip*)));

	connect( m_midiClip->instrumentTrack(), SIGNAL( midiNoteOn( const lmms::Note& ) ), this, SLOT( startRecordNote( const lmms::Note& ) ) );
	connect( m_midiClip->instrumentTrack(), SIGNAL( midiNoteOff( const lmms::Note& ) ), this, SLOT( finishRecordNote( const lmms::Note& ) ) );
	connect( m_midiClip, SIGNAL(dataChanged()), this, SLOT(update()));
	connect( m_midiClip->instrumentTrack()->pianoModel(), SIGNAL(dataChanged()), this, SLOT(update()));

	connect(m_midiClip->instrumentTrack()->firstKeyModel(), SIGNAL(dataChanged()), this, SLOT(update()));
	connect(m_midiClip->instrumentTrack()->lastKeyModel(), SIGNAL(dataChanged()), this, SLOT(update()));
	connect(m_midiClip->instrumentTrack()->microtuner()->keymapModel(), SIGNAL(dataChanged()), this, SLOT(update()));
	connect(m_midiClip->instrumentTrack()->microtuner()->keyRangeImportModel(), SIGNAL(dataChanged()),
		this, SLOT(update()));
	connect(m_midiClip, &MidiClip::lengthChanged, this, qOverload<>(&QWidget::update));

	update();
	emit currentMidiClipChanged();
}



void PianoRoll::hideMidiClip( MidiClip* clip )
{
	if( m_midiClip == clip )
	{
		setCurrentMidiClip( nullptr );
	}
}


int PianoRoll::trackOctaveSize() const
{
	if (!m_midiClip) { return KeysPerOctave; }
	auto ut = m_midiClip->instrumentTrack()->microtuner();
	return ut->enabled() ? ut->octaveSize() : KeysPerOctave;
}


void PianoRoll::selectRegionFromPixels( int xStart, int xEnd )
{

	xStart -= m_whiteKeyWidth;
	xEnd -= m_whiteKeyWidth;

	// select an area of notes
	int posTicks = xStart * TimePos::ticksPerBar() / m_ppb +
					m_currentPosition;
	int keyNum = 0;
	m_selectStartTick = posTicks;
	m_selectedTick = 0;
	m_selectStartKey = keyNum;
	m_selectedKeys = 1;
	// change size of selection

	// get tick in which the cursor is posated
	posTicks = xEnd  * TimePos::ticksPerBar() / m_ppb +
					m_currentPosition;
	keyNum = 120;

	m_selectedTick = posTicks - m_selectStartTick;
	if( (int) m_selectStartTick + m_selectedTick < 0 )
	{
		m_selectedTick = -static_cast<int>(
					m_selectStartTick );
	}
	m_selectedKeys = keyNum - m_selectStartKey;
	if( keyNum <= m_selectStartKey )
	{
		--m_selectedKeys;
	}

	computeSelectedNotes( false );
}




void PianoRoll::drawNoteRect( QPainter & p, int x, int y,
				int width, const Note * n, const QColor & noteCol, const QColor & noteTextColor,
				const QColor & selCol, const int noteOpc, const bool borders, bool drawNoteName )
{
	++x;
	++y;
	width -= 2;

	if( width <= 0 )
	{
		width = 2;
	}

	// Volume
	auto const volumeRange = static_cast<float>(MaxVolume - MinVolume);
	auto const volumeSpan = static_cast<float>(n->getVolume() - MinVolume);
	float const volumeRatio = volumeSpan / volumeRange;
	int volVal = qMin( 255, 100 + static_cast<int>( volumeRatio * 155.0f) );

	// Panning
	auto const panningRange = static_cast<float>(PanningRight - PanningLeft);
	auto const leftPanSpan = static_cast<float>(PanningRight - n->getPanning());
	auto const rightPanSpan = static_cast<float>(n->getPanning() - PanningLeft);

	float leftPercent = qMin<float>( 1.0f, leftPanSpan / panningRange * 2.0f );
	float rightPercent = qMin<float>( 1.0f, rightPanSpan / panningRange * 2.0f );

	QColor col{noteCol};
	QPen pen;

	if( n->selected() )
	{
		col = QColor( selCol );
	}

	const int borderWidth = borders ? 1 : 0;

	const int noteHeight = m_keyLineHeight - 1 - borderWidth;
	int noteWidth = width + 1 - borderWidth;

	// adjust note to make it a bit faded if it has a lower volume
	// in stereo using gradients
	QColor lcol = QColor::fromHsv( col.hue(), col.saturation(),
				       static_cast<int>(volVal * leftPercent), noteOpc );
	QColor rcol = QColor::fromHsv( col.hue(), col.saturation(),
				       static_cast<int>(volVal * rightPercent), noteOpc );

	QLinearGradient gradient( x, y, x, y + noteHeight );
	gradient.setColorAt( 0, rcol );
	gradient.setColorAt( 1, lcol );
	p.setBrush( gradient );

	if ( borders )
	{
		p.setPen( col );
	}
	else
	{
		p.setPen( Qt::NoPen );
	}

	p.drawRect( x, y, noteWidth, noteHeight );

	// UTAU voice-color indicator: a stripe along the bottom edge, in a
	// per-color hue, when the note's effective color is not the default.
	if (isUtauClip())
	{
		const QString effective = n->hasVoiceColor() ? n->voiceColor() : m_cachedDefaultColor;
		if (!effective.isEmpty() && noteHeight > 8)
		{
			const QColor stripe = QColor::fromHsv(
					(int)(qHash(effective) % 360), 190, 255);
			p.setPen(Qt::NoPen);
			p.setBrush(stripe);
			p.drawRect(x, y + noteHeight - 3, noteWidth, 3);
		}
	}

	// Draw note key text (lyrics always draw, even when note labels are off)
	if (drawNoteName || !n->lyric().isEmpty())
	{
		p.save();
		int const noteTextHeight = static_cast<int>(noteHeight * 0.8);
		if (noteTextHeight > 6)
		{
			// Show the note's lyric if it has one, otherwise its key name.
			QString noteKeyString = n->lyric().isEmpty() ? getNoteString(n->key()) : n->lyric();

			QFont noteFont(p.font());
			const bool hasLyric = !n->lyric().isEmpty();
			noteFont = adjustedToPixelSize(noteFont,
					hasLyric ? std::max(noteTextHeight, 14) : noteTextHeight);
			if (hasLyric)
				noteFont.setBold(true);
			QFontMetrics fontMetrics(noteFont);
			QSize textSize = fontMetrics.size(Qt::TextSingleLine, noteKeyString);

			int const distanceToBorder = 2;
			int const xOffset = borderWidth + distanceToBorder;

			// noteTextHeight, textSize are not suitable for determining vertical spacing,
			// capHeight() can be used for this, but requires Qt 5.8.
			// We use boundingRect() with QChar (the QString version returns wrong value).
			QRect const boundingRect = fontMetrics.boundingRect(QChar::fromLatin1('H'));
			int const yOffset = (noteHeight - boundingRect.top() - boundingRect.bottom()) / 2;

			// Lyrics are drawn even when wider than the note (like
			// OpenUtau) so words stay readable on short notes.
			if (!n->lyric().isEmpty() || textSize.width() < noteWidth - xOffset)
			{
				p.setPen(noteTextColor);
				p.setFont(noteFont);
				QPoint textStart(x + xOffset, y + yOffset);

				p.drawText(textStart, noteKeyString);
			}
		}
		p.restore();
	}

	// draw the note endmark, to hint the user to resize
	p.setBrush( col );
	if( width > 2 )
	{
		const int endmarkWidth = 3 - borderWidth;
		p.drawRect( x + noteWidth - endmarkWidth, y, endmarkWidth, noteHeight );
	}
}




void PianoRoll::drawDetuningInfo( QPainter & _p, const Note * _n, int _x,
								int _y ) const
{
	int middle_y = _y + m_keyLineHeight / 2;
	_p.setBrush(QBrush(m_noteColor));
	_p.setPen(m_noteColor);
	_p.setClipRect(
		m_whiteKeyWidth,
		PR_TOP_MARGIN,
		width() - m_whiteKeyWidth,
		keyAreaBottom() - PR_TOP_MARGIN);

	// Draw lines for the detuning automation, treating cubic hermit curves
	// as straight lines for now. Also draw discrete jumps.
	int old_x = 0;
	int old_y = 0;

	timeMap & map = _n->detuning()->automationClip()->getTimeMap();
	for (timeMap::const_iterator it = map.begin(); it != map.end(); ++it)
	{
		// Current node values
		int cur_ticks = POS(it);
		int cur_x = _x + cur_ticks * m_ppb / TimePos::ticksPerBar();
		const float cur_level = INVAL(it);
		int cur_y = middle_y - cur_level * m_keyLineHeight;

		// First line to represent the inValue of the first node
		if (it == map.begin())
		{
			_p.drawLine(cur_x - 1, cur_y, cur_x + 1, cur_y);
			_p.drawLine(cur_x, cur_y - 1, cur_x, cur_y + 1);
		}
		// All subsequent lines will take the outValue of the previous node
		// and the inValue of the current node. It will also draw a vertical
		// line if there was a discrete jump (from old_x,old_y to pre_x,pre_y)
		else
		{
			// Previous node values (based on outValue). We just calculate
			// the y level because the x will be the same as old_x.
			const auto pit = std::prev(it);
			const auto nit = std::next(it);

			const float pre_level = OUTVAL(pit);
			int pre_y = middle_y - pre_level * m_keyLineHeight;

			// Draws the line representing the discrete jump if there's one
			if (old_y != pre_y)
			{
				_p.drawLine(old_x, old_y, old_x, pre_y);
			}

			// Now draw the lines representing the actual progression from one
			// node to the other
			switch (_n->detuning()->automationClip()->progressionType())
			{
				case AutomationClip::ProgressionType::Discrete:
					_p.drawLine(old_x, pre_y, cur_x, pre_y);
					_p.drawLine(cur_x, pre_y, cur_x, cur_y);
					break;
				case AutomationClip::ProgressionType::CubicHermite: /* TODO */
				case AutomationClip::ProgressionType::Linear:
					_p.drawLine(old_x, pre_y, cur_x, cur_y);
					break;
			}

			// If we are in the last node and there's a discrete jump, we draw a
			// vertical line representing it
			if (nit == map.end())
			{
				const float last_level = OUTVAL(it);
				if (cur_level != last_level)
				{
					int last_y = middle_y - last_level * m_keyLineHeight;
					_p.drawLine(cur_x, cur_y, cur_x, last_y);
				}
			}
		}

		old_x = cur_x;
		old_y = cur_y;
	}

	if (m_editMode == EditMode::Detuning && _n->selected())
	{
		for (timeMap::const_iterator it = map.begin(); it != map.end(); ++it)
		{
			int curTicks = POS(it);
			int curX = _x + curTicks * m_ppb / TimePos::ticksPerBar();
			const float curLevel = INVAL(it);
			int curY = middle_y - curLevel * m_keyLineHeight;
			_p.drawEllipse(
				curX - DETUNING_HANDLE_RADIUS,
				curY - DETUNING_HANDLE_RADIUS,
				2 * DETUNING_HANDLE_RADIUS,
				2 * DETUNING_HANDLE_RADIUS);
		}
	}
}




void PianoRoll::removeSelection()
{
	m_selectStartTick = 0;
	m_selectedTick = 0;
	m_selectStartKey = 0;
	m_selectedKeys = 0;
}




void PianoRoll::clearSelectedNotes()
{
	if( m_midiClip != nullptr )
	{
		for( Note *note : m_midiClip->notes() )
		{
			note->setSelected( false );
		}
	}
}



void PianoRoll::shiftSemiTone(int amount) //Shift notes by amount semitones
{
	if (!hasValidMidiClip()) { return; }

	auto selectedNotes = getSelectedNotes();
	//If no notes are selected, shift all of them, otherwise shift selection
	if (selectedNotes.empty()) { shiftSemiTone(m_midiClip->notes(), amount); }
	else { shiftSemiTone(selectedNotes, amount); }
}

void PianoRoll::shiftSemiTone(const NoteVector& notes, int amount)
{
	m_midiClip->addJournalCheckPoint();
	for (Note *note : notes) { note->setKey( note->key() + amount ); }

	m_midiClip->rearrangeAllNotes();
	m_midiClip->dataChanged();
	//We modified the song
	update();
	getGUI()->songEditor()->update();
}




void PianoRoll::shiftPos(int amount) //Shift notes pos by amount
{
	if (!hasValidMidiClip()) { return; }

	auto selectedNotes = getSelectedNotes();
	//If no notes are selected, shift all of them, otherwise shift selection
	if (selectedNotes.empty()) { shiftPos(m_midiClip->notes(), amount); }
	else { shiftPos(selectedNotes, amount); }
}

void PianoRoll::shiftPos(const NoteVector& notes, int amount)
{
	m_midiClip->addJournalCheckPoint();

	if (notes.empty()) {
		return;
	}

	auto leftMostPos = notes.front()->pos();
	//Limit leftwards shifts to prevent moving left of clip start
	auto shiftAmount = (leftMostPos > -amount) ? amount : -leftMostPos;
	if (shiftAmount == 0) { return; }

	for (Note *note : notes) { note->setPos( note->pos() + shiftAmount ); }

	m_midiClip->rearrangeAllNotes();
	m_midiClip->updateLength();
	m_midiClip->dataChanged();
	// we modified the song
	update();
	getGUI()->songEditor()->update();
}




bool PianoRoll::isSelection() const // are any notes selected?
{
	for( const Note *note : m_midiClip->notes() )
	{
		if( note->selected() )
		{
			return true;
		}
	}

	return false;
}



int PianoRoll::selectionCount() const // how many notes are selected?
{
	return getSelectedNotes().size();
}



void PianoRoll::keyPressEvent(QKeyEvent* ke)
{
	if(m_stepRecorder.isRecording())
	{
		bool handled = m_stepRecorder.keyPressEvent(ke);
		if(handled)
		{
			ke->accept();
			update();
			return;
		}
	}

	// UTAU curve lanes: selection delete + curve clipboard.
	if (hasValidMidiClip() && isUtauClip() && isCurveLaneMode())
	{
		if (auto* inst = phonemeLaneInstrument(this, m_midiClip))
		{
			const bool ctrl = ke->modifiers() & Qt::ControlModifier;
			const int clipStartTick = m_midiClip->startPosition().getTicks();
			const QString curveAbbr = curveLaneAbbr();
			const double curveDef = curveLaneDefault();
			auto clearRange = [&](int t0, int t1) {
				QMap<double, double> pts;
				for (int t = t0; t <= t1; ++t)
					pts[t] = curveDef;
				inst->setPartCurvePoints(curveAbbr, pts);
			};
			if ((ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace) && m_pitdHasSel)
			{
				m_midiClip->addJournalCheckPoint();
				clearRange(m_pitdSelStartTick, m_pitdSelEndTick);
				m_pitdHasSel = false;
				ke->accept();
				update();
				return;
			}
			if (ctrl && ke->key() == Qt::Key_C && m_pitdHasSel)
			{
				const auto all = inst->partCurvePoints(curveAbbr);
				m_pitdClipboard.clear();
				for (auto it = all.constBegin(); it != all.constEnd(); ++it)
				{
					if (it.key() >= m_pitdSelStartTick && it.key() <= m_pitdSelEndTick)
						m_pitdClipboard[it.key()] = it.value();
				}
				m_pitdClipboardStartTick = m_pitdSelStartTick;
				ke->accept();
				return;
			}
			if (ctrl && ke->key() == Qt::Key_X && m_pitdHasSel)
			{
				const auto all = inst->partCurvePoints(curveAbbr);
				m_pitdClipboard.clear();
				for (auto it = all.constBegin(); it != all.constEnd(); ++it)
				{
					if (it.key() >= m_pitdSelStartTick && it.key() <= m_pitdSelEndTick)
						m_pitdClipboard[it.key()] = it.value();
				}
				m_pitdClipboardStartTick = m_pitdSelStartTick;
				m_midiClip->addJournalCheckPoint();
				clearRange(m_pitdSelStartTick, m_pitdSelEndTick);
				m_pitdHasSel = false;
				ke->accept();
				update();
				return;
			}
			if (ctrl && ke->key() == Qt::Key_V && !m_pitdClipboard.isEmpty())
			{
				m_midiClip->addJournalCheckPoint();
				const int destStart = clipStartTick + m_currentPosition.getTicks();
				const int shift = destStart - m_pitdClipboardStartTick;
				QMap<double, double> pts;
				for (auto it = m_pitdClipboard.constBegin(); it != m_pitdClipboard.constEnd(); ++it)
					pts[it.key() + shift] = it.value();
				inst->setPartCurvePoints(curveAbbr, pts);
				ke->accept();
				update();
				return;
			}
		}
	}

	if( hasValidMidiClip() && ke->modifiers() == Qt::NoModifier )
	{
		const int key_num = PianoView::getKeyFromKeyEvent( ke );

		if (!ke->isAutoRepeat() && key_num > -1)
		{
			if (isUtauClip())
			{
				startUtauDirectPreview(key_num, QString(), QString(), MidiDefaultVelocity, true);
			}
			else
			{
				m_midiClip->instrumentTrack()->pianoModel()->handleKeyPress(key_num);
				//  if a chord is set, play all chord notes (simulate click on all):
				playChordNotes(key_num);
			}
			ke->accept();
			return;
		}
	}

	switch( ke->key() )
	{
		case Qt::Key_Up:
		case Qt::Key_Down:
			{
				int direction = (ke->key() == Qt::Key_Up ? +1 : -1);
				if( ( ke->modifiers() & Qt::ControlModifier ) && m_action == Action::None )
				{
					// shift selection by one octave
					// if nothing selected, shift _everything_
					if (hasValidMidiClip())
					{
						// An octave could potentially be greater or less than twelve semitones if the microtuner is in use.
						const auto microtuner = m_midiClip->instrumentTrack()->microtuner();
						if (microtuner->enabled())
						{
							shiftSemiTone(microtuner->octaveSize() * direction);
						}
						else
						{
							shiftSemiTone(12 * direction);
						}
					}
				}
				else if((ke->modifiers() & Qt::ShiftModifier) && m_action == Action::None)
				{
					// Move selected notes by one semitone
					if (hasValidMidiClip())
					{
						shiftSemiTone( 1 * direction );
					}
				}
				else
				{
					// scroll
					m_topBottomScroll->setValue( m_topBottomScroll->value() -
						cm_scrollAmtVert * direction );

					// if they are moving notes around or resizing,
					// recalculate the note/resize position
					if( m_action == Action::MoveNote ||
							m_action == Action::ResizeNote )
					{
						dragNotes(
							m_lastMouseX,
							m_lastMouseY,
							ke->modifiers() & Qt::AltModifier,
							ke->modifiers() & Qt::ShiftModifier,
							ke->modifiers() & Qt::ControlModifier
						);
					}
				}
				ke->accept();
				break;
			}

		case Qt::Key_Right:
		case Qt::Key_Left:
			{
				int direction = (ke->key() == Qt::Key_Right ? +1 : -1);
				if( ke->modifiers() & Qt::ControlModifier && m_action == Action::None )
				{
					// Move selected notes by one bar to the left
					if (hasValidMidiClip())
					{
						shiftPos( direction * TimePos::ticksPerBar() );
					}
				}
				else if( ke->modifiers() & Qt::ShiftModifier && m_action == Action::None)
				{
					// move notes
					if (hasValidMidiClip())
					{
						bool quantized = ! ( ke->modifiers() & Qt::AltModifier );
						int amt = quantized ? quantization() : 1;
						shiftPos( direction * amt );
					}
				}
				else if( ke->modifiers() & Qt::AltModifier)
				{
					// switch to editing a clip adjacent to this one in the song editor
					if (hasValidMidiClip())
					{
						MidiClip * c = direction > 0 ? m_midiClip->nextMidiClip()
										: m_midiClip->previousMidiClip();
						if(c != nullptr)
						{
							setCurrentMidiClip(c);
						}
					}
				}
				else
				{
					// scroll
					m_leftRightScroll->setValue( m_leftRightScroll->value() +
						direction * cm_scrollAmtHoriz );

					// if they are moving notes around or resizing,
					// recalculate the note/resize position
					if( m_action == Action::MoveNote ||
							m_action == Action::ResizeNote )
					{
						dragNotes(
							m_lastMouseX,
							m_lastMouseY,
							ke->modifiers() & Qt::AltModifier,
							ke->modifiers() & Qt::ShiftModifier,
							ke->modifiers() & Qt::ControlModifier
						);
					}

				}
				ke->accept();
				break;
			}

		case Qt::Key_A:
			if (ke->modifiers() & Qt::ControlModifier && m_editMode != EditMode::Strum && m_editMode != EditMode::Knife)
			{
				ke->accept();
				if (ke->modifiers() & Qt::ShiftModifier)
				{
					// Ctrl + Shift + A = deselect all notes
					clearSelectedNotes();
				}
				else
				{
					// Ctrl + A = select all notes
					selectAll();
				}
				update();
			}
			break;

		case Qt::Key_Escape:
			// On the Knife mode or Strum mode, ESC cancels it
			if (m_editMode == EditMode::Knife)
			{
				cancelKnifeAction();
			}
			else if (m_editMode == EditMode::Strum)
			{
				cancelStrumAction();
			}
			else
			{
				// Same as Ctrl + Shift + A
				clearSelectedNotes();
			}
			break;

		case Qt::Key_Backspace:
		case Qt::Key_Delete:
			deleteSelectedNotes();
			ke->accept();
			break;

		case Qt::Key_Home:
			m_timeLine->timeline()->setTicks(0);
			Engine::getSong()->setPlayPos(0, Song::PlayMode::None);
			ke->accept();
			break;

		case Qt::Key_0:
		case Qt::Key_1:
		case Qt::Key_2:
		case Qt::Key_3:
		case Qt::Key_4:
		case Qt::Key_5:
		case Qt::Key_6:
		case Qt::Key_7:
		case Qt::Key_8:
		case Qt::Key_9:
		{
			int len = 1 + ke->key() - Qt::Key_0;
			if( len == 10 )
			{
				len = 0;
			}
			if( ke->modifiers() & ( Qt::ControlModifier | Qt::KeypadModifier ) )
			{
				m_noteLenModel.setValue( len );
				ke->accept();
			}
			else if( ke->modifiers() & Qt::AltModifier )
			{
				m_quantizeModel.setValue( len );
				ke->accept();
			}
			break;
		}

		case Qt::Key_Control:
			// Ctrl will not enter selection mode if we are
			// in Knife mode, but unquantize it
			if (m_editMode == EditMode::Knife)
			{
				break;
			}
			// Enter selection mode if:
			// -> this window is active
			// -> shift is not pressed
			// (<S-C-drag> is shortcut for sticky note resize)
			if ( !( ke->modifiers() & Qt::ShiftModifier ) && isActiveWindow() )
			{
				m_ctrlMode = m_editMode;
				m_editMode = EditMode::Select;
				setCursor( Qt::ArrowCursor );
				ke->accept();
			}
			break;
		default:
			ke->ignore();
			break;
	}

	update();
}




void PianoRoll::keyReleaseEvent(QKeyEvent* ke )
{
	if( hasValidMidiClip() && ke->modifiers() == Qt::NoModifier )
	{
		const int key_num = PianoView::getKeyFromKeyEvent( ke );
		if (!ke->isAutoRepeat() && key_num > -1)
		{
			if (isUtauClip())
			{
				// sustained preview stops on key release
				stopUtauDirectPreview();
				ke->accept();
				return;
			}
			m_midiClip->instrumentTrack()->pianoModel()->handleKeyRelease(key_num);
			// if a chord is set, simulate click release on all chord notes
			pauseChordNotes(key_num);
			ke->accept();
			return;
		}
	}

	switch( ke->key() )
	{
		case Qt::Key_Control:
			if (m_editMode == EditMode::Knife)
			{
				break;
			}
			computeSelectedNotes( ke->modifiers() & Qt::ShiftModifier);
			m_editMode = m_ctrlMode;
			if (m_editMode == EditMode::Strum) { setupSelectedChords(); }
			update();
			break;

		// update after undo/redo
		case Qt::Key_Z:
		case Qt::Key_R:
			if( hasValidMidiClip() && ke->modifiers() == Qt::ControlModifier )
			{
				update();
			}
			break;
		default:
			ke->ignore();
			break;
	}

	update();
}




void PianoRoll::leaveEvent(QEvent * e )
{
	QWidget::leaveEvent( e );
	s_textFloat->hide();
	update(); // cleaning inner mouse-related graphics
}




int PianoRoll::noteEditTop() const
{
	return pitchLaneBottom();
}

int PianoRoll::phonemeLaneTop() const
{
	// Overlay anchored to the bottom edge of the key area (OU
	// PhonemeCanvas: Grid.Row=3, VerticalAlignment=Bottom, Height=60):
	// its bottom edge touches the note-edit area (PITD lane) below.
	return keyAreaBottom() - PHONEME_LANE_HEIGHT;
}

int PianoRoll::pitchLaneTop() const
{
	// Pitch lane removed (zero height placeholder at the resize bar).
	return keyAreaBottom() + NOTE_EDIT_RESIZE_BAR;
}

int PianoRoll::pitchLaneBottom() const
{
	return pitchLaneTop();
}

int PianoRoll::pitchLaneY(double cents) const
{
	const int topKey = std::clamp(m_startKey + m_pianoKeysVisible - 1, 0, NumKeys - 1);
	const int bottomKey = topKey - m_pianoKeysVisible;
	const double centerCents = (topKey + bottomKey) / 2.0 * 100.0;
	const int centerY = pitchLaneTop() + m_pitchLaneHeight / 2;
	return centerY - (int)std::lround((cents - centerCents) / 100.0 * m_keyLineHeight);
}

double PianoRoll::pitchLaneCentsAtY(int y) const
{
	const int topKey = std::clamp(m_startKey + m_pianoKeysVisible - 1, 0, NumKeys - 1);
	const int bottomKey = topKey - m_pianoKeysVisible;
	const double centerCents = (topKey + bottomKey) / 2.0 * 100.0;
	const int centerY = pitchLaneTop() + m_pitchLaneHeight / 2;
	return centerCents + (centerY - y) * 100.0 / std::max(1, m_keyLineHeight);
}

int PianoRoll::pitchLaneX(const Note* note, double xMs) const
{
	if (!note || !m_midiClip)
		return 0;
	auto* song = Engine::getSong();
	const double tempo = song && song->tempoModel().value() > 0 ? song->tempoModel().value() : 120.0;
	const int tpq = song ? song->getPlayPos().ticksPerBeat(song->getTimeSigModel()) : 48;
	const double msPerTick = tpq > 0 ? 60000.0 / tempo / tpq : 10.0;
	// Piano-roll note positions are clip-local ticks (see main notes
	// loop in paintEvent) — do NOT add the clip's absolute start.
	const int localTick = note->pos().getTicks() + (int)std::lround(xMs / msPerTick);
	return m_whiteKeyWidth + (localTick - m_currentPosition.getTicks()) *
			m_ppb / TimePos::ticksPerBar();
}

double PianoRoll::pitchLaneMsAtX(const Note* note, int x) const
{
	if (!note || !m_midiClip)
		return 0;
	auto* song = Engine::getSong();
	const double tempo = song && song->tempoModel().value() > 0 ? song->tempoModel().value() : 120.0;
	const int tpq = song ? song->getPlayPos().ticksPerBeat(song->getTimeSigModel()) : 48;
	const double msPerTick = tpq > 0 ? 60000.0 / tempo / tpq : 10.0;
	const int tick = m_currentPosition.getTicks() +
			(x - m_whiteKeyWidth) * TimePos::ticksPerBar() / std::max(1, m_ppb);
	const int relTick = tick - note->pos().getTicks();
	return relTick * msPerTick;
}




int PianoRoll::noteEditBottom() const
{
	// UTAU mode reserves a lyric lane below the note-edit area.
	return height() - PR_BOTTOM_MARGIN - (isUtauClip() ? 30 : 0);
}

// --- UTAU phoneme-lane hit testing + drag editing (OU PhonemeCanvas) -------

bool PianoRoll::hitTestPhoneme(const QPoint& pos, int& infoIdx, int& kind) const
{
	kind = -1;
	infoIdx = -1;
	if (!m_midiClip || !isUtauClip() || !m_showPhonemeLane)
		return false;
	Instrument* instrument = phonemeLaneInstrument(this, m_midiClip);
	if (!instrument)
		return false;
	const auto timeline = instrument->phonemeTimeline();
	const int clipStartTick = m_midiClip->startPosition().getTicks();
	const double yBase = phonemeLaneTop() + 29;
	const double envH = 22;
	auto tickToX = [&](double localTick) {
		return m_whiteKeyWidth + (int)std::lround(
				(localTick - m_currentPosition.getTicks()) *
				m_ppb / (double)TimePos::ticksPerBar());
	};
	auto envY = [&](double yv) { return yBase + (1.0 - yv / 100.0) * envH; };
	auto within = [](double dx, double dy) { return std::abs(dx) < 4 && std::abs(dy) < 4; };

	// Envelope points first (OU order: p0, p1, p3, p4 across all phonemes).
	for (size_t pi = 0; pi < timeline.size(); ++pi)
	{
		const auto& info = timeline[pi];
		const double localStart = info.startTick - clipStartTick;
		const int px0 = tickToX(localStart + info.envelopeTicks[0]);
		if (within(px0 - pos.x(), (envY(info.envelopeY[0]) - 1) - pos.y()))
		{
			infoIdx = (int)pi; kind = 0; return true;
		}
		const int px1 = tickToX(localStart + info.envelopeTicks[1]);
		if (within(px1 - pos.x(), envY(info.envelopeY[1]) - pos.y()))
		{
			infoIdx = (int)pi; kind = 1; return true;
		}
		const int px3 = tickToX(localStart + info.envelopeTicks[3]);
		if (within(px3 - pos.x(), envY(info.envelopeY[3]) - pos.y()))
		{
			infoIdx = (int)pi; kind = 2; return true;
		}
		const bool nextAdjacent = pi + 1 < timeline.size() &&
				timeline[pi + 1].startTick <= info.startTick + info.envelopeTicks[4] + 0.5;
		if (nextAdjacent)
		{
			const int px4 = tickToX(localStart + info.envelopeTicks[4]);
			if (within(px4 - pos.x(), (envY(info.envelopeY[4]) - 1) - pos.y()))
			{
				infoIdx = (int)pi; kind = 3; return true;
			}
		}
	}
	// Position lines.
	for (size_t pi = 0; pi < timeline.size(); ++pi)
	{
		const int px = tickToX(timeline[pi].startTick - clipStartTick);
		if (std::abs(px - pos.x()) < 3)
		{
			infoIdx = (int)pi; kind = 4; return true;
		}
	}
	// Body region (hover only, kind stays -1): OU third pass.
	for (size_t pi = 0; pi < timeline.size(); ++pi)
	{
		const auto& info = timeline[pi];
		if (info.error)
			continue;
		const double localStart = info.startTick - clipStartTick;
		const double leftTick = localStart + info.envelopeTicks[0] +
				(info.envelopeTicks[1] - info.envelopeTicks[0]) / 2;
		const double rightTick = localStart + info.envelopeTicks[4] +
				(info.envelopeTicks[4] - info.envelopeTicks[3]) / 2;
		if (pos.x() >= tickToX(leftTick) && pos.x() <= tickToX(rightTick) &&
				pos.y() >= phonemeLaneTop() + 29)
		{
			infoIdx = (int)pi; kind = -1; return true;
		}
	}
	return false;
}

bool PianoRoll::hitTestPhonemeAlias(const QPoint& pos, int& infoIdx) const
{
	infoIdx = -1;
	if (!m_midiClip || !isUtauClip() || !m_showPhonemeLane)
		return false;
	Instrument* instrument = phonemeLaneInstrument(this, m_midiClip);
	if (!instrument)
		return false;
	const auto timeline = instrument->phonemeTimeline();
	const int clipStartTick = m_midiClip->startPosition().getTicks();
	auto tickToX = [&](double localTick) {
		return m_whiteKeyWidth + (int)std::lround(
				(localTick - m_currentPosition.getTicks()) *
				m_ppb / (double)TimePos::ticksPerBar());
	};
	QFont labelFont = font();
	labelFont.setPixelSize(12);
	// Mirror the paint loop exactly (offscreen skip, label range
	// gate, bold metrics for overridden labels): any divergence
	// shifts the collision-raised rows and hits the wrong phoneme.
	const int laneLeft = noteEditLeft();
	const int laneRight = noteEditRight();
	double lastTextEndX = -1e18;
	bool raiseText = false;
	for (size_t pi = 0; pi < timeline.size(); ++pi)
	{
		const auto& info = timeline[pi];
		if (info.alias.isEmpty())
			continue;
		const double localStart = info.startTick - clipStartTick;
		const int envFirstX = tickToX(localStart + info.envelopeTicks[0]);
		const int envLastX = tickToX(localStart + info.envelopeTicks[4]);
		if (envLastX < laneLeft - 480 || envFirstX > laneRight + 480)
			continue;
		const int posX = tickToX(localStart);
		if (posX < laneLeft - 10 || posX > laneRight)
			continue;
		if (posX < lastTextEndX)
			raiseText = !raiseText;
		else
			raiseText = false;
		const int textY = phonemeLaneTop() + (raiseText ? 1 : 15);
		QFont thisFont = labelFont;
		const bool boldLabel = info.note &&
				!info.note->phonemeOverride(info.overrideIndex).alias.isEmpty();
		thisFont.setBold(boldLabel);
		const QFontMetrics thisFm(thisFont);
		const int textW = thisFm.horizontalAdvance(info.alias);
		const QRect box(posX + 2, textY + 1, textW + 4, 15);
		lastTextEndX = posX + textW + 4;
		if (box.contains(pos))
		{
			infoIdx = (int)pi;
			return true;
		}
	}
	return false;
}

void PianoRoll::applyPhonemeDrag(const QPoint& pos)
{
	if (!m_midiClip || m_phDragInfoIdx < 0)
		return;
	Instrument* instrument = phonemeLaneInstrument(this, m_midiClip);
	if (!instrument)
		return;
	const auto timeline = instrument->phonemeTimeline();
	if (m_phDragReset)
	{
		// OU PhonemeResetState re-hit-tests on every move.
		int hi = -1, hk = -1;
		if (hitTestPhoneme(pos, hi, hk) && hk >= 0)
		{
			m_phDragInfoIdx = hk == 3 ? hi + 1 : hi;
			m_phDragKind = hk == 4 ? 1 : hk == 0 ? 2 : hk == 1 ? 3 : hk == 2 ? 4 : 5;
		}
	}
	if (m_phDragInfoIdx < 0 || m_phDragInfoIdx >= (int)timeline.size())
		return;
	const auto& info = timeline[m_phDragInfoIdx];
	if (!info.note)
		return;
	auto* note = const_cast<Note*>(info.note);
	auto& ovr = note->phonemeOverride(info.overrideIndex);

	auto* song = Engine::getSong();
	const double tempo = song->tempoModel().value() > 0 ? song->tempoModel().value() : 120.0;
	const int tpq = song->getPlayPos().ticksPerBeat(song->getTimeSigModel());
	const double msPerTick = tpq > 0 ? 60000.0 / tempo / tpq : 10.0;
	const int clipStartTick = m_midiClip->startPosition().getTicks();
	const int localTick = m_currentPosition.getTicks() +
			(pos.x() - m_whiteKeyWidth) * TimePos::ticksPerBar() / std::max(1, m_ppb);
	const double localStart = info.startTick - clipStartTick;
	const double pointRelMs = (localTick - localStart) * msPerTick;

	QString tip;
	switch (m_phDragKind)
	{
	case 1: // move (position line) -> offset in UST ticks
	{
		const double ustPerLmms = tpq > 0 ? 480.0 / tpq : 10.0;
		if (m_phDragReset)
			ovr.offsetTicks = 0;
		else
			ovr.offsetTicks = (float)(m_phDragStartOffset +
					(localTick - m_phDragStartTick) * ustPerLmms);
		tip = tr("Offset: %1 ms").arg(QString::number(
				ovr.offsetTicks * msPerTick * (tpq > 0 ? tpq / 480.0 : 1.0), 'f', 1));
		break;
	}
	case 2: // preutter (p0)
	{
		const double preutterMs = -pointRelMs;
		ovr.preutterDelta = m_phDragReset ? 0 : (float)(preutterMs - info.autoPreutterMs);
		tip = tr("Preutter: %1 ms (%2 ms)").arg(QString::number(info.preutterMs + ovr.preutterDelta, 'f', 1))
				.arg(QString::number(ovr.preutterDelta, 'f', 1));
		break;
	}
	case 3: // attack time (p1)
	{
		const double baseRel = std::max(-info.preutterMs + 5, -info.preutterMs + info.fadeInMs);
		ovr.attackDelta = m_phDragReset ? 0 : (float)(pointRelMs - baseRel);
		tip = tr("Attack: %1 ms").arg(QString::number(ovr.attackDelta, 'f', 1));
		break;
	}
	case 4: // release time (p3)
	{
		const double baseRel = std::max(info.envelopeTicks[2] * msPerTick,
				info.envelopeTicks[4] * msPerTick - info.fadeOutMs);
		ovr.releaseDelta = m_phDragReset ? 0 : (float)(baseRel - pointRelMs);
		tip = tr("Release: %1 ms").arg(QString::number(ovr.releaseDelta, 'f', 1));
		break;
	}
	case 5: // overlap (p4 -> edits NEXT phoneme's overlapDelta; info already retargeted)
	{
		const double base = -info.preutterMs + info.autoOverlapMs;
		ovr.overlapDelta = m_phDragReset ? 0 : (float)(pointRelMs - base);
		tip = tr("Overlap: %1 ms (%2 ms)").arg(QString::number(info.preutterMs * 0 + (info.autoOverlapMs + ovr.overlapDelta), 'f', 1))
				.arg(QString::number(ovr.overlapDelta, 'f', 1));
		break;
	}
	}
	if (!tip.isEmpty())
		showTextFloat(tip, pos, 1000);
	m_midiClip->dataChanged();
	update();
}

bool PianoRoll::isCurveLaneMode() const
{
	return m_noteEditMode == NoteEditMode::PitchDev ||
			m_noteEditMode == NoteEditMode::GenCurve ||
			m_noteEditMode == NoteEditMode::BreCurve ||
			m_noteEditMode == NoteEditMode::TenCurve ||
			m_noteEditMode == NoteEditMode::VoicCurve;
}

QString PianoRoll::curveLaneAbbr() const
{
	switch (m_noteEditMode)
	{
	case NoteEditMode::GenCurve: return QStringLiteral("genc");
	case NoteEditMode::BreCurve: return QStringLiteral("brec");
	case NoteEditMode::TenCurve: return QStringLiteral("tenc");
	case NoteEditMode::VoicCurve: return QStringLiteral("voic");
	case NoteEditMode::PitchDev:
	default: return QStringLiteral("pitd");
	}
}

void PianoRoll::curveLaneRange(double& lo, double& hi) const
{
	switch (m_noteEditMode)
	{
	case NoteEditMode::GenCurve: lo = -100.0; hi = 100.0; break;
	case NoteEditMode::BreCurve:
	case NoteEditMode::TenCurve:
	case NoteEditMode::VoicCurve: lo = 0.0; hi = 100.0; break;
	case NoteEditMode::PitchDev:
	default: lo = -1200.0; hi = 1200.0; break;
	}
}

double PianoRoll::curveLaneDefault() const
{
	// Matches the engine's sampleCurve defaults per curve.
	return m_noteEditMode == NoteEditMode::VoicCurve ? 100.0 : 0.0;
}

double PianoRoll::curveValueAtY(int y) const
{
	double lo, hi;
	curveLaneRange(lo, hi);
	const int top = noteEditTop();
	const int h = std::max(1, noteEditBottom() - top);
	const double frac = std::clamp((double)(y - top) / h, 0.0, 1.0);
	return std::clamp(lo + (hi - lo) * (1.0 - frac), lo, hi);
}

void PianoRoll::applyCurveDrag(const QPoint& pos, bool shiftHeld, bool ctrlShiftHeld)
{
	if (!m_midiClip)
		return;
	const int clipStartTick = m_midiClip->startPosition().getTicks();
	const int localTick = m_currentPosition.getTicks() +
			(pos.x() - m_whiteKeyWidth) * TimePos::ticksPerBar() / std::max(1, m_ppb);
	const int absTick = clipStartTick + localTick;
	double val = m_pitdErase ? curveLaneDefault() : curveValueAtY(pos.y());
	if (shiftHeld && !ctrlShiftHeld)
		val = m_pitdStartVal;
	if (ctrlShiftHeld && m_pitdFirstTick >= 0)
	{
		// OU vertical adjust: whole dragged segment takes current value.
		const int lo = std::min(m_pitdFirstTick, m_pitdLastTick >= 0 ? m_pitdLastTick : absTick);
		const int hi = std::max(m_pitdFirstTick, m_pitdLastTick >= 0 ? m_pitdLastTick : absTick);
		for (int t = lo; t <= hi; ++t)
			m_pitdDragPoints[t] = val;
	}
	else if (m_pitdLastTick >= 0 && absTick != m_pitdLastTick)
	{
		const int t0 = m_pitdLastTick;
		const double v0 = m_pitdLastVal;
		const int t1 = absTick;
		const double v1 = val;
		const int lo = std::min(t0, t1), hi = std::max(t0, t1);
		for (int t = lo; t <= hi; ++t)
		{
			const double f = (t1 != t0) ? (double)(t - t0) / (t1 - t0) : 0.0;
			m_pitdDragPoints[t] = v0 + (v1 - v0) * f;
		}
	}
	else
	{
		m_pitdDragPoints[absTick] = val;
	}
	m_pitdLastTick = absTick;
	m_pitdLastVal = val;
	showTextFloat(QString::number((int)std::lround(val)), pos, 1000);
	update();
}

double PianoRoll::pitchMsPerTick() const
{
	double bpm = 120.0;
	if (auto* song = Engine::getSong())
		bpm = song->tempoModel().value();
	if (bpm <= 0)
		bpm = 120.0;
	return 60000.0 / (bpm * 48.0);
}

int PianoRoll::pitchCenterY(const Note* note) const
{
	const int topKey = qBound(0, m_startKey + m_pianoKeysVisible - 1, NumKeys - 1);
	const int y = (topKey - note->key()) * m_keyLineHeight + keyAreaTop() - 1;
	return y + m_keyLineHeight / 2;
}

QPointF PianoRoll::pitchPointPixel(const Note* note, const Note* prev, int index) const
{
	const double msPerTick = pitchMsPerTick();
	const double durMs = std::max(0.0, (double)note->length().getTicks() * msPerTick);
	const auto& pts = note->pitchPoints();
	const double xMs = pts[index].xMs;
	const double evalCents = evalPitchPointsCents(
			note, prev, std::clamp(xMs, 0.0, durMs), durMs);
	const double localTick = note->pos().getTicks() + xMs / msPerTick;
	const double x = m_whiteKeyWidth + (localTick - m_currentPosition.getTicks()) *
			m_ppb / (double)TimePos::ticksPerBar();
	const double devCents = note->tuningCents() + evalCents;
	const double y = pitchCenterY(note) - devCents / 100.0 * m_keyLineHeight;
	return QPointF(x, y);
}

bool PianoRoll::hitTestPitchHandle(const QPoint& pos, Note*& outNote, int& outIndex) const
{
	if (!m_midiClip || !m_showPitch)
		return false;
	NoteVector notes = m_midiClip->notes();
	std::sort(notes.begin(), notes.end(), [](const Note* a, const Note* b) {
		return a->pos().getTicks() < b->pos().getTicks();
	});
	for (size_t ni = 0; ni < notes.size(); ++ni)
	{
		Note* note = notes[ni];
		const Note* prev = ni > 0 ? notes[ni - 1] : nullptr;
		for (int i = 0; i < (int)note->pitchPoints().size(); ++i)
		{
			const QPointF px = pitchPointPixel(note, prev, i);
			if (std::abs(pos.x() - px.x()) < 4 && std::abs(pos.y() - px.y()) < 4)
			{
				outNote = note;
				outIndex = i;
				return true;
			}
		}
	}
	return false;
}

bool PianoRoll::hitTestPitchCurve(const QPoint& pos, Note*& outNote, int& outIndex, bool& onPoint) const
{
	onPoint = false;
	if (!m_showPitch)
		return false;
	if (hitTestPitchHandle(pos, outNote, outIndex))
	{
		onPoint = true;
		return true;
	}
	if (!m_midiClip)
		return false;
	const double msPerTick = pitchMsPerTick();
	NoteVector notes = m_midiClip->notes();
	std::sort(notes.begin(), notes.end(), [](const Note* a, const Note* b) {
		return a->pos().getTicks() < b->pos().getTicks();
	});
	const double localTick = m_currentPosition.getTicks() +
			(pos.x() - m_whiteKeyWidth) * (double)TimePos::ticksPerBar() / std::max(1, m_ppb);
	for (size_t ni = 0; ni < notes.size(); ++ni)
	{
		Note* note = notes[ni];
		if (note->length().getTicks() <= 0)
			continue;
		const Note* prev = ni > 0 ? notes[ni - 1] : nullptr;
		const double durMs = note->length().getTicks() * msPerTick;
		const double centerY = pitchCenterY(note);
		auto pixelAt = [&](double tMs) {
			const double evalCents = evalPitchPointsCents(note, prev, tMs, durMs);
			const double devCents = note->tuningCents() + evalCents;
			const double x = m_whiteKeyWidth +
					(note->pos().getTicks() + tMs / msPerTick - m_currentPosition.getTicks()) *
					m_ppb / (double)TimePos::ticksPerBar();
			return QPointF(x, centerY - devCents / 100.0 * m_keyLineHeight);
		};
		QPointF prevPx = pixelAt(0);
		const double stepMs = 5.0;
		for (double tMs = stepMs; ; tMs += stepMs)
		{
			const double tt = std::min(tMs, durMs);
			const QPointF px = pixelAt(tt);
			// distance from pos to segment prevPx..px
			const QPointF seg = px - prevPx;
			const double len2 = seg.x() * seg.x() + seg.y() * seg.y();
			double t = len2 > 0 ? ((pos.x() - prevPx.x()) * seg.x() + (pos.y() - prevPx.y()) * seg.y()) / len2 : 0;
			t = std::clamp(t, 0.0, 1.0);
			const double dx = pos.x() - (prevPx.x() + seg.x() * t);
			const double dy = pos.y() - (prevPx.y() + seg.y() * t);
			if (dx * dx + dy * dy < 12.25) // ~3.5px, OU uses <3px
			{
				const double mouseXMms = (localTick - note->pos().getTicks()) * msPerTick;
				int insertIdx = 0;
				for (const auto& p : note->pitchPoints())
					if (p.xMs <= mouseXMms)
						++insertIdx;
				outNote = note;
				outIndex = insertIdx;
				onPoint = false;
				return true;
			}
			if (tt >= durMs)
				break;
			prevPx = px;
		}
	}
	return false;
}

void PianoRoll::applyPitchPointDrag(const QPoint& pos, Qt::KeyboardModifiers modifiers)
{
	if (!m_midiClip || !m_pitchDragNote)
		return;
	Note* note = m_pitchDragNote;
	auto& pts = note->pitchPoints();
	if (m_pitchDragIndex < 0 || m_pitchDragIndex >= (int)pts.size())
		return;
	const double msPerTick = pitchMsPerTick();
	const double localTick = m_currentPosition.getTicks() +
			(pos.x() - m_whiteKeyWidth) * (double)TimePos::ticksPerBar() / std::max(1, m_ppb);
	double xMs = (localTick - note->pos().getTicks()) * msPerTick;
	const bool isFirst = m_pitchDragIndex == 0;
	const bool isLast = m_pitchDragIndex == (int)pts.size() - 1;
	if (!isFirst)
		xMs = std::max(xMs, (double)pts[m_pitchDragIndex - 1].xMs);
	if (!isLast)
		xMs = std::min(xMs, (double)pts[m_pitchDragIndex + 1].xMs);
	const double centsDev = (pitchCenterY(note) - pos.y()) /
			(double)m_keyLineHeight * 100.0 - note->tuningCents();
	float yStored = (float)(centsDev / 10.0);
	if (isLast)
	{
		yStored = 0.0f; // OU: last point locked to the note tone
	}
	else if (isFirst && note->pitchSnapFirst())
	{
		const Note* prev = nullptr;
		for (Note* cand : m_midiClip->notes())
			if (cand != note && cand->endPos().getTicks() == note->pos().getTicks() &&
					(!prev || cand->pos().getTicks() > prev->pos().getTicks()))
				prev = cand;
		const double currAdj = note->key() + note->tuningCents() / 100.0;
		const double prevAdj = prev ? prev->key() + prev->tuningCents() / 100.0 : currAdj;
		yStored = (float)((prevAdj - currAdj) * 10.0);
	}
	else if (modifiers & Qt::ControlModifier)
	{
		yStored = (float)(std::round(centsDev / 100.0) * 10.0); // semitone snap
	}
	else if ((modifiers & Qt::AltModifier) && (modifiers & Qt::ShiftModifier) &&
			pts.size() > 2 && !isLast)
	{
		yStored = pts[m_pitchDragIndex + 1].y;
	}
	else if ((modifiers & Qt::ShiftModifier) && pts.size() > 2 && !isFirst)
	{
		yStored = pts[m_pitchDragIndex - 1].y;
	}
	pts[m_pitchDragIndex].xMs = (float)xMs;
	pts[m_pitchDragIndex].y = yStored;
	showTextFloat(tr("%1ms, %2cent").arg(xMs, 0, 'f', 1)
			.arg((int)std::lround(yStored * 10.0f)), pos, 1000);
	m_midiClip->dataChanged();
	update();
}

void PianoRoll::stampPitchDraw(const QPoint& pos)
{
	if (!m_midiClip)
		return;
	const int clipStartTick = m_midiClip->startPosition().getTicks();
	const int localTick = (int)std::lround(m_currentPosition.getTicks() +
			(pos.x() - m_whiteKeyWidth) * (double)TimePos::ticksPerBar() / std::max(1, m_ppb));
	const int absTick = clipStartTick + localTick;
	const double msPerTick = pitchMsPerTick();
	NoteVector notes = m_midiClip->notes();
	std::sort(notes.begin(), notes.end(), [](const Note* a, const Note* b) {
		return a->pos().getTicks() < b->pos().getTicks();
	});
	const Note* note = nullptr;
	const Note* prev = nullptr;
	for (size_t i = 0; i < notes.size(); ++i)
	{
		if (localTick >= notes[i]->pos().getTicks() &&
				localTick < notes[i]->endPos().getTicks())
		{
			note = notes[i];
			prev = i > 0 ? notes[i - 1] : nullptr;
			break;
		}
	}
	if (!note)
		return;
	const double durMs = std::max(1.0, (double)note->length().getTicks() * msPerTick);
	const double relMs = (localTick - note->pos().getTicks()) * msPerTick;
	double baseCents = (note->key() + note->tuningCents() / 100.0) * 100.0 +
			evalPitchPointsCents(note, prev, relMs, durMs) +
			evalVibratoCentsFor(note, relMs, durMs);
	const double drawnCents = (note->key() + note->tuningCents() / 100.0) * 100.0 +
			(pitchCenterY(note) - pos.y()) / (double)m_keyLineHeight * 100.0;
	double val = drawnCents - baseCents;
	if (m_pitchDrawLastTick >= 0 && absTick != m_pitchDrawLastTick)
	{
		const int t0 = m_pitchDrawLastTick;
		const double v0 = m_pitdLastVal;
		const int lo = std::min(t0, absTick), hi = std::max(t0, absTick);
		for (int t = lo; t <= hi; ++t)
		{
			const double f = (double)(t - t0) / (double)(absTick - t0);
			m_pitdDragPoints[t] = v0 + (val - v0) * f;
		}
	}
	else
		m_pitdDragPoints[absTick] = val;
	m_pitchDrawLastTick = absTick;
	m_pitdLastVal = val;
	showTextFloat(QString::number((int)std::lround(val)), pos, 1000);
	update();
}

bool PianoRoll::isUtauClip() const
{
	if (!m_midiClip)
		return false;
	if (auto* track = dynamic_cast<InstrumentTrack*>(m_midiClip->getTrack()))
	{
		if (auto* instrument = track->instrument())
		{
			const QString descName = QString(instrument->descriptor()->name);
			return descName == QStringLiteral("utauinstrument") || descName == QStringLiteral("vocaloidinstrument");
		}
	}
	return false;
}




int PianoRoll::noteEditRight() const
{
	return width() - PR_RIGHT_MARGIN - (isUtauClip() ? UTAU_PANEL_WIDTH : 0);
}




int PianoRoll::noteEditLeft() const
{
	return m_whiteKeyWidth;
}




int PianoRoll::keyAreaTop() const
{
	return PR_TOP_MARGIN;
}




int PianoRoll::keyAreaBottom() const
{
	// The phoneme lane overlays the bottom edge of the key area
	// (like OU PhonemeCanvas anchored to the notes row bottom), so
	// it consumes no layout height; PITD lives in the note-edit lane.
	return height() - PR_BOTTOM_MARGIN - m_notesEditHeight;
}




void PianoRoll::mousePressEvent(QMouseEvent * me )
{
	m_startedWithShift = me->modifiers() & Qt::ShiftModifier;

	if( ! hasValidMidiClip() )
	{
		return;
	}

	const auto pos = position(me);

	// -- UTAU phoneme lane: drag envelope points / position line to
	// edit phoneme timing deltas (OU PhonemeCanvas interactions).
	if (isUtauClip() && pos.x() >= noteEditLeft() && pos.x() <= noteEditRight() &&
			pos.y() >= phonemeLaneTop() && pos.y() < phonemeLaneTop() + PHONEME_LANE_HEIGHT)
	{
		Instrument* phInst = phonemeLaneInstrument(this, m_midiClip);
		int infoIdx = -1, kind = -1;
		const bool aliasHit = hitTestPhonemeAlias(pos, infoIdx);
		if ((me->modifiers() & Qt::ControlModifier) && me->button() == Qt::LeftButton && aliasHit)
		{
			// Ctrl+click alias: open the slice's folder (OU opens oto editor).
			QString folder;
			if (phInst)
			{
				const auto timeline = phInst->phonemeTimeline();
				if (infoIdx >= 0 && infoIdx < (int)timeline.size() &&
						!timeline[infoIdx].wavPath.isEmpty())
					folder = QFileInfo(timeline[infoIdx].wavPath).absolutePath();
				else
					folder = phInst->bankFolderPath();
			}
			if (!folder.isEmpty())
				QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
			return;
		}
		const int aliasInfoIdx = infoIdx;
		const bool anyHit = hitTestPhoneme(pos, infoIdx, kind);
		const bool pointHit = anyHit && kind >= 0;
		if (me->button() == Qt::RightButton)
		{
			// Right-click: reset this phoneme back to default
			// (clear the whole override: alias + all deltas).
			const int rstIdx = aliasHit ? aliasInfoIdx : (anyHit ? infoIdx : -1);
			if (rstIdx >= 0 && phInst)
			{
				const auto timeline = phInst->phonemeTimeline();
				if (rstIdx < (int)timeline.size() && timeline[rstIdx].note)
				{
					m_midiClip->addJournalCheckPoint();
					auto* note = const_cast<Note*>(timeline[rstIdx].note);
					note->phonemeOverride(timeline[rstIdx].overrideIndex) = Note::PhonemeOverride{};
					m_midiClip->dataChanged();
					update();
				}
			}
			return;
		}
		if (me->button() == Qt::LeftButton)
		{
			// First click writes the phoneme into the phoneme menu:
			// materialize its override with the current automatic
			// alias (once; later clicks/drags edit the stored data).
			const int matIdx = aliasHit ? aliasInfoIdx : (anyHit ? infoIdx : -1);
			if (matIdx >= 0 && phInst)
			{
				const auto timeline = phInst->phonemeTimeline();
				if (matIdx < (int)timeline.size() && timeline[matIdx].note &&
						!timeline[matIdx].alias.isEmpty())
				{
					auto* note = const_cast<Note*>(timeline[matIdx].note);
					auto& ovr = note->phonemeOverride(timeline[matIdx].overrideIndex);
					if (ovr.alias.isEmpty())
					{
						m_midiClip->addJournalCheckPoint();
						ovr.alias = timeline[matIdx].alias;
						m_midiClip->dataChanged();
						update();
					}
				}
			}
		}
		if (me->button() == Qt::LeftButton && pointHit && phInst)
		{
			m_midiClip->addJournalCheckPoint();
			m_phDragReset = false;
			m_phDragKind = kind == 4 ? 1 : kind == 0 ? 2 : kind == 1 ? 3 : kind == 2 ? 4 : 5;
			m_phDragInfoIdx = kind == 3 ? infoIdx + 1 : infoIdx;
			m_phDragStartTick = m_currentPosition.getTicks() +
					(pos.x() - m_whiteKeyWidth) * TimePos::ticksPerBar() / std::max(1, m_ppb);
			const auto timeline = phInst->phonemeTimeline();
			m_phDragStartOffset = 0;
			if (m_phDragInfoIdx >= 0 && m_phDragInfoIdx < (int)timeline.size() &&
					timeline[m_phDragInfoIdx].note)
			{
				const auto& tInfo = timeline[m_phDragInfoIdx];
				m_phDragStartOffset =
						const_cast<Note*>(tInfo.note)->phonemeOverride(tInfo.overrideIndex).offsetTicks;
			}
			m_action = Action::PhonemeDrag;
			applyPhonemeDrag(pos);
		}
		return;
	}

	// -- UTAU curve lanes (PITD/GEN/BRE/TEN/VOIC note-edit modes):
	// select / pen / eraser tools.
	if (isUtauClip() && isCurveLaneMode() &&
			pos.x() >= noteEditLeft() && pos.x() <= noteEditRight() &&
			pos.y() >= noteEditTop() && pos.y() <= noteEditBottom() &&
			(me->button() == Qt::LeftButton || me->button() == Qt::RightButton))
	{
		const int clipStartTick = m_midiClip->startPosition().getTicks();
		auto tickAtPos = [&]() {
			return clipStartTick + m_currentPosition.getTicks() +
					(pos.x() - m_whiteKeyWidth) * TimePos::ticksPerBar() / std::max(1, m_ppb);
		};
		if (me->button() == Qt::LeftButton && m_pitdTool == 0)
		{
			int tick = tickAtPos();
			const int q = quantization();
			if (q > 0)
				tick = (tick / q) * q;
			m_pitdSelecting = true;
			m_pitdHasSel = false;
			m_pitdSelStartTick = tick;
			m_pitdSelEndTick = tick;
			m_action = Action::PitdDrag;
			update();
			return;
		}
		m_midiClip->addJournalCheckPoint();
		m_pitdHasSel = false;
		m_pitdErase = me->button() == Qt::RightButton || m_pitdTool == 2;
		m_pitdLastTick = -1;
		m_pitdFirstTick = tickAtPos();
		m_pitdDragPoints.clear();
		m_pitdStartVal = curveValueAtY(pos.y());
		m_action = Action::PitdDrag;
		applyCurveDrag(pos, me->modifiers() & Qt::ShiftModifier,
				(me->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) ==
						(Qt::ControlModifier | Qt::ShiftModifier));
		return;
	}

	// -- UTAU pitch points: click handles/curve to add or drag points,
	// right-click for shape/snap/delete/add menu (OU PitchPointEditState
	// + PitAdd/PitDel commands). Active whenever the ShowPitch toggle
	// is on, in all normal modes (Select/Draw/Detuning...); Erase,
	// Knife, Strum and PitchDraw keep priority for their own clicks.
	// Ctrl bypasses to note selection. Dragging is continuous
	// milliseconds - no grid quantization.
	if (isUtauClip() && m_showPitch &&
			m_editMode != EditMode::PitchDraw && m_editMode != EditMode::Erase &&
			m_editMode != EditMode::Knife && m_editMode != EditMode::Strum &&
			pos.x() >= noteEditLeft() && pos.x() <= noteEditRight() &&
			pos.y() >= keyAreaTop() && pos.y() < keyAreaBottom())
	{
		auto addPointAt = [this](Note* note, int insertIdx, const QPoint& atPos) {
			const double localTick = m_currentPosition.getTicks() +
					(atPos.x() - m_whiteKeyWidth) * (double)TimePos::ticksPerBar() /
					std::max(1, m_ppb);
			const double xMs = (localTick - note->pos().getTicks()) * pitchMsPerTick();
			int idx = 0;
			for (const auto& p : note->pitchPoints())
				if (p.xMs <= xMs)
					++idx;
			Note::PitchPoint np;
			np.xMs = (float)xMs;
			np.y = (float)(((pitchCenterY(note) - atPos.y()) /
					(double)m_keyLineHeight * 100.0 - note->tuningCents()) / 10.0);
			np.shape = 'p'; // spline: bends through neighbouring points
			note->pitchPoints().insert(idx, np);
			return idx;
		};
		if (me->button() == Qt::RightButton)
		{
			Note* hNote = nullptr;
			int hIdx = -1;
			if (hitTestPitchHandle(pos, hNote, hIdx))
			{
				QMenu menu;
				const char curShape = hNote->pitchPoints()[hIdx].shape;
				auto addShape = [&](const QString& label, char shape) {
					QAction* a = menu.addAction(label);
					a->setCheckable(true);
					a->setChecked(curShape == shape);
					connect(a, &QAction::triggered, this,
							[this, hNote, hIdx, shape]() {
								m_midiClip->addJournalCheckPoint();
								hNote->pitchPoints()[hIdx].shape = shape;
								m_midiClip->dataChanged();
								update();
							});
				};
				addShape(tr("Ease in-out"), 's');
				addShape(tr("Linear"), 'l');
				addShape(tr("Ease in"), 'i');
				addShape(tr("Ease out"), 'o');
				addShape(tr("Smooth (spline)"), 'p');
				if (hIdx == 0)
				{
					QAction* snapA = menu.addAction(tr("Snap to previous pitch"));
					snapA->setCheckable(true);
					snapA->setChecked(hNote->pitchSnapFirst());
					connect(snapA, &QAction::toggled, this, [this, hNote](bool on) {
						m_midiClip->addJournalCheckPoint();
						hNote->setPitchSnapFirst(on);
						m_midiClip->dataChanged();
						update();
					});
				}
				if (hIdx != 0 && hIdx != (int)hNote->pitchPoints().size() - 1)
				{
					QAction* delA = menu.addAction(tr("Delete pitch point"));
					connect(delA, &QAction::triggered, this, [this, hNote, hIdx]() {
						m_midiClip->addJournalCheckPoint();
						hNote->pitchPoints().erase(hNote->pitchPoints().begin() + hIdx);
						m_midiClip->dataChanged();
						update();
					});
				}
				menu.exec(me->globalPosition().toPoint());
				return;
			}
			Note* cNote = nullptr;
			int cIdx = -1;
			bool cOnPoint = false;
			if (hitTestPitchCurve(pos, cNote, cIdx, cOnPoint) && !cOnPoint)
			{
				QMenu menu;
				QAction* addA = menu.addAction(tr("Add pitch point here"));
				connect(addA, &QAction::triggered, this, [this, cNote, cIdx, pos, addPointAt]() {
					m_midiClip->addJournalCheckPoint();
					addPointAt(cNote, cIdx, pos);
					m_midiClip->dataChanged();
					update();
				});
				menu.exec(me->globalPosition().toPoint());
				return;
			}
			if (m_editMode == EditMode::Select)
			{
				if (Note* bodyNote = noteUnderMouse())
				{
					QMenu menu;
					QAction* addA = menu.addAction(tr("Add pitch point here"));
					connect(addA, &QAction::triggered, this, [this, bodyNote, pos, addPointAt]() {
						m_midiClip->addJournalCheckPoint();
						addPointAt(bodyNote, 0, pos);
						m_midiClip->dataChanged();
						update();
					});
					menu.exec(me->globalPosition().toPoint());
					return;
				}
			}
		}
		else if (me->button() == Qt::LeftButton &&
				!(me->modifiers() & Qt::ControlModifier) &&
				!(m_editMode == EditMode::Detuning &&
						(me->modifiers() & Qt::ShiftModifier)))
		{
			Note* hNote = nullptr;
			int hIdx = -1;
			bool onPoint = false;
			if (hitTestPitchCurve(pos, hNote, hIdx, onPoint))
			{
				m_midiClip->addJournalCheckPoint();
				m_pitchDragNote = hNote;
				m_pitchDragIsNew = !onPoint;
				m_pitchDragDrawMode = false;
				if (!onPoint)
					hIdx = addPointAt(hNote, hIdx, pos);
				m_pitchDragIndex = hIdx;
				m_action = Action::PitchPoint;
				applyPitchPointDrag(pos, me->modifiers());
				return;
			}
		}
	}

	// -- UTAU pitch draw tool: freehand-stamp PITD deviation over notes
	// (OU DrawPitchState; deviation vs the sampled base pitch curve).
	if (isUtauClip() && m_editMode == EditMode::PitchDraw &&
			me->button() == Qt::LeftButton &&
			pos.x() >= noteEditLeft() && pos.x() <= noteEditRight() &&
			pos.y() >= keyAreaTop() && pos.y() < keyAreaBottom())
	{
		m_midiClip->addJournalCheckPoint();
		m_pitdDragPoints.clear();
		m_pitchDrawLastTick = -1;
		m_pitdLastVal = 0;
		m_action = Action::PitchDrawDrag;
		stampPitchDraw(pos);
		return;
	}

	// -- Knife
	if (m_editMode == EditMode::Knife && me->button() == Qt::LeftButton)
	{
		updateKnifePos(me, true);
		m_knifeDown = true;
		update();
		return;
	}

	if (m_editMode == EditMode::Strum && me->button() == Qt::LeftButton)
	{
		// Only strum if the user is dragging a selected note
		if (Note* note = noteUnderMouse(); note && note->selected())
		{
			updateStrumPos(me, true, me->modifiers() & Qt::ShiftModifier);
			m_strumEnabled = true;
			update();
		}
		return;
	}

	if (m_editMode == EditMode::Detuning)
	{
		// Let users access automation editor with shift-click, if they want the old functionality
		Note* clickedNote = noteUnderMouse();
		if (clickedNote && me->modifiers() & Qt::ShiftModifier)
		{
			if (clickedNote->detuning() == nullptr)
			{
				clickedNote->createDetuning();
				AutomationClip* detuningClip = clickedNote->detuning()->automationClip();
				connect(detuningClip, SIGNAL(dataChanged()), this, SLOT(update()));
			}
			getGUI()->automationEditor()->setGhostMidiClip(m_midiClip);
			getGUI()->automationEditor()->open(clickedNote->detuning()->automationClip());
			return;
		}

		// Only the currently selected notes are used for detuning
		// If the user is clicking on a note without any others selected, make that note selected so that it will be counted
		if (clickedNote && !clickedNote->selected() && getSelectedNotes().empty())
		{
			clickedNote->setSelected(true);
			// If there are already automation nodes in the detuning curve, don't immediately place a new when the user clicks on the note to select it
			if (clickedNote->detuning() && clickedNote->detuning()->hasAutomation()) { return; }
		}

		// Create detuning curves for each note if they don't have them already
		for (Note* note: getSelectedNotes())
		{
			if (note->detuning() == nullptr)
			{
				note->createDetuning();
				AutomationClip* detuningClip = note->detuning()->automationClip();
				connect(detuningClip, SIGNAL(dataChanged()), this, SLOT(update()));
			}
		}

		m_midiClip->addJournalCheckPoint();

		// Perform the dragging/adding/removing of automation nodes
		updateParameterEditPos(me, Note::ParameterType::Detuning);
		return;
	}

	// if holding control, go to selection mode unless shift is also pressed
	if( me->modifiers() & Qt::ControlModifier && m_editMode != EditMode::Select )
	{
		m_ctrlMode = m_editMode;
		m_editMode = EditMode::Select;
		setCursor( Qt::ArrowCursor );
		update();
	}

	// keep track of the point where the user clicked down
	if( me->button() == Qt::LeftButton )
	{
		m_moveStartX = pos.x();
		m_moveStartY = pos.y();
	}

	if (me->button() == Qt::LeftButton
		&& pos.y() > keyAreaBottom() && pos.y() < noteEditTop())
	{
		// resizing the note edit area
		m_action = Action::ResizeNoteEditArea;
		return;
	}

	if (pos.y() > PR_TOP_MARGIN)
	{
		bool edit_note = (pos.y() > noteEditTop());

		int key_num = getKey(pos.y());

		int x = pos.x();


		if (x > m_whiteKeyWidth)
		{
			// set, move or resize note

			x -= m_whiteKeyWidth;

			// get tick in which the user clicked
			int pos_ticks = x * TimePos::ticksPerBar() / m_ppb +
							m_currentPosition;


			// get note-vector of current MIDI clip
			const NoteVector & notes = m_midiClip->notes();

			// will be our iterator in the following loop
			auto it = notes.rbegin();

			// loop through whole note-vector...
			while (it != notes.rend())
			{
				Note *note = *it;
				TimePos len = note->length();
				if( len < 0 )
				{
					len = 4;
				}
				// and check whether the user clicked on an
				// existing note or an edit-line
				if( pos_ticks >= note->pos() &&
						len > 0 &&
					(
					( ! edit_note &&
					pos_ticks <= note->pos() + len &&
					note->key() == key_num )
					||
					( edit_note &&
					pos_ticks <= note->pos() +
						NOTE_EDIT_LINE_WIDTH * TimePos::ticksPerBar() / m_ppb )
					)
					)
				{
					break;
				}
				++it;
			}

			// first check whether the user clicked in note-edit-
			// area
			if( edit_note )
			{
				m_midiClip->addJournalCheckPoint();
				// scribble note edit changes
				mouseMoveEvent( me );
				return;
			}
			// left button??
			else if( me->button() == Qt::LeftButton &&
							m_editMode == EditMode::Draw )
			{
				// whether this action creates new note(s) or not
				bool is_new_note = false;

				Note * created_new_note = nullptr;
				// did it reach end of vector because
				// there's no note??
				if (it == notes.rend())
				{
					is_new_note = true;
					m_midiClip->addJournalCheckPoint();

					// then set new note

					// clear selection and select this new note
					clearSelectedNotes();

					// +32 to quanitize the note correctly when placing notes with
					// the mouse.  We do this here instead of in note.quantized
					// because live notes should still be quantized at the half.
					TimePos note_pos( pos_ticks - ( quantization() / 2 ) );
					TimePos note_len( newNoteLen() );

					Note new_note( note_len, note_pos, key_num );
					new_note.setSelected( true );
					new_note.setPanning( m_lastNotePanning );
					new_note.setVolume( m_lastNoteVolume );
					if (isUtauClip())
					{
						// OU CreateNote default portamento points (-40ms/+40ms).
						new_note.setPitchPoints({
								{-40.0f, 0.0f, 's'}, {40.0f, 0.0f, 's'}});
						new_note.setPitchSnapFirst(true);
					}
					created_new_note = m_midiClip->addNote( new_note );

					const InstrumentFunctionNoteStacking::Chord & chord = InstrumentFunctionNoteStacking::ChordTable::getInstance()
						.getChordByName( m_chordModel.currentText() );

					if( ! chord.isEmpty() )
					{
						// if a chord is selected, create following notes in chord
						// or arpeggio mode
						const bool arpeggio = me->modifiers() & Qt::ShiftModifier;
						for( int i = 1; i < chord.size(); i++ )
						{
							if( arpeggio )
							{
								note_pos += note_len;
							}
							Note new_note( note_len, note_pos, key_num + chord[i] );
							new_note.setSelected( true );
							new_note.setPanning( m_lastNotePanning );
							new_note.setVolume( m_lastNoteVolume );
							if (isUtauClip())
							{
								new_note.setPitchPoints({
										{-40.0f, 0.0f, 's'}, {40.0f, 0.0f, 's'}});
								new_note.setPitchSnapFirst(true);
							}
							m_midiClip->addNote( new_note );
						}
					}

					// reset it so that it can be used for
					// ops (move, resize) after this
					// code-block
					it = notes.rbegin();
					while (it != notes.rend() && *it != created_new_note)
					{
						++it;
					}
				}

				Note *current_note = *it;
				m_currentNote = current_note;
				m_lastNotePanning = current_note->getPanning();
				m_lastNoteVolume = current_note->getVolume();
				m_lenOfNewNotes = current_note->length();

				// remember which key and tick we started with
				m_mouseDownKey = m_startKey;
				m_mouseDownTick = m_currentPosition;

				//If clicked on an unselected note, remove selection and select that new note
				if (!m_currentNote->selected())
				{
					clearSelectedNotes();
					m_currentNote->setSelected( true );
				}

				auto selectedNotes = getSelectedNotes();

				m_moveBoundaryLeft = selectedNotes.front()->pos().getTicks();
				m_moveBoundaryRight = selectedNotes.front()->endPos();
				m_moveBoundaryBottom = selectedNotes.front()->key();
				m_moveBoundaryTop = m_moveBoundaryBottom;

				//Figure out the bounding box of all the selected notes
				for (Note *note: selectedNotes)
				{
					// remember note starting positions
					note->setOldKey( note->key() );
					note->setOldPos( note->pos() );
					note->setOldLength( note->length() );

					m_moveBoundaryLeft = qMin(note->pos().getTicks(), (tick_t) m_moveBoundaryLeft);
					m_moveBoundaryRight = qMax((int) note->endPos(), m_moveBoundaryRight);
					m_moveBoundaryBottom = qMin(note->key(), m_moveBoundaryBottom);
					m_moveBoundaryTop = qMax(note->key(), m_moveBoundaryTop);
				}

				// clicked at the "tail" of the note?
				if (x + m_currentPosition * m_ppb / TimePos::ticksPerBar() >
						m_currentNote->endPos() * m_ppb / TimePos::ticksPerBar() - resizeGripWidth(*m_currentNote)
					&& m_currentNote->length() > 0 )
				{
					m_midiClip->addJournalCheckPoint();
					// then resize the note
					m_action = Action::ResizeNote;

					//Calculate the minimum length we should allow when resizing
					//each note, and let all notes use the smallest one found
					m_minResizeLen = quantization();
					for (Note *note : selectedNotes)
					{
						//Notes from the pattern editor can have a negative length, so
						//change their length to the displayed one before resizing
						if (note->oldLength() <= 0) { note->setOldLength(4); }
						//Let the note be sized down by quantized increments, stopping
						//when the next step down would result in a negative length
						int thisMin = note->oldLength() % quantization();
						//The initial value for m_minResizeLen is the minimum length of
						//a note divisible by the current Q. Therefore we ignore notes
						//where thisMin == 0 when checking for a new minimum
						if (thisMin > 0 && thisMin < m_minResizeLen) { m_minResizeLen = thisMin; }
					}

					// set resize-cursor
					setCursor( Qt::SizeHorCursor );
				}
				else
				{
					if( ! created_new_note )
					{
						m_midiClip->addJournalCheckPoint();
					}

					// otherwise move it
					m_action = Action::MoveNote;

					// set move-cursor
					setCursor( Qt::SizeAllCursor );

					// if they're holding shift, copy all selected notes
					if( ! is_new_note && me->modifiers() & Qt::ShiftModifier )
					{
						for (Note *note: selectedNotes)
						{
							Note *newNote = m_midiClip->addNote(*note, false);
							newNote->setSelected(false);
						}

						if (!selectedNotes.empty())
						{
							// added new notes, so must update engine, song, etc
							Engine::getSong()->setModified();
							update();
							getGUI()->songEditor()->update();
						}
					}

					// play the note
					testPlayNote( m_currentNote );
				}

				Engine::getSong()->setModified();
			}
			else if( ( me->buttons() == Qt::RightButton &&
							m_editMode == EditMode::Draw ) ||
					m_editMode == EditMode::Erase )
			{
				// erase single note
				m_mouseDownRight = true;
				if (it != notes.rend())
				{
					m_midiClip->addJournalCheckPoint();
					m_midiClip->removeNote( *it );
					Engine::getSong()->setModified();
				}
			}
			else if( me->button() == Qt::LeftButton &&
							m_editMode == EditMode::Select )
			{
				// select an area of notes

				m_selectStartTick = pos_ticks;
				m_selectedTick = 0;
				m_selectStartKey = key_num;
				m_selectedKeys = 1;
				m_action = Action::SelectNotes;

				// call mousemove to fix glitch where selection
				// appears in wrong spot on mousedown
				mouseMoveEvent( me );
			}

			update();
		}
		else if (pos.y() < keyAreaBottom())
		{
			// reference to last key needed for both
			// right click (used for copy all keys on note)
			// and for playing the key when left-clicked
			m_lastKey = key_num;

			// clicked on keyboard on the left
			if( me->buttons() == Qt::RightButton )
			{
				// right click - tone marker contextual menu
				m_pianoKeySelected = getKey(pos.y());
				m_semiToneMarkerMenu->popup(mapToGlobal(pos));
			}
			else if( me->buttons() == Qt::LeftButton )
			{
				// left click - play the note
				int v = ((float) x) / ((float) m_whiteKeyWidth) * MidiDefaultVelocity;
				if (isUtauClip())
				{
					// UTAU: clicking/holding the piano key previews the
					// voicebank slice directly, sustained while held.
					startUtauDirectPreview(key_num, QString(), QString(), v, true);
				}
				else
				{
					m_midiClip->instrumentTrack()->pianoModel()->handleKeyPress(key_num, v);
					// if a chord is set, play the chords notes as well:
					playChordNotes(key_num, v);
				}
			}
		}
		else
		{
			if( me->buttons() == Qt::LeftButton )
			{
				// clicked in the box below the keys to the left of note edit area
				m_noteEditMode = (NoteEditMode)(((int)m_noteEditMode)+1);
				if( m_noteEditMode == NoteEditMode::Count )
				{
					m_noteEditMode = (NoteEditMode) 0;
				}
				repaint();
			}
			else if( me->buttons() == Qt::RightButton )
			{
				// pop menu asking which one they want to edit
				m_noteEditMenu->popup(mapToGlobal(pos));
			}
		}
	}
}




void PianoRoll::mouseDoubleClickEvent(QMouseEvent * me )
{
	if( ! hasValidMidiClip() )
	{
		return;
	}

	const auto pos = position(me);

	// UTAU phoneme lane: double-click an alias label to edit the
	// phoneme override for that phoneme (OU LyricBoxPhoneme): forced
	// alias plus offset/preutter/overlap/attack/release deltas,
	// pre-filled from the note's stored override.
	if (isUtauClip() && pos.x() >= noteEditLeft() && pos.x() <= noteEditRight() &&
			pos.y() >= phonemeLaneTop() && pos.y() < phonemeLaneTop() + PHONEME_LANE_HEIGHT)
	{
		int ai = -1;
		if (hitTestPhonemeAlias(pos, ai))
		{
			if (auto* phInst = phonemeLaneInstrument(this, m_midiClip))
			{
				const auto timeline = phInst->phonemeTimeline();
				if (ai >= 0 && ai < (int)timeline.size() && timeline[ai].note)
				{
					auto* note = const_cast<Note*>(timeline[ai].note);
					auto& ovr = note->phonemeOverride(timeline[ai].overrideIndex);
					QDialog dlg(this);
					dlg.setWindowTitle(tr("Phoneme override"));
					auto* dlgLayout = new QVBoxLayout(&dlg);
					auto* infoLbl = new QLabel(tr("Phoneme: %1\nNote lyric: %2 (pitch %3)%4")
							.arg(timeline[ai].alias,
								note->lyric().isEmpty() ? tr("(default)") : note->lyric(),
								QString::number(note->key()),
								timeline[ai].overrideIndex == 1 ? tr(", trailing VC")
								: timeline[ai].overrideIndex == 2 ? tr(", preC") : QString()),
							&dlg);
					infoLbl->setWordWrap(true);
					dlgLayout->addWidget(infoLbl);
					auto* form = new QFormLayout;
					auto* aliasEdit = new QLineEdit(
							ovr.alias.isEmpty() ? timeline[ai].alias : ovr.alias, &dlg);
					aliasEdit->setPlaceholderText(
							tr("%1 (automatic)").arg(timeline[ai].alias));
					form->addRow(tr("Override alias (empty = automatic):"), aliasEdit);
					auto addDeltaSpin = [&form, &dlg](const QString& label, double value,
							double lo, double hi, const QString& suffix) {
						auto* spin = new QDoubleSpinBox(&dlg);
						spin->setRange(lo, hi);
						spin->setDecimals(1);
						spin->setSingleStep(1.0);
						spin->setSuffix(suffix);
						spin->setValue(value);
						form->addRow(label, spin);
						return spin;
					};
					auto* offsetSpin = addDeltaSpin(tr("Position offset:"),
							ovr.offsetTicks, -960, 960, tr(" ticks"));
					auto* preSpin = addDeltaSpin(tr("Preutterance delta:"),
							ovr.preutterDelta, -500, 500, tr(" ms"));
					auto* ovlSpin = addDeltaSpin(tr("Overlap delta:"),
							ovr.overlapDelta, -500, 500, tr(" ms"));
					auto* atkSpin = addDeltaSpin(tr("Attack delta:"),
							ovr.attackDelta, -500, 500, tr(" ms"));
					auto* relSpin = addDeltaSpin(tr("Release delta:"),
							ovr.releaseDelta, -500, 500, tr(" ms"));
					dlgLayout->addLayout(form);
					auto* resetBtn = new QPushButton(tr("Reset override"), &dlg);
					connect(resetBtn, &QPushButton::clicked, &dlg, [aliasEdit, offsetSpin,
							preSpin, ovlSpin, atkSpin, relSpin]() {
						aliasEdit->clear();
						offsetSpin->setValue(0);
						preSpin->setValue(0);
						ovlSpin->setValue(0);
						atkSpin->setValue(0);
						relSpin->setValue(0);
					});
					dlgLayout->addWidget(resetBtn);
					auto* buttons = new QDialogButtonBox(
							QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
					connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
					connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
					dlgLayout->addWidget(buttons);
					if (dlg.exec() == QDialog::Accepted)
					{
						m_midiClip->addJournalCheckPoint();
						ovr.alias = aliasEdit->text().trimmed();
						ovr.offsetTicks = (float)offsetSpin->value();
						ovr.preutterDelta = (float)preSpin->value();
						ovr.overlapDelta = (float)ovlSpin->value();
						ovr.attackDelta = (float)atkSpin->value();
						ovr.releaseDelta = (float)relSpin->value();
						m_midiClip->dataChanged();
						update();
					}
				}
			}
		}
		return;
	}

	// UTAU pitch points: double-click a handle to delete it.
	if (isUtauClip() && pos.x() >= noteEditLeft() && pos.x() <= noteEditRight() &&
			pos.y() >= keyAreaTop() && pos.y() < keyAreaBottom())
	{
		Note* hNote = nullptr;
		int hIdx = -1;
		if (hitTestPitchHandle(pos, hNote, hIdx))
		{
			m_midiClip->addJournalCheckPoint();
			hNote->pitchPoints().erase(hNote->pitchPoints().begin() + hIdx);
			m_midiClip->dataChanged();
			update();
			return;
		}
	}

	// if they clicked in the note edit area, enter value for the volume bar
	if (pos.x() > noteEditLeft() && pos.x() < noteEditRight()
		&& pos.y() > noteEditTop() && pos.y() < noteEditBottom())
	{
		// get values for going through notes
		int pixel_range = 4;
		int x = pos.x() - m_whiteKeyWidth;
		const int ticks_start = ( x-pixel_range/2 ) *
					TimePos::ticksPerBar() / m_ppb + m_currentPosition;
		const int ticks_end = ( x+pixel_range/2 ) *
					TimePos::ticksPerBar() / m_ppb + m_currentPosition;
		const int ticks_middle = x * TimePos::ticksPerBar() / m_ppb + m_currentPosition;

		// go through notes to figure out which one we want to change
		bool altPressed = me->modifiers() & Qt::AltModifier;
		NoteVector nv;
		for ( Note * i : m_midiClip->notes() )
		{
			if( i->withinRange( ticks_start, ticks_end ) || ( i->selected() && !altPressed ) )
			{
				nv.push_back(i);
			}
		}
		// make sure we're on a note
		if( nv.size() > 0 )
		{
			const Note * closest = nullptr;
			int closest_dist = 9999999;
			// if we caught multiple notes and we're not editing a
			// selection, find the closest...
			if( nv.size() > 1 && !isSelection() )
			{
				for ( const Note * i : nv )
				{
					const int dist = qAbs( i->pos().getTicks() - ticks_middle );
					if( dist < closest_dist ) { closest = i; closest_dist = dist; }
				}
				// ... then remove all notes from the vector that aren't on the same exact time
				auto it = nv.begin();
				while (it != nv.end())
				{
					const Note *note = *it;
					if( note->pos().getTicks() != closest->pos().getTicks() )
					{
						it = nv.erase( it );
					}
					else
					{
						it++;
					}
				}
			}
			enterValue( &nv );
		}
	}
	else if (Note* clickedNote = noteUnderMouse())
	{
		// Double-clicked a note in the piano area: edit its lyric/text
		// (used e.g. as the UTAU lyric by the UTAU instrument).
		bool ok = false;
		const QString text = QInputDialog::getText(this, tr("Note lyric"),
				tr("Lyric for this note (empty = default):"),
				QLineEdit::Normal, clickedNote->lyric(), &ok);
		if (ok)
		{
			const QString newLyric = text.trimmed();
			const bool applyToSelection =
					clickedNote->selected() && getSelectedNotes().size() > 1;
			bool changed = false;
			if (applyToSelection)
			{
				for (Note* n : getSelectedNotes())
				{
					if (n != nullptr && n->lyric() != newLyric)
					{
						changed = true;
						break;
					}
				}
			}
			else
			{
				changed = clickedNote->lyric() != newLyric;
			}
			if (!changed)
				return;
			m_midiClip->addJournalCheckPoint();
			if (applyToSelection)
			{
				for (Note* n : getSelectedNotes())
				{
					if (n != nullptr)
						n->setLyric(newLyric);
				}
			}
			else
			{
				clickedNote->setLyric(newLyric);
			}
			update();
		}
	}
	else
	{
		QWidget::mouseDoubleClickEvent(me);
	}
}




Note* PianoRoll::panelTargetNote()
{
	if (m_currentNote)
		return m_currentNote;
	const NoteVector selected = getSelectedNotes();
	return selected.empty() ? nullptr : selected.front();
}

void PianoRoll::startUtauDirectPreview(int key, const QString& lyric,
		const QString& voiceColor, int velocity, bool sustainLoop, int toneShift)
{
	if (!isUtauClip())
		return;
	if (auto* inst = phonemeLaneInstrument(this, m_midiClip))
		inst->previewVoicebankNote(key, lyric, voiceColor, velocity, sustainLoop, toneShift);
	m_utauPreviewActive = true;
}

void PianoRoll::stopUtauDirectPreview()
{
	m_utauPreviewActive = false;
	if (!isUtauClip())
		return;
	if (auto* inst = phonemeLaneInstrument(this, m_midiClip))
		inst->stopVoicebankPreview();
}

void PianoRoll::testPlayNote( Note * n )
{
	m_lastKey = n->key();

	if( ! n->isPlaying() && ! m_recording && ! m_stepRecorder.isRecording())
	{
		n->setIsPlaying( true );

		const int baseVelocity = m_midiClip->instrumentTrack()->midiPort()->baseVelocity();

		if (isUtauClip())
		{
			// UTAU: preview only while the note is clicked and held
			// (press starts it, release stops it via pauseTestNotes /
			// mouseReleaseEvent) - straight from the voicebank slice
			// for this note's lyric/color/pitch.
			startUtauDirectPreview(n->key(), n->lyric(), n->voiceColor(),
					n->midiVelocity(baseVelocity), true, n->toneShift());
			m_utauPreviewActive = true;
		}
		else
		{
			m_midiClip->instrumentTrack()->pianoModel()->handleKeyPress(n->key(), n->midiVelocity(baseVelocity));

			// if a chord is set, play the chords notes as well:
			playChordNotes(n->key(), n->midiVelocity(baseVelocity));

			MidiEvent event( MidiMetaEvent, -1, n->key(), panningToMidi( n->getPanning() ) );

			event.setMetaEvent( MidiNotePanning );

			m_midiClip->instrumentTrack()->processInEvent( event, 0 );
		}
	}
}




void PianoRoll::pauseTestNotes( bool pause )
{
	if (pause && m_utauPreviewActive)
		stopUtauDirectPreview();
	for (Note *note : m_midiClip->notes())
	{
		if( note->isPlaying() )
		{
			if( pause )
			{
				// stop note
				m_midiClip->instrumentTrack()->pianoModel()->handleKeyRelease( note->key() );

				// if a chord was set, stop the chords notes as well:
				pauseChordNotes(note->key());
			}
			else
			{
				// start note
				note->setIsPlaying( false );
				testPlayNote( note );
			}
		}
	}
}

void PianoRoll::playChordNotes(int key, int velocity)
{
	// if a chord is set, play the chords notes beside the base note.
	Piano *pianoModel = m_midiClip->instrumentTrack()->pianoModel();
	const InstrumentFunctionNoteStacking::Chord & chord =
			InstrumentFunctionNoteStacking::ChordTable::getInstance().getChordByName(
				m_chordModel.currentText());
	if (!chord.isEmpty())
	{
		for (int i = 1; i < chord.size(); ++i)
		{
			pianoModel->handleKeyPress(key + chord[i], velocity);
		}
	}
}

void PianoRoll::pauseChordNotes(int key)
{
	// if a chord was set, stop the chords notes beside the base note.
	Piano *pianoModel = m_midiClip->instrumentTrack()->pianoModel();
	const InstrumentFunctionNoteStacking::Chord & chord =
			InstrumentFunctionNoteStacking::ChordTable::getInstance().getChordByName(
				m_chordModel.currentText());
	if (!chord.isEmpty())
	{
		for (int i = 1; i < chord.size(); ++i)
		{
			pianoModel->handleKeyRelease(key + chord[i]);
		}
	}
}

void PianoRoll::setKnifeAction()
{
	if (m_editMode != EditMode::Knife)
	{
		m_knifeMode = m_editMode;
		m_editMode = EditMode::Knife;
		m_action = Action::Knife;
		m_knifeDown = false;
		setCursor(Qt::ArrowCursor);
		update();

		TextFloat::displayMessage(tr("Knife Tool"),
			tr("Click and drag over notes to cut along a line\nHold Shift to automatically remove short ends"),
			embed::getIconPixmap("edit_knife"), 4000);
	}
}

void PianoRoll::cancelKnifeAction()
{
	m_editMode = m_knifeMode;
	m_action = Action::None;
	m_knifeDown = false;
	update();
}

void PianoRoll::setStrumAction()
{
	if (m_editMode != EditMode::Strum)
	{
		m_strumMode = m_editMode;
		m_editMode = EditMode::Strum;
		m_action = Action::Strum;
		m_strumEnabled = false;
		setupSelectedChords();
		setCursor(Qt::ArrowCursor);
		update();
	}
}

void PianoRoll::cancelStrumAction()
{
	m_editMode = m_strumMode;
	m_action = Action::None;
	m_strumEnabled = false;
	update();
}

void PianoRoll::testPlayKey( int key, int velocity, int pan )
{
	if (isUtauClip())
	{
		// Glissando/click across piano keys: each key previews its
		// voicebank slice directly, sustained while held (replaces
		// the previous key).
		m_lastKey = key;
		startUtauDirectPreview(key, QString(), QString(), velocity, true);
		return;
	}
	Piano *pianoModel = m_midiClip->instrumentTrack()->pianoModel();
	// turn off old key
	pianoModel->handleKeyRelease( m_lastKey );
	// if a chord was set, stop the chords notes as well
	pauseChordNotes(m_lastKey);

	// remember which one we're playing
	m_lastKey = key;

	// play new key
	pianoModel->handleKeyPress( key, velocity );
	// and if a chord is set, play chord notes:
	playChordNotes(key, velocity);
}




void PianoRoll::computeSelectedNotes(bool shift)
{
	if( m_selectStartTick == 0 &&
		m_selectedTick == 0 &&
		m_selectStartKey == 0 &&
		m_selectedKeys == 0 )
	{
		// don't bother, there's no selection
		return;
	}

	// setup selection-vars
	int sel_pos_start = m_selectStartTick;
	int sel_pos_end = m_selectStartTick+m_selectedTick;
	if( sel_pos_start > sel_pos_end )
	{
		qSwap<int>( sel_pos_start, sel_pos_end );
	}

	int sel_key_start = m_selectStartKey - m_startKey + 1;
	int sel_key_end = sel_key_start + m_selectedKeys;
	if( sel_key_start > sel_key_end )
	{
		qSwap<int>( sel_key_start, sel_key_end );
	}

	//int y_base = noteEditTop() - 1;
	if( hasValidMidiClip() )
	{
		for( Note *note : m_midiClip->notes() )
		{
			// make a new selection unless they're holding shift
			if( ! shift )
			{
				note->setSelected( false );
			}

			int len_ticks = note->length();

			if( len_ticks == 0 )
			{
				continue;
			}
			else if( len_ticks < 0 )
			{
				len_ticks = 4;
			}

			const int key = note->key() - m_startKey + 1;

			int pos_ticks = note->pos();

			// if the selection even barely overlaps the note
			if( key > sel_key_start &&
				key <= sel_key_end &&
				pos_ticks + len_ticks > sel_pos_start &&
				pos_ticks < sel_pos_end )
			{
				// remove from selection when holding shift
				bool selected = shift && note->selected();
				note->setSelected( ! selected);
			}
		}
	}

	removeSelection();
	update();
}




void PianoRoll::mouseReleaseEvent( QMouseEvent * me )
{
	bool mustRepaint = false;

	s_textFloat->hide();

	// Quit knife mode or strum mode if we pressed and released the right mouse button
	if (m_editMode == EditMode::Knife && me->button() == Qt::RightButton)
	{
		cancelKnifeAction();
	}
	else if (m_editMode == EditMode::Strum && me->button() == Qt::RightButton)
	{
		cancelStrumAction();
	}

	if( me->button() & Qt::LeftButton )
	{
		mustRepaint = true;

		if( m_action == Action::SelectNotes && m_editMode == EditMode::Select )
		{
			// select the notes within the selection rectangle and
			// then destroy the selection rectangle
			computeSelectedNotes(
					me->modifiers() & Qt::ShiftModifier );
		}
		else if( m_action == Action::PhonemeDrag )
		{
			applyPhonemeDrag(position(me));
			m_phDragKind = 0;
			m_phDragInfoIdx = -1;
			m_phDragReset = false;
		}
		else if( m_action == Action::PitdDrag )
		{
			if (m_pitdSelecting)
			{
				m_pitdSelecting = false;
				m_pitdHasSel = m_pitdSelStartTick != m_pitdSelEndTick;
				if (m_pitdSelStartTick > m_pitdSelEndTick)
					std::swap(m_pitdSelStartTick, m_pitdSelEndTick);
			}
			else
			{
				applyCurveDrag(position(me), me->modifiers() & Qt::ShiftModifier,
						(me->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) ==
								(Qt::ControlModifier | Qt::ShiftModifier));
				if (!m_pitdDragPoints.isEmpty())
				{
					if (auto* inst = phonemeLaneInstrument(this, m_midiClip))
						inst->setPartCurvePoints(curveLaneAbbr(), m_pitdDragPoints);
					m_pitdDragPoints.clear();
				}
			}
			m_pitdLastTick = -1;
			m_pitdErase = false;
		}
		else if( m_action == Action::PitchDrawDrag )
		{
			stampPitchDraw(position(me));
			if (!m_pitdDragPoints.isEmpty())
			{
				if (auto* inst = phonemeLaneInstrument(this, m_midiClip))
					inst->setPartCurvePoints(QStringLiteral("pitd"), m_pitdDragPoints);
				m_pitdDragPoints.clear();
			}
			m_pitchDrawLastTick = -1;
		}
		else if( m_action == Action::PitchPoint )
		{
			applyPitchPointDrag(position(me), me->modifiers());
			// OU: dragging an interior point onto a neighbour deletes it.
			if (m_pitchDragNote && m_pitchDragIndex > 0)
			{
				auto& pts = m_pitchDragNote->pitchPoints();
				const int idx = m_pitchDragIndex;
				if (idx < (int)pts.size() && pts.size() > 2 && idx < (int)pts.size() - 1)
				{
					const Note* prevNote = nullptr;
					for (Note* cand : m_midiClip->notes())
						if (cand != m_pitchDragNote &&
								cand->pos().getTicks() < m_pitchDragNote->pos().getTicks() &&
								(!prevNote || cand->pos().getTicks() > prevNote->pos().getTicks()))
							prevNote = cand;
					const QPointF curPx = pitchPointPixel(m_pitchDragNote, prevNote, idx);
					for (int nb : {idx - 1, idx + 1})
					{
						const QPointF nbPx = pitchPointPixel(m_pitchDragNote, prevNote, nb);
						const double dx = curPx.x() - nbPx.x();
						const double dy = curPx.y() - nbPx.y();
						if (dx * dx + dy * dy < 64.0)
						{
							pts.erase(pts.begin() + idx);
							break;
						}
					}
				}
			}
			m_pitchDragNote = nullptr;
			m_pitchDragIndex = -1;
			m_pitchDragIsNew = false;
			m_pitchDragDrawMode = false;
			m_pitchStampedPoints.clear();
			m_pitchExistingXs.clear();
			m_midiClip->dataChanged();
		}
		else if( m_action == Action::MoveNote )
		{
			// we moved one or more notes so they have to be
			// moved properly according to new starting-
			// time in the note-array of clip
			m_midiClip->rearrangeAllNotes();

		}
		else if (m_action == Action::Strum || m_strumEnabled)
		{
			m_strumEnabled = false;
    }
		else if (m_action == Action::Knife && hasValidMidiClip())
		{
			bool deleteShortEnds = me->modifiers() & Qt::ShiftModifier;
			const NoteVector selectedNotes = getSelectedNotes();
			m_midiClip->splitNotesAlongLine(!selectedNotes.empty() ? selectedNotes : m_midiClip->notes(), TimePos(m_knifeStartTickPos), m_knifeStartKey, TimePos(m_knifeEndTickPos), m_knifeEndKey, deleteShortEnds);
			m_knifeDown = false;
		}

		if( m_action == Action::MoveNote || m_action == Action::ResizeNote )
		{
			// if we only moved one note, deselect it so we can
			// edit the notes in the note edit area
			if( selectionCount() == 1 )
			{
				clearSelectedNotes();
			}
		}
	}

	if (m_editMode == EditMode::Detuning || m_ctrlMode == EditMode::Detuning)
	{
		applyParameterEditPos(Note::ParameterType::Detuning);
	}

	if( me->button() & Qt::RightButton )
	{
		m_mouseDownRight = false;
		mustRepaint = true;
	}

	if( hasValidMidiClip() )
	{
		// stop UTAU held-note direct preview on release
		if (m_utauPreviewActive)
			stopUtauDirectPreview();

		// turn off all notes that are playing
		for ( Note *note : m_midiClip->notes() )
		{
			if( note->isPlaying() )
			{
				m_midiClip->instrumentTrack()->pianoModel()->
						handleKeyRelease( note->key() );
				pauseChordNotes(note->key());
				note->setIsPlaying( false );
			}
		}

		// stop playing keys that we let go of
		m_midiClip->instrumentTrack()->pianoModel()->
						handleKeyRelease( m_lastKey );
		pauseChordNotes(m_lastKey);
	}

	m_currentNote = nullptr;

	if (m_action != Action::Knife && m_action != Action::Strum)
	{
		m_action = Action::None;
	}

	if( m_editMode == EditMode::Draw )
	{
		setCursor( Qt::ArrowCursor );
	}

	if( mustRepaint )
	{
		repaint();
	}
}




void PianoRoll::mouseMoveEvent( QMouseEvent * me )
{
	if( ! hasValidMidiClip() )
	{
		update();
		return;
	}

	const auto pos = position(me);

	if (m_action == Action::PhonemeDrag)
	{
		applyPhonemeDrag(pos);
		return;
	}

	if (m_action == Action::PitchPoint)
	{
		applyPitchPointDrag(pos, me->modifiers());
		return;
	}

	if (m_action == Action::PitchDrawDrag)
	{
		stampPitchDraw(pos);
		return;
	}

	if (m_action == Action::PitdDrag)
	{
		if (m_pitdSelecting)
		{
			const int clipStartTick = m_midiClip->startPosition().getTicks();
			int tick = clipStartTick + m_currentPosition.getTicks() +
					(pos.x() - m_whiteKeyWidth) * TimePos::ticksPerBar() / std::max(1, m_ppb);
			const int q = quantization();
			if (q > 0)
				tick = (tick / q) * q;
			m_pitdSelEndTick = tick;
			update();
			return;
		}
		applyCurveDrag(pos, me->modifiers() & Qt::ShiftModifier,
				(me->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) ==
						(Qt::ControlModifier | Qt::ShiftModifier));
		return;
	}

	if( m_action == Action::None && me->buttons() == 0 )
	{
		// UTAU phoneme lane hover: highlight + SizeHor cursor on targets.
		if (isUtauClip() && pos.x() >= noteEditLeft() && pos.x() <= noteEditRight() &&
				pos.y() >= phonemeLaneTop() && pos.y() < phonemeLaneTop() + PHONEME_LANE_HEIGHT)
		{
			int hi = -1, hk = -1;
			const bool hit = hitTestPhoneme(pos, hi, hk);
			const int newHover = hit ? hi : -1;
			if (newHover != m_hoverInfoIdx)
			{
				m_hoverInfoIdx = newHover;
				update();
				if (newHover >= 0)
				{
					if (auto* instH = phonemeLaneInstrument(this, m_midiClip))
					{
						const auto tl = instH->phonemeTimeline();
						if (newHover < (int)tl.size() && tl[newHover].error)
							showTextFloat(tl[newHover].errorText, pos, 3000);
					}
				}
			}
			setCursor(hit && hk >= 0 ? Qt::SizeHorCursor : Qt::ArrowCursor);
			return;
		}
		// When cursor is between note editing area and volume/panning
		// area show vertical size cursor.
		if (pos.y() > keyAreaBottom() && pos.y() < noteEditTop())
		{
			setCursor( Qt::SizeVerCursor );
			return;
		}
	}
	else if( m_action == Action::ResizeNoteEditArea )
	{
		// Don't try to show more keys than the full keyboard, bail if trying to
		if (m_pianoKeysVisible == NumKeys && pos.y() > m_moveStartY)
		{
			return;
		}
		int newHeight = height() - pos.y();
		if (pos.y() < KEY_AREA_MIN_HEIGHT)
		{
			newHeight = height() - KEY_AREA_MIN_HEIGHT -
				PR_TOP_MARGIN - PR_BOTTOM_MARGIN; // - NOTE_EDIT_RESIZE_BAR
		}
		// change m_notesEditHeight and then repaint
		m_notesEditHeight = qMax(NOTE_EDIT_MIN_HEIGHT, newHeight);
		m_userSetNotesEditHeight = m_notesEditHeight;
		m_stepRecorderWidget.setBottomMargin(PR_BOTTOM_MARGIN + m_notesEditHeight);
		updateScrollbars();
		updatePositionLineHeight();
		repaint();
		return;
	}

	// Update Knife position if we are on knife mode
	if (m_editMode == EditMode::Knife)
	{
		updateKnifePos(me, false);
	}
	else if (m_editMode == EditMode::Detuning && (m_parameterEditDownLeft || m_parameterEditDownRight))
	{
		// Update the current dragging/adding/removal of automation nodes in the detuning curves of the selected notes.
		updateParameterEditPos(me, Note::ParameterType::Detuning);
	}
	// Update Strum position if we are in strum mode
	else if (m_editMode == EditMode::Strum && m_strumEnabled)
	{
		updateStrumPos(me, false, me->modifiers() & Qt::ShiftModifier);
	}
	else if (pos.y() > PR_TOP_MARGIN || m_action != Action::None)
	{
		// TODO convert this into a proper separate action so that it doesn't require
		// cursor to be within the bounds *while* dragging.
		// See: https://github.com/LMMS/lmms/pull/8389#issuecomment-4486111452
		bool edit_note = (pos.y() > noteEditTop())
			&& m_action != Action::SelectNotes;


		int key_num = getKey(pos.y());
		int x = pos.x();

		// see if they clicked on the keyboard on the left
		if (x < m_whiteKeyWidth && m_action == Action::None
		    && ! edit_note && key_num != m_lastKey
			&& me->buttons() & Qt::LeftButton )
		{
			// clicked on a key, play the note
			testPlayKey(key_num, ((float) x) / ((float) m_whiteKeyWidth) * MidiDefaultVelocity, 0);
			update();
			return;
		}

		x -= m_whiteKeyWidth;

		if( me->buttons() & Qt::LeftButton
			&& m_editMode == EditMode::Draw
			&& (m_action == Action::MoveNote || m_action == Action::ResizeNote ) )
		{
			// handle moving notes and resizing them
			bool replay_note = key_num != m_lastKey
							&& m_action == Action::MoveNote;
			const bool shiftCopy = m_action == Action::MoveNote && ( me->modifiers() & Qt::ShiftModifier ) && ! m_startedWithShift;
			// UTAU pitch drags glide the sounding preview voice
			// (portamento) instead of rebaking per semitone step.
			const bool utauGlide = replay_note && !shiftCopy && isUtauClip();

			if( !utauGlide && ( replay_note || ( m_action == Action::MoveNote && ( me->modifiers() & Qt::ShiftModifier ) && ! m_startedWithShift ) ) )
			{
				pauseTestNotes();
			}

			dragNotes(
				pos.x(),
				pos.y(),
				me->modifiers() & Qt::AltModifier,
				me->modifiers() & Qt::ShiftModifier,
				me->modifiers() & Qt::ControlModifier
			);

			if( utauGlide )
			{
				// previewVoicebankNote internally: cache hit -> publish
				// true-pitch slice; miss with voice sounding -> glide now
				// + async true-pitch bake; miss without voice -> bake.
				if( m_currentNote )
				{
					const int baseVelocity = m_midiClip->instrumentTrack()->midiPort()->baseVelocity();
					startUtauDirectPreview( m_currentNote->key(), m_currentNote->lyric(),
							m_currentNote->voiceColor(), m_currentNote->midiVelocity( baseVelocity ),
							true, m_currentNote->toneShift() );
					m_lastKey = m_currentNote->key();
				}
			}
			else if( replay_note && m_action == Action::MoveNote && !shiftCopy )
			{
				pauseTestNotes( false );
			}
		}
		else if( m_editMode != EditMode::Erase &&
			( edit_note || m_action == Action::ChangeNoteProperty ) &&
				( me->buttons() & Qt::LeftButton || me->buttons() & Qt::MiddleButton
				|| ( me->buttons() & Qt::RightButton && me->modifiers() & Qt::ShiftModifier ) ) )
		{
			// editing note properties

			// Change notes within a certain pixel range of where
			// the mouse cursor is
			int pixel_range = 14;

			// convert to ticks so that we can check which notes
			// are in the range
			int ticks_start = ( x-pixel_range/2 ) *
					TimePos::ticksPerBar() / m_ppb + m_currentPosition;
			int ticks_end = ( x+pixel_range/2 ) *
					TimePos::ticksPerBar() / m_ppb + m_currentPosition;

			// get note-vector of current MIDI clip
			const NoteVector & notes = m_midiClip->notes();

			// determine what volume/panning to set note to
			// if middle-click, set to defaults
			volume_t vol = DefaultVolume;
			panning_t pan = DefaultPanning;

			if( me->buttons() & Qt::LeftButton )
			{
				vol = std::clamp(static_cast<volume_t>(MinVolume
					+ static_cast<float>(std::max(0, noteEditBottom() - pos.y()))
					/ static_cast<float>(noteEditBottom() - noteEditTop())
					* (MaxVolume - MinVolume)), MinVolume, MaxVolume);

				pan = std::clamp(static_cast<panning_t>(PanningLeft
					+ static_cast<float>(std::max(0, noteEditBottom() - pos.y()))
					/ static_cast<float>(noteEditBottom() - noteEditTop())
					* (PanningRight - PanningLeft)), PanningLeft, PanningRight);
			}

			if( m_noteEditMode == NoteEditMode::Volume )
			{
				m_lastNoteVolume = vol;
				showVolTextFloat(vol, position(me));
			}
			else if( m_noteEditMode == NoteEditMode::Panning )
			{
				m_lastNotePanning = pan;
				showPanTextFloat(pan, position(me));
			}

			// When alt is pressed we only edit the note under the cursor
			bool altPressed = me->modifiers() & Qt::AltModifier;
			// We iterate from last note in MIDI clip to the first,
			// chronologically
			auto it = notes.rbegin();
			while (it != notes.rend())
			{
				Note* n = *it;

				bool isUnderPosition = n->withinRange( ticks_start, ticks_end );
				// Play note under the cursor
				if ( isUnderPosition ) { testPlayNote( n ); }
				// If note is:
				// Under the cursor, when there is no selection
				// Selected, and alt is not pressed
				// Under the cursor, selected, and alt is pressed
				if ( ( isUnderPosition && !isSelection() ) ||
					  ( n->selected() && !altPressed ) ||
					  ( isUnderPosition && n->selected() && altPressed )
					)
				{
					if( m_noteEditMode == NoteEditMode::Volume )
					{
						n->setVolume( vol );

						const int baseVelocity = m_midiClip->instrumentTrack()->midiPort()->baseVelocity();

						m_midiClip->instrumentTrack()->processInEvent( MidiEvent( MidiKeyPressure, -1, n->key(), n->midiVelocity( baseVelocity ) ) );
					}
					else if( m_noteEditMode == NoteEditMode::Panning )
					{
						n->setPanning( pan );
						MidiEvent evt( MidiMetaEvent, -1, n->key(), panningToMidi( pan ) );
						evt.setMetaEvent( MidiNotePanning );
						m_midiClip->instrumentTrack()->processInEvent( evt );
					}
				}
				else if( n->isPlaying() && !isSelection() )
				{
					// mouse not over this note, stop playing it.
					m_midiClip->instrumentTrack()->pianoModel()->handleKeyRelease( n->key() );
					pauseChordNotes(n->key());

					n->setIsPlaying( false );
				}


				++it;
			}

			// Emit MIDI clip has changed
			m_midiClip->dataChanged();
		}

		else if( me->buttons() == Qt::NoButton && m_editMode == EditMode::Draw )
		{
			// set move- or resize-cursor

			// get tick in which the cursor is posated
			int pos_ticks = ( x * TimePos::ticksPerBar() ) /
						m_ppb + m_currentPosition;

			// get note-vector of current MIDI clip
			const NoteVector & notes = m_midiClip->notes();

			// will be our iterator in the following loop
			auto it = notes.rbegin();

			// loop through whole note-vector...
			while (it != notes.rend())
			{
				Note *note = *it;
				// and check whether the cursor is over an
				// existing note
				if( pos_ticks >= note->pos() &&
			    		pos_ticks <= note->pos() +
							note->length() &&
					note->key() == key_num &&
					note->length() > 0 )
				{
					break;
				}
				++it;
			}

			// did it reach end of vector because there's
			// no note??
			if (it != notes.rend())
			{
				Note *note = *it;
				// x coordinate of the right edge of the note
				int noteRightX = ( note->pos() + note->length() -
					m_currentPosition) * m_ppb/TimePos::ticksPerBar();
				// cursor at the "tail" of the note?
				bool atTail = note->length() > 0 && x > noteRightX - resizeGripWidth(*note);
				Qt::CursorShape cursorShape = atTail ? Qt::SizeHorCursor :
													Qt::SizeAllCursor;
				setCursor( cursorShape );
			}
			else
			{
				// the cursor is over no note, so restore cursor
				setCursor( Qt::ArrowCursor );
			}
		}
		else if( me->buttons() & Qt::LeftButton &&
						m_editMode == EditMode::Select &&
						m_action == Action::SelectNotes )
		{
			// change size of selection

			// get tick in which the cursor is posated
			int pos_ticks = x * TimePos::ticksPerBar() / m_ppb +
							m_currentPosition;

			m_selectedTick = pos_ticks - m_selectStartTick;
			if( (int) m_selectStartTick + m_selectedTick < 0 )
			{
				m_selectedTick = -static_cast<int>(
							m_selectStartTick );
			}
			m_selectedKeys = key_num - m_selectStartKey;
			if( key_num <= m_selectStartKey )
			{
				--m_selectedKeys;
			}
		}
		else if( ( m_editMode == EditMode::Draw && me->buttons() & Qt::RightButton )
				|| ( m_editMode == EditMode::Erase && me->buttons() ) )
		{
			// holding down right-click to delete notes or holding down
			// any key if in erase mode

			// get tick in which the user clicked
			int pos_ticks = x * TimePos::ticksPerBar() / m_ppb +
							m_currentPosition;


			// get note-vector of current MIDI clip
			const NoteVector & notes = m_midiClip->notes();

			// will be our iterator in the following loop
			auto it = notes.begin();

			// loop through whole note-vector...
			while( it != notes.end() )
			{
				Note *note = *it;
				TimePos len = note->length();
				if( len < 0 )
				{
					len = 4;
				}
				// and check whether the user clicked on an
				// existing note or an edit-line
				if( pos_ticks >= note->pos() &&
						len > 0 &&
					(
					( ! edit_note &&
					pos_ticks <= note->pos() + len &&
					note->key() == key_num )
					||
					( edit_note &&
					pos_ticks <= note->pos() +
							NOTE_EDIT_LINE_WIDTH *
						TimePos::ticksPerBar() /
								m_ppb )
					)
					)
				{
					// delete this note
					it = m_midiClip->removeNote(it);
					Engine::getSong()->setModified();
				}
				else
				{
					++it;
				}
			}
		}
		else if (me->buttons() == Qt::NoButton && m_editMode != EditMode::Draw && m_editMode != EditMode::Knife && m_editMode != EditMode::Strum)
		{
			// Is needed to restore cursor when it previously was set to
			// Qt::SizeVerCursor (between keyAreaBottom and noteEditTop)
			setCursor( Qt::ArrowCursor );
		}
	}
	else
	{
		setCursor( Qt::ArrowCursor );
	}

	m_lastMouseX = pos.x();
	m_lastMouseY = pos.y();

	update();
}


void PianoRoll::updateParameterEditPos(QMouseEvent* me, Note::ParameterType paramType)
{
	// If this is the first time this function is called (not mouseMove or mouseRelease), initialize the variables.
	if (me->type() == QEvent::MouseButtonPress)
	{
		// Mouse button press event does not seem to remember buttons which are already pressed, so the || keeps the previous state.
		m_parameterEditDownLeft = m_parameterEditDownLeft || me->button() & Qt::LeftButton;
		// Do not allow right click mode if left click is already held.
		m_parameterEditDownRight = (m_parameterEditDownRight || me->button() & Qt::RightButton) && m_parameterEditDownLeft == false;
		m_lastParameterEditTick = std::nullopt;
		// Get the note with the closest automation curve to the mouse cursor
		m_parameterEditClickedNote = parameterEditNoteUnderMouse(paramType);
	}

	if (!m_parameterEditClickedNote) { return; }

	// Calculate the key and time of the mouse cursor in the piano roll
	int keyNum = getKey(me->y());
	int posTicks = (me->x() - m_whiteKeyWidth) *
			TimePos::ticksPerBar() / m_ppb + m_currentPosition;

	// Calculate the relative position of the mouse with respect to the note.
	TimePos relativePos = Note::quantized(posTicks - m_parameterEditClickedNote->pos(), quantization());
	int relativeKey = keyNum - m_parameterEditClickedNote->key();

	// Set the quantization of the automation editor to match the piano roll. This is not an ideal system, but it works.
	AutomationClip::setQuantization(quantization());

	// Loop through all of the selected notes and update the drag position in each.
	bool updateLastEditTick = true; // Only update m_lastParameterEditTick if the user isn't trying to drag the first node left/right, or any other node onto the first node.
	for (Note* note: getSelectedNotes())
	{
		AutomationClip* aClip = note->parameterCurve(paramType);
		if (aClip == nullptr) { continue; }
		// If left-clicking, add/drag a node.
		if (m_parameterEditDownLeft)
		{
			// Don't allow the user to drag the first node from the start of the note. They can drag it up and down, but if they try to move it from the first tick, apply the previous drag and start a new one to preserve the node
			if (m_lastParameterEditTick != std::nullopt && Note::quantized(m_lastParameterEditTick.value() - m_parameterEditClickedNote->pos(), quantization()) == 0 && relativePos != 0)
			{
				updateLastEditTick = false;
				aClip->setDragValue(0, relativeKey);
			}
			// Also, don't let the user drag another node onto the first node, since that creates issues with the first node changing height without the user intending it to
			else if (m_lastParameterEditTick != std::nullopt && Note::quantized(m_lastParameterEditTick.value() - m_parameterEditClickedNote->pos(), quantization()) > 0 && relativePos <= 0)
			{
				updateLastEditTick = false;
				aClip->setDragValue(quantization(), relativeKey);
			}
			else
			{
				aClip->setDragValue(relativePos, relativeKey);
			}
		}
		// If right-clicking, remove nodes.
		else if (m_parameterEditDownRight)
		{
			// If the last position of the mouse exists, remove all nodes which the mouse has dragged over since the last mouse event.
			// std::nullopt means there is no previous mouse position, meaning that the drag just started.
			if (m_lastParameterEditTick != std::nullopt)
			{
				// Don't allow the user to accidentally remove the default node at the very start of the note, by making sure the tick range is >= 1
				if (!(m_lastParameterEditTick.value() - m_parameterEditClickedNote->pos() == 0 && relativePos == 0))
				{
					aClip->removeNodes(std::max(1, m_lastParameterEditTick.value() - m_parameterEditClickedNote->pos()), std::max(TimePos{1}, relativePos));
				}
			}
			else
			{
				// If the drag just started, only remove at that one time pos
				// But don't allow the user to delete the first node
				if (relativePos != 0)
				{
					aClip->removeNode(relativePos);
				}
			}
		}
	}
	if (updateLastEditTick) { m_lastParameterEditTick = posTicks; }
}

void PianoRoll::applyParameterEditPos(Note::ParameterType paramType)
{
	// If the left button was just released, apply the drag on all of the notes' automation clips.
	if (m_parameterEditDownLeft)
	{
		for (Note* note: getSelectedNotes())
		{
			AutomationClip* aClip = note->parameterCurve(paramType);
			if (aClip == nullptr) { continue; }

			aClip->applyDragValue();
		}
	}
	m_parameterEditDownRight = false;
	m_parameterEditDownLeft = false;
	m_parameterEditClickedNote = nullptr;
}



void PianoRoll::updateKnifePos(QMouseEvent* me, bool initial)
{
	const auto pos = position(me);

	// Calculate the TimePos from the mouse
	int mouseViewportPosX = pos.x() - m_whiteKeyWidth;
	int mouseViewportPosY = keyAreaBottom() - 1 - pos.y();
	int mouseTickPos = mouseViewportPosX * TimePos::ticksPerBar() / m_ppb + m_currentPosition;
	int mouseKey = std::round(1.f * mouseViewportPosY / m_keyLineHeight) + m_startKey - 1;

	// If ctrl is not pressed, quantize the position
	if (!(me->modifiers() & Qt::ControlModifier))
	{
		mouseTickPos = std::round(1.f * mouseTickPos / quantization()) * quantization();
	}

	if (initial)
	{
		m_knifeStartTickPos = mouseTickPos;
		m_knifeStartKey = mouseKey;
	}
	m_knifeEndTickPos = mouseTickPos;
	m_knifeEndKey = mouseKey;
}

/*
 * Setup chords
 *
 * A chord is an island of notes--as the loop goes over the notes, if the notes overlap,
 * they are part of the same chord. Else, they are part of a new chord.
*/
void PianoRoll::setupSelectedChords()
{
	if (!hasValidMidiClip()) { return; }
	m_selectedChords.clear();
	m_midiClip->rearrangeAllNotes();

	const NoteVector& selectedNotes = getSelectedNotes();
	if (selectedNotes.empty()) { return; }

	int maxTime = -1;
	NoteVector currentChord;
	for (Note* note: selectedNotes)
	{
		// If the note is not in the current chord range (and this isn't the first chord), start a new chord.
		if (note->pos() >= maxTime && maxTime != -1)
		{
			// Sort the notes by key before adding the chord to the vector
			std::sort(currentChord.begin(), currentChord.end(), [](Note* a, Note* b){ return a->key() < b->key(); });
			m_selectedChords.push_back(currentChord);
			currentChord.clear();
			maxTime = note->endPos();
		}
		maxTime = std::max(maxTime, static_cast<int>(note->endPos()));
		currentChord.push_back(note);
	}
	// Add final chord
	std::sort(currentChord.begin(), currentChord.end(), [](Note* a, Note* b){ return a->key() < b->key(); });
	m_selectedChords.push_back(currentChord);
}

/*
 * Perform the Strum
 *
 * Notes above the clicked note (relative to each chord) will be strummed down, notes below will be strummed up.
 * Holding shift raises the amount of movement to a power, causing the strum to be curved/warped.
*/
void PianoRoll::updateStrumPos(QMouseEvent* me, bool initial, bool warp)
{
	if (!hasValidMidiClip()) { return; }
	// Calculate the TimePos from the mouse
	const auto pos = position(me);
	int mouseViewportPos = pos.x() - m_whiteKeyWidth;
	int mouseTickPos = mouseViewportPos * TimePos::ticksPerBar() / m_ppb + m_currentPosition;
	// Should we add quantization? probably not?
	if (initial)
	{
		m_strumStartTime = mouseTickPos;
		m_strumStartVertical =  pos.y();
	}
	m_strumCurrentTime = mouseTickPos;
	m_strumCurrentVertical =  pos.y();
	int strumTicksHorizontal = m_strumCurrentTime - m_strumStartTime;
	float strumPower = fastPow10f(0.01f * (m_strumCurrentVertical - m_strumStartVertical));

	if (initial)
	{
		m_midiClip->addJournalCheckPoint();

		Note* clickedNote = noteUnderMouse();
		if (clickedNote == nullptr) { return; }

		for (NoteVector chord: m_selectedChords)
		{
			for (Note* note: chord)
			{
				// Save the current note position
				note->setOldPos(note->pos());
				// if this is the clicked note, calculate it's ratio up the chord
				if (note == clickedNote && chord.size() > 1)
				{
					m_strumHeightRatio = 1.f * std::distance(chord.begin(), std::find(chord.begin(), chord.end(), clickedNote)) / (chord.size() - 1);
				}
			}
		}
	}

	for (NoteVector chord: m_selectedChords)
	{
		// Don't strum a chord with only one note
		if (chord.size() <= 1) { continue; }
		for (size_t i = 0; i < chord.size(); ++i)
		{
			float heightRatio = 1.f * i / (chord.size() - 1);
			float ratio = 0.0f;

			if (heightRatio == m_strumHeightRatio)
			{
				ratio = 1.f;
			}
			else if (heightRatio < m_strumHeightRatio)
			{
				ratio = heightRatio / m_strumHeightRatio;
			}
			else
			{
				ratio = (1.f - heightRatio) / (1.f - m_strumHeightRatio);
			}

			if (warp)
			{
				ratio = std::pow(ratio, strumPower);
			}
			chord.at(i)->setPos(std::max(0, static_cast<tick_t>(chord.at(i)->oldPos() + ratio * strumTicksHorizontal)));
		}
	}
	m_midiClip->rearrangeAllNotes();
	m_midiClip->updateLength();
	m_midiClip->dataChanged();
}



void PianoRoll::dragNotes(int x, int y, bool alt, bool shift, bool ctrl)
{
	// dragging one or more notes around

	// convert pixels to ticks and keys
	int off_x = x - m_moveStartX;
	int off_ticks = off_x * TimePos::ticksPerBar() / m_ppb;
	int off_key = getKey( y ) - getKey( m_moveStartY );

	// handle scroll changes while dragging
	off_ticks -= m_mouseDownTick - m_currentPosition;
	off_key -= m_mouseDownKey - m_startKey;

	// get note-vector of current MIDI clip
	const NoteVector & notes = m_midiClip->notes();

	if (m_action == Action::MoveNote)
	{
		// Calculate the offset for either Nudge or Snap modes
		int noteOffset = off_ticks;
		if (m_gridMode == GridMode::Snap && quantization () > 1)
		{
			// Get the mouse timeline absolute position
			TimePos mousePos(m_currentNote->oldPos().getTicks() + off_ticks);

			// We create a mousePos that is relative to the end of the note instead
			// of the beginning. That's to see if we will snap the beginning or end
			// of the note
			TimePos mousePosEnd(mousePos);
			mousePosEnd += m_currentNote->oldLength();

			// Now we quantize the mouse position to snap it to the grid
			TimePos mousePosQ = mousePos.quantize(static_cast<float>(quantization()) / DefaultTicksPerBar);
			TimePos mousePosEndQ = mousePosEnd.quantize(static_cast<float>(quantization()) / DefaultTicksPerBar);

			bool snapEnd = std::abs(mousePosEndQ - mousePosEnd) < std::abs(mousePosQ - mousePos);

			// Set the offset
			noteOffset = snapEnd
			? mousePosEndQ.getTicks() - m_currentNote->oldPos().getTicks() - m_currentNote->oldLength().getTicks()
			: mousePosQ.getTicks() - m_currentNote->oldPos().getTicks();
		}
		else if (m_gridMode == GridMode::Nudge)
		{
			// if they're not holding alt, quantize the offset
			if (!alt)
			{
				noteOffset = floor(off_ticks / quantization()) * quantization();
			}
		}

		// Make sure notes won't go outside boundary conditions
		if (m_moveBoundaryLeft + noteOffset < 0)
		{
			noteOffset = -m_moveBoundaryLeft;
		}
		if (m_moveBoundaryTop + off_key >= NumKeys)
		{
			off_key = -m_moveBoundaryTop + NumKeys - 1;
		}
		if (m_moveBoundaryBottom + off_key < 0)
		{
			off_key = -m_moveBoundaryBottom;
		}

		// Apply offset to all selected notes
		for (Note *note : getSelectedNotes())
		{
			// Quick resize is only enabled on Nudge mode, since resizing the note
			// while in Snap mode breaks the calculation of the note offset
			if (shift && ! m_startedWithShift && m_gridMode == GridMode::Nudge)
			{
				// quick resize, toggled by holding shift after starting a note move, but not before
				int ticks_new = note->oldLength().getTicks() + noteOffset;
				if( ticks_new <= 0 )
				{
					ticks_new = 1;
				}
				note->setLength( TimePos( ticks_new ) );
				m_lenOfNewNotes = note->length();
			}
			else
			{
				// moving note

				// Final position of the note
				TimePos posTicks(note->oldPos().getTicks() + noteOffset);
				int key_num = note->oldKey() + off_key;

				note->setPos(posTicks);
				note->setKey(key_num);
			}
		}
	}
	else if (m_action == Action::ResizeNote)
	{
		// When resizing notes:
		// If shift is not pressed, resize the selected notes but do not rearrange them
		// If shift is pressed we resize and rearrange only the selected notes
		// If shift + ctrl then we also rearrange all posterior notes (sticky)
		// If shift is pressed but only one note is selected, apply sticky

		// Quantize the resizing if alt is not pressed
		if (!alt)
		{
			off_ticks = floor(off_ticks / quantization()) * quantization();
		}

		auto selectedNotes = getSelectedNotes();

		if (shift)
		{
			// Algorithm:
			// Relative to the starting point of the left-most selected note,
			//   all selected note start-points and *endpoints* (not length) should be scaled by a calculated factor.
			// This factor is such that the endpoint of the note whose handle is being dragged should lie under the cursor.
			// first, determine the start-point of the left-most selected note:
			int stretchStartTick = -1;
			for (const Note *note : selectedNotes)
			{
				if (stretchStartTick < 0 || note->oldPos().getTicks() < stretchStartTick)
				{
					stretchStartTick = note->oldPos().getTicks();
				}
			}
			// determine the ending tick of the right-most selected note
			const Note *posteriorNote = nullptr;
			for (const Note *note : selectedNotes)
			{
				if (posteriorNote == nullptr ||
					note->oldPos().getTicks() + note->oldLength().getTicks() >
					posteriorNote->oldPos().getTicks() + posteriorNote->oldLength().getTicks())
				{
					posteriorNote = note;
				}
			}
			int posteriorEndTick = posteriorNote->pos().getTicks() + posteriorNote->length().getTicks();
			// end-point of the note whose handle is being dragged:
			int stretchEndTick = m_currentNote->oldPos().getTicks() + m_currentNote->oldLength().getTicks();
			// Calculate factor by which to scale the start-point and end-point of all selected notes
			float scaleFactor = (float)(stretchEndTick - stretchStartTick + off_ticks) / qMax(1, stretchEndTick - stretchStartTick);
			scaleFactor = qMax(0.0f, scaleFactor);

			// process all selected notes & determine how much the endpoint of the right-most note was shifted
			int posteriorDeltaThisFrame = 0;
			for (Note *note : selectedNotes)
			{
				// scale relative start and end positions by scaleFactor
				int newStart = stretchStartTick + scaleFactor *
					(note->oldPos().getTicks() - stretchStartTick);
				int newEnd = stretchStartTick + scaleFactor *
					(note->oldPos().getTicks()+note->oldLength().getTicks() - stretchStartTick);
				// if  not holding alt, quantize the offsets
				if (!alt)
				{
					// quantize start time
					int oldStart = note->oldPos().getTicks();
					int startDiff = newStart - oldStart;
					startDiff = floor(startDiff / quantization()) * quantization();
					newStart = oldStart + startDiff;
					// quantize end time
					int oldEnd = oldStart + note->oldLength().getTicks();
					int endDiff = newEnd - oldEnd;
					endDiff = floor(endDiff / quantization()) * quantization();
					newEnd = oldEnd + endDiff;
				}
				int newLength = qMax(1, newEnd-newStart);
				if (note == posteriorNote)
				{
					posteriorDeltaThisFrame = (newStart+newLength) -
						(note->pos().getTicks() + note->length().getTicks());
				}
				note->setLength( TimePos(newLength) );
				note->setPos( TimePos(newStart) );

				m_lenOfNewNotes = note->length();
			}
			if (ctrl || selectionCount() == 1)
			{
				// if holding ctrl or only one note is selected, reposition posterior notes
				for (Note *note : notes)
				{
					if (!note->selected() && note->pos().getTicks() >= posteriorEndTick)
					{
						int newStart = note->pos().getTicks() + posteriorDeltaThisFrame;
						note->setPos( TimePos(newStart) );
					}
				}
			}
		}
		else
		{
			// shift is not pressed; stretch length of selected notes but not their position
			int minLength = alt ? 1 : m_minResizeLen.getTicks();

			if (m_gridMode == GridMode::Snap)
			{
				// Calculate the end point of the note being dragged
				TimePos oldEndPoint = m_currentNote->oldPos() + m_currentNote->oldLength();
				// Quantize that position
				TimePos quantizedEndPoint = Note::quantized(oldEndPoint, quantization());
				// Add that difference to the offset from the resize
				off_ticks += quantizedEndPoint - oldEndPoint;
			}

			for (Note *note : selectedNotes)
			{
				int newLength = qMax(minLength, note->oldLength() + off_ticks);
				note->setLength(TimePos(newLength));

				m_lenOfNewNotes = note->length();
			}
		}
	}

	m_midiClip->updateLength();
	m_midiClip->dataChanged();
	Engine::getSong()->setModified();
}


int PianoRoll::resizeGripWidth(const Note& note) const
{
	const int noteWidth = note.length() * m_ppb / TimePos::ticksPerBar();
	return std::min(RESIZE_GRIP_WIDTH, static_cast<int>(std::round(RESIZE_GRIP_MAX_WIDTH_FRACTION * noteWidth)));
}


void PianoRoll::paintGL()
{

	struct PaintTimer {
		std::chrono::steady_clock::time_point t0{std::chrono::steady_clock::now()};
		~PaintTimer() {
			const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
					std::chrono::steady_clock::now() - t0).count();
			if (qEnvironmentVariableIsSet("UTAMS_TIMING") && ms > 2)
				qWarning("[TIMING] PianoRoll paint: %lldms", (long long)ms);
		}
	} paintTimer;
	updateLyricStrip();
	bool drawNoteNames = ConfigManager::inst()->value( "ui", "printnotelabels").toInt();

	QStyleOption opt;
	opt.initFrom( this );
	QPainter p( this );
	style()->drawPrimitive( QStyle::PE_Widget, &opt, &p, this );

	QBrush bgColor = p.background();

	// fill with bg color
	p.fillRect( 0, 0, width(), height(), bgColor );

	if (isUtauClip())
	{
		// Lyric lane background (reserves the strip below the note area)
		const QRect laneRect(0, noteEditBottom(), width(), 30);
		p.fillRect(laneRect, bgColor.color().lighter(115));
		p.setPen(bgColor.color().darker(150));
		p.drawLine(laneRect.topLeft(), laneRect.topRight());
	}

	if (!hasValidMidiClip())
	{
		const auto icon = embed::getIconPixmap("pr_no_clip");
		const int x = (width() - icon.width()) / 2;
		const int y = (height() - icon.height()) / 2;
		p.drawPixmap(x, y, icon);

		p.setPen(QApplication::palette().color(QPalette::Active, QPalette::Text));
		QRect textRect(0, y + icon.height() + 5, width(), 30);
		p.drawText(textRect, Qt::AlignHCenter | Qt::AlignTop,
			tr("Double-click on an instrument clip in Song Editor to open it here"));
		return;
	}

	// Sub-tick continuous-scroll offset (see autoScroll()): shifts all
	// tick-coordinate drawing by the fractional pixel remainder so
	// content glides instead of stepping whole ticks. The playhead
	// line is a child widget and already uses the float position.
	// No paint translate: continuous scroll uses the existing
	// tick-stepped mechanics (scrollbar position), smoothed by
	// the playhead clock only for line/arrow placement.

	// set font-size to 80% of key line height
	QFont f = p.font();
	int keyFontSize = m_keyLineHeight * 0.8;
	p.setFont(adjustedToPixelSize(f, keyFontSize));
	QFontMetrics fontMetrics(p.font());
	// G-1 is one of the widest; plus one pixel margin for the shadow
	QRect const boundingRect = fontMetrics.boundingRect(QString("G-1")) + QMargins(0, 0, 1, 0);

	auto xCoordOfTick = [this](int tick) {
		return m_whiteKeyWidth + (int)std::lround(
			(tick - m_currentPosition.getTicks()) * (double)m_ppb / TimePos::ticksPerBar());
	};

	// Order of drawing
	// - vertical quantization lines
	// - piano roll + horizontal key lines
	// - alternating bar colors
	// - vertical beat lines
	// - vertical bar lines
	// - marked semitones
	// - note editing
	// - notes
	// - selection frame
	// - highlight hovered note
	// - note edit area resize bar
	// - cursor mode icon

	if (hasValidMidiClip())
	{
		int pianoAreaHeight = keyAreaBottom() - keyAreaTop();
		m_pianoKeysVisible = pianoAreaHeight / m_keyLineHeight;
		int partialKeyVisible = pianoAreaHeight % m_keyLineHeight;
		// check if we're below the minimum key area size
		if (m_pianoKeysVisible * m_keyLineHeight < KEY_AREA_MIN_HEIGHT)
		{
			m_pianoKeysVisible = KEY_AREA_MIN_HEIGHT / m_keyLineHeight;
			partialKeyVisible = KEY_AREA_MIN_HEIGHT % m_keyLineHeight;
			// if we have a partial key, just show it
			if (partialKeyVisible > 0)
			{
				m_pianoKeysVisible += 1;
				partialKeyVisible = 0;
			}
			// have to modify the notes edit area height instead
			m_notesEditHeight = height() - (m_pianoKeysVisible * m_keyLineHeight)
				- PR_TOP_MARGIN - PR_BOTTOM_MARGIN;
		}
		// check if we're trying to show more keys than available
		else if (m_pianoKeysVisible >= NumKeys)
		{
			m_pianoKeysVisible = NumKeys;
			// have to modify the notes edit area height instead
			m_notesEditHeight = height() - (NumKeys * m_keyLineHeight) -
				PR_TOP_MARGIN - PR_BOTTOM_MARGIN;
			partialKeyVisible = 0;
		}
		int topKey = std::clamp(m_startKey + m_pianoKeysVisible - 1, 0, NumKeys - 1);
		int topNote = topKey % KeysPerOctave;
		// if not resizing the note edit area, we can change m_notesEditHeight
		if (m_action != Action::ResizeNoteEditArea && partialKeyVisible != 0)
		{
			// calculate the height change adding and subtracting the partial key
			int noteAreaPlus = (m_notesEditHeight + partialKeyVisible) - m_userSetNotesEditHeight;
			int noteAreaMinus = m_userSetNotesEditHeight - (m_notesEditHeight - partialKeyVisible);
			// if adding the partial key to height is more distant from the set height
			// we want to subtract the partial key
			if (noteAreaPlus > noteAreaMinus)
			{
				m_notesEditHeight -= partialKeyVisible;
				// since we're adding a partial key, we add one to the number visible
				m_pianoKeysVisible += 1;
			}
			// otherwise we add height
			else { m_notesEditHeight += partialKeyVisible; }
		}
		int x, q = quantization(), tick;

		// draw vertical quantization lines
		// If we're over 100% zoom, we allow all quantization level grids
		if (m_zoomingModel.value() <= 3)
		{
			// we're under 100% zoom
			// allow quantization grid up to 1/24 for triplets
			if (q % 3 != 0 && q < 8) { q = 8; }
			// allow quantization grid up to 1/32 for normal notes
			else if (q < 6) { q = 6; }
		}
    
		p.setPen(m_lineColor);
		for (tick = m_currentPosition - m_currentPosition % q,
			x = xCoordOfTick(tick);
			x <= width();
			tick += q, x = xCoordOfTick(tick))
		{
			p.drawLine(x, keyAreaTop(), x, noteEditBottom());
		}

		// draw horizontal grid lines and piano notes
		// Piano keys and horizontal lines are fixed chrome: draw them
		// without the continuous-scroll content translate, otherwise
		// the keyboard shakes by up to half a tick at high zoom.
		p.save();
		p.setTransform(QTransform());
		p.setClipRect(0, keyAreaTop(), width(), keyAreaBottom() - keyAreaTop());
		// the first grid line from the top Y position
		int grid_line_y = keyAreaTop() + m_keyLineHeight - 1;

		// lambda function for returning the height of a key
		auto keyHeight = [&](
			const int key
		) -> int
		{
			switch (prKeyOrder[key % KeysPerOctave])
			{
			case KeyType::WhiteBig:
				return m_whiteKeyBigHeight;
			case KeyType::WhiteSmall:
				return m_whiteKeySmallHeight;
			case KeyType::Black:
				return m_blackKeyHeight;
			}
			return 0; // should never happen
		};
		// lambda function for returning the distance to the top of a key
		auto gridCorrection = [&](
			const int key
		) -> int
		{
			const int keyCode = key % KeysPerOctave;
			switch (prKeyOrder[keyCode])
			{
			case KeyType::WhiteBig:
				return m_whiteKeySmallHeight;
			case KeyType::WhiteSmall:
				// These two keys need to adjust up small height instead of only key line height
				if (static_cast<Key>(keyCode) == Key::C || static_cast<Key>(keyCode) == Key::F)
				{
					return m_whiteKeySmallHeight;
				}
			case KeyType::Black:
				return m_blackKeyHeight;
			}
			return 0; // should never happen
		};
		auto keyWidth = [&](
			const int key
		) -> int
		{
			switch (prKeyOrder[key % KeysPerOctave])
			{
			case KeyType::WhiteSmall:
			case KeyType::WhiteBig:
				return m_whiteKeyWidth;
			case KeyType::Black:
				return m_blackKeyWidth;
			}
			return 0; // should never happen
		};
		// lambda function to draw a key
		auto drawKey = [&](
			const int key,
			const int yb)
		{
			const bool mapped = m_midiClip->instrumentTrack()->isKeyMapped(key);
			const bool pressed = m_midiClip->instrumentTrack()->pianoModel()->isKeyPressed(key);
			const int keyCode = key % KeysPerOctave;
			const int yt = yb - gridCorrection(key);
			const int kh = keyHeight(key);
			const int kw = keyWidth(key);
			// set key colors
			p.setPen(QColor(0, 0, 0));
			switch (prKeyOrder[keyCode])
			{
			case KeyType::WhiteSmall:
			case KeyType::WhiteBig:
				if (mapped)
				{
					if (pressed) { p.setBrush(m_whiteKeyActiveBackground); }
					else { p.setBrush(m_whiteKeyInactiveBackground); }
				}
				else
				{
					p.setBrush(m_whiteKeyDisabledBackground);
				}
				break;
			case KeyType::Black:
				if (mapped)
				{
					if (pressed) { p.setBrush(m_blackKeyActiveBackground); }
					else { p.setBrush(m_blackKeyInactiveBackground); }
				}
				else
				{
					p.setBrush(m_blackKeyDisabledBackground);
				}
			}
			// draw key
			p.drawRect(PIANO_X, yt, kw, kh);
			// draw note name
			if (static_cast<Key>(keyCode) == Key::C || (drawNoteNames && Piano::isWhiteKey(key)))
			{
				// small font sizes have 1 pixel offset instead of 2
				auto zoomOffset = m_zoomYLevels[m_zoomingYModel.value()] > 1.0f ? 2 : 1;
				QString noteString = getNoteString(key);
				QRect textRect(
					m_whiteKeyWidth - boundingRect.width() - 2,
					yb - m_keyLineHeight + zoomOffset,
					boundingRect.width(),
					boundingRect.height()
				);
				p.setPen(pressed ? m_whiteKeyActiveTextShadow : m_whiteKeyInactiveTextShadow);
				p.drawText(textRect.adjusted(0, 1, 1, 0), Qt::AlignRight | Qt::AlignHCenter, noteString);
				p.setPen(pressed ? m_whiteKeyActiveTextColor : m_whiteKeyInactiveTextColor);
				// if (static_cast<Key>(keyCode) == Key::C) { p.setPen(textColor()); }
				// else { p.setPen(textColorLight()); }
				p.drawText(textRect, Qt::AlignRight | Qt::AlignHCenter, noteString);
			}
		};
		// lambda for drawing the horizontal grid line
		auto drawHorizontalLine = [&](
			const int key,
			const int y
		)
		{
			if (static_cast<Key>(key % KeysPerOctave) == Key::C) { p.setPen(m_beatLineColor); }
			else { p.setPen(m_lineColor); }
			p.drawLine(m_whiteKeyWidth, y, width(), y);
		};
		// correct y offset of the top key
		switch (prKeyOrder[topNote])
		{
		case KeyType::WhiteSmall:
		case KeyType::WhiteBig:
			break;
		case KeyType::Black:
			// draw extra white key
			drawKey(topKey + 1, grid_line_y - m_keyLineHeight);
		}
		// loop through visible keys
		const int lastKey = qMax(0, topKey - m_pianoKeysVisible);
		for (int key = topKey; key > lastKey; --key)
		{
			bool whiteKey = Piano::isWhiteKey(key);
			if (whiteKey)
			{
				drawKey(key, grid_line_y);
				drawHorizontalLine(key, grid_line_y);
				grid_line_y += m_keyLineHeight;
			}
			else
			{
				// draw next white key
				drawKey(key - 1, grid_line_y + m_keyLineHeight);
				drawHorizontalLine(key - 1, grid_line_y + m_keyLineHeight);
				// draw black key over previous and next white key
				drawKey(key, grid_line_y);
				drawHorizontalLine(key, grid_line_y);
				// drew two grid keys so skip ahead properly
				grid_line_y += m_keyLineHeight + m_keyLineHeight;
				// capture double key draw
				--key;
			}
		}

		p.restore();

		// don't draw over keys
		p.setClipRect(m_whiteKeyWidth, keyAreaTop(), width(), noteEditBottom() - keyAreaTop());

		// draw alternating shading on bars
		float timeSignature =
			static_cast<float>(Engine::getSong()->getTimeSigModel().getNumerator()) /
			static_cast<float>(Engine::getSong()->getTimeSigModel().getDenominator());
		float zoomFactor = m_zoomLevels[m_zoomingModel.value()];
		//the bars which disappears at the left side by scrolling
		int leftBars = m_currentPosition * zoomFactor / TimePos::ticksPerBar();
		//iterates the visible bars and draw the shading on uneven bars
		for (int x = m_whiteKeyWidth, barCount = leftBars;
			x < width() + m_currentPosition * zoomFactor / timeSignature;
			x += m_ppb, ++barCount)
		{
			if ((barCount + leftBars) % 2 != 0)
			{
				p.fillRect(x - m_currentPosition * zoomFactor / timeSignature,
					PR_TOP_MARGIN,
					m_ppb,
					height() - (PR_BOTTOM_MARGIN + PR_TOP_MARGIN),
					m_backgroundShade);
			}
		}

		// draw vertical beat lines
		int ticksPerBeat = DefaultTicksPerBar /
			Engine::getSong()->getTimeSigModel().getDenominator();
		p.setPen(m_beatLineColor);
		for(tick = m_currentPosition - m_currentPosition % ticksPerBeat,
			x = xCoordOfTick( tick );
			x <= width();
			tick += ticksPerBeat, x = xCoordOfTick(tick))
		{
			p.drawLine(x, PR_TOP_MARGIN, x, noteEditBottom());
		}

		// draw vertical bar lines
		p.setPen(m_barLineColor);
		for(tick = m_currentPosition - m_currentPosition % TimePos::ticksPerBar(),
			x = xCoordOfTick( tick );
			x <= width();
			tick += TimePos::ticksPerBar(), x = xCoordOfTick(tick))
		{
			p.drawLine(x, PR_TOP_MARGIN, x, noteEditBottom());
		}

		// draw marked semitones after the grid
		for(x = 0; x < m_markedSemiTones.size(); ++x)
		{
			const int key_num = m_markedSemiTones.at(x);
			const int y = yCoordOfKey(key_num);
			if(y >= keyAreaBottom() - 1) { break; }
			p.fillRect(m_whiteKeyWidth + 1,
				y,
				width() - 10,
				m_keyLineHeight,
				m_markedSemitoneColor);
		}
	}

	// reset MIDI clip
	p.setClipRect(0, 0, width(), height());

	// erase the area below the piano, because there might be keys that
	// should be only half-visible
	p.fillRect( QRect( 0, keyAreaBottom(),
			m_whiteKeyWidth, noteEditBottom() - keyAreaBottom()), bgColor);

	// display note editing info
	f.setBold(false);
	p.setFont(adjustedToPixelSize(f, SMALL_FONT_SIZE));
	p.setPen(m_noteModeColor);
	p.drawText( QRect( 0, keyAreaBottom(),
					  m_whiteKeyWidth, noteEditBottom() - keyAreaBottom()),
			   Qt::AlignCenter | Qt::TextWordWrap,
			   m_nemStr.at(static_cast<int>(m_noteEditMode)) + ":" );

	// set clipping area, because we are not allowed to paint over
	// keyboard...
	p.setClipRect(
		m_whiteKeyWidth,
		PR_TOP_MARGIN,
		width() - m_whiteKeyWidth,
		height() - PR_TOP_MARGIN - PR_BOTTOM_MARGIN);

	// following code draws all notes in visible area
	// and the note editing stuff (volume, panning, etc)

	// setup selection-vars
	int sel_pos_start = m_selectStartTick;
	int sel_pos_end = m_selectStartTick+m_selectedTick;
	if( sel_pos_start > sel_pos_end )
	{
		qSwap<int>( sel_pos_start, sel_pos_end );
	}

	int sel_key_start = m_selectStartKey - m_startKey + 1;
	int sel_key_end = sel_key_start + m_selectedKeys;
	if( sel_key_start > sel_key_end )
	{
		qSwap<int>( sel_key_start, sel_key_end );
	}

	int y_base = keyAreaBottom() - 1;
	if( hasValidMidiClip() )
	{
		p.setClipRect(
			m_whiteKeyWidth,
			PR_TOP_MARGIN,
			width() - m_whiteKeyWidth,
			height() - PR_TOP_MARGIN);

		const int topKey = qBound(0, m_startKey + m_pianoKeysVisible - 1, NumKeys - 1);
		const int bottomKey = topKey - m_pianoKeysVisible;

		QPolygonF editHandles;

		// Return a note's Y position on the grid
		auto noteYPos = [&](const int key)
		{
			return (topKey - key) * m_keyLineHeight + keyAreaTop() - 1;
		};

		// UTAU character portrait over the grid, under the notes
		// (mirrors OpenUtau's PortraitCanvas: top-right, 100 px margin).
		if (isUtauClip())
		{
			if (auto* track = dynamic_cast<InstrumentTrack*>(m_midiClip->getTrack()))
			{
				if (auto* instrument = track->instrument())
				{
					QPixmap pm = instrument->instrumentPortraitTall();
					if (pm.isNull())
						pm = instrument->instrumentPortrait();
					if (!pm.isNull())
					{
						const int areaH = keyAreaBottom() - keyAreaTop();
						int targetH = instrument->instrumentPortraitHeight();
						if (targetH <= 0)
							targetH = std::min(pm.height(), 800);
						targetH = std::min(targetH, areaH);
						if (targetH > 0)
						{
							const qint64 key = pm.cacheKey();
							const double opacity = std::clamp(
									instrument->instrumentPortraitOpacity(), 0.0, 1.0);
							if (key != m_portraitCanvasKey || targetH != m_portraitCanvasH ||
									opacity != m_portraitCanvasOpacity)
							{
								m_portraitCanvasKey = key;
								m_portraitCanvasH = targetH;
								m_portraitCanvasOpacity = opacity;
								const int targetW = std::max(1, pm.width() * targetH /
										std::max(1, pm.height()));
								QPixmap scaled = pm.scaled(targetW, targetH,
										Qt::KeepAspectRatio, Qt::SmoothTransformation);
								if (opacity < 1.0f)
								{
									// Bake opacity into the cached canvas once instead
									// of per-paint alpha blending.
									QPixmap faded(scaled.size());
									faded.fill(Qt::transparent);
									QPainter fp(&faded);
									fp.setOpacity(opacity);
									fp.drawPixmap(0, 0, scaled);
									scaled = faded;
								}
								m_portraitCanvas = scaled;
							}
							const int x = noteEditRight() - m_portraitCanvas.width() - 100;
							p.drawPixmap(x, keyAreaTop(), m_portraitCanvas);
						}
					}
				}
			}
		}

		// -- Begin ghost MIDI clip
		if( !m_ghostNotes.empty() )
		{
			// Ghost notes are stored in absolute song ticks; subtract the
			// open clip's timeline origin to draw them in its local view.
			const int openContentStart =
				m_midiClip->startPosition().getTicks() +
				m_midiClip->startTimeOffset().getTicks();
			for( const Note *note : m_ghostNotes )
			{
				int len_ticks = note->length();

				if( len_ticks == 0 )
				{
					continue;
				}
				else if( len_ticks < 0 )
				{
					len_ticks = 4;
				}

				int pos_ticks = note->pos().getTicks() - openContentStart;

				int note_width = len_ticks * m_ppb / TimePos::ticksPerBar();
				const int x = (int)std::lround((pos_ticks - m_currentPosition.getTicks()) * (double)m_ppb / TimePos::ticksPerBar());
				// skip this note if not in visible area at all
				if (!(x + note_width >= 0 && x <= width() - m_whiteKeyWidth))
				{
					continue;
				}

				// is the note in visible area?
				if (note->key() > bottomKey && note->key() <= topKey)
				{

					// we've done and checked all, let's draw the note
					drawNoteRect(
						p, x + m_whiteKeyWidth, noteYPos(note->key()), note_width,
						note, m_ghostNoteColor, m_ghostNoteTextColor, m_selectedNoteColor,
						m_ghostNoteOpacity, m_ghostNoteBorders, drawNoteNames);
				}

			}
		}
		// -- End ghost MIDI clip

		// UTAU curve lane content (replaces volume/panning lines in
		// curve note-edit modes, so the lanes never overlap).
		if (isUtauClip() && isCurveLaneMode())
		{
			if (auto* tr = dynamic_cast<InstrumentTrack*>(m_midiClip->getTrack()))
			{
				if (auto* inst = tr->instrument())
				{
					const QRect pitdRect(noteEditLeft(), noteEditTop(),
							std::max(0, noteEditRight() - noteEditLeft()),
							std::max(0, noteEditBottom() - noteEditTop()));
					if (pitdRect.height() > 8)
					{
						p.save();
						p.setClipRect(pitdRect);
						p.fillRect(pitdRect, bgColor.color().darker(115));
						p.setPen(bgColor.color().darker(150));
						p.drawLine(pitdRect.topLeft(), pitdRect.topRight());
						double cLo, cHi;
						curveLaneRange(cLo, cHi);
						const double cDef = curveLaneDefault();
						const double cRange = cHi - cLo;
						auto yForVal = [&](double v) {
							return pitdRect.top() + (1.0 - (v - cLo) / cRange) * pitdRect.height();
						};
						for (double gv : {cLo, cLo + 0.25 * cRange, cDef, cLo + 0.75 * cRange, cHi})
						{
							const bool isDef = gv == cDef;
							QColor gc = isDef ? QColor(61, 155, 233, 160) : m_lineColor;
							if (!isDef)
								gc.setAlpha(55);
							p.setPen(QPen(gc, 1, isDef ? Qt::SolidLine : Qt::DotLine));
							const int gy = (int)std::lround(yForVal(gv));
							p.drawLine(pitdRect.left(), gy, pitdRect.right(), gy);
						}

						// Const-ref curve (no per-frame copy of dense curves); copy
						// only while curve-dragging overlays live points.
						QMap<double, double> pitdCopy;
						const QMap<double, double>* pitdPtr = &inst->partCurvePoints(curveLaneAbbr());
						if (!m_pitdDragPoints.isEmpty())
						{
							pitdCopy = *pitdPtr;
							for (auto dit = m_pitdDragPoints.constBegin(); dit != m_pitdDragPoints.constEnd(); ++dit)
								pitdCopy[dit.key()] = dit.value();
							pitdPtr = &pitdCopy;
						}
						const auto& pitdPts = *pitdPtr;
						const int clipStartTickD = m_midiClip->startPosition().getTicks();
						auto samplePitd = [&](double absTick) {
							if (pitdPts.isEmpty() || absTick < pitdPts.firstKey() || absTick > pitdPts.lastKey())
								return cDef;
							auto ub = pitdPts.upperBound(absTick);
							if (ub == pitdPts.constBegin())
								return ub.value();
							--ub;
							if (ub.key() == absTick)
								return ub.value();
							auto nx = std::next(ub);
							if (nx == pitdPts.constEnd())
								return cDef;
							const double span = nx.key() - ub.key();
							return span > 0 ? ub.value() + (nx.value() - ub.value()) * (absTick - ub.key()) / span
									: ub.value();
						};
						auto tickToXd = [&](double localTick) {
							return m_whiteKeyWidth + (int)std::lround(
									(localTick - m_currentPosition.getTicks()) *
									m_ppb / (double)TimePos::ticksPerBar());
						};

						// Segment-colored curve: blue at center/default,
						// accent where deviating (OU expression lanes).
						const QColor pitdBlue(61, 155, 233);
						const double atDefThresh = cRange * 0.001;
						int prevX = -1, prevY = 0;
						double prevVal = 0;
						for (int x = pitdRect.left(); x <= pitdRect.right(); x += 4)
						{
							const double localTick = m_currentPosition.getTicks() +
									(x - m_whiteKeyWidth) * (double)TimePos::ticksPerBar() / std::max(1, m_ppb);
							const double v = samplePitd(clipStartTickD + localTick);
							const int y = (int)std::lround(yForVal(v));
							if (prevX >= 0)
							{
								const bool atCenter = std::abs(v - cDef) < atDefThresh && std::abs(prevVal - cDef) < atDefThresh;
								p.setPen(QPen(atCenter ? pitdBlue : m_selectedNoteColor, atCenter ? 1.5 : 2.0));
								p.drawLine(prevX, prevY, x, y);
							}
							prevX = x;
							prevY = y;
							prevVal = v;
						}

						// Selection range shading.
						if (m_pitdHasSel || m_pitdSelecting)
						{
							const int sx0 = tickToXd(std::min(m_pitdSelStartTick, m_pitdSelEndTick) - clipStartTickD);
							const int sx1 = tickToXd(std::max(m_pitdSelStartTick, m_pitdSelEndTick) - clipStartTickD);
							QColor selFill = m_selectedNoteColor;
							selFill.setAlpha(45);
							p.fillRect(QRect(sx0, pitdRect.top(), std::max(1, sx1 - sx0), pitdRect.height()), selFill);
						}

						// Stored points (decimated for dense curves).
						if (!pitdPts.isEmpty())
						{
							const int stride = std::max(1, (int)pitdPts.size() / 1200);
							const double firstVisibleTick = clipStartTickD + m_currentPosition.getTicks() +
									(pitdRect.left() - m_whiteKeyWidth) * (double)TimePos::ticksPerBar() / std::max(1, m_ppb);
							int idx = 0;
							for (auto it = pitdPts.lowerBound(firstVisibleTick); it != pitdPts.constEnd(); ++it, ++idx)
							{
								const int x = tickToXd(it.key() - clipStartTickD);
								if (x > pitdRect.right())
									break;
								if (idx % stride != 0)
									continue;
								const int y = (int)std::lround(yForVal(it.value()));
								p.setPen(QPen(QColor(0, 0, 0, 200), 1));
								p.setBrush(std::abs(it.value() - cDef) < atDefThresh ? QColor(61, 155, 233) : m_selectedNoteColor);
								p.drawEllipse(QPointF(x, y), 3, 3);
							}
						}
						else
						{
							QColor hintCol = m_textColor;
							hintCol.setAlpha(140);
							p.setPen(hintCol);
							const QString hintText = this->tr("%1 — drag to draw · right-drag erases")
									.arg(m_nemStr.at((int)m_noteEditMode));
							const QFontMetrics hintFm(p.font());
							p.drawText(pitdRect.center().x() - hintFm.horizontalAdvance(hintText) / 2,
									pitdRect.center().y(), hintText);
						}
						p.restore();
					}
				}
			}
		}

		for( const Note *note : m_midiClip->notes() )
		{
			int len_ticks = note->length();

			if( len_ticks == 0 )
			{
				continue;
			}
			else if( len_ticks < 0 )
			{
				len_ticks = 4;
			}

			int pos_ticks = note->pos();
			int note_width = len_ticks * m_ppb / TimePos::ticksPerBar();

			int detuningLength = note->detuning() != nullptr && !note->detuning()->automationClip()->getTimeMap().isEmpty()
				? note->detuning()->automationClip()->getTimeMap().lastKey() * m_ppb / TimePos::ticksPerBar()
				: note_width;

			const int x = (int)std::lround((pos_ticks - m_currentPosition.getTicks()) * (double)m_ppb / TimePos::ticksPerBar());
			// Skip this note if not in visible area at all
			// But still draw the note if the detuning curve extends past the end of it.
			if (!(x + std::max(note_width, detuningLength) >= 0 && x <= width() - m_whiteKeyWidth))
			{
				continue;
			}

			// is the note in visible area?
			if (note->key() > bottomKey && note->key() <= topKey)
			{
				// We've done and checked all, let's draw the note with
				// the appropriate color
				const auto fillColor = note->type() == Note::Type::Regular ? m_noteColor : m_stepNoteColor;

				drawNoteRect(
					p, x + m_whiteKeyWidth, noteYPos(note->key()), note_width,
					note, fillColor, m_noteTextColor, m_selectedNoteColor,
					m_noteOpacity, m_noteBorders, drawNoteNames
				);

				// (Phoneme alias labels live in the phoneme lane below;
				// no duplicate panel above the note.)
			}

			// draw note editing stuff
			int editHandleTop = 0;
			if( m_noteEditMode == NoteEditMode::Volume )
			{
				QColor color = m_barColor.lighter(30 + (note->getVolume() * 90 / MaxVolume));
				if( note->selected() )
				{
					color = m_selectedNoteColor;
				}
				p.setPen( QPen( color, NOTE_EDIT_LINE_WIDTH ) );

				editHandleTop = noteEditBottom() -
					( (float)( note->getVolume() - MinVolume ) ) /
					( (float)( MaxVolume - MinVolume ) ) *
					( (float)( noteEditBottom() - noteEditTop() ) );

				p.drawLine( QLineF ( noteEditLeft() + x + 0.5, editHandleTop + 0.5,
							noteEditLeft() + x + 0.5, noteEditBottom() + 0.5 ) );

			}
			else if( m_noteEditMode == NoteEditMode::Panning )
			{
				QColor color = m_noteColor;
				if( note->selected() )
				{
					color = m_selectedNoteColor;
				}

				p.setPen( QPen( color, NOTE_EDIT_LINE_WIDTH ) );

				editHandleTop = noteEditBottom() -
					( (float)( note->getPanning() - PanningLeft ) ) /
					( (float)( (PanningRight - PanningLeft ) ) ) *
					( (float)( noteEditBottom() - noteEditTop() ) );

				p.drawLine( QLine( noteEditLeft() + x, noteEditTop() +
						( (float)( noteEditBottom() - noteEditTop() ) ) / 2.0f,
						    noteEditLeft() + x , editHandleTop ) );
			}
			editHandles << QPoint ( x + noteEditLeft(),
						editHandleTop );

			if( note->hasDetuningInfo() )
			{
				drawDetuningInfo(p, note, x + m_whiteKeyWidth, noteYPos(note->key()));
				p.setClipRect(
					m_whiteKeyWidth,
					PR_TOP_MARGIN,
					width() - m_whiteKeyWidth,
					height() - PR_TOP_MARGIN);
			}
		}

		// UTAU pitch-points overlay (OU style): evaluated per-note pitch
		// curve over the notes, handles on selected notes' points.
		if (isUtauClip() && m_showPitch && !m_midiClip->notes().empty())
		{
			const double msPerTickP = pitchMsPerTick();
			NoteVector sortedNotes = m_midiClip->notes();
			std::sort(sortedNotes.begin(), sortedNotes.end(),
					[](const Note* a, const Note* b) {
						return a->pos().getTicks() < b->pos().getTicks();
					});
			const QRect pitchClip(noteEditLeft(), keyAreaTop(),
					std::max(0, noteEditRight() - noteEditLeft()),
					std::max(0, keyAreaBottom() - keyAreaTop()));
			p.save();
			p.setClipRect(pitchClip);
			for (size_t ni = 0; ni < sortedNotes.size(); ++ni)
			{
				const Note* note = sortedNotes[ni];
				if (note->length().getTicks() <= 0 || note->pitchPoints().size() < 2)
					continue; // OU RenderPitchBend: nothing drawn below 2 points
				const Note* prev = ni > 0 ? sortedNotes[ni - 1] : nullptr;
				const double durMs = note->length().getTicks() * msPerTickP;
				const double centerY = noteYPos(note->key()) + m_keyLineHeight / 2.0;
				const double stepMs = std::max(5.0, durMs / 220.0);
				QPolygonF curve;
				for (double tMs = 0; ; tMs += stepMs)
				{
					const double tt = std::min(tMs, durMs);
					const double evalCents = evalPitchPointsCents(note, prev, tt, durMs);
					const double devCents = note->tuningCents() + evalCents;
					const double x = m_whiteKeyWidth +
							(note->pos().getTicks() + tt / msPerTickP - m_currentPosition.getTicks()) *
							m_ppb / (double)TimePos::ticksPerBar();
					curve << QPointF(x, centerY - devCents / 100.0 * m_keyLineHeight);
					if (tt >= durMs)
						break;
				}
				p.setPen(QPen(m_selectedNoteColor, 1.5));
				p.setBrush(Qt::NoBrush);
				p.drawPolyline(curve);
				{
					// OU RenderPitchBend: handle at every stored point
					// (first filled iff snapFirst, others outline).
					// Decimate only dense sets (>6px spacing kept) so
					// imported every-5ms data stays readable.
					double lastHandleX = -1e18;
					for (int pi2 = 0; pi2 < (int)note->pitchPoints().size(); ++pi2)
					{
						const QPointF hp = pitchPointPixel(note, prev, pi2);
						if (hp.x() - lastHandleX < 6.0 &&
								pi2 + 1 < (int)note->pitchPoints().size())
							continue;
						lastHandleX = hp.x();
						p.setPen(QPen(m_selectedNoteColor, 1));
						p.setBrush(pi2 == 0 && note->pitchSnapFirst()
								? QColor(m_selectedNoteColor) : Qt::NoBrush);
						p.drawEllipse(hp, 4, 4);
					}
				}
			}
			p.restore();
		}

		// draw clip bounds
		p.fillRect(
			xCoordOfTick(m_midiClip->length() - m_midiClip->startTimeOffset()),
			PR_TOP_MARGIN,
			width() - 10,
			noteEditBottom(),
			m_outOfBoundsShade
		);
		p.fillRect(
			0,
			PR_TOP_MARGIN,
			xCoordOfTick(-m_midiClip->startTimeOffset()),
			noteEditBottom(),
			m_outOfBoundsShade
		);

		// -- Knife tool (draw cut line)
		if (m_action == Action::Knife && m_knifeDown)
		{
			int x1 = xCoordOfTick(m_knifeStartTickPos);
			int y1 = y_base - (m_knifeStartKey - m_startKey + 1) * m_keyLineHeight;
			int x2 = xCoordOfTick(m_knifeEndTickPos);
			int y2 = y_base - (m_knifeEndKey - m_startKey + 1) * m_keyLineHeight;

			p.setPen(QPen(m_knifeCutLineColor, 1));
			p.drawLine(x1, y1, x2, y2);
		}
		// -- End knife tool

		//draw current step recording notes
		for( const Note *note : m_stepRecorder.getCurStepNotes() )
		{
			int len_ticks = note->length();

			if( len_ticks == 0 )
			{
				continue;
			}


			int pos_ticks = note->pos();

			int note_width = len_ticks * m_ppb / TimePos::ticksPerBar();
			const int x = (int)std::lround((pos_ticks - m_currentPosition.getTicks()) * (double)m_ppb / TimePos::ticksPerBar());
			// skip this note if not in visible area at all
			if (!(x + note_width >= 0 && x <= width() - m_whiteKeyWidth))
			{
				continue;
			}

			// is the note in visible area?
			if (note->key() > bottomKey && note->key() <= topKey)
			{

				// we've done and checked all, let's draw the note
				drawNoteRect(
					p, x + m_whiteKeyWidth, noteYPos(note->key()), note_width,
					note, m_currentStepNoteColor, m_noteTextColor, m_selectedNoteColor,
					m_noteOpacity, m_noteBorders, drawNoteNames);
			}
		}

		p.setPen(QPen(m_noteColor, NOTE_EDIT_LINE_WIDTH + 2));
		p.drawPoints( editHandles );

	}

	p.setClipRect(
		m_whiteKeyWidth,
		PR_TOP_MARGIN,
		width() - m_whiteKeyWidth,
		height() - PR_TOP_MARGIN - m_notesEditHeight - PR_BOTTOM_MARGIN);

		// UTAU phoneme lane (mirrors OpenUtau PhonemeCanvas): alias
		// labels with collision-raised rows, closed envelope polygons,
		// envelope points, and phoneme position lines. Adjacent
		// envelopes overlap into the familiar crossfade X shapes.
		if (isUtauClip() && m_showPhonemeLane)
		{
			if (auto* tr = dynamic_cast<InstrumentTrack*>(m_midiClip->getTrack()))
			{
				if (auto* phInstrument = tr->instrument())
				{
					const QRect phLane(noteEditLeft(), phonemeLaneTop(),
							std::max(0, noteEditRight() - noteEditLeft()), PHONEME_LANE_HEIGHT);
					p.save();
					p.setClipRect(phLane);
					// No background fill: grid lines stay visible through
					// the lane for placement reference (OU-like transparency
					// taken to fully transparent at user request).
					p.setPen(bgColor.color().darker(150));
					p.drawLine(phLane.topLeft(), phLane.topRight());

					const double yBase = phLane.top() + 29;
					const double envH = 22;
					p.setPen(QPen(m_lineColor, 1));
					p.drawLine(phLane.left(), (int)(yBase + envH), phLane.right(), (int)(yBase + envH));
					// Bottom edge meets the lane below (no gap).
					p.setPen(bgColor.color().darker(150));
					p.drawLine(phLane.bottomLeft(), phLane.bottomRight());

					const int clipStartTickP = m_midiClip->startPosition().getTicks();
					auto tickToX = [&](double localTick) {
						return m_whiteKeyWidth + (int)std::lround(
								(localTick - m_currentPosition.getTicks()) *
								m_ppb / (double)TimePos::ticksPerBar());
					};

					const auto timeline = phInstrument->phonemeTimeline();
					const NoteVector phSelected = getSelectedNotes();
					QSet<const Note*> phSelectedSet;
					phSelectedSet.reserve(phSelected.size() * 2);
					for (const Note* sn : phSelected)
						phSelectedSet.insert(sn);
					QFont labelFont = p.font();
					labelFont.setPixelSize(12);
					const QFontMetrics labelFm(labelFont);
					QFont boldLabelFont = labelFont;
					boldLabelFont.setBold(true);
					const QFontMetrics boldLabelFm(boldLabelFont);
					double lastTextEndX = -1e18;
					bool raiseText = false;

					for (size_t pi = 0; pi < timeline.size(); ++pi)
					{
						const auto& info = timeline[pi];
						const double localStart = info.startTick - clipStartTickP;
						QPointF envPts[5];
						for (int e = 0; e < 5; ++e)
						{
							const int ex = tickToX(localStart + info.envelopeTicks[e]);
							const double yv = std::clamp(info.envelopeY[e], 0.0, 130.0);
							const double ey = yBase + (1.0 - yv / 100.0) * envH;
							envPts[e] = QPointF(ex, ey);
						}
						if (envPts[4].x() < phLane.left() - 480 || envPts[0].x() > phLane.right() + 480)
							continue;

						const bool isSelected = info.note && phSelectedSet.contains(info.note);
						QColor fillCol = isSelected ? m_selectedNoteColor : m_noteColor;
						fillCol.setAlpha(isSelected ? 80 : 42);
						QColor penCol = fillCol.lighter(160);
						penCol.setAlpha(170);

						const bool hovered = (int)pi == m_hoverInfoIdx;
						if (!info.error)
						{
						QPolygonF poly;
						for (const auto& pt : envPts)
							poly << pt;
						p.setPen(QPen(penCol, hovered ? 2 : 1));
						p.setBrush(fillCol);
						p.drawPolygon(poly);

						// Envelope points (p0, p1, p3, p4 if next adjacent);
						// inner dot when the matching delta override is active.
						auto drawEnvPoint = [&](int e, double yOff, bool deltaActive) {
							p.setBrush(m_selectedNoteColor);
							p.setPen(QPen(penCol, 1));
							const QPointF c(envPts[e].x(), envPts[e].y() + yOff);
							p.drawEllipse(c, 3.5, 3.5);
							if (deltaActive)
							{
								p.setBrush(Qt::white);
								p.setPen(Qt::NoPen);
								p.drawEllipse(c, 1.75, 1.75);
							}
						};
						const Note* infoNote = info.note;
						auto ovrOf = [infoNote](int idx) -> const Note::PhonemeOverride* {
							return infoNote ? &infoNote->phonemeOverride(idx) : nullptr;
						};
						const auto* ovr0 = ovrOf(info.overrideIndex);
						const bool dPre = ovr0 && ovr0->preutterDelta != 0;
						const bool dAtk = ovr0 && ovr0->attackDelta != 0;
						const bool dRel = ovr0 && ovr0->releaseDelta != 0;
						const bool nextAdjacent = pi + 1 < timeline.size() &&
								timeline[pi + 1].startTick <= info.startTick + info.envelopeTicks[4] + 0.5;
						bool dOvl = false;
						if (nextAdjacent)
						{
							const auto* ovrNext = timeline[pi + 1].note ?
									&timeline[pi + 1].note->phonemeOverride(timeline[pi + 1].overrideIndex) : nullptr;
							dOvl = ovrNext && ovrNext->overlapDelta != 0;
						}
						drawEnvPoint(0, -1, dPre);
						drawEnvPoint(1, 0, dAtk);
						drawEnvPoint(3, 0, dRel);
						if (nextAdjacent)
							drawEnvPoint(4, -1, dOvl);
						p.setBrush(Qt::NoBrush);
						} // !info.error (envelope)

						// Phoneme position line.
						const int posX = tickToX(localStart);
						p.setPen(QPen(info.error ? QColor(220, 70, 70) : m_selectedNoteColor, 1));
						p.drawLine(posX, (int)yBase, posX, (int)(yBase + envH));

						// Alias label with collision raising (OU AliasPosition).
						if (!info.alias.isEmpty() && posX >= phLane.left() - 10 && posX <= phLane.right())
						{
							if (posX < lastTextEndX)
								raiseText = !raiseText;
							else
								raiseText = false;
							const int textY = phLane.top() + (raiseText ? 1 : 15);
							QFont thisFont = labelFont;
							const bool boldLabel = info.note &&
									!info.note->phonemeOverride(info.overrideIndex).alias.isEmpty();
							thisFont.setBold(boldLabel);
							const QFontMetrics& thisFm = boldLabel ? boldLabelFm : labelFm;
							const int textW = thisFm.horizontalAdvance(info.alias);
							const int boxX = posX + 2;
							p.setFont(thisFont);
							p.setPen(QPen(info.error ? QColor(220, 70, 70)
									: isSelected ? m_selectedNoteColor : m_lineColor,
									hovered ? 2 : 1));
							p.setBrush(info.error ? QColor(120, 20, 20, 200) : bgColor);
							p.drawRoundedRect(boxX, textY + 1, textW + 4, 15, 4, 4);
							p.setPen(Qt::white);
							p.drawText(boxX + 2, textY + 13, info.alias);
							lastTextEndX = posX + textW + 4;
						}
					}
					if (m_editMode == EditMode::Detuning)
						p.fillRect(phLane, QColor(0, 0, 0, 59));
					p.restore();
				}
			}
		}

	// now draw selection-frame
	int x = ( ( sel_pos_start - m_currentPosition ) * m_ppb ) /
						TimePos::ticksPerBar();
	int w = ( ( ( sel_pos_end - m_currentPosition ) * m_ppb ) /
						TimePos::ticksPerBar() ) - x;
	int y = (int) y_base - sel_key_start * m_keyLineHeight;
	int h = (int) y_base - sel_key_end * m_keyLineHeight - y;
	p.setPen(m_selectedNoteColor);
	p.setBrush( Qt::NoBrush );
	p.drawRect(x + m_whiteKeyWidth, y, w, h);

	// TODO: Get this out of paint event
	int l = ( hasValidMidiClip() )? (int) m_midiClip->length() - m_midiClip->startTimeOffset() : 0;

	// reset scroll-range
	if( m_leftRightScroll->maximum() != l )
	{
		m_leftRightScroll->setRange( 0, l );
		m_leftRightScroll->setPageStep( l );
	}

	// set line colors
	auto editAreaCol = QColor(m_lineColor);
	auto currentKeyCol = QColor(m_beatLineColor);

	editAreaCol.setAlpha( 64 );
	currentKeyCol.setAlpha( 64 );

	// horizontal line for the key under the cursor
	if(hasValidMidiClip() && getGUI()->pianoRoll()->hasFocus())
	{
		int key_num = getKey( mapFromGlobal( QCursor::pos() ).y() );
		p.fillRect(
			10,
			yCoordOfKey(key_num) + 3,
			width() - 10,
			m_keyLineHeight - 7,
			currentKeyCol);
	}

	// bar to resize note edit area
	p.setClipRect( 0, 0, width(), height() );
	p.fillRect( QRect( 0, keyAreaBottom(),
					width()-PR_RIGHT_MARGIN, NOTE_EDIT_RESIZE_BAR ), editAreaCol );

	if (getGUI()->pianoRoll()->hasFocus())
	{
		const QPixmap * cursor = nullptr;
		// draw current edit-mode-icon below the cursor
		switch( m_editMode )
		{
			case EditMode::Draw:
				if( m_mouseDownRight )
				{
					cursor = &m_toolErase;
				}
				else if( m_action == Action::MoveNote )
				{
					cursor = &m_toolMove;
				}
				else
				{
					cursor = &m_toolDraw;
				}
				break;
			case EditMode::Erase:
				cursor = &m_toolErase;
				break;
			case EditMode::Select:
				cursor = &m_toolSelect;
				break;
			case EditMode::Detuning:
				cursor = &m_toolOpen;
				break;
			case EditMode::Knife:
				cursor = &m_toolKnife;
				break;
			case EditMode::Strum:
				cursor = &m_toolStrum;
				break;
		}
		QPoint mousePosition = mapFromGlobal( QCursor::pos() );
		if( cursor != nullptr && mousePosition.y() > keyAreaTop() && mousePosition.x() > noteEditLeft())
		{
			p.drawPixmap( mousePosition + QPoint( 8, 8 ), *cursor );
		}
	}
}




void PianoRoll::updateScrollbars()
{
	m_leftRightScroll->setGeometry(
		m_whiteKeyWidth,
		height() - SCROLLBAR_SIZE,
		width() - m_whiteKeyWidth,
		SCROLLBAR_SIZE
	);
	m_topBottomScroll->setGeometry(
		width() - SCROLLBAR_SIZE - (isUtauClip() ? UTAU_PANEL_WIDTH : 0),
		PR_TOP_MARGIN,
		SCROLLBAR_SIZE,
		height() - PR_TOP_MARGIN - SCROLLBAR_SIZE
	);
	int pianoAreaHeight = keyAreaBottom() - PR_TOP_MARGIN;
	int numKeysVisible = pianoAreaHeight / m_keyLineHeight;
	m_totalKeysToScroll = qMax(0, NumKeys - numKeysVisible);
	m_topBottomScroll->setRange(0, m_totalKeysToScroll);
	if (m_startKey > m_totalKeysToScroll)
	{
		m_startKey = qMax(0, m_totalKeysToScroll);
	}
	m_topBottomScroll->setValue(m_totalKeysToScroll - m_startKey);
}

// responsible for moving/resizing scrollbars after window-resizing
void PianoRoll::resizeEvent(QResizeEvent* re)
{
	if (re)
		QOpenGLWidget::resizeEvent(re);
	updatePositionLineHeight();
	updateScrollbars();
	m_timeLine->setFixedWidth(width());
	if (m_lyricEdit)
	{
		const int y = noteEditBottom() + 4;
		m_lyricLabel->setGeometry(4, y + 2, 44, 22);
		m_lyricEdit->setGeometry(52, y, 280, 22);
		if (m_durationLabel)
			m_durationLabel->setGeometry(340, y + 2, std::max(0, noteEditRight() - 348), 22);
	}
	if (m_pitdSelectBtn)
	{
		const int bx = noteEditLeft() + 4;
		const int by = noteEditBottom() - 26;
		m_pitdSelectBtn->setGeometry(bx, by, 24, 22);
		m_pitdPenBtn->setGeometry(bx + 28, by, 24, 22);
		m_pitdEraseBtn->setGeometry(bx + 56, by, 24, 22);
	}
	if (m_utauPanel)
		m_utauPanel->setGeometry(width() - UTAU_PANEL_WIDTH, PR_TOP_MARGIN, UTAU_PANEL_WIDTH,
				std::max(0, noteEditBottom() - PR_TOP_MARGIN));
	updateLyricStrip();
	update();
}

void PianoRoll::updateLyricStrip()
{
	if (!m_lyricEdit)
		return;
	const bool utau = isUtauClip();
	m_lyricLabel->setVisible(utau);
	m_lyricEdit->setVisible(utau);
	if (m_utauPanel)
	{
		m_utauPanel->setVisible(utau);
		if (utau)
		{
			Instrument* instrument = nullptr;
			if (auto* track = dynamic_cast<InstrumentTrack*>(m_midiClip->getTrack()))
				instrument = track->instrument();
			if (instrument)
			{
				m_cachedDefaultColor = instrument->defaultVoiceColor();
				if (m_portraitLabel)
				{
					const QPixmap pm = instrument->instrumentPortrait();
					const qint64 key = pm.isNull() ? 0 : pm.cacheKey();
					if (key != m_lastPortraitKey)
					{
						m_lastPortraitKey = key;
						if (pm.isNull())
						{
							m_portraitLabel->clear();
							m_portraitLabel->setVisible(false);
						}
						else
						{
							QPixmap scaled = pm.scaled(168, 150, Qt::KeepAspectRatioByExpanding,
									Qt::SmoothTransformation);
							scaled = scaled.copy(0, 0, qMin(168, scaled.width()),
									qMin(150, scaled.height()));
							m_portraitLabel->setPixmap(scaled);
							m_portraitLabel->setVisible(true);
						}
					}
				}
				{
					const bool showPitdTools = isCurveLaneMode();
					if (m_pitdSelectBtn)
					{
						m_pitdSelectBtn->setVisible(showPitdTools);
						m_pitdPenBtn->setVisible(showPitdTools);
						m_pitdEraseBtn->setVisible(showPitdTools);
						m_pitdSelectBtn->setChecked(m_pitdTool == 0);
						m_pitdPenBtn->setChecked(m_pitdTool == 1);
						m_pitdEraseBtn->setChecked(m_pitdTool == 2);
					}
				}
				if (m_renderStatusLabel)
				{
					const QString status = instrument->renderStatusText();
					if (m_renderStatusLabel->text() != status)
					{
						m_renderStatusLabel->setText(status);
						const QString color = status.contains(tr("Ready")) ? QStringLiteral("#2e7d32")
								: status.contains(tr("Rendering")) ? QStringLiteral("#b26a00")
								: QStringLiteral("#888888");
						m_renderStatusLabel->setStyleSheet(
								QStringLiteral("color: %1; font-weight: bold;").arg(color));
					}
				}
				const QStringList colors = instrument->supportedVoiceColors();
				if (colors != m_lastVoiceColors)
				{
					m_lastVoiceColors = colors;
					auto populate = [](QComboBox* combo, const QStringList& cols,
							bool withInherit) {
						const QSignalBlocker blocker(combo);
						combo->clear();
						if (withInherit)
							combo->addItem(QCoreApplication::translate("PianoRoll",
									"(inherit track default)"), QString());
						for (const auto& c : cols)
							combo->addItem(c.isEmpty()
									? QCoreApplication::translate("PianoRoll", "(default)") : c, c);
					};
					populate(m_trackColorCombo, colors, false);
					populate(m_noteColorCombo, colors, true);
				}
				{
					const QSignalBlocker blocker(m_trackColorCombo);
					const int idx = m_trackColorCombo->findData(instrument->defaultVoiceColor());
					if (idx >= 0)
						m_trackColorCombo->setCurrentIndex(idx);
				}
				if (!m_noteColorCombo->hasFocus())
				{
					// "(inherit track default)" is index 0; an explicit
					// color (including "") is found by its data value.
					const Note* shown = m_currentNote;
					if (!shown)
					{
						const NoteVector selected = getSelectedNotes();
						if (selected.size() == 1)
							shown = selected[0];
					}
					const QSignalBlocker blocker(m_noteColorCombo);
					int idx = 0;
					if (shown && shown->hasVoiceColor())
					{
						const int found = m_noteColorCombo->findData(shown->voiceColor());
						if (found > 0)
							idx = found;
					}
					m_noteColorCombo->setCurrentIndex(idx);
				}
				if (m_noteColorInfo)
				{
					const Note* shown = m_currentNote;
					if (!shown)
					{
						const NoteVector selected = getSelectedNotes();
						if (selected.size() == 1)
							shown = selected[0];
					}
					QString info;
					if (shown)
					{
						const QString effective = shown->hasVoiceColor()
								? shown->voiceColor() : m_cachedDefaultColor;
						info = tr("Selected note sounds: %1")
								.arg(effective.isEmpty() ? tr("(default)") : effective);
					}
					if (m_noteColorInfo->text() != info)
						m_noteColorInfo->setText(info);
				}
				{
					const Note* shown = m_currentNote;
					if (!shown)
					{
						const NoteVector selected = getSelectedNotes();
						if (selected.size() == 1)
							shown = selected[0];
					}
					auto fieldValue = [](const Note* n, const QString& key) {
						if (key == QStringLiteral("vel")) return n->exprVel() >= 0 ? (int)std::lround(n->exprVel()) : -1;
						if (key == QStringLiteral("vol")) return n->exprVol() >= 0 ? (int)std::lround(n->exprVol()) : -1;
						if (key == QStringLiteral("atk")) return n->exprAtk() >= 0 ? (int)std::lround(n->exprAtk()) : -1;
						if (key == QStringLiteral("dec")) return n->exprDec() >= 0 ? (int)std::lround(n->exprDec()) : -1;
						if (key == QStringLiteral("norm")) return n->exprNorm() >= 0 ? (int)std::lround(n->exprNorm()) : -1;
						if (key == QStringLiteral("mod")) return (int)std::lround(n->exprMod());
						if (key == QStringLiteral("modp")) return (int)std::lround(n->exprModp());
						if (key == QStringLiteral("gen")) return n->exprGen();
						if (key == QStringLiteral("bre")) return n->exprBre();
						if (key == QStringLiteral("lpf")) return n->exprLpf();
						if (key == QStringLiteral("shft")) return n->toneShift();
						if (key == QStringLiteral("alt")) return n->alternate();
						if (key == QStringLiteral("viblen")) return (int)std::lround(n->vibLength());
						if (key == QStringLiteral("vibper")) return (int)std::lround(n->vibPeriod());
						if (key == QStringLiteral("vibdep")) return (int)std::lround(n->vibDepth());
						if (key == QStringLiteral("vibin")) return (int)std::lround(n->vibIn());
						if (key == QStringLiteral("vibout")) return (int)std::lround(n->vibOut());
						if (key == QStringLiteral("vibshift")) return (int)std::lround(n->vibShift());
						if (key == QStringLiteral("vibdrift")) return (int)std::lround(n->vibDrift());
						if (key == QStringLiteral("vibvol")) return (int)std::lround(n->vibVolLink());
						return 0;
					};
					auto syncSpins = [&fieldValue, shown](const QMap<QString, QSpinBox*>& map) {
						if (!shown)
							return;
						for (auto it = map.constBegin(); it != map.constEnd(); ++it)
						{
							if (it.value()->hasFocus())
								continue;
							const int v = fieldValue(shown, it.key());
							if (it.value()->value() != v)
							{
								const QSignalBlocker blocker(it.value());
								it.value()->setValue(v);
							}
						}
					};
					syncSpins(m_exprSpins);
					syncSpins(m_vibSpins);
					if (m_toneShiftSpin && shown && !m_toneShiftSpin->hasFocus())
					{
						const QSignalBlocker blocker(m_toneShiftSpin);
						m_toneShiftSpin->setValue(shown->toneShift());
					}
					if (m_directCheck && shown && !m_directCheck->hasFocus())
					{
						const QSignalBlocker blocker(m_directCheck);
						m_directCheck->setChecked(shown->direct());
					}
				}
			}
		}
	}
	if (m_durationLabel)
	{
		m_durationLabel->setVisible(utau);
		if (utau)
		{
			const Note* shown = m_currentNote;
			if (!shown)
			{
				const NoteVector selected = getSelectedNotes();
				if (selected.size() == 1)
					shown = selected[0];
				else if (selected.size() > 1)
				{
					const QString text = tr("%1 notes selected").arg(selected.size());
					if (m_durationLabel->text() != text)
						m_durationLabel->setText(text);
				}
			}
			if (shown)
			{
				const int tpq = Engine::getSong()->getPlayPos().ticksPerBeat(
						Engine::getSong()->getTimeSigModel());
				const double tempo = Engine::getSong()->tempoModel().value() > 0
						? Engine::getSong()->tempoModel().value() : 120.0;
				const int lmmsTicks = shown->length().getTicks();
				const int ustTicks = tpq > 0 ? (int)std::lround(lmmsTicks * 480.0 / tpq) : lmmsTicks;
				const double ms = tpq > 0 ? lmmsTicks * 60000.0 / tempo / tpq : 0;
				const QString lyric = shown->lyric().trimmed().isEmpty()
						? tr("(no lyric)") : shown->lyric().trimmed();
				const QString text = tr("%1 · %2 · duration %3 ticks · %4 ms")
						.arg(lyric, getNoteString(shown->key()))
						.arg(ustTicks)
						.arg((int)std::lround(ms));
				if (m_durationLabel->text() != text)
					m_durationLabel->setText(text);
			}
		}
	}
	if (!utau || m_lyricEdit->hasFocus() || m_lyricEditDirty)
		return;
	QString desired;
	if (m_currentNote)
		desired = m_currentNote->lyric();
	else
	{
		const NoteVector selected = getSelectedNotes();
		if (selected.size() == 1)
			desired = selected[0]->lyric();
		else if (selected.size() > 1)
		{
			// Show the shared lyric if all selected notes agree;
			// otherwise leave the strip blank (mixed selection).
			desired = selected[0]->lyric();
			for (size_t i = 1; i < selected.size(); ++i)
			{
				if (selected[i]->lyric() != desired)
				{
					desired.clear();
					break;
				}
			}
		}
	}
	m_lyricEditBaseline = desired;
	if (m_lyricEdit->text() != desired)
		m_lyricEdit->setText(desired);
}


void PianoRoll::adjustLeftRightScoll(int value)
{
	m_leftRightScroll->setValue(m_leftRightScroll->value() -
							value * 0.3f / m_zoomLevels[m_zoomingModel.value()]);
}



void PianoRoll::wheelEvent(QWheelEvent * we )
{
	we->accept();
	// handle wheel events for note edit area - for editing note vol/pan with mousewheel
	const auto pos = we->position().toPoint();
	if (pos.x() > noteEditLeft() && pos.x() < noteEditRight()
		&& pos.y() > noteEditTop() && pos.y() < noteEditBottom())
	{
		if (!hasValidMidiClip()) {return;}
		// get values for going through notes
		int pixel_range = 8;
		int x = pos.x() - m_whiteKeyWidth;
		int ticks_start = ( x - pixel_range / 2 ) *
					TimePos::ticksPerBar() / m_ppb + m_currentPosition;
		int ticks_end = ( x + pixel_range / 2 ) *
					TimePos::ticksPerBar() / m_ppb + m_currentPosition;

		// When alt is pressed we only edit the note under the cursor
		bool altPressed = we->modifiers() & Qt::AltModifier;

		// go through notes to figure out which one we want to change
		NoteVector nv;
		bool isSelection = false;
		for ( Note * i : m_midiClip->notes() )
		{
			if (i->selected() && !altPressed) // found a selected note
			{
				if (!isSelection)
				{
					// drop other notes if we are realizing this is a selection now
					isSelection = true;
					nv.clear();
				}

				nv.push_back(i);
			}

			// not on selection - just push back the note if it is within range
			if (!isSelection && i->withinRange(ticks_start, ticks_end))
			{
				nv.push_back(i);
			}
		}

		if( nv.size() > 0 )
		{
			const int step = (we->angleDelta().y() > 0 ? 1 : -1) * (we->inverted() ? -1 : 1);

			if( m_noteEditMode == NoteEditMode::Volume )
			{
				for ( Note * n : nv )
				{
					volume_t vol = qBound<int>( MinVolume, n->getVolume() + step, MaxVolume );
					n->setVolume( vol );
				}
				bool allVolumesEqual = std::all_of( nv.begin(), nv.end(),
					[nv](const Note *note)
					{
						return note->getVolume() == nv[0]->getVolume();
					});
				if ( allVolumesEqual )
				{
					// show the volume hover-text only if all notes have the
					// same volume
					showVolTextFloat(nv[0]->getVolume(), pos, 1000);
				}
				// Emit MIDI clip has changed
				m_midiClip->dataChanged();
			}
			else if( m_noteEditMode == NoteEditMode::Panning )
			{
				for ( Note * n : nv )
				{
					panning_t pan = qBound(PanningLeft, static_cast<panning_t>(n->getPanning() + step), PanningRight);
					n->setPanning(pan);
				}
				bool allPansEqual = std::all_of( nv.begin(), nv.end(),
					[nv](const Note *note)
					{
						return note->getPanning() == nv[0]->getPanning();
					});
				if ( allPansEqual )
				{
					// show the pan hover-text only if all notes have the same
					// panning
					showPanTextFloat(nv[0]->getPanning(), pos, 1000);
				}
			}
			update();
		}
	}

	// not in note edit area, so handle scrolling/zooming and quantization change
	else
	if( we->modifiers() & Qt::ControlModifier && we->modifiers() & Qt::AltModifier )
	{
		int q = m_quantizeModel.value();
		if((we->angleDelta().x() + we->angleDelta().y()) > 0) // alt + scroll becomes horizontal scroll on KDE
		{
			q--;
		}
		else if((we->angleDelta().x() + we->angleDelta().y()) < 0) // alt + scroll becomes horizontal scroll on KDE
		{
			q++;
		}
		q = qBound( 0, q, m_quantizeModel.size() - 1 );
		m_quantizeModel.setValue( q );
	}
	else if( we->modifiers() & Qt::ControlModifier && we->modifiers() & Qt::ShiftModifier )
	{
		int l = m_noteLenModel.value();
		if(we->angleDelta().y() > 0)
		{
			l--;
		}
		else if(we->angleDelta().y() < 0)
		{
			l++;
		}
		l = qBound( 0, l, m_noteLenModel.size() - 1 );
		m_noteLenModel.setValue( l );
	}
	else if( we->modifiers() & Qt::ControlModifier )
	{
		int z = m_zoomingModel.value();
		if(we->angleDelta().y() > 0)
		{
			z++;
		}
		else if(we->angleDelta().y() < 0)
		{
			z--;
		}
		z = qBound( 0, z, m_zoomingModel.size() - 1 );

		int x = (pos.x() - m_whiteKeyWidth) * TimePos::ticksPerBar();
		// ticks based on the mouse x-position where the scroll wheel was used
		int ticks = x / m_ppb;
		// what would be the ticks in the new zoom level on the very same mouse x
		int newTicks = x / (DEFAULT_PR_PPB * m_zoomLevels[z]);
		// scroll so the tick "selected" by the mouse x doesn't move on the screen
		m_leftRightScroll->setValue(m_leftRightScroll->value() + ticks - newTicks);
		// update combobox with zooming-factor
		m_zoomingModel.setValue( z );
	}

	// FIXME: Reconsider if determining orientation is necessary in Qt6.
	else if (std::abs(we->angleDelta().x()) > std::abs(we->angleDelta().y())) // scrolling is horizontal
	{
		adjustLeftRightScoll(we->angleDelta().x());
	}
	else if(we->modifiers() & Qt::ShiftModifier)
	{
		adjustLeftRightScoll(we->angleDelta().y());
	}
	else
	{
		m_topBottomScroll->setValue(m_topBottomScroll->value() -
							we->angleDelta().y() / 30);
	}
}




void PianoRoll::focusOutEvent( QFocusEvent * )
{
	if( hasValidMidiClip() )
	{
		for( int i = 0; i < NumKeys; ++i )
		{
			m_midiClip->instrumentTrack()->pianoModel()->midiEventProcessor()->processInEvent( MidiEvent( MidiNoteOff, -1, i, 0 ) );
			m_midiClip->instrumentTrack()->pianoModel()->setKeyState( i, false );
		}
	}
	if (m_editMode == EditMode::Knife) {
		m_editMode = m_knifeMode;
		m_action = Action::None;
	}
	else if (m_editMode == EditMode::Strum)
	{
		m_editMode = m_strumMode;
		m_action = Action::None;
	}
	else
	{
		m_editMode = m_ctrlMode;
	}
	update();
}

void PianoRoll::focusInEvent( QFocusEvent * ev )
{
	if ( hasValidMidiClip() )
	{
		// Assign midi device
		m_midiClip->instrumentTrack()->autoAssignMidiDevice(true);
	}
	QWidget::focusInEvent(ev);
}



int PianoRoll::getKey(const int y) const
{
	// Since keys are numbered from the bottom up, we must get the cursor's
	// distance from the bottom of the editor, as if the bottom pixel was number 0.
	// keyAreaBottom() is the first row BELOW the editor, therefore we subtract 1.
	const int distanceFromBottom = keyAreaBottom() - 1 - y;
	// As we divide the distance by keyLineHeight, we want to floor() the result,
	// which is exactly what integer division does, but only for POSITIVE numbers.
	// Therefore we calculate the distance from absolute 0 (to ensure it is positive)
	// before dividing.
	const int fromAbsoluteBottom = m_startKey * m_keyLineHeight + distanceFromBottom;
	return std::clamp(fromAbsoluteBottom / m_keyLineHeight, 0, NumKeys - 1);
}



int PianoRoll::yCoordOfKey(const int key) const
{
	// m_startKey is the bottomost visible key and keyAreaBottom() is the first pixel BELOW the editor.
	// Count number of keys from bottom, multiply by key height, and add one key height
	// since we want to return the TOP pixel of given key
	return keyAreaBottom() - ((key - m_startKey + 1) * m_keyLineHeight);
}



QList<int> PianoRoll::getAllOctavesForKey( int keyToMirror ) const
{
	QList<int> keys;

	int trackKeysPerOctave = trackOctaveSize();
	for (int i = keyToMirror % trackKeysPerOctave; i < NumKeys; i += trackKeysPerOctave)
	{
		keys.append(i);
	}

	return keys;
}

Song::PlayMode PianoRoll::desiredPlayModeForAccompany() const
{
	if (m_midiClip->getTrack()->trackContainer() ==	Engine::patternStore())
	{
		return Song::PlayMode::Pattern;
	}
	return Song::PlayMode::Song;
}




void PianoRoll::play()
{
	if( ! hasValidMidiClip() )
	{
		return;
	}

	if( Engine::getSong()->playMode() != Song::PlayMode::MidiClip )
	{
		Engine::getSong()->playMidiClip( m_midiClip );
	}
	else
	{
		Engine::getSong()->togglePause();
	}
}




void PianoRoll::record()
{
	if( Engine::getSong()->isPlaying() )
	{
		stop();
	}
	if( m_recording || ! hasValidMidiClip() )
	{
		return;
	}

	m_midiClip->addJournalCheckPoint();
	m_recording = true;

	Engine::getSong()->playMidiClip( m_midiClip, false );

	m_timeLine->setRecording(true);
	m_positionLine->setRecording(true);
}




void PianoRoll::recordAccompany()
{
	if( Engine::getSong()->isPlaying() )
	{
		stop();
	}
	if( m_recording || ! hasValidMidiClip() )
	{
		return;
	}

	m_midiClip->addJournalCheckPoint();
	m_recording = true;

	if( m_midiClip->getTrack()->trackContainer() == Engine::getSong() )
	{
		Engine::getSong()->playSong();
	}
	else
	{
		Engine::getSong()->playPattern();
	}

	auto* songEditor = GuiApplication::instance()->songEditor()->m_editor;

	songEditor->timeLine()->setRecording(true);
	songEditor->positionLine()->setRecording(true);
}




bool PianoRoll::toggleStepRecording()
{
	if(m_stepRecorder.isRecording())
	{
		m_stepRecorder.stop();
	}
	else
	{
		if(hasValidMidiClip())
		{
			if(Engine::getSong()->isPlaying())
			{
				m_stepRecorder.start(0, newNoteLen());
			}
			else
			{
				m_stepRecorder.start(
					Engine::getSong()->getPlayPos(
						Song::PlayMode::MidiClip), newNoteLen());
			}
		}
	}

	return m_stepRecorder.isRecording();
}




void PianoRoll::stop()
{
	Engine::getSong()->stop();
	m_recording = false;
	m_scrollBack = m_timeLine->autoScroll() != TimeLineWidget::AutoScrollState::Disabled;

	auto* songEditor = GuiApplication::instance()->songEditor()->m_editor;

	songEditor->timeLine()->setRecording(false);
	songEditor->positionLine()->setRecording(false);
	m_timeLine->setRecording(false);
	m_positionLine->setRecording(false);
}




void PianoRoll::startRecordNote(const Note & n )
{
	if(hasValidMidiClip())
	{
		if( m_recording &&
			Engine::getSong()->isPlaying() &&
			(Engine::getSong()->playMode() == desiredPlayModeForAccompany() ||
			Engine::getSong()->playMode() == Song::PlayMode::MidiClip ))
		{
			TimePos sub;
			if( Engine::getSong()->playMode() == Song::PlayMode::Song )
			{
				sub = m_midiClip->startPosition();
			}
			Note n1( 1, Engine::getSong()->getPlayPos(
						Engine::getSong()->playMode() ) - sub,
					n.key(), n.getVolume(), n.getPanning() );
			if( n1.pos() >= 0 )
			{
				m_recordingNotes << n1;
			}
		}
		else if (m_stepRecorder.isRecording())
		{
			m_stepRecorder.notePressed(n);
		}
	}
}




void PianoRoll::finishRecordNote(const Note & n )
{
	if(hasValidMidiClip())
	{
		if( m_recording &&
			Engine::getSong()->isPlaying() &&
				( Engine::getSong()->playMode() ==
						desiredPlayModeForAccompany() ||
					Engine::getSong()->playMode() ==
						Song::PlayMode::MidiClip ) )
		{
			for( QList<Note>::Iterator it = m_recordingNotes.begin();
						it != m_recordingNotes.end(); ++it )
			{
				if( it->key() == n.key() )
				{
					Note n1(n.length(), it->pos(),
							it->key(), it->getVolume(),
							it->getPanning(), n.detuning());

					if (m_doAutoQuantization)
					{
						n1.quantizeLength(quantization());
						n1.quantizePos(quantization());
					}
					n1.setLength(std::max(n1.length(), TimePos(1)));
					m_midiClip->addNote(n1, false);
					update();
					m_recordingNotes.erase( it );
					break;
				}
			}
		}
		else if (m_stepRecorder.isRecording())
		{
			m_stepRecorder.noteReleased(n);
		}
	}
}




void PianoRoll::horScrolled(int new_pos )
{
	m_currentPosition = new_pos;
	m_stepRecorderWidget.setCurrentPosition(m_currentPosition);
	m_timeLine->update();
	updatePositionLinePos();
	update();
}




void PianoRoll::verScrolled( int new_pos )
{
	// revert value
	m_startKey = qMax(0, m_totalKeysToScroll - new_pos);

	update();
}




void PianoRoll::setShowPitch(bool on)
{
	if (m_showPitch == on)
		return;
	m_showPitch = on;
	ConfigManager::inst()->setValue("ui", "utau_showpitch", on ? "1" : "0");
	emit showPitchChanged(on);
	update();
}

void PianoRoll::setEditMode(int mode)
{
	if (static_cast<EditMode>(mode) == EditMode::PitchDraw &&
			m_editMode != EditMode::PitchDraw)
		m_prevEditMode = m_editMode;
	if (static_cast<EditMode>(mode) == EditMode::PitchDraw)
	{
		TextFloat::displayMessage(tr("Pitch Draw"),
			tr("Draw over notes to stamp pitch deviation (UTAU PITD)\n"
			   "Deviation is relative to the note's pitch curve"),
			embed::getIconPixmap("automation"), 4000);
	}
	if (static_cast<EditMode>(mode) == EditMode::Detuning)
	{
		if (isUtauClip())
		{
			TextFloat::displayMessage(tr("Pitch Bending (UTAU pitch points)"),
				tr("Click/drag on the pitch curve to add and bend points (no grid snap)\n"
				   "Shift-click a note to open its detuning in the Automation Editor"),
				embed::getIconPixmap("automation"), 4000);
		}
		else
		{
			TextFloat::displayMessage(tr("Pitch Bending"),
				tr("Click and drag on a note or selection to edit its detuning curve\nShift-click to open the note in Automation Editor"),
				embed::getIconPixmap("automation"), 4000);
		}
	}
	m_ctrlMode = m_editMode = (EditMode) mode;
}




void PianoRoll::selectAll()
{
	if( ! hasValidMidiClip() )
	{
		return;
	}

	// if first_time = true, we HAVE to set the vars for select
	bool first_time = true;

	for( const Note *note : m_midiClip->notes() )
	{
		int len_ticks = static_cast<int>( note->length() ) > 0 ?
				static_cast<int>( note->length() ) : 1;

		const int key = note->key();

		int pos_ticks = note->pos();
		if( key <= m_selectStartKey || first_time )
		{
			// if we move start-key down, we have to add
			// the difference between old and new start-key
			// to m_selectedKeys, otherwise the selection
			// is just moved down...
			m_selectedKeys += m_selectStartKey
							- ( key - 1 );
			m_selectStartKey = key - 1;
		}
		if( key >= m_selectedKeys + m_selectStartKey ||
							first_time )
		{
			m_selectedKeys = key - m_selectStartKey;
		}
		if( pos_ticks < m_selectStartTick ||
							first_time )
		{
			m_selectStartTick = pos_ticks;
		}
		if( pos_ticks + len_ticks >
			m_selectStartTick + m_selectedTick ||
							first_time )
		{
			m_selectedTick = pos_ticks +
						len_ticks -
						m_selectStartTick;
		}
		first_time = false;
	}
}




// returns vector with pointers to all selected notes
NoteVector PianoRoll::getSelectedNotes() const
{
	NoteVector selectedNotes;

	if (hasValidMidiClip())
	{
		for( Note *note : m_midiClip->notes() )
		{
			if( note->selected() )
			{
				selectedNotes.push_back( note );
			}
		}
	}
	return selectedNotes;
}

// selects all notess associated with m_lastKey
void PianoRoll::selectNotesOnKey()
{
	if (hasValidMidiClip()) {
		for (Note * note : m_midiClip->notes()) {
			if (note->key() == m_lastKey) {
				note->setSelected(true);
			}
		}
	}
}

void PianoRoll::enterValue( NoteVector* nv )
{

	if( m_noteEditMode == NoteEditMode::Volume )
	{
		bool ok;
		int new_val;
		new_val = QInputDialog::getInt(	this, "Piano roll: note velocity",
					tr( "Please enter a new value between %1 and %2:" ).
						arg( MinVolume ).arg( MaxVolume ),
					(*nv)[0]->getVolume(),
					MinVolume, MaxVolume, 1, &ok );

		if( ok )
		{
			for ( Note * n : *nv )
			{
				n->setVolume( new_val );
			}
			m_lastNoteVolume = new_val;
		}
	}
	else if( m_noteEditMode == NoteEditMode::Panning )
	{
		bool ok;
		int new_val;
		new_val = QInputDialog::getInt(	this, "Piano roll: note panning",
					tr( "Please enter a new value between %1 and %2:" ).
							arg( PanningLeft ).arg( PanningRight ),
						(*nv)[0]->getPanning(),
						PanningLeft, PanningRight, 1, &ok );

		if( ok )
		{
			for ( Note * n : *nv )
			{
				n->setPanning( new_val );
			}
			m_lastNotePanning = new_val;
		}

	}
}


void PianoRoll::updateYScroll()
{
	m_topBottomScroll->setGeometry(width() - SCROLLBAR_SIZE - (isUtauClip() ? UTAU_PANEL_WIDTH : 0), PR_TOP_MARGIN,
						SCROLLBAR_SIZE,
						height() - PR_TOP_MARGIN -
						SCROLLBAR_SIZE);

	const int visible_space = keyAreaBottom() - keyAreaTop();
	m_totalKeysToScroll = qMax(0, NumKeys - 1 - visible_space / m_keyLineHeight);

	m_topBottomScroll->setRange(0, m_totalKeysToScroll);

	if(m_startKey > m_totalKeysToScroll)
	{
		m_startKey = m_totalKeysToScroll;
	}
	m_topBottomScroll->setValue(m_totalKeysToScroll - m_startKey);
}


void PianoRoll::copyToClipboard( const NoteVector & notes ) const
{
	// For copyString() and MimeType enum class
	using namespace Clipboard;

	DataFile dataFile( DataFile::Type::ClipboardData );
	QDomElement note_list = dataFile.createElement( "note-list" );
	dataFile.content().appendChild( note_list );

	TimePos start_pos( notes.front()->pos().getBar(), 0 );
	for( const Note *note : notes )
	{
		Note clip_note( *note );
		clip_note.setPos( clip_note.pos( start_pos ) );
		clip_note.saveState( dataFile, note_list );
	}

	copyString( dataFile.toString(), MimeType::Default );
}




void PianoRoll::copySelectedNotes()
{
	NoteVector selected_notes = getSelectedNotes();

	if( ! selected_notes.empty() )
	{
		copyToClipboard( selected_notes );
	}
}




void PianoRoll::cutSelectedNotes()
{
	if( ! hasValidMidiClip() )
	{
		return;
	}

	NoteVector selected_notes = getSelectedNotes();

	if( ! selected_notes.empty() )
	{
		m_midiClip->addJournalCheckPoint();

		copyToClipboard( selected_notes );

		Engine::getSong()->setModified();

		for( Note *note : selected_notes )
		{
			// note (the memory of it) is also deleted by
			// MidiClip::removeNote(...) so we don't have to do that
			m_midiClip->removeNote( note );
		}
	}

	update();
	getGUI()->songEditor()->update();
}




void PianoRoll::pasteNotes()
{
	// For getString() and MimeType enum class
	using namespace Clipboard;

	if( ! hasValidMidiClip() )
	{
		return;
	}

	QString value = getString( MimeType::Default );

	if( ! value.isEmpty() )
	{
		DataFile dataFile( value.toUtf8() );

		QDomNodeList list = dataFile.elementsByTagName( Note::classNodeName() );

		// remove selection and select the newly pasted notes
		clearSelectedNotes();

		if( ! list.isEmpty() )
		{
			m_midiClip->addJournalCheckPoint();
		}

		for( int i = 0; ! list.item( i ).isNull(); ++i )
		{
			// create the note
			Note cur_note;
			cur_note.restoreState( list.item( i ).toElement() );
			cur_note.setPos(cur_note.pos() + Note::quantized(m_timeLine->timeline()->pos(), quantization()));

			// select it
			cur_note.setSelected( true );

			// add to MIDI clip
			m_midiClip->addNote( cur_note, false );
		}

		// we only have to do the following lines if we pasted at
		// least one note...
		Engine::getSong()->setModified();
		update();
		getGUI()->songEditor()->update();
	}
}




//Return false if no notes are deleted
bool PianoRoll::deleteSelectedNotes()
{
	if (!hasValidMidiClip()) { return false; }

	auto selectedNotes = getSelectedNotes();
	if (selectedNotes.empty()) { return false; }

	m_midiClip->addJournalCheckPoint();

	for (Note* note: selectedNotes) { m_midiClip->removeNote( note ); }

	Engine::getSong()->setModified();
	update();
	getGUI()->songEditor()->update();
	return true;
}




void PianoRoll::autoScroll( const TimePos & t )
{
	const int w = width() - m_whiteKeyWidth;
	if (m_timeLine->autoScroll() == TimeLineWidget::AutoScrollState::Stepped)
	{
		m_smoothScrollPx = 0;
		if (t > m_currentPosition + w * TimePos::ticksPerBar() / m_ppb)
		{
			m_leftRightScroll->setValue(t.getBar() * TimePos::ticksPerBar());
		}
		else if (t < m_currentPosition)
		{
			TimePos t2 = std::max(t - w * TimePos::ticksPerBar() *
						TimePos::ticksPerBar() / m_ppb, static_cast<tick_t>(0));
			m_leftRightScroll->setValue(t2.getBar() * TimePos::ticksPerBar());
		}
	}
	else if (m_timeLine->autoScroll() == TimeLineWidget::AutoScrollState::Continuous)
	{
		// Scrollbar values are whole ticks, which quantizes content
		// motion to tick steps (several px each when zoomed in) with
		// uneven velocity. Target the extrapolated float playhead,
		// step the scrollbar by whole ticks, and carry the sub-tick
		// remainder as a pixel offset applied in paintEvent().
		const double tickFloat = extrapolatedTickPosition(*m_timeLine->timeline(),
			Engine::getSong()->isPlaying(), m_predictedTicks, m_lastPredictTime,
			m_predictInitialized, m_lastExactTick, m_lastExactChange,
			m_timelineAdvancing);
		const double halfWindowTicks = static_cast<double>(w) * TimePos::ticksPerBar() / m_ppb / 2.0;
		const double target = std::max(0.0, tickFloat - halfWindowTicks);
		const int scrollTick = static_cast<int>(std::lround(target));
		m_smoothScrollPx = -static_cast<int>(std::lround(
			(target - scrollTick) * m_ppb / TimePos::ticksPerBar()));
		m_leftRightScroll->setValue(scrollTick);
		update();
	}
	else
	{
		m_smoothScrollPx = 0;
	}
	m_timeLine->setScrollShiftPx(0);
	m_scrollBack = false;
}



void PianoRoll::updatePosition()
{
	const TimePos& t = m_timeLine->timeline()->pos();
	if ((Engine::getSong()->isPlaying()
			&& Engine::getSong()->playMode() == Song::PlayMode::MidiClip
			&& m_timeLine->autoScroll() != TimeLineWidget::AutoScrollState::Disabled
		) || m_scrollBack)
	{
		autoScroll(t);
	}
	else if (!m_recording)
	{
		m_smoothScrollPx = 0;
	}
	updatePositionLinePos();
}

void PianoRoll::updatePositionLinePos()
{
	// ticks relative to m_currentPosition
	// < 0 = outside viewport left
	// > width = outside viewport right
	const auto* timeline = m_timeLine->timeline();
	const double tickFloat = extrapolatedTickPosition(*timeline,
		Engine::getSong()->isPlaying(), m_predictedTicks, m_lastPredictTime,
		m_predictInitialized, m_lastExactTick, m_lastExactChange,
		m_timelineAdvancing);
	const int pos = (int)std::lround((tickFloat - m_currentPosition.getTicks()) *
			m_ppb / TimePos::ticksPerBar());
	// Ruler arrow follows this line's tip exactly.
	m_timeLine->setExternalMarkerX(pos + m_whiteKeyWidth);
	// if pos is within visible range, show it
	if (hasValidMidiClip() && pos >= 0 && pos <= width() - m_whiteKeyWidth)
	{
		m_positionLine->show();
		// adjust pos for piano keys width and self line width (align to rightmost of line)
		m_positionLine->move(pos + m_whiteKeyWidth - (m_positionLine->width() - 1), keyAreaTop());
	}
	else
	{
		m_positionLine->hide();
	}
}


void PianoRoll::updatePositionLineHeight()
{
	m_positionLine->setFixedHeight(keyAreaBottom() - keyAreaTop());
}




void PianoRoll::updatePositionAccompany()
{
	const TimePos& t = Engine::getSong()->getPlayPos(Song::PlayMode::Song);
	Song * s = Engine::getSong();

	if( m_recording && hasValidMidiClip() &&
					s->playMode() != Song::PlayMode::MidiClip )
	{
		TimePos pos = t;
		if (s->playMode() != Song::PlayMode::Pattern)
		{
			pos -= m_midiClip->startPosition() + m_midiClip->startTimeOffset();
		}
		if( (int) pos > 0 )
		{
			// Passing false to prevent any `positionJumped` signals from being emitted, since this movement is supposed
			// to be smoothly tracking the Song's timeline, not the from user forcefully dragging it.
			m_timeLine->timeline()->setTicks(pos, false);
			autoScroll( pos );
		}
	}
}


void PianoRoll::updatePositionStepRecording( const TimePos & t )
{
	if( m_stepRecorder.isRecording() )
	{
		autoScroll( t );
	}
}


void PianoRoll::zoomingChanged()
{
	// Coalesce slider-drag steps: application happens once per
	// vsync tick (see periodicUpdate connection in ctor), so a
	// drag does not thrash full repaints at slider-event rate.
	m_zoomDirty = true;
}



void PianoRoll::applyZoomChanged()
{
	m_ppb = m_zoomLevels[m_zoomingModel.value()] * DEFAULT_PR_PPB;

	assert( m_ppb > 0 );

	m_timeLine->setPixelsPerBar( m_ppb );
	m_stepRecorderWidget.setPixelsPerBar( m_ppb );
	m_positionLine->zoomChange(m_zoomLevels[m_zoomingModel.value()]);
	updatePositionLinePos();

	update();
}


void PianoRoll::zoomingYChanged()
{
	m_zoomYDirty = true;
}



void PianoRoll::applyZoomYChanged()
{
	m_keyLineHeight = m_zoomYLevels[m_zoomingYModel.value()] * DEFAULT_KEY_LINE_HEIGHT;
	m_whiteKeySmallHeight = qFloor(m_keyLineHeight * 1.5);
	m_whiteKeyBigHeight = m_keyLineHeight * 2;
	m_blackKeyHeight = m_keyLineHeight; //round(m_keyLineHeight * 1.3333);

	updateYScroll();
	update();
}


void PianoRoll::quantizeChanged()
{
	update();
}

void PianoRoll::noteLengthChanged()
{
	m_stepRecorder.setStepsLength(newNoteLen());
	update();
}

void PianoRoll::keyChanged()
{
	markSemiTone(SemiToneMarkerAction::MarkCurrentScale, false);
}

int PianoRoll::quantization() const
{
	if( m_quantizeModel.value() == 0 )
	{
		if( m_noteLenModel.value() > 0 )
		{
			return newNoteLen();
		}
		else
		{
			return DefaultTicksPerBar / 16;
		}
	}

	return DefaultTicksPerBar / Quantizations[m_quantizeModel.value() - 1];
}


void PianoRoll::quantizeNotes(QuantizeAction mode)
{
	if( ! hasValidMidiClip() )
	{
		return;
	}

	m_midiClip->addJournalCheckPoint();

	NoteVector notes = getSelectedNotes();

	if( notes.empty() )
	{
		for( Note* n : m_midiClip->notes() )
		{
			notes.push_back( n );
		}
	}

	for( Note* n : notes )
	{
		if( n->length() == TimePos( 0 ) )
		{
			continue;
		}

		Note copy(*n);
		m_midiClip->removeNote( n );
		if (mode == QuantizeAction::Both || mode == QuantizeAction::Pos)
		{
			copy.quantizePos(quantization());
		}
		if (mode == QuantizeAction::Both || mode == QuantizeAction::Length)
		{
			copy.quantizeLength(quantization());
		}
		m_midiClip->addNote(copy, false);
	}

	update();
	getGUI()->songEditor()->update();
	Engine::getSong()->setModified();
}




void PianoRoll::updateSemiToneMarkerMenu()
{
	const InstrumentFunctionNoteStacking::ChordTable& chord_table =
			InstrumentFunctionNoteStacking::ChordTable::getInstance();
	const InstrumentFunctionNoteStacking::Chord& scale =
			chord_table.getScaleByName( m_scaleModel.currentText() );
	const InstrumentFunctionNoteStacking::Chord& chord =
			chord_table.getChordByName( m_chordModel.currentText() );

	emit semiToneMarkerMenuScaleSetEnabled( ! scale.isEmpty() );
	emit semiToneMarkerMenuChordSetEnabled( ! chord.isEmpty() );
}




TimePos PianoRoll::newNoteLen() const
{
	if( m_noteLenModel.value() == 0 )
	{
		return m_lenOfNewNotes;
	}

	QString text = m_noteLenModel.currentText();
	return DefaultTicksPerBar / text.right( text.length() - 2 ).toInt();
}




bool PianoRoll::mouseOverNote()
{
	return hasValidMidiClip() && noteUnderMouse() != nullptr;
}




Note * PianoRoll::noteUnderMouse()
{
	QPoint pos = mapFromGlobal( QCursor::pos() );

	if (pos.x() <= m_whiteKeyWidth
		|| pos.x() > width() - SCROLLBAR_SIZE
		|| pos.y() < PR_TOP_MARGIN
		|| pos.y() > keyAreaBottom() )
	{
		return nullptr;
	}

	int key_num = getKey( pos.y() );
	int pos_ticks = (pos.x() - m_whiteKeyWidth) *
			TimePos::ticksPerBar() / m_ppb + m_currentPosition;

	// loop through whole note-vector...
	for( Note* const& note : m_midiClip->notes() )
	{
		// and check whether the cursor is over an
		// existing note
		if( pos_ticks >= note->pos()
				&& pos_ticks <= note->endPos()
				&& note->key() == key_num
				&& note->length() > 0 )
		{
			return note;
		}
	}

	return nullptr;
}


Note * PianoRoll::parameterEditNoteUnderMouse(Note::ParameterType paramType)
{
	QPoint pos = mapFromGlobal(QCursor::pos());

	if (pos.x() <= m_whiteKeyWidth
		|| pos.x() > width() - SCROLLBAR_SIZE
		|| pos.y() < PR_TOP_MARGIN
		|| pos.y() > keyAreaBottom())
	{
		return nullptr;
	}

	// Get the key and time pos of the cursor
	int keyNum = getKey(pos.y());
	int posTicks = (pos.x() - m_whiteKeyWidth) *
			TimePos::ticksPerBar() / m_ppb + m_currentPosition;

	// Loop through all notes having their detuning/parameter being edited, and find the one whose automation curve is closest to the mouse.
	int minScore = -1;
	Note* closestNote = nullptr;
	for (Note* note : getSelectedNotes())
	{
		// Skip note if the mouse is outside of its start time
		if (posTicks < note->pos()) { continue; }

		TimePos relativePos = posTicks - note->pos();
		int relativeKey = keyNum - note->key();

		AutomationClip* aClip = note->parameterCurve(paramType);
		if (aClip == nullptr) { continue; }

		int differenceFromCurve = std::abs(relativeKey - aClip->valueAt(relativePos));
		int verticalPixelOffset = differenceFromCurve * m_keyLineHeight;

		int lastNodeTime = !aClip->getTimeMap().isEmpty() ? aClip->getTimeMap().lastKey() : 0;
		int horizontalPixelOffset = (posTicks > note->endPos() && relativePos > lastNodeTime) ? (relativePos - lastNodeTime) * m_ppb / TimePos::ticksPerBar() : 0;

		int distanceScore = verticalPixelOffset * verticalPixelOffset + horizontalPixelOffset * horizontalPixelOffset;

		if (distanceScore < minScore || minScore == -1)
		{
			minScore = distanceScore;
			closestNote = note;
		}
	}
	return closestNote;
}

void PianoRoll::changeSnapMode()
{
	//	GridMode::Nudge,
	//	GridMode::Snap,
	//	GridMode::Free - to be implemented

	m_gridMode = static_cast<GridMode>(m_snapModel.value());
}

PianoRollWindow::PianoRollWindow() :
	Editor(true, true),
	m_editor(new PianoRoll())
{
	setCentralWidget( m_editor );

	m_playAction->setToolTip(tr( "Play/pause current clip (Space)" ) );
	m_recordAction->setToolTip(tr( "Record notes from MIDI-device/channel-piano" ) );
	m_recordAccompanyAction->setToolTip( tr( "Record notes from MIDI-device/channel-piano while playing song or pattern track" ) );
	m_toggleStepRecordingAction->setToolTip( tr( "Record notes from MIDI-device/channel-piano, one step at the time" ) );
	m_stopAction->setToolTip( tr( "Stop playing of current clip (Space)" ) );

	DropToolBar *notesActionsToolBar = addDropToolBarToTop( tr( "Edit actions" ) );

	// init edit-buttons at the top
	auto editModeGroup = new ActionGroup(this);
	QAction* drawAction = editModeGroup->addAction( embed::getIconPixmap( "edit_draw" ), tr( "Draw mode (Shift+D)" ) );
	QAction* eraseAction = editModeGroup->addAction( embed::getIconPixmap( "edit_erase" ), tr("Erase mode (Shift+E)" ) );
	QAction* selectAction = editModeGroup->addAction( embed::getIconPixmap( "edit_select" ), tr( "Select mode (Shift+S)" ) );
	// Pitch Bend button: on UTAU clips it toggles pitch-points
	// editing (replacing LMMS detuning mode there); on other clips
	// it keeps the original detuning ("Pitch Bend") behavior.
	// Kept outside the exclusive group so enum indices stay aligned.
	QAction* pitchBendAction = new QAction( embed::getIconPixmap( "automation" ), tr("Pitch Bend mode (Shift+T)"), this );
	pitchBendAction->setCheckable( true );

	drawAction->setChecked( true );

	drawAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_D ));
	eraseAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_E));
	selectAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_S));
	pitchBendAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_T));

	connect( editModeGroup, SIGNAL(triggered(int)), m_editor, SLOT(setEditMode(int)));

	// UTAU pitch-draw tool (stamps PITD deviations over notes): kept
	// outside the exclusive group so enum indices stay aligned.
	QAction* pitchDrawAction = new QAction( embed::getIconPixmap( "automation" ), tr( "Pitch draw (UTAU PITD stamp, Shift+P)" ), this );
	pitchDrawAction->setCheckable( true );
	pitchDrawAction->setShortcut( keySequence( Qt::SHIFT, Qt::Key_P ) );
	connect( pitchDrawAction, &QAction::triggered, this, [this, editModeGroup, pitchDrawAction, pitchBendAction]() {
		if ( m_editor->editMode() == PianoRoll::EditMode::PitchDraw )
		{
			// Toggle off: restore the mode active before PitchDraw.
			m_editor->setEditMode( static_cast<int>( m_editor->prevEditMode() ) );
			pitchDrawAction->setChecked( false );
			const int prevIdx = static_cast<int>( m_editor->prevEditMode() );
			const auto groupActions = editModeGroup->actions();
			for ( int i = 0; i < groupActions.size(); ++i )
				groupActions.at( i )->setChecked( i == prevIdx );
			if ( prevIdx == static_cast<int>( PianoRoll::EditMode::Detuning ) )
				pitchBendAction->setChecked( true );
		}
		else
		{
			m_editor->setEditMode( static_cast<int>( PianoRoll::EditMode::PitchDraw ) );
			pitchDrawAction->setChecked( true );
			pitchBendAction->setChecked( false );
			for ( QAction* a : editModeGroup->actions() )
				a->setChecked( false );
		}
	} );
	connect( editModeGroup, &ActionGroup::triggered, pitchDrawAction,
			[pitchDrawAction](int) { pitchDrawAction->setChecked(false); } );
	connect( editModeGroup, &ActionGroup::triggered, pitchBendAction,
			[pitchBendAction](int) { pitchBendAction->setChecked(false); } );

	// Pitch Bend button behavior (see creation note above).
	connect( pitchBendAction, &QAction::triggered, this, [this, editModeGroup, pitchDrawAction, pitchBendAction]() {
		if ( m_editor->isUtauClip() )
		{
			m_editor->setShowPitch( !m_editor->showPitch() );
			pitchBendAction->setChecked( m_editor->showPitch() );
		}
		else
		{
			m_editor->setEditMode( static_cast<int>( PianoRoll::EditMode::Detuning ) );
			pitchBendAction->setChecked( true );
			pitchDrawAction->setChecked( false );
			for ( QAction* a : editModeGroup->actions() )
				a->setChecked( false );
		}
	} );
	connect( m_editor, &PianoRoll::showPitchChanged, pitchBendAction,
			[this, pitchBendAction](bool on) {
				if ( !m_editor->isUtauClip() )
					return;
				const QSignalBlocker blocker( pitchBendAction );
				pitchBendAction->setChecked( on );
			} );
	connect( m_editor, &PianoRoll::currentMidiClipChanged, pitchBendAction,
			[this, pitchBendAction]() {
				const QSignalBlocker blocker( pitchBendAction );
				pitchBendAction->setChecked(
						m_editor->isUtauClip() && m_editor->showPitch() );
			} );

	// Quantize combo button
	auto quantizeButton = new QToolButton(notesActionsToolBar);
	auto quantizeButtonMenu = new QMenu(quantizeButton);

	auto quantizeAction = new QAction(embed::getIconPixmap("quantize"), tr("Quantize"), this);
	auto quantizePosAction = new QAction(tr("Quantize positions"), this);
	auto quantizeLengthAction = new QAction(tr("Quantize lengths"), this);

	connect(quantizeAction, &QAction::triggered, [this](){ m_editor->quantizeNotes(); });
	connect(quantizePosAction, &QAction::triggered, [this](){ m_editor->quantizeNotes(PianoRoll::QuantizeAction::Pos); });
	connect(quantizeLengthAction, &QAction::triggered, [this](){ m_editor->quantizeNotes(PianoRoll::QuantizeAction::Length); });

	quantizeButton->setPopupMode(QToolButton::MenuButtonPopup);
	quantizeButton->setDefaultAction(quantizeAction);
	quantizeButton->setMenu(quantizeButtonMenu);
	quantizeButtonMenu->addAction(quantizePosAction);
	quantizeButtonMenu->addAction(quantizeLengthAction);

	notesActionsToolBar->addAction( drawAction );
	notesActionsToolBar->addAction( eraseAction );
	notesActionsToolBar->addAction( selectAction );
	notesActionsToolBar->addAction( pitchBendAction );
	notesActionsToolBar->addAction( pitchDrawAction );
	notesActionsToolBar->addSeparator();

	notesActionsToolBar->addWidget(quantizeButton);

	// -- File actions
	DropToolBar* fileActionsToolBar = addDropToolBarToTop(tr("File actions"));

	// -- File ToolButton
	m_fileToolsButton = new QToolButton(m_toolBar);
	m_fileToolsButton->setIcon(embed::getIconPixmap("file"));
	m_fileToolsButton->setPopupMode(QToolButton::InstantPopup);

	// Import / export
	auto importAction = new QAction(embed::getIconPixmap("project_import"), tr("Import clip"), m_fileToolsButton);

	auto exportAction = new QAction(embed::getIconPixmap("project_export"), tr("Export clip"), m_fileToolsButton);

	m_fileToolsButton->addAction(importAction);
	m_fileToolsButton->addAction(exportAction);
	fileActionsToolBar->addWidget(m_fileToolsButton);

	connect(importAction, SIGNAL(triggered()), this, SLOT(importMidiClip()));
	connect(exportAction, SIGNAL(triggered()), this, SLOT(exportMidiClip()));
	// -- End File actions

	// Copy + paste actions
	DropToolBar *copyPasteActionsToolBar =  addDropToolBarToTop( tr( "Copy paste controls" ) );

	auto cutAction = new QAction(embed::getIconPixmap("edit_cut"), tr("Cut (%1+X)").arg(UI_CTRL_KEY), this);

	auto copyAction = new QAction(embed::getIconPixmap("edit_copy"), tr("Copy (%1+C)").arg(UI_CTRL_KEY), this);

	auto pasteAction = new QAction(embed::getIconPixmap("edit_paste"), tr("Paste (%1+V)").arg(UI_CTRL_KEY), this);

	cutAction->setShortcut(keySequence(Qt::CTRL, Qt::Key_X));
	copyAction->setShortcut(keySequence(Qt::CTRL, Qt::Key_C));
	pasteAction->setShortcut(keySequence(Qt::CTRL, Qt::Key_V));

	connect( cutAction, SIGNAL(triggered()), m_editor, SLOT(cutSelectedNotes()));
	connect( copyAction, SIGNAL(triggered()), m_editor, SLOT(copySelectedNotes()));
	connect( pasteAction, SIGNAL(triggered()), m_editor, SLOT(pasteNotes()));

	copyPasteActionsToolBar->addAction( cutAction );
	copyPasteActionsToolBar->addAction( copyAction );
	copyPasteActionsToolBar->addAction( pasteAction );


	DropToolBar *timeLineToolBar = addDropToolBarToTop( tr( "Timeline controls" ) );
	m_editor->m_timeLine->addToolButtons( timeLineToolBar );

	// -- Note modifier tools
	auto noteToolsButton = new QToolButton(m_toolBar);
	noteToolsButton->setIcon(embed::getIconPixmap("tool"));
	noteToolsButton->setPopupMode(QToolButton::InstantPopup);

	auto glueAction = new QAction(embed::getIconPixmap("glue"), tr("Glue"), noteToolsButton);
	connect(glueAction, SIGNAL(triggered()), m_editor, SLOT(glueNotes()));
	glueAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_G));

	auto knifeAction = new QAction(embed::getIconPixmap("edit_knife"), tr("Knife"), noteToolsButton);
	connect(knifeAction, &QAction::triggered, m_editor, &PianoRoll::setKnifeAction);
	knifeAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_K));

	auto strumAction = new QAction(embed::getIconPixmap("arp_free"), tr("Strum"), noteToolsButton);
	connect(strumAction, &QAction::triggered, m_editor, &PianoRoll::setStrumAction);
	strumAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_J));

	auto fillAction = new QAction(embed::getIconPixmap("fill"), tr("Fill"), noteToolsButton);
	connect(fillAction, &QAction::triggered, [this](){ m_editor->fitNoteLengths(true); });
	fillAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_F));

	auto cutOverlapsAction = new QAction(embed::getIconPixmap("cut_overlaps"), tr("Cut overlaps"), noteToolsButton);
	connect(cutOverlapsAction, &QAction::triggered, [this](){ m_editor->fitNoteLengths(false); });
	cutOverlapsAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_C));

	auto minLengthAction = new QAction(embed::getIconPixmap("min_length"), tr("Min length as last"), noteToolsButton);
	connect(minLengthAction, &QAction::triggered, [this](){ m_editor->constrainNoteLengths(false); });

	auto maxLengthAction = new QAction(embed::getIconPixmap("max_length"), tr("Max length as last"), noteToolsButton);
	connect(maxLengthAction, &QAction::triggered, [this](){ m_editor->constrainNoteLengths(true); });

	auto reverseAction = new QAction(embed::getIconPixmap("flip_x"), tr("Reverse Notes"), noteToolsButton);
	connect(reverseAction, &QAction::triggered, [this](){ m_editor->reverseNotes(); });
	reverseAction->setShortcut(keySequence(Qt::SHIFT, Qt::Key_R));

	noteToolsButton->addAction(glueAction);
	noteToolsButton->addAction(knifeAction);
	noteToolsButton->addAction(strumAction);
	noteToolsButton->addAction(fillAction);
	noteToolsButton->addAction(cutOverlapsAction);
	noteToolsButton->addAction(minLengthAction);
	noteToolsButton->addAction(maxLengthAction);
	noteToolsButton->addAction(reverseAction);

	notesActionsToolBar->addWidget(noteToolsButton);

	addToolBarBreak();


	DropToolBar *zoomAndNotesToolBar = addDropToolBarToTop( tr( "Zoom and note controls" ) );

	auto zoom_lbl = new QLabel(m_toolBar);
	zoom_lbl->setPixmap( embed::getIconPixmap( "zoom_x" ) );

	m_zoomingComboBox = new ComboBox( m_toolBar );
	m_zoomingComboBox->setModel( &m_editor->m_zoomingModel );
	m_zoomingComboBox->setFixedSize( 64, ComboBox::DEFAULT_HEIGHT );
	m_zoomingComboBox->setToolTip( tr( "Horizontal zooming") );

	auto zoom_y_lbl = new QLabel(m_toolBar);
	zoom_y_lbl->setPixmap(embed::getIconPixmap("zoom_y"));

	m_zoomingYComboBox = new ComboBox(m_toolBar);
	m_zoomingYComboBox->setModel(&m_editor->m_zoomingYModel);
	m_zoomingYComboBox->setFixedSize(64, ComboBox::DEFAULT_HEIGHT);
	m_zoomingYComboBox->setToolTip(tr("Vertical zooming"));

	// setup quantize-stuff
	auto quantize_lbl = new QLabel(m_toolBar);
	quantize_lbl->setPixmap( embed::getIconPixmap( "quantize" ) );

	m_quantizeComboBox = new ComboBox( m_toolBar );
	m_quantizeComboBox->setModel( &m_editor->m_quantizeModel );
	m_quantizeComboBox->setFixedSize(85, ComboBox::DEFAULT_HEIGHT);
	m_quantizeComboBox->setToolTip( tr( "Quantization") );

	// setup note-len-stuff
	auto note_len_lbl = new QLabel(m_toolBar);
	note_len_lbl->setPixmap( embed::getIconPixmap( "note" ) );

	m_noteLenComboBox = new ComboBox( m_toolBar );
	m_noteLenComboBox->setModel( &m_editor->m_noteLenModel );
	m_noteLenComboBox->setFixedSize( 105, ComboBox::DEFAULT_HEIGHT );
	m_noteLenComboBox->setToolTip( tr( "Note length") );

	// setup key-stuff
	m_keyComboBox = new ComboBox(m_toolBar);
	m_keyComboBox->setModel(&m_editor->m_keyModel);
	m_keyComboBox->setFixedSize(72, ComboBox::DEFAULT_HEIGHT);
	m_keyComboBox->setToolTip(tr("Key"));

	// setup scale-stuff
	auto scale_lbl = new QLabel(m_toolBar);
	scale_lbl->setPixmap( embed::getIconPixmap( "scale" ) );

	m_scaleComboBox = new ComboBox( m_toolBar );
	m_scaleComboBox->setModel( &m_editor->m_scaleModel );
	m_scaleComboBox->setFixedSize(155, ComboBox::DEFAULT_HEIGHT);
	m_scaleComboBox->setToolTip( tr( "Scale") );

	// setup chord-stuff
	auto chord_lbl = new QLabel(m_toolBar);
	chord_lbl->setPixmap( embed::getIconPixmap( "chord" ) );

	m_chordComboBox = new ComboBox( m_toolBar );
	m_chordComboBox->setModel( &m_editor->m_chordModel );
	m_chordComboBox->setFixedSize(125, ComboBox::DEFAULT_HEIGHT);
	m_chordComboBox->setToolTip( tr( "Chord" ) );

	// setup snap-stuff
	auto snapLbl = new QLabel(m_toolBar);
	snapLbl->setPixmap(embed::getIconPixmap("gridmode"));

	m_snapComboBox = new ComboBox(m_toolBar);
	m_snapComboBox->setModel(&m_editor->m_snapModel);
	m_snapComboBox->setFixedSize(96, ComboBox::DEFAULT_HEIGHT);
	m_snapComboBox->setToolTip(tr("Snap mode"));

	// -- Clear ghost MIDI clip button
	m_clearGhostButton = new QPushButton( m_toolBar );
	m_clearGhostButton->setIcon( embed::getIconPixmap( "clear_ghost_note" ) );
	m_clearGhostButton->setToolTip( tr( "Clear ghost notes" ) );
	m_clearGhostButton->setEnabled( false );
	connect( m_clearGhostButton, SIGNAL(clicked()), m_editor, SLOT(clearGhostClip()));
	connect( m_editor, SIGNAL(ghostClipSet(bool)), this, SLOT(ghostClipSet(bool)));

	// Wrap label icons and comboboxes in a single widget so when
	// the window is resized smaller in width it hides both
	auto zoom_widget = new QWidget();
	auto zoom_hbox = new QHBoxLayout();
	zoom_hbox->setContentsMargins(0, 0, 0, 0);
	zoom_hbox->addWidget(zoom_lbl);
	zoom_hbox->addWidget(m_zoomingComboBox);
	zoom_widget->setLayout(zoom_hbox);
	zoomAndNotesToolBar->addWidget(zoom_widget);

	auto zoomY_widget = new QWidget();
	auto zoomY_hbox = new QHBoxLayout();
	zoomY_hbox->setContentsMargins(0, 0, 0, 0);
	zoomY_hbox->addWidget(zoom_y_lbl);
	zoomY_hbox->addWidget(m_zoomingYComboBox);
	zoomY_widget->setLayout(zoomY_hbox);
	zoomAndNotesToolBar->addWidget(zoomY_widget);

	auto quantize_widget = new QWidget();
	auto quantize_hbox = new QHBoxLayout();
	quantize_hbox->setContentsMargins(0, 0, 0, 0);
	quantize_hbox->addWidget(quantize_lbl);
	quantize_hbox->addWidget(m_quantizeComboBox);
	quantize_widget->setLayout(quantize_hbox);
	zoomAndNotesToolBar->addSeparator();
	zoomAndNotesToolBar->addWidget(quantize_widget);

	auto note_widget = new QWidget();
	auto note_hbox = new QHBoxLayout();
	note_hbox->setContentsMargins(0, 0, 0, 0);
	note_hbox->addWidget(note_len_lbl);
	note_hbox->addWidget(m_noteLenComboBox);
	note_widget->setLayout(note_hbox);
	zoomAndNotesToolBar->addSeparator();
	zoomAndNotesToolBar->addWidget(note_widget);

	auto scale_widget = new QWidget();
	auto scale_hbox = new QHBoxLayout();
	scale_hbox->setContentsMargins(0, 0, 0, 0);
	scale_hbox->addWidget(scale_lbl);
	// Add the key selection between scale label and key
	scale_hbox->addWidget(m_keyComboBox);
	scale_hbox->addWidget(m_scaleComboBox);
	scale_widget->setLayout(scale_hbox);
	zoomAndNotesToolBar->addSeparator();
	zoomAndNotesToolBar->addWidget(scale_widget);

	auto chord_widget = new QWidget();
	auto chord_hbox = new QHBoxLayout();
	chord_hbox->setContentsMargins(0, 0, 0, 0);
	chord_hbox->addWidget(chord_lbl);
	chord_hbox->addWidget(m_chordComboBox);
	chord_widget->setLayout(chord_hbox);
	zoomAndNotesToolBar->addSeparator();
	zoomAndNotesToolBar->addWidget(chord_widget);

	zoomAndNotesToolBar->addSeparator();
	zoomAndNotesToolBar->addWidget( m_clearGhostButton );

	auto snapWidget = new QWidget();
	auto snapHbox = new QHBoxLayout();
	snapHbox->setContentsMargins(0, 0, 0, 0);
	snapHbox->addWidget(snapLbl);
	snapHbox->addWidget(m_snapComboBox);
	snapWidget->setLayout(snapHbox);
	zoomAndNotesToolBar->addSeparator();
	zoomAndNotesToolBar->addWidget(snapWidget);

	// setup our actual window
	setFocusPolicy( Qt::StrongFocus );
	setFocus();
	setWindowIcon( embed::getIconPixmap( "piano" ) );
	setCurrentMidiClip( nullptr );

	// Connections
	connect( m_editor, SIGNAL(currentMidiClipChanged()), this, SIGNAL(currentMidiClipChanged()));
	connect( m_editor, SIGNAL(currentMidiClipChanged()), this, SLOT(updateAfterMidiClipChange()));
}




const MidiClip* PianoRollWindow::currentMidiClip() const
{
	return m_editor->currentMidiClip();
}




void PianoRollWindow::setGhostMidiClips( const QVector<MidiClip*>& clips )
{
	m_editor->setGhostMidiClips( clips );
}


void PianoRollWindow::setGhostMidiClip( MidiClip* clip )
{
	m_editor->setGhostMidiClip( clip );
}




static QString utauWindowSuffix( const MidiClip* clip )
{
	if (clip)
	{
		if (auto* track = dynamic_cast<InstrumentTrack*>(clip->getTrack()))
		{
			if (auto* instrument = track->instrument())
			{
				const QString descName = QString(instrument->descriptor()->name);
				if (descName == QStringLiteral("utauinstrument"))
					return QStringLiteral(" (UTAU)");
				if (descName == QStringLiteral("vocaloidinstrument"))
					return QStringLiteral(" (VOCALOID4)");
			}
		}
	}
	return QString();
}

void PianoRollWindow::setCurrentMidiClip( MidiClip* clip, int focusLocalTick )
{
	m_editor->setCurrentMidiClip( clip, focusLocalTick );

	if ( clip )
	{
		setWindowTitle( tr( "Piano-Roll - %1" ).arg( clip->name() ) + utauWindowSuffix( clip ) );
		m_fileToolsButton->setEnabled(true);
		connect( clip->instrumentTrack(), SIGNAL(nameChanged()), this, SLOT(updateAfterMidiClipChange()));
		connect( clip, SIGNAL(dataChanged()), this, SLOT(updateAfterMidiClipChange()));
	}
	else
	{
		setWindowTitle( tr( "Piano-Roll - no clip" ) );
		m_fileToolsButton->setEnabled(false);
	}
}




bool PianoRollWindow::isRecording() const
{
	return m_editor->isRecording();
}




int PianoRollWindow::quantization() const
{
	return m_editor->quantization();
}




void PianoRollWindow::play()
{
	m_editor->play();
}




void PianoRollWindow::stop()
{
	m_editor->stop();
}




void PianoRollWindow::record()
{
	stopStepRecording(); //step recording mode is mutually exclusive with other record modes

	m_editor->record();
}




void PianoRollWindow::recordAccompany()
{
	stopStepRecording(); //step recording mode is mutually exclusive with other record modes

	m_editor->recordAccompany();
}


void PianoRollWindow::toggleStepRecording()
{
	if(isRecording())
	{
		// step recording mode is mutually exclusive with other record modes
		// stop them before starting step recording
		stop();
	}

	m_editor->toggleStepRecording();

	updateStepRecordingIcon();
}

void PianoRollWindow::stopRecording()
{
	m_editor->stopRecording();
}




void PianoRollWindow::reset()
{
	m_editor->reset();
}




void PianoRollWindow::saveSettings( QDomDocument & doc, QDomElement & de )
{
	if( !m_editor->ghostNotes().empty() )
	{
		QDomElement ghostNotesRoot = doc.createElement( "ghostnotes" );
		ghostNotesRoot.setAttribute( "absolute", "1" );
		for( Note *note : m_editor->ghostNotes() )
		{
			QDomElement ghostNoteNode = doc.createElement( "ghostnote" );
			ghostNoteNode.setAttribute( "len", note->length() );
			ghostNoteNode.setAttribute( "key", note->key() );
			ghostNoteNode.setAttribute( "pos", note->pos() );

			ghostNotesRoot.appendChild(ghostNoteNode);
		}
		de.appendChild( ghostNotesRoot );
	}

	if (m_editor->m_markedSemiTones.length() > 0)
	{
		QDomElement markedSemiTonesRoot = doc.createElement("markedSemiTones");
		for (int markedSemiTone : m_editor->m_markedSemiTones)
		{
			QDomElement semiToneNode = doc.createElement("semiTone");
			semiToneNode.setAttribute("key", markedSemiTone);
			markedSemiTonesRoot.appendChild(semiToneNode);
		}
		de.appendChild(markedSemiTonesRoot);
	}

	de.setAttribute("stopbehaviour", static_cast<int>(
		Engine::getSong()->getTimeline(Song::PlayMode::MidiClip).stopBehaviour()));

	de.setAttribute("key", m_editor->m_keyModel.value());
	de.setAttribute("chord", m_editor->m_chordModel.value());
	de.setAttribute("scale", m_editor->m_scaleModel.value());

	MainWindow::saveWidgetState( this, de );
}




void PianoRollWindow::loadSettings( const QDomElement & de )
{
	m_editor->loadGhostNotes( de.firstChildElement("ghostnotes") );

	MainWindow::restoreWidgetState( this, de );

	Engine::getSong()->getTimeline(Song::PlayMode::MidiClip).setStopBehaviour(
		static_cast<Timeline::StopBehaviour>(de.attribute("stopbehaviour").toInt()));

	m_editor->m_keyModel.setInitValue(de.attribute("key").toInt());
	m_editor->m_chordModel.setInitValue(de.attribute("chord").toInt());
	m_editor->m_scaleModel.setInitValue(de.attribute("scale").toInt());
	m_editor->loadMarkedSemiTones(de.firstChildElement("markedSemiTones"));

	// update margins here because we're later in the startup process
	// We can't earlier because everything is still starting with the
	// WHITE_KEY_WIDTH default
	QMargins qm = m_editor->m_stepRecorderWidget.margins();
	qm.setLeft(m_editor->m_whiteKeyWidth);
	m_editor->m_stepRecorderWidget.setMargins(qm);
	m_editor->m_timeLine->setXOffset(m_editor->m_whiteKeyWidth);
}




QSize PianoRollWindow::sizeHint() const
{
	return { INITIAL_PIANOROLL_WIDTH, INITIAL_PIANOROLL_HEIGHT };
}



bool PianoRollWindow::hasFocus() const
{
	return m_editor->hasFocus();
}



void PianoRollWindow::showEvent(QShowEvent*)
{
	// A new user might try to open PianoRoll in an empty project unaware that they first need to create a clip.
	// To make life easier for them we create and/or open the first clip in an empty project.

	// Has a clip already, do nothing
	if (m_editor->hasValidMidiClip()) { return; }

	InstrumentTrack* firstTrack = nullptr;
	MidiClip* firstEmptyClip = nullptr;
	MidiClip* firstMelodyClip = nullptr;

	// Iterate through all instrument tracks in the Song
	for (auto track: Engine::getSong()->tracks())
	{
		if (track->type() != Track::Type::Instrument) { continue; }
		auto instrumentTrack = static_cast<InstrumentTrack*>(track);
		if (!firstTrack) { firstTrack = instrumentTrack; }

		// Iterate through all midi clips in each track
		for (auto clip: instrumentTrack->getClips())
		{
			auto midiClip = static_cast<MidiClip*>(clip);

			// Remember the first empty clip in the Song (ignore subsequent empty clips)
			if (midiClip->notes().empty())
			{
				if (!firstEmptyClip) { firstEmptyClip = midiClip; }
			}
			// Remember the first non-empty clip in the Song
			else if (!firstMelodyClip)
			{
				firstMelodyClip = midiClip;
			}
			// If there are multiple clips with notes, do nothing
			else
			{
				return;
			}
		}
	}
	// If we found a clip, open it
	if (firstMelodyClip || firstEmptyClip)
	{
		m_editor->setCurrentMidiClip(firstMelodyClip ? firstMelodyClip : firstEmptyClip);
	}
	// If we found a track with no clips, create a clip and open it
	else if (firstTrack)
	{
		m_editor->setCurrentMidiClip(new MidiClip(firstTrack));
	}
}


void PianoRollWindow::updateAfterMidiClipChange()
{
	setEnabled(m_editor->hasValidMidiClip());
	m_editor->m_timeLine->setVisible(m_editor->hasValidMidiClip());

	clipRenamed();
	updateStepRecordingIcon(); //MIDI clip change turn step recording OFF - update icon accordingly
}

void PianoRollWindow::clipRenamed()
{
	if ( currentMidiClip() )
	{
		setWindowTitle( tr( "Piano-Roll - %1" ).arg( currentMidiClip()->name() ) +
				utauWindowSuffix( currentMidiClip() ) );
		m_fileToolsButton->setEnabled(true);
	}
	else
	{
		setWindowTitle( tr( "Piano-Roll - no clip" ) );
		m_fileToolsButton->setEnabled(false);
	}
}




void PianoRollWindow::ghostClipSet( bool state )
{
	m_clearGhostButton->setEnabled( state );
}




void PianoRollWindow::exportMidiClip()
{
	FileDialog exportDialog(this, tr("Export clip"), "",
		tr("XML clip file (*.xpt *.xptz)"));

	auto layout = dynamic_cast<QGridLayout*>(exportDialog.layout());
	QCheckBox* onlySelectedNotesCheckBox = nullptr;
	if (layout)
	{
		onlySelectedNotesCheckBox = new QCheckBox(tr("Export only selected notes"), &exportDialog);
		layout->addWidget(onlySelectedNotesCheckBox);
	}

	exportDialog.setAcceptMode(FileDialog::AcceptSave);

	if (exportDialog.exec() == QDialog::Accepted &&
		!exportDialog.selectedFiles().isEmpty() &&
		!exportDialog.selectedFiles().first().isEmpty())
	{
		QString suffix =
			ConfigManager::inst()->value("app", "nommpz").toInt() == 0
				? "xptz"
				: "xpt";
		exportDialog.setDefaultSuffix(suffix);

		const QString fullPath = exportDialog.selectedFiles()[0];

		// Check if only the selected notes should be exported
		auto* midiClip = m_editor->m_midiClip;

		const bool onlySelectedNotes = onlySelectedNotesCheckBox && onlySelectedNotesCheckBox->isChecked();

		DataFile dataFile(DataFile::Type::MidiClip);
		midiClip->exportToXML(dataFile, dataFile.content(), onlySelectedNotes);

		if (dataFile.writeFile(fullPath))
		{
			TextFloat::displayMessage(tr("Export clip success"),
				tr("Clip saved to %1").arg(fullPath),
				embed::getIconPixmap("project_export"), 4000);
		}
	}
}




void PianoRollWindow::importMidiClip()
{
	// Overwrite confirmation.
	if (!m_editor->m_midiClip->empty() &&
		QMessageBox::warning(
			nullptr,
			tr("Import clip."),
			tr("You are about to import a clip, this will "
				"overwrite your current clip. Do you want to "
				"continue?"),
			QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes
		) != QMessageBox::Yes)
	{
		return;
	}

	FileDialog importDialog(this, tr("Open clip"), "",
		tr("XML clip file (*.xpt *.xptz)"));
	importDialog.setFileMode(FileDialog::ExistingFile);

	if (importDialog.exec() == QDialog::Accepted &&
		!importDialog.selectedFiles().isEmpty())
	{
		const QString fullPath = importDialog.selectedFiles()[0];
		DataFile dataFile(fullPath);

		if (dataFile.head().isNull())
		{
			return;
		}

		TimePos pos = m_editor->m_midiClip->startPosition(); // Backup position in timeline.

		m_editor->m_midiClip->loadSettings(dataFile.content());
		m_editor->m_midiClip->movePosition(pos);

		TextFloat::displayMessage(tr("Import clip success"),
			tr("Imported clip %1!").arg(fullPath),
			embed::getIconPixmap("project_import"), 4000);
	}
}




void PianoRollWindow::focusInEvent( QFocusEvent * event )
{
	// when the window is given focus, also give focus to the actual piano roll
	m_editor->setFocus( event->reason() );
}

void PianoRollWindow::stopStepRecording()
{
	if(m_editor->isStepRecording())
	{
		m_editor->toggleStepRecording();
		updateStepRecordingIcon();
	}
}

void PianoRollWindow::updateStepRecordingIcon()
{
	if(m_editor->isStepRecording())
	{
		m_toggleStepRecordingAction->setIcon(embed::getIconPixmap("record_step_on"));
	}
	else
	{
		m_toggleStepRecordingAction->setIcon(embed::getIconPixmap("record_step_off"));
	}
}


} // namespace gui

} // namespace lmms
