/*
 * Vst3ParamDialog.h - generic parameter editor for VST3 plug-ins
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

#ifndef LMMS_VST3_PARAM_DIALOG_H
#define LMMS_VST3_PARAM_DIALOG_H

#include <QDialog>
#include <QVector>

class QLabel;
class QSlider;

namespace lmms
{

class Vst3ParameterSet;
class Vst3Plugin;

namespace gui
{

// Non-modal dialog listing a VST3 plug-in's automatable parameters as
// sliders bound to their LMMS models (so values can be automated).
class Vst3ParamDialog : public QDialog
{
	Q_OBJECT
public:
	Vst3ParamDialog(Vst3Plugin* plugin, Vst3ParameterSet* parameters, QWidget* parent);
	~Vst3ParamDialog() override = default;

private slots:
	void syncFromPlugin();

private:
	Vst3Plugin* m_plugin = nullptr;
	Vst3ParameterSet* m_parameters = nullptr;
	QVector<QSlider*> m_sliders;
	QVector<QLabel*> m_valueLabels;
	bool m_updating = false;
};

} // namespace gui
} // namespace lmms

#endif // LMMS_VST3_PARAM_DIALOG_H
