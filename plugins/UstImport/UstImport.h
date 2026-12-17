/*
 * UstImport.h - import .ustx/.ust (OpenUtau/UTAU) projects into LMMS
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

#ifndef LMMS_UST_IMPORT_H
#define LMMS_UST_IMPORT_H

#include <QString>

#include "ImportFilter.h"

namespace lmms
{

class UstImport : public ImportFilter
{
	Q_OBJECT
public:
	UstImport(const QString& file);
	~UstImport() override = default;
	gui::PluginView* instantiateView(QWidget*) override { return nullptr; }

private:
	bool tryImport(TrackContainer* tc) override;
	bool importUstx(TrackContainer* tc, const QString& path);
	bool importUst(TrackContainer* tc, const QString& path);
};

} // namespace lmms

#endif // LMMS_UST_IMPORT_H
