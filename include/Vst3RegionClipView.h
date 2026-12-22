/*
 * Vst3RegionClipView.h - view for movable VST3 timing region clips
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

#ifndef LMMS_GUI_VST3_REGION_CLIP_VIEW_H
#define LMMS_GUI_VST3_REGION_CLIP_VIEW_H

#include "MidiClipView.h"

namespace lmms
{

class Vst3RegionClip;

namespace gui
{

class Vst3RegionClipView : public MidiClipView
{
	Q_OBJECT
public:
	Vst3RegionClipView(Vst3RegionClip* clip, TrackView* parent);
	~Vst3RegionClipView() override = default;

public slots:
	void update() override;

protected:
	void constructContextMenu(QMenu* cm) override;
	void mouseDoubleClickEvent(QMouseEvent* me) override;
	void paintEvent(QPaintEvent* pe) override;

private:
	void openPluginEditor();
	void refreshPreview();

	Vst3RegionClip* m_regionClip = nullptr;
};

} // namespace gui
} // namespace lmms

#endif // LMMS_GUI_VST3_REGION_CLIP_VIEW_H
