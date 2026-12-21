/*
 * SingingExport.h - export active UTAU / VOCALOID4 tracks to USTX / VSQX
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

#ifndef LMMS_SINGING_EXPORT_H
#define LMMS_SINGING_EXPORT_H

#include <QString>

namespace lmms
{

class Song;

namespace SingingExport
{

// Exports all active (unmuted, non-empty) UTAU tracks as an OpenUtau .ustx project.
bool exportUstx(Song& song, const QString& fileName, QString* errorMessage = nullptr);

// Exports all active (unmuted, non-empty) VOCALOID4 tracks as a .vsqx project.
bool exportVsqx(Song& song, const QString& fileName, QString* errorMessage = nullptr);

} // namespace SingingExport

} // namespace lmms

#endif // LMMS_SINGING_EXPORT_H
