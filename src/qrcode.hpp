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
#include <vector>

/* Small QR code encoder: byte mode, error correction level M, versions 1-10
 * (up to 213 bytes). Written for DragonCam from the QR code standard
 * (ISO/IEC 18004). */
class QrCode {
public:
	/* Empty code (Size() == 0) if the text is too long */
	static QrCode Encode(const std::string &text);

	int Size() const { return size; }
	bool Dark(int x, int y) const { return modules[(size_t)y * size + x] != 0; }

private:
	int size = 0;
	std::vector<unsigned char> modules;
};
