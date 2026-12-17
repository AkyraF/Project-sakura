/*
 * Vst3ParamDialog.cpp - generic parameter editor for VST3 plug-ins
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

#include "Vst3ParamDialog.h"

#include <QGridLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QVBoxLayout>

#include "AutomatableModel.h"
#include "Vst3Parameters.h"
#include "Vst3Plugin.h"

namespace lmms::gui
{

Vst3ParamDialog::Vst3ParamDialog(Vst3Plugin* plugin, Vst3ParameterSet* parameters, QWidget* parent) :
	QDialog(parent),
	m_plugin(plugin),
	m_parameters(parameters)
{
	setWindowTitle(tr("VST3 parameters"));
	setAttribute(Qt::WA_DeleteOnClose, true);
	resize(520, 420);

	auto* layout = new QVBoxLayout(this);

	auto* scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	layout->addWidget(scroll);

	auto* content = new QWidget(scroll);
	auto* grid = new QGridLayout(content);
	grid->setColumnStretch(1, 1);

	const auto& entries = m_parameters->entries();
	m_sliders.reserve(entries.size());
	m_valueLabels.reserve(entries.size());

	for (int i = 0; i < entries.size(); ++i)
	{
		const auto& entry = entries[i];
		auto* title = new QLabel(entry.title.isEmpty() ? QStringLiteral("#%1").arg(i) : entry.title, content);
		title->setToolTip(entry.title);
		const int titleWidth = title->fontMetrics().horizontalAdvance(title->text());
		if (titleWidth > 200)
			title->setText(title->fontMetrics().elidedText(title->text(), Qt::ElideRight, 200));

		auto* slider = new QSlider(Qt::Horizontal, content);
		slider->setRange(0, 1000);
		slider->setValue(qRound(entry.model->value() * 1000.f));

		auto* valueLabel = new QLabel(QString::number(entry.model->value(), 'f', 2), content);
		valueLabel->setMinimumWidth(48);
		valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

		grid->addWidget(title, i, 0);
		grid->addWidget(slider, i, 1);
		grid->addWidget(valueLabel, i, 2);

		m_sliders.push_back(slider);
		m_valueLabels.push_back(valueLabel);

		FloatModel* model = entry.model;
		connect(slider, &QSlider::valueChanged, this, [this, model, valueLabel](int v) {
			if (m_updating)
				return;
			m_updating = true;
			model->setValue(v / 1000.f);
			valueLabel->setText(QString::number(model->value(), 'f', 2));
			m_updating = false;
		});
		connect(model, &FloatModel::dataChanged, this, [this, i, valueLabel]() {
			if (m_updating)
				return;
			m_updating = true;
			const float v = m_parameters->entries()[i].model->value();
			m_sliders[i]->setValue(qRound(v * 1000.f));
			valueLabel->setText(QString::number(v, 'f', 2));
			m_updating = false;
		});
	}

	if (entries.isEmpty())
	{
		auto* label = new QLabel(tr("This plug-in has no automatable parameters."), content);
		grid->addWidget(label, 0, 0);
	}

	scroll->setWidget(content);

	auto* buttons = new QHBoxLayout;
	auto* syncButton = new QPushButton(tr("Sync from plug-in"), this);
	connect(syncButton, &QPushButton::clicked, this, &Vst3ParamDialog::syncFromPlugin);
	auto* closeButton = new QPushButton(tr("Close"), this);
	connect(closeButton, &QPushButton::clicked, this, &QDialog::close);
	buttons->addWidget(syncButton);
	buttons->addStretch();
	buttons->addWidget(closeButton);
	layout->addLayout(buttons);
}

void Vst3ParamDialog::syncFromPlugin()
{
	m_parameters->syncFromPlugin();
}

} // namespace lmms::gui
