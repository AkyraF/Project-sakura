/*
 * VocaloidImport.h - import .vsqx/.vpr (VOCALOID4) projects into LMMS
 *
 * Copyright (c) 2026 LMMS VST3 fork contributors
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * sell it under the terms of the GNU General Public License (see
 * the file COPYING in the main LMMS source directory for more details).
 *
 */

#ifndef LMMS_VOCALOID_IMPORT_H
#define LMMS_VOCALOID_IMPORT_H

#include <QString>

#include "ImportFilter.h"

namespace lmms
{

class VocaloidImport : public ImportFilter
{
	Q_OBJECT
public:
	VocaloidImport(const QString& file);
	~VocaloidImport() override = default;
	gui::PluginView* instantiateView(QWidget*) override { return nullptr; }

private:
	bool tryImport(TrackContainer* tc) override;
	bool importVsqx(TrackContainer* tc, const QString& path);
	bool importVpr(TrackContainer* tc, const QString& path);
};

} // namespace lmms

#endif // LMMS_VOCALOID_IMPORT_H
