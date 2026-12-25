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

#include <obs.h>

#include <cstdint>
#include <functional>
#include <vector>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct AVBufferRef;
struct SwsContext;

/* H.264 / HEVC decoder (FFmpeg from OBS). Hardware (D3D11VA) if possible,
 * else software. Frames come out as I420 or NV12, turned upright. */
class Decoder {
public:
	enum Codec { H264 = 0, HEVC = 1 };

	~Decoder();

	bool Open(Codec codec, const uint8_t *config, size_t configSize, bool hardware);
	void Close();
	bool IsOpen() const { return ctx != nullptr; }
	bool Hardware() const { return hwUsed; }

	/* quarterTurns: clockwise turns to show the picture upright */
	using Output = std::function<void(const obs_source_frame &)>;
	bool Decode(const uint8_t *data, size_t size, bool key, int64_t ptsUs, int quarterTurns, bool mirror,
		    const Output &out);

private:
	void Emit(AVFrame *frame, int quarterTurns, bool mirror, const Output &out);

	AVCodecContext *ctx = nullptr;
	AVBufferRef *hwDevice = nullptr;
	AVFrame *frame = nullptr, *swFrame = nullptr, *convFrame = nullptr;
	AVPacket *packet = nullptr;
	SwsContext *sws = nullptr;
	std::vector<uint8_t> config;
	std::vector<uint8_t> rotated;
	bool hwUsed = false;
	bool needKey = true;
};
