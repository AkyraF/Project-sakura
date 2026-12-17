/*
 * Vst3SubPluginFeatures.cpp - sub-plugin discovery for VST3 effects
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

#include "Vst3SubPluginFeatures.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

#include <QFileInfo>
#include <QPair>
#include <QLabel>
#include <QVBoxLayout>

#include "ConfigManager.h"
#include "Vst3Plugin.h"

namespace lmms
{

Vst3SubPluginFeatures::Vst3SubPluginFeatures(Plugin::Type type) :
	SubPluginFeatures(type)
{
}

void Vst3SubPluginFeatures::fillDescriptionWidget(QWidget* parent, const Key* key) const
{
	auto* layout = new QVBoxLayout(parent);
	layout->addWidget(new QLabel(QWidget::tr("Name: ") + key->name, parent));
	layout->addWidget(new QLabel(
			QWidget::tr("File: ") + key->attributes.value("file"), parent));
}

void Vst3SubPluginFeatures::listSubPluginKeys(const Plugin::Descriptor* desc, KeyList& kl) const
{
	QStringList dirs = Vst3Plugin::defaultSearchDirectories();
	const QString vstDir = ConfigManager::inst()->vstDir();
	if (!vstDir.isEmpty() && !dirs.contains(vstDir))
		dirs.append(vstDir);

	// Unlike VST2 (.dll suffix = one plug-in), a .vst3 bundle can contain
	// several classes (instrument, effect, compatibility, ARA...), so
	// enumerate factories and expose every Fx class. This loads each
	// module once (no instantiation) when the dialog is opened.
	const QStringList bundles = Vst3Plugin::findBundlesIn(dirs);
	// Enumerate in parallel (bounded): a few bundles have multi-second
	// factory init; sequential scanning pins one core at startup.
	// Results stay in bundle order; unchanged bundles come from the
	// persistent scan cache without loading their modules at all.
	QVector<QVector<Vst3Plugin::ClassInfo>> allClasses(bundles.size());
	{
		std::atomic<int> nextIndex{0};
		auto worker = [&]() {
			while (true)
			{
				const int idx = nextIndex.fetch_add(1);
				if (idx >= bundles.size())
					break;
				QString error;
				Vst3Plugin::enumerateClasses(bundles[idx], allClasses[idx], error);
			}
		};
		std::vector<std::thread> threads;
		const int threadCount = std::min(4, (int)bundles.size());
		for (int i = 0; i < threadCount; ++i)
			threads.emplace_back(worker);
		for (auto& t : threads)
			t.join();
	}
	for (int bi = 0; bi < bundles.size(); ++bi)
	{
		const QString& bundle = bundles[bi];
		for (const auto& ci : allClasses[bi])
		{
			if (!Vst3Plugin::isEffectClass(ci))
				continue;
			Key::AttributeMap attrs;
			attrs["file"] = bundle;
			attrs["uid"] = ci.uid;
			attrs["classname"] = ci.name;
			const QString displayName =
					ci.name.isEmpty() ? QFileInfo(bundle).baseName() : ci.name;
			kl.push_back(Key(desc, displayName, attrs));
		}
	}
}

} // namespace lmms
