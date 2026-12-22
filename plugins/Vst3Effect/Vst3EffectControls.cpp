/*
 * Vst3EffectControls.cpp - controls for VST3 effect plug-ins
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

#include "Vst3EffectControls.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QReadWriteLock>
#include <QStringList>
#include <QVBoxLayout>

#include "EffectControlDialog.h"
#include "PathUtil.h"
#include "Vst3Effect.h"
#include "Vst3ParamDialog.h"

namespace lmms
{

Vst3EffectControls::Vst3EffectControls(Vst3Effect* effect) :
	EffectControls(effect),
	m_effect(effect)
{
}


void Vst3EffectControls::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	parent.setAttribute("plugin", m_effect->pluginFile());
	parent.setAttribute("classuid", m_effect->classUID());
	QWriteLocker locker(&m_effect->m_pluginLock);
	m_guiVisible = m_effect->m_plugin != nullptr && m_effect->m_plugin->editorVisible();
	parent.setAttribute("guivisible", m_guiVisible ? 1 : 0);
	if (m_effect->m_plugin != nullptr)
	{
		const QByteArray state = m_effect->m_plugin->saveState();
		if (!state.isEmpty())
		{
			parent.setAttribute("state", QString::fromLatin1(state.toBase64()));
		}
		m_effect->m_parameters.saveSettings(doc, parent);
	}
}


void Vst3EffectControls::loadSettings(const QDomElement& element)
{
	QWriteLocker locker(&m_effect->m_pluginLock);
	m_guiVisible = element.attribute("guivisible").toInt() != 0;
	if (m_effect->m_plugin == nullptr)
	{
		return;
	}
	const QString state = element.attribute("state");
	if (!state.isEmpty())
	{
		m_effect->m_plugin->loadState(QByteArray::fromBase64(state.toLatin1()));
	}
	m_effect->m_parameters.loadSettings(element);
	m_effect->m_parameters.syncNonAutomatedFromPlugin();

	if (m_guiVisible && m_effect->m_plugin->hasEditor())
	{
		m_effect->m_plugin->showEditor();
	}
	else
	{
		m_effect->m_plugin->hideEditor();
	}
}


int Vst3EffectControls::controlCount()
{
	// Always expose the control dialog so load errors and the reload action
	// remain reachable.
	return 1;
}


gui::EffectControlDialog* Vst3EffectControls::createView()
{
	return new gui::Vst3EffectControlDialog(this);
}


void Vst3EffectControls::togglePluginUi()
{
	QReadLocker locker(&m_effect->m_pluginLock);
	if (m_effect->m_plugin == nullptr)
	{
		return;
	}
	if (m_effect->m_plugin->editorVisible())
	{
		m_effect->m_plugin->hideEditor();
		m_guiVisible = false;
	}
	else if (m_effect->m_plugin->hasEditor())
	{
		m_effect->m_plugin->showEditor();
		m_guiVisible = true;
	}
}


namespace gui
{

Vst3EffectControlDialog::Vst3EffectControlDialog(Vst3EffectControls* controls) :
	EffectControlDialog(controls),
	m_controls(controls)
{
	auto* layout = new QVBoxLayout(this);
	layout->setContentsMargins(8, 8, 8, 8);
	layout->setSpacing(4);

	m_nameLabel = new QLabel(this);
	QFont bold = m_nameLabel->font();
	bold.setBold(true);
	m_nameLabel->setFont(bold);
	m_nameLabel->setWordWrap(true);
	layout->addWidget(m_nameLabel);

	m_infoLabel = new QLabel(this);
	m_infoLabel->setWordWrap(true);
	layout->addWidget(m_infoLabel);

	m_errorLabel = new QLabel(this);
	m_errorLabel->setWordWrap(true);
	m_errorLabel->setStyleSheet(QStringLiteral("color: #ff7b7b;"));
	m_errorLabel->hide();
	layout->addWidget(m_errorLabel);

	auto* buttons = new QHBoxLayout;
	m_toggleButton = new QPushButton(tr("Plug-in GUI"), this);
	m_toggleButton->setCheckable(true);
	m_toggleButton->setToolTip(tr("Show or hide the plug-in's own editor window"));
	connect(m_toggleButton, &QPushButton::clicked, this,
			&Vst3EffectControlDialog::togglePluginUi);

	m_paramsButton = new QPushButton(tr("Parameters..."), this);
	connect(m_paramsButton, &QPushButton::clicked, this,
			&Vst3EffectControlDialog::manageParameters);

	m_reloadButton = new QPushButton(tr("Reload"), this);
	m_reloadButton->setToolTip(tr("Reload the effect and restore its state"));
	connect(m_reloadButton, &QPushButton::clicked, this,
			&Vst3EffectControlDialog::reloadPlugin);

	auto* notesOffButton = new QPushButton(tr("Notes off"), this);
	connect(notesOffButton, &QPushButton::clicked, this,
			&Vst3EffectControlDialog::noteOffAll);

	auto* closeButton = new QPushButton(tr("Close"), this);
	connect(closeButton, &QPushButton::clicked, this, &QWidget::close);

	buttons->addWidget(m_toggleButton);
	buttons->addWidget(m_paramsButton);
	buttons->addWidget(m_reloadButton);
	buttons->addWidget(notesOffButton);
	buttons->addStretch();
	buttons->addWidget(closeButton);
	layout->addLayout(buttons);

	updateState();
}


void Vst3EffectControlDialog::updateState()
{
	auto* effect = m_controls->vst3Effect();
	if (!effect)
	{
		return;
	}
	QReadLocker locker(&effect->m_pluginLock);
	Vst3Plugin* p = effect->plugin();
	if (p != nullptr)
	{
		m_nameLabel->setText(p->name().isEmpty() ? tr("VST3 effect") : p->name());
		QStringList info;
		if (!p->vendor().isEmpty()) { info << p->vendor(); }
		if (!p->version().isEmpty()) { info << p->version(); }
		if (!p->subCategories().isEmpty())
		{
			QString subs = p->subCategories();
			info << subs.replace('|', QStringLiteral(", "));
		}
		const QString abs = PathUtil::toAbsolute(effect->pluginFile());
		if (!abs.isEmpty()) { info << abs; }
		m_infoLabel->setText(info.join(QStringLiteral("  ·  ")));
		m_errorLabel->hide();
		const bool hasEditor = p->hasEditor();
		m_toggleButton->setEnabled(hasEditor);
		m_toggleButton->setChecked(hasEditor && p->editorVisible());
		m_paramsButton->setEnabled(true);
		m_reloadButton->setEnabled(!effect->pluginFile().isEmpty());
	}
	else
	{
		m_nameLabel->setText(tr("VST3 effect not loaded"));
		const QString abs = effect->pluginFile().isEmpty()
				? QString() : PathUtil::toAbsolute(effect->pluginFile());
		m_infoLabel->setText(abs);
		if (!effect->loadError().isEmpty())
		{
			m_errorLabel->setText(effect->loadError());
			m_errorLabel->show();
		}
		else
		{
			m_errorLabel->hide();
		}
		m_toggleButton->setEnabled(false);
		m_toggleButton->setChecked(false);
		m_paramsButton->setEnabled(false);
		m_reloadButton->setEnabled(!effect->pluginFile().isEmpty());
	}
}


void Vst3EffectControlDialog::togglePluginUi()
{
	m_controls->togglePluginUi();
	updateState();
}


void Vst3EffectControlDialog::manageParameters()
{
	auto* effect = m_controls->vst3Effect();
	if (!effect)
	{
		return;
	}
	{
		QReadLocker locker(&effect->m_pluginLock);
		if (!effect->plugin())
		{
			return;
		}
	}
	if (effect->paramDialog())
	{
		effect->paramDialog()->raise();
		effect->paramDialog()->activateWindow();
		return;
	}
	// Keep the effect alive: Vst3ParamDialog is a top-level dialog with
	// WA_DeleteOnClose, and closePlugin() deletes it if it is still open.
	auto* dialog = new Vst3ParamDialog(effect->plugin(), &effect->m_parameters, nullptr);
	effect->paramDialog() = dialog;
	dialog->show();
}


void Vst3EffectControlDialog::reloadPlugin()
{
	if (auto* effect = m_controls->vst3Effect())
	{
		effect->reloadPlugin();
	}
	updateState();
}


void Vst3EffectControlDialog::noteOffAll()
{
	if (auto* effect = m_controls->vst3Effect())
	{
		effect->noteOffAll();
	}
}

} // namespace gui
} // namespace lmms
