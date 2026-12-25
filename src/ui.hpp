/*
DragonCam - use your phone as a camera in OBS Studio
Copyright (C) 2026 RedDragonNode

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#pragma once

#include <string>

/* Big QR code and addresses for one source (Qt main thread) */
void ShowQrDialog(const std::string &source, const std::string &uri, int port);

/* Tools > DragonCam: USB, network search, app download */
void OpenSettingsDialog();
void CloseDialogs();
