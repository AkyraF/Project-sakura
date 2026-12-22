/*
 * Vst3EffectControls.h - controls for VST3 effect plug-ins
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

#ifndef LMMS_VST3_EFFECT_CONTROLS_H
#define LMMS_VST3_EFFECT_CONTROLS_H

#include "EffectControls.h"
#include "EffectControlDialog.h"

class QLabel;
class QPushButton;

namespace lmms
{

class Vst3Effect;

class Vst3EffectControls : public EffectControls
{
	Q_OBJECT
public:
	Vst3EffectControls(Vst3Effect* effect);
	~Vst3EffectControls() override = default;

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& element) override;
	inline QString nodeName() const override
	{
		return "vst3effectcontrols";
	}

	int controlCount() override;
	gui::EffectControlDialog* createView() override;

	void togglePluginUi();

	Vst3Effect* vst3Effect() const { return m_effect; }

private:
	Vst3Effect* m_effect = nullptr;
	bool m_guiVisible = false;
};

namespace gui
{

class Vst3EffectControlDialog : public EffectControlDialog
{
	Q_OBJECT
public:
	Vst3EffectControlDialog(Vst3EffectControls* controls);
	~Vst3EffectControlDialog() override = default;

private slots:
	void togglePluginUi();
	void manageParameters();
	void reloadPlugin();
	void noteOffAll();
	void updateState();

private:
	Vst3EffectControls* m_controls = nullptr;
	QLabel* m_nameLabel = nullptr;
	QLabel* m_infoLabel = nullptr;
	QLabel* m_errorLabel = nullptr;
	QPushButton* m_toggleButton = nullptr;
	QPushButton* m_paramsButton = nullptr;
	QPushButton* m_reloadButton = nullptr;
};

} // namespace gui
} // namespace lmms

#endif // LMMS_VST3_EFFECT_CONTROLS_H
