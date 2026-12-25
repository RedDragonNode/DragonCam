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

#include <QImage>
#include <QString>
#include <QStringList>

struct PlaceholderInfo {
	QString source; /* source name */
	QString pc;     /* PC name */
	QString title;  /* big status line */
	QString detail; /* small line under it */
	QStringList addresses;
	int port = 0;
	QString qrText; /* empty: no QR code */
	QString qrCaption;
};

/* Picture shown while no phone sends video, drawn for 1280x720 and scaled
 * to width x height so the source keeps the size of the camera picture */
QImage RenderPlaceholder(const PlaceholderInfo &info, int width, int height);

/* QR code as an image, each module `scale` pixels, with a quiet zone */
QImage RenderQr(const QString &text, int scale);
