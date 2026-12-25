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

#include "decoder.hpp"

#include <plugin-support.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#include <cstring>

namespace {

AVPixelFormat PickFormat(AVCodecContext *ctx, const AVPixelFormat *formats)
{
	for (const AVPixelFormat *f = formats; *f != AV_PIX_FMT_NONE; f++)
		if (*f == AV_PIX_FMT_D3D11 && ctx->hw_device_ctx)
			return *f;
	/* First software format */
	for (const AVPixelFormat *f = formats; *f != AV_PIX_FMT_NONE; f++) {
		const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(*f);
		if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL))
			return *f;
	}
	return formats[0];
}

/* Copies one plane, turned clockwise by quarter turns and mirrored.
 * bpp: bytes per sample (1 for Y/U/V, 2 for interleaved UV). */
void TurnPlane(const uint8_t *src, int srcStride, int w, int h, int bpp, uint8_t *dst, int dstStride, int turns,
	       bool mirror)
{
	const int dw = (turns & 1) ? h : w;
	const int dh = (turns & 1) ? w : h;
	for (int y = 0; y < dh; y++) {
		uint8_t *row = dst + (size_t)y * dstStride;
		for (int x = 0; x < dw; x++) {
			const int xx = mirror ? dw - 1 - x : x;
			int sx, sy;
			switch (turns) {
			case 1: /* 90 clockwise: dst(x,y) = src(y, h-1-x) */
				sx = y;
				sy = h - 1 - xx;
				break;
			case 2:
				sx = w - 1 - xx;
				sy = h - 1 - y;
				break;
			case 3:
				sx = w - 1 - y;
				sy = xx;
				break;
			default:
				sx = xx;
				sy = y;
				break;
			}
			const uint8_t *p = src + (size_t)sy * srcStride + (size_t)sx * bpp;
			if (bpp == 1)
				row[x] = *p;
			else
				memcpy(row + (size_t)x * 2, p, 2);
		}
	}
}

} // namespace

Decoder::~Decoder()
{
	Close();
}

void Decoder::Close()
{
	if (ctx)
		avcodec_free_context(&ctx);
	if (hwDevice)
		av_buffer_unref(&hwDevice);
	if (frame)
		av_frame_free(&frame);
	if (swFrame)
		av_frame_free(&swFrame);
	if (convFrame)
		av_frame_free(&convFrame);
	if (packet)
		av_packet_free(&packet);
	if (sws) {
		sws_freeContext(sws);
		sws = nullptr;
	}
	hwUsed = false;
	needKey = true;
}

