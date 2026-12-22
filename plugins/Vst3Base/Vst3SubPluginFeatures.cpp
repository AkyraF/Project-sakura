/*
 * Vst3SubPluginFeatures.cpp - sub-plugin discovery for VST3 instruments/effects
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

#include <QDir>
#include <QFileInfo>
#include <QFont>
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
	auto bold = QFont();
	bold.setBold(true);
	auto* nameLabel = new QLabel(key->name, parent);
	nameLabel->setFont(bold);
	layout->addWidget(nameLabel);

	const QString vendor = key->attributes.value("vendor");
	const QString version = key->attributes.value("version");
	if (!vendor.isEmpty())
	{
		layout->addWidget(new QLabel(QWidget::tr("Vendor: ") + vendor +
				(version.isEmpty() ? QString() : QStringLiteral(" ") + version), parent));
	}
	if (!key->attributes.value("category").isEmpty())
	{
		layout->addWidget(new QLabel(QWidget::tr("Category: ") +
				key->attributes.value("category"), parent));
	}
	auto* fileLabel = new QLabel(QWidget::tr("File: ") + key->attributes.value("file"), parent);
	fileLabel->setWordWrap(true);
	layout->addWidget(fileLabel);
}


void Vst3SubPluginFeatures::listSubPluginKeys(const Plugin::Descriptor* desc, KeyList& kl) const
{
	QStringList dirs = Vst3Plugin::defaultSearchDirectories();
	const QString vstDir = QDir::cleanPath(ConfigManager::inst()->vstDir());
	if (!vstDir.isEmpty() && !dirs.contains(vstDir, Qt::CaseInsensitive))
	{
		dirs.append(vstDir);
	}

	const QStringList bundles = Vst3Plugin::findBundlesIn(dirs);
	QVector<QVector<Vst3Plugin::ClassInfo>> allClasses(bundles.size());

	// Enumerate in parallel (bounded) because a few bundles have
	// multi-second factory initialization. Results stay in bundle order and
	// unchanged bundles come straight from the persistent scan cache.
	{
		std::atomic<int> nextIndex{0};
		auto worker = [&]() {
			while (true)
			{
				const int idx = nextIndex.fetch_add(1);
				if (idx >= bundles.size())
				{
					break;
				}
				QString error;
				Vst3Plugin::enumerateClasses(bundles[idx], allClasses[idx], error);
			}
		};
		std::vector<std::thread> threads;
		const int threadCount = std::min(4, static_cast<int>(bundles.size()));
		for (int i = 0; i < threadCount; ++i)
		{
			threads.emplace_back(worker);
		}
		for (auto& t : threads)
		{
			t.join();
		}
	}

	const bool wantInstrument = m_type == Plugin::Type::Instrument;
	for (int bi = 0; bi < bundles.size(); ++bi)
	{
		const QString& bundle = bundles[bi];
		int matchingClasses = 0;
		for (const auto& ci : allClasses[bi])
		{
			if (wantInstrument ? Vst3Plugin::isInstrumentClass(ci) : Vst3Plugin::isEffectClass(ci))
			{
				++matchingClasses;
			}
		}
		// A loader module is labelled with the name of the installed program
		// it fronts (e.g. synthv-flat.vst3 -> "Synthesizer V Studio Flat")
		// instead of its generic internal class name.
		const Vst3Plugin::ProgramInfo program = Vst3Plugin::programInfo(bundle);
		for (const auto& ci : allClasses[bi])
		{
			const bool matches = wantInstrument
					? Vst3Plugin::isInstrumentClass(ci)
					: Vst3Plugin::isEffectClass(ci);
			if (!matches)
			{
				continue;
			}
			Key::AttributeMap attrs;
			attrs["file"] = bundle;
			attrs["uid"] = ci.uid;
			attrs["classname"] = ci.name;
			attrs["vendor"] = ci.vendor;
			attrs["version"] = ci.version;
			attrs["category"] = ci.category;
			QString displayName =
					ci.name.isEmpty() ? QFileInfo(bundle).baseName() : ci.name;
			if (!program.displayName.isEmpty())
			{
				displayName = matchingClasses > 1
						? program.displayName + QStringLiteral(" - ") + displayName
						: program.displayName;
			}
			kl.push_back(Key(desc, displayName, attrs));
		}
	}
}

} // namespace lmms
