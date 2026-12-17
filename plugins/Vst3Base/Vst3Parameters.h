/*
 * Vst3Parameters.h - LMMS automatable models for VST3 plug-in parameters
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

#ifndef LMMS_VST3_PARAMETERS_H
#define LMMS_VST3_PARAMETERS_H

#include <QDomElement>
#include <QString>
#include <QVector>

#include <cstdint>
#include <functional>

#include "AutomatableModel.h"
#include "Model.h"
#include "Vst3Plugin.h"

class QDomDocument;

namespace lmms
{

// Owns one FloatModel per automatable VST3 parameter. Model order is the
// plug-in's parameter order (instrument and effect hosts both only expose
// parameters the plug-in marks automatable, so plug-ins advertising
// thousands of internal MIDI-controller placeholders stay usable).
// Models are Qt children of the supplied parent model (the instrument or
// effect), so they are destroyed with their owner; call clear() before
// deleting models explicitly when rebuilding for a different plug-in.
class Vst3ParameterSet
{
public:
	struct Entry
	{
		FloatModel* model = nullptr;
		uint32_t id = 0;
		QString title;
	};

	~Vst3ParameterSet() { clear(); }

	void clear()
	{
		for (auto& e : m_entries)
			delete e.model;
		m_entries.clear();
		m_plugin = nullptr;
	}

	// (Re)create models for p. onChange(id, value) fires whenever a model
	// value changes for a reason other than syncing from the plug-in.
	void rebuild(Vst3Plugin* p, Model* parent,
			std::function<void(uint32_t, float)> onChange)
	{
		clear();
		m_plugin = p;
		if (!p)
			return;
		for (const auto& param : p->parameters())
		{
			if (!param.automatable)
				continue;
			const float init = p->getParameterValue(param.id);
			auto* model = new FloatModel(init, 0.f, 1.f, 0.01f, parent, param.title);
			model->setInitValue(init);
			const uint32_t id = param.id;
			QObject::connect(model, &FloatModel::dataChanged, model,
					[this, id, model, onChange]() {
						if (!m_syncing && onChange)
							onChange(id, model->value());
					}, Qt::DirectConnection);
			m_entries.push_back({model, id, param.title});
		}
	}

	const QVector<Entry>& entries() const { return m_entries; }
	bool isEmpty() const { return m_entries.isEmpty(); }

	int indexOfId(uint32_t id) const
	{
		for (int i = 0; i < m_entries.size(); ++i)
			if (m_entries[i].id == id)
				return i;
		return -1;
	}

	// Pull current normalized values from the plug-in into the models
	// (without emitting change notifications to the plug-in).
	void syncFromPlugin()
	{
		if (!m_plugin)
			return;
		m_syncing = true;
		for (auto& e : m_entries)
		{
			const float v = m_plugin->getParameterValue(e.id);
			e.model->setValue(v, true);
			e.model->setInitValue(v);
		}
		m_syncing = false;
	}

	// Like syncFromPlugin but leaves automated/connected models alone
	// (their project values win over the plug-in state).
	void syncNonAutomatedFromPlugin()
	{
		if (!m_plugin)
			return;
		m_syncing = true;
		for (auto& e : m_entries)
		{
			if (e.model->isAutomated() || e.model->controllerConnection())
				continue;
			const float v = m_plugin->getParameterValue(e.id);
			e.model->setValue(v, true);
			e.model->setInitValue(v);
		}
		m_syncing = false;
	}

	// Set one model from a plug-in-side change (editor GUI).
	void setFromPluginValue(uint32_t id, float value)
	{
		const int i = indexOfId(id);
		if (i < 0)
			return;
		m_syncing = true;
		m_entries[i].model->setValue(value, true);
		m_syncing = false;
	}

	void queueAll() const
	{
		if (!m_plugin)
			return;
		for (const auto& e : m_entries)
			m_plugin->queueParameter(e.id, e.model->value());
	}

	static QString nameForIndex(int i) { return QStringLiteral("param%1").arg(i); }

	void saveSettings(QDomDocument& doc, QDomElement& parent) const
	{
		for (int i = 0; i < m_entries.size(); ++i)
			m_entries[i].model->saveSettings(doc, parent, nameForIndex(i));
	}

	void loadSettings(const QDomElement& el)
	{
		for (int i = 0; i < m_entries.size(); ++i)
			m_entries[i].model->loadSettings(el, nameForIndex(i));
		queueAll();
	}

private:
	Vst3Plugin* m_plugin = nullptr;
	QVector<Entry> m_entries;
	bool m_syncing = false;
};

} // namespace lmms

#endif // LMMS_VST3_PARAMETERS_H
