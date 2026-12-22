/*
 * Vst3RegionClip.h - movable timing region for VST3 instrument plug-ins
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

#ifndef LMMS_VST3_REGION_CLIP_H
#define LMMS_VST3_REGION_CLIP_H

#include <QVector>

#include "MidiClip.h"

namespace lmms
{

// A clip on a VST3 instrument track that represents the plug-in's own
// timeline (e.g. VOCALOID Editor / Synthesizer V sequences).  It carries a
// cached waveform preview rendered from the plug-in output, so the region
// gives a real visual timing reference in the Song Editor.  Moving it shifts
// the plug-in transport offset (handled in Vst3Instrument), it holds no
// LMMS MIDI notes.
class LMMS_EXPORT Vst3RegionClip : public MidiClip
{
	Q_OBJECT
public:
	explicit Vst3RegionClip(InstrumentTrack* instrumentTrack);
	Vst3RegionClip(const Vst3RegionClip& other);
	~Vst3RegionClip() override = default;

	QString nodeName() const override { return QStringLiteral("vst3region"); }

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& element) override;

	gui::ClipView* createView(gui::TrackView* tv) override;
	Vst3RegionClip* clone() override { return new Vst3RegionClip(*this); }

	const QVector<float>& previewPeaks() const { return m_previewPeaks; }
	tick_t previewTicks() const { return m_previewTicks; }
	bool hasPreview() const { return !m_previewPeaks.isEmpty() && m_previewTicks > 0; }
	float previewMaxPeak() const { return m_previewMaxPeak; }

	// Peaks are normalized 0..1; previewTicks is the tick length that was
	// rendered (may differ from the current clip length after resizing).
	void setRegionPreview(const QVector<float>& peaks, tick_t previewTicks);
	void clearRegionPreview();

private:
	QVector<float> m_previewPeaks;
	tick_t m_previewTicks = 0;
	float m_previewMaxPeak = 0.f;
};

} // namespace lmms

#endif // LMMS_VST3_REGION_CLIP_H
