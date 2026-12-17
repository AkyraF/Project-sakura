/*
 * PluginFactory.cpp
 *
 * Copyright (c) 2015 Lukas W <lukaswhl/at/gmail.com>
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

#include "PluginFactory.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QLibrary>
#include <QRegularExpression>
#include <memory>
#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>
#include "lmmsconfig.h"

#include "ConfigManager.h"
#include "Plugin.h"

// QT qHash specialization, needs to be in global namespace
qint64 qHash(const QFileInfo& fi)
{
	return qHash(fi.absoluteFilePath());
}

namespace lmms
{


#ifdef LMMS_BUILD_WIN32
	QStringList nameFilters("*.dll");
#else
	QStringList nameFilters("lib*.so");
#endif

std::unique_ptr<PluginFactory> PluginFactory::s_instance;

PluginFactory::PluginFactory()
{
	setupSearchPaths();
	discoverPlugins();
}

void PluginFactory::setupSearchPaths()
{
	// Adds a search path relative to the main executable if the path exists.
	auto addRelativeIfExists = [](const QString & path) {
		QDir dir(qApp->applicationDirPath());
		if (!path.isEmpty() && dir.cd(path)) {
			QDir::addSearchPath("plugins", dir.absolutePath());
		}
	};

	// We're either running LMMS installed on an Unixoid or we're running a
	// portable version like we do on Windows.
	// We want to find our plugins in both cases:
	//  (a) Installed (Unix):
	//      e.g. binary at /usr/bin/lmms - plugin dir at /usr/lib/lmms/
	//  (b) Portable:
	//      e.g. binary at "C:/Program Files/LMMS/lmms.exe"
	//           plugins at "C:/Program Files/LMMS/plugins/"

#ifndef LMMS_BUILD_WIN32
	addRelativeIfExists("../lib/lmms"); // Installed
#endif
	addRelativeIfExists("plugins"); // Portable
#ifdef PLUGIN_DIR // We may also have received a relative directory via a define
	addRelativeIfExists(PLUGIN_DIR);
#endif
	// Or via an environment variable:
	if (const char* env_path = std::getenv("LMMS_PLUGIN_DIR"))
		QDir::addSearchPath("plugins", env_path);

	QDir::addSearchPath("plugins", ConfigManager::inst()->workingDir() + "plugins");
}

PluginFactory* PluginFactory::instance()
{
	if (s_instance == nullptr)
		s_instance = std::make_unique<PluginFactory>();

	return s_instance.get();
}

PluginFactory* getPluginFactory()
{
	return PluginFactory::instance();
}

Plugin::DescriptorList PluginFactory::descriptors() const
{
	return m_descriptors.values();
}

Plugin::DescriptorList PluginFactory::descriptors(Plugin::Type type) const
{
	return m_descriptors.values(type);
}

const PluginFactory::PluginInfoList& PluginFactory::pluginInfos() const
{
	return m_pluginInfos;
}

PluginFactory::PluginInfoAndKey PluginFactory::pluginSupportingExtension(const QString& ext)
{
	return m_pluginByExt.value(ext, PluginInfoAndKey());
}

PluginFactory::PluginInfo PluginFactory::pluginInfo(const char* name) const
{
	for (const PluginInfo& info : m_pluginInfos)
	{
		if (qstrcmp(info.descriptor->name, name) == 0)
			return info;
	}
	return PluginInfo();
}

QString PluginFactory::errorString(QString pluginName) const
{
	static QString notfound = qApp->translate("PluginFactory", "Plugin not found.");
	return m_errors.value(pluginName, notfound);
}

void PluginFactory::discoverPlugins()
{
	DescriptorMap descriptors;
	PluginInfoList pluginInfos;
	m_pluginByExt.clear();

	QSet<QFileInfo> fileSet;
	for (const QString& searchPath : QDir::searchPaths("plugins"))
	{
		auto discoveredPluginList = QDir(searchPath).entryInfoList(nameFilters);
		fileSet.unite(QSet<QFileInfo>(discoveredPluginList.begin(), discoveredPluginList.end()));
	}

	// Apply any plugin filters from environment LMMS_EXCLUDE_PLUGINS
	filterPlugins(fileSet);

	// Deterministic order for parallel loading and merging.
	QVector<QFileInfo> files(fileSet.begin(), fileSet.end());
	std::sort(files.begin(), files.end(),
			[](const QFileInfo& a, const QFileInfo& b) {
				return a.absoluteFilePath() < b.absoluteFilePath();
			});

	struct LoadResult
	{
		std::shared_ptr<QLibrary> library;
		QString error;
		Plugin::Descriptor* descriptor = nullptr;
		bool loadOk = false;
		bool resolveTried = false;
		bool done = false;
	};
	QVector<LoadResult> results(files.size());

	auto tryLoadOne = [&files, &results](int i) {
		auto library = std::make_shared<QLibrary>(files[i].absoluteFilePath());
		results[i].library = library;
		if (!library->load())
		{
			results[i].error = library->errorString();
			results[i].done = true;
			return;
		}
		results[i].loadOk = true;
		if (library->resolve("lmms_plugin_main"))
		{
			QString descriptorName = files[i].baseName() + "_plugin_descriptor";
			if (descriptorName.left(3) == "lib")
				descriptorName = descriptorName.mid(3);
			results[i].descriptor = reinterpret_cast<Plugin::Descriptor*>(
					library->resolve(descriptorName.toUtf8().constData()));
			results[i].resolveTried = true;
		}
		results[i].done = true;
	};

	// Cheap dependency handling: zynaddsubfx needs ZynAddSubFxCore
	// loaded first. Libraries stay alive in results, so every module
	// loads exactly once (the old code loaded+unloaded all twice).
	for (int i = 0; i < files.size(); ++i)
		if (files[i].baseName().contains("ZynAddSubFxCore", Qt::CaseInsensitive))
			tryLoadOne(i);

	// Load the remaining libraries in parallel (bounded): sequential
	// loading pinned the GUI thread for seconds at startup.
	{
		std::atomic<int> nextIndex{0};
		auto worker = [&]() {
			while (true)
			{
				const int i = nextIndex.fetch_add(1);
				if (i >= files.size())
					break;
				if (!results[i].done)
					tryLoadOne(i);
			}
		};
		std::vector<std::thread> threads;
		const int threadCount = std::min(4, (int)files.size());
		for (int t = 0; t < threadCount; ++t)
			threads.emplace_back(worker);
		for (auto& t : threads)
			t.join();
	}

	for (int i = 0; i < files.size(); ++i)
	{
		const auto& file = files[i];
		const auto& result = results[i];
		if (!result.loadOk)
		{
			m_errors[file.baseName()] = result.error;
			qWarning("%s", qPrintable(result.error));
			continue;
		}
		if (result.resolveTried && result.descriptor == nullptr)
		{
			QString descriptorName = file.baseName() + "_plugin_descriptor";
			if( descriptorName.left(3) == "lib" )
			{
				descriptorName = descriptorName.mid(3);
			}
			qWarning() << qApp->translate("PluginFactory", "LMMS plugin %1 does not have a plugin descriptor named %2!").
						 arg(file.absoluteFilePath()).arg(descriptorName);
			continue;
		}
		if(!result.descriptor)
		{
			continue;
		}

		PluginInfo info;
		info.file = file;
		info.library = result.library;
		info.descriptor = result.descriptor;
		pluginInfos << info;

		auto addSupportedFileTypes =
			[this](QString supportedFileTypes,
				const PluginInfo& info,
				const Plugin::Descriptor::SubPluginFeatures::Key* key = nullptr)
			{
				if(!supportedFileTypes.isNull())
				{
					for (const QString& ext : supportedFileTypes.split(','))
					{
						PluginInfoAndKey infoAndKey;
						infoAndKey.info = info;
						infoAndKey.key = key
							? *key
							: Plugin::Descriptor::SubPluginFeatures::Key();
						m_pluginByExt.insert(ext, infoAndKey);
					}
				}
			};

		if (info.descriptor->supportedFileTypes)
			addSupportedFileTypes(QString(info.descriptor->supportedFileTypes), info);

		if (info.descriptor->subPluginFeatures)
		{
			Plugin::Descriptor::SubPluginFeatures::KeyList
				subPluginKeys;
			info.descriptor->subPluginFeatures->listSubPluginKeys(
				info.descriptor,
				subPluginKeys);
			for(const Plugin::Descriptor::SubPluginFeatures::Key& key
				: subPluginKeys)
			{
				addSupportedFileTypes(key.additionalFileExtensions(), info, &key);
			}
		}

		descriptors.insert(info.descriptor->type, info.descriptor);
	}

	m_pluginInfos = pluginInfos;
	m_descriptors = descriptors;
}

// Builds QList<QRegularExpression> based on environment variable envVar
QList<QRegularExpression> PluginFactory::getExcludePatterns(const char* envVar) {
	QList<QRegularExpression> excludePatterns;
	QString excludePatternString = std::getenv(envVar);

	if (!excludePatternString.isEmpty()) {
		QStringList patterns = excludePatternString.split(',');
		for (const QString& pattern : patterns) {
			if (pattern.trimmed().isEmpty()) {
				continue;
			}
			QRegularExpression regex(pattern.trimmed());
			if (regex.isValid()) {
				excludePatterns << regex;
			} else {
				qWarning() << "Invalid regular expression:" << pattern;
			}
		}
	}
	return excludePatterns;
}

// Filter plugins based on environment variable, e.g. export LMMS_EXCLUDE_PLUGINS="libcarla"
void PluginFactory::filterPlugins(QSet<QFileInfo>& files) {
	// Get filter
	QList<QRegularExpression> excludePatterns = getExcludePatterns("LMMS_EXCLUDE_PLUGINS");
	if (excludePatterns.isEmpty()) {
		return;
	}

  	// Get files to remove
	QSet<QFileInfo> filesToRemove;
	for (const QFileInfo& fileInfo : files) {
		bool exclude = false;
		QString filePath = fileInfo.filePath();

		for (const QRegularExpression& pattern : excludePatterns) {
			if (pattern.match(filePath).hasMatch()) {
				exclude = true;
				break;
			}
		}

		if (exclude) {
			filesToRemove.insert(fileInfo);
		}
	}

	// Remove them
	for (const QFileInfo& fileInfo : filesToRemove) {
		files.remove(fileInfo);
	}
}

QString PluginFactory::PluginInfo::name() const
{
	return descriptor ? descriptor->name : QString();
}


} // namespace lmms