bool Decoder::Open(Codec codec, const uint8_t *cfg, size_t cfgSize, bool hardware)
{
	Close();
	const AVCodec *dec = avcodec_find_decoder(codec == HEVC ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
	if (!dec)
		return false;
	ctx = avcodec_alloc_context3(dec);
	if (!ctx)
		return false;
	ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
	ctx->flags2 |= AV_CODEC_FLAG2_FAST;
	ctx->thread_type = FF_THREAD_SLICE;
	ctx->thread_count = 0;
	if (hardware && av_hwdevice_ctx_create(&hwDevice, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) == 0) {
		ctx->hw_device_ctx = av_buffer_ref(hwDevice);
		ctx->get_format = PickFormat;
	}
	if (avcodec_open2(ctx, dec, nullptr) < 0) {
		Close();
		return false;
	}
	config.assign(cfg, cfg + cfgSize);
	frame = av_frame_alloc();
	swFrame = av_frame_alloc();
	packet = av_packet_alloc();
	needKey = true;
	return true;
}

bool Decoder::Decode(const uint8_t *data, size_t size, bool key, int64_t ptsUs, int quarterTurns, bool mirror,
		     const Output &out)
{
	if (!ctx)
		return false;
	if (needKey && !key)
		return true; /* wait for a picture we can start with */
	needKey = false;

	std::vector<uint8_t> buf;
	const uint8_t *payload = data;
	size_t payloadSize = size;
	if (key && !config.empty()) {
		/* Phones send SPS/PPS once; repeat them so we can always restart */
		buf.reserve(config.size() + size + AV_INPUT_BUFFER_PADDING_SIZE);
		buf.insert(buf.end(), config.begin(), config.end());
		buf.insert(buf.end(), data, data + size);
		payload = buf.data();
		payloadSize = buf.size();
	}
	if (av_new_packet(packet, (int)payloadSize) < 0)
		return false;
	memcpy(packet->data, payload, payloadSize);
	packet->pts = ptsUs;
	if (key)
		packet->flags |= AV_PKT_FLAG_KEY;
	int ret = avcodec_send_packet(ctx, packet);
	av_packet_unref(packet);
	if (ret < 0 && ret != AVERROR(EAGAIN)) {
		needKey = true;
		return false;
	}
	while ((ret = avcodec_receive_frame(ctx, frame)) == 0) {
		AVFrame *use = frame;
		if (frame->format == AV_PIX_FMT_D3D11) {
			hwUsed = true;
			av_frame_unref(swFrame);
			if (av_hwframe_transfer_data(swFrame, frame, 0) < 0) {
				av_frame_unref(frame);
				continue;
			}
			av_frame_copy_props(swFrame, frame);
			use = swFrame;
		}
		Emit(use, quarterTurns, mirror, out);
		av_frame_unref(frame);
	}
	return ret == AVERROR(EAGAIN) || ret == AVERROR_EOF;
}

void Decoder::Emit(AVFrame *f, int turns, bool mirror, const Output &out)
{
	AVFrame *src = f;
	const int fmt = f->format;
	const bool i420 = fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUVJ420P;
	const bool nv12 = fmt == AV_PIX_FMT_NV12;
	if (!i420 && !nv12) {
		/* Rare formats (10 bit, 4:2:2): convert to I420 */
		sws = sws_getCachedContext(sws, f->width, f->height, (AVPixelFormat)fmt, f->width, f->height,
					   AV_PIX_FMT_YUV420P, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
		if (!sws)
			return;
		if (!convFrame)
			convFrame = av_frame_alloc();
		if (convFrame->width != f->width || convFrame->height != f->height) {
			av_frame_unref(convFrame);
			convFrame->format = AV_PIX_FMT_YUV420P;
			convFrame->width = f->width;
			convFrame->height = f->height;
			if (av_frame_get_buffer(convFrame, 32) < 0)
				return;
		}
		sws_scale(sws, f->data, f->linesize, 0, f->height, convFrame->data, convFrame->linesize);
		convFrame->color_range = f->color_range;
		convFrame->colorspace = f->colorspace;
		src = convFrame;
	}
	const bool isNv12 = src->format == AV_PIX_FMT_NV12;

	obs_source_frame of = {};
	of.format = isNv12 ? VIDEO_FORMAT_NV12 : VIDEO_FORMAT_I420;
	of.timestamp = 0; /* set by the caller */
	const bool full = src->color_range == AVCOL_RANGE_JPEG || fmt == AV_PIX_FMT_YUVJ420P;
	of.full_range = full;
	video_colorspace cs = VIDEO_CS_709;
	if (src->colorspace == AVCOL_SPC_BT470BG || src->colorspace == AVCOL_SPC_SMPTE170M)
		cs = VIDEO_CS_601;
	else if (src->colorspace == AVCOL_SPC_BT2020_NCL)
		cs = VIDEO_CS_2100_PQ;
	if (cs == VIDEO_CS_2100_PQ)
		cs = VIDEO_CS_709; /* 8-bit output: show HDR phones as SDR */
	video_format_get_parameters_for_format(cs, full ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL, of.format,
					       of.color_matrix, of.color_range_min, of.color_range_max);

	const int w = src->width & ~1, h = src->height & ~1;
	if (turns == 0 && !mirror) {
		for (int i = 0; i < (isNv12 ? 2 : 3); i++) {
			of.data[i] = src->data[i];
			of.linesize[i] = (uint32_t)src->linesize[i];
		}
		of.width = (uint32_t)w;
		of.height = (uint32_t)h;
		out(of);
		return;
	}
	const int dw = (turns & 1) ? h : w, dh = (turns & 1) ? w : h;
	const size_t ySize = (size_t)dw * dh, cSize = ySize / 4;
	rotated.resize(ySize + cSize * 2);
	uint8_t *y = rotated.data();
	TurnPlane(src->data[0], src->linesize[0], w, h, 1, y, dw, turns, mirror);
	of.data[0] = y;
	of.linesize[0] = (uint32_t)dw;
	if (isNv12) {
		TurnPlane(src->data[1], src->linesize[1], w / 2, h / 2, 2, y + ySize, dw, turns, mirror);
		of.data[1] = y + ySize;
		of.linesize[1] = (uint32_t)dw;
	} else {
		TurnPlane(src->data[1], src->linesize[1], w / 2, h / 2, 1, y + ySize, dw / 2, turns, mirror);
		TurnPlane(src->data[2], src->linesize[2], w / 2, h / 2, 1, y + ySize + cSize, dw / 2, turns, mirror);
		of.data[1] = y + ySize;
		of.data[2] = y + ySize + cSize;
		of.linesize[1] = of.linesize[2] = (uint32_t)dw / 2;
	}
	of.width = (uint32_t)dw;
	of.height = (uint32_t)dh;
	out(of);
}
