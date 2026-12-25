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

#include "phone-source.hpp"
#include "decoder.hpp"
#include "placeholder.hpp"
#include "service.hpp"
#include "ui.hpp"

#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <winsock2.h>
#include <ws2tcpip.h>

#include <nlohmann/json.hpp>

#include <QString>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using json = nlohmann::json;
using namespace dragoncam;

#define T(key) obs_module_text(key)

namespace {

/* Message types, see docs/protocol.md */
enum : uint8_t {
	MsgHello = 0x01,
	MsgVideoConfig = 0x02,
	MsgVideo = 0x03,
	MsgAudioConfig = 0x04,
	MsgAudio = 0x05,
	MsgStatus = 0x06,
	MsgPong = 0x07,
	MsgWelcome = 0x81,
	MsgConfig = 0x82,
	MsgPing = 0x83,
	MsgKeyframe = 0x84,
};

constexpr uint32_t MaxPayload = 32 * 1024 * 1024;
constexpr int ProtocolVersion = 1;

std::atomic<uint64_t> nextId{1};

uint32_t Be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

uint16_t Be16(const uint8_t *p)
{
	return (uint16_t)(p[0] << 8 | p[1]);
}

int64_t Be64(const uint8_t *p)
{
	uint64_t v = 0;
	for (int i = 0; i < 8; i++)
		v = v << 8 | p[i];
	return (int64_t)v;
}

bool RecvAll(SOCKET s, uint8_t *buf, size_t len)
{
	while (len) {
		const int n = recv(s, (char *)buf, (int)std::min<size_t>(len, 1 << 20), 0);
		if (n <= 0)
			return false;
		buf += n;
		len -= (size_t)n;
	}
	return true;
}

bool SendAll(SOCKET s, const uint8_t *buf, size_t len)
{
	while (len) {
		const int n = send(s, (const char *)buf, (int)len, 0);
		if (n <= 0)
			return false;
		buf += n;
		len -= (size_t)n;
	}
	return true;
}

struct Options {
	int port = 0;
	std::string camera;
	int width = 1920, height = 1080;
	int fps = 30;
	int bitrate = 10; /* Mbit/s */
	std::string codec = "h264";
	bool audio = true;
	bool stereo = false;
	bool torch = false;
	double zoom = 1.0;
	std::string focus = "auto";
	bool stabilize = false;
	int rotation = -1; /* -1 from the phone, else quarter turns */
	bool mirror = false;
	bool lowLatency = true;
	bool hwDecode = true;
	bool placeholder = true;
	bool pauseHidden = false;
};

class PhoneSource {
public:
	PhoneSource(obs_data_t *settings, obs_source_t *src);
	~PhoneSource();

	void Update(obs_data_t *settings);
	obs_properties_t *Properties();
	void SetActive(bool active);

	/* For the "connection" button */
	void ShowConnectInfo();

private:
	void ServerLoop();
	void ClientLoop(SOCKET s, bool usb);
	void DropClient();
	bool Send(uint8_t type, const void *data, size_t len);
	bool SendJson(uint8_t type, const json &j);
	void SendConfig();
	void HandleHello(const uint8_t *p, size_t n);
	void HandleVideo(const uint8_t *p, size_t n);
	void HandleAudio(const uint8_t *p, size_t n);
	uint64_t MapTime(int64_t ptsUs);
	void ShowPlaceholder();
	void Announce();
	std::string StatusText();
	void SaveCameras(const std::string &cameras, const std::string &device);
	void RefreshProperties();

	obs_source_t *source;
	const uint64_t id;

	std::mutex optMutex;
	Options opt;
	std::atomic<bool> active{false};
	std::atomic<bool> portChanged{true};

	std::atomic<bool> stop{false};
	std::thread server;
	std::string boundError;

	/* Client: one phone at a time, a new one replaces the old */
	std::mutex clientMutex;
	SOCKET client = INVALID_SOCKET;
	std::thread clientThread;
	std::mutex sendMutex;
	std::atomic<bool> helloDone{false};

	/* What the phone told us (guarded by infoMutex) */
	std::mutex infoMutex;
	std::string device;
	json cameras = json::array();
	json status = json::object();
	std::string remote;
	bool remoteUsb = false;
	int videoW = 0, videoH = 0;
	int lastW = 0, lastH = 0; /* size of the last picture, kept after disconnect */
	double fpsMeasured = 0;
	int rttMs = -1;
	bool hwDecoding = false;

	/* Client thread only */
	Decoder decoder;
	Decoder::Codec codec = Decoder::H264;
	std::vector<uint8_t> codecConfig;
	std::atomic<bool> reopenDecoder{false};
	bool decoderLogged = false;
	uint32_t audioRate = 48000;
	int audioChannels = 1;
	int64_t clockOffset = 0;
	int64_t windowMin = INT64_MAX;
	uint64_t windowStart = 0;
	bool clockValid = false;
	uint64_t fpsWindowStart = 0;
	int fpsFrames = 0;

	std::atomic<uint64_t> lastVideo{0};
	std::atomic<bool> placeholderDirty{true};
	std::atomic<bool> showingPlaceholder{false};
};

Options ReadOptions(obs_data_t *s)
{
	Options o;
	o.port = (int)obs_data_get_int(s, "port");
	o.camera = obs_data_get_string(s, "camera");
	const char *res = obs_data_get_string(s, "resolution");
	int w = 0, h = 0;
	if (res && sscanf(res, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
		o.width = w;
		o.height = h;
	}
	o.fps = (int)obs_data_get_int(s, "fps");
	o.bitrate = (int)obs_data_get_int(s, "bitrate");
	o.codec = obs_data_get_string(s, "codec");
	o.audio = obs_data_get_bool(s, "audio");
	o.stereo = obs_data_get_bool(s, "stereo");
	o.torch = obs_data_get_bool(s, "torch");
	o.zoom = obs_data_get_double(s, "zoom");
	o.focus = obs_data_get_string(s, "focus");
	o.stabilize = obs_data_get_bool(s, "stabilize");
	o.rotation = (int)obs_data_get_int(s, "rotation");
	o.mirror = obs_data_get_bool(s, "mirror");
	o.lowLatency = obs_data_get_bool(s, "low_latency");
	o.hwDecode = obs_data_get_bool(s, "hw_decode");
	o.placeholder = obs_data_get_bool(s, "placeholder");
	o.pauseHidden = obs_data_get_bool(s, "pause_hidden");
	return o;
}

PhoneSource::PhoneSource(obs_data_t *settings, obs_source_t *src) : source(src), id(nextId++)
{
	NetInit();
	/* A new source (or a copy) gets its own port */
	int port = (int)obs_data_get_int(settings, "port");
	if (port <= 0 || PortTaken(id, port)) {
		port = FindFreePort(id, port > 0 ? port : 0);
		obs_data_set_int(settings, "port", port);
	}
	const char *cams = obs_data_get_string(settings, "cameras");
	if (cams && *cams) {
		json j = json::parse(cams, nullptr, false);
		if (j.is_array())
			cameras = j;
	}
	device = obs_data_get_string(settings, "device");
	Update(settings);
	server = std::thread([this] { ServerLoop(); });
}

PhoneSource::~PhoneSource()
{
	stop = true;
	if (server.joinable())
		server.join();
	DropClient();
	UnregisterSource(id);
}

void PhoneSource::Update(obs_data_t *settings)
{
	/* "Defaults" in the properties sets the port to 0: pick a free one */
	int port = (int)obs_data_get_int(settings, "port");
	if (port < 1024 || port > 65535 || PortTaken(id, port)) {
		int current;
		{
			std::lock_guard<std::mutex> lock(optMutex);
			current = opt.port;
		}
		/* Keep the port we listen on, so the phone stays connected */
		port = current >= 1024 && !PortTaken(id, current) ? current : FindFreePort(id, 0);
		obs_data_set_int(settings, "port", port);
	}
	const Options o = ReadOptions(settings);
	bool hwChanged;
	{
		std::lock_guard<std::mutex> lock(optMutex);
		if (o.port != opt.port)
			portChanged = true;
		hwChanged = o.hwDecode != opt.hwDecode;
		if (o.width != opt.width || o.height != opt.height) {
			std::lock_guard<std::mutex> l(infoMutex);
			lastW = lastH = 0;
		}
		opt = o;
	}
	obs_source_set_async_unbuffered(source, o.lowLatency);
	if (hwChanged)
		reopenDecoder = true;
	placeholderDirty = true;
	SendConfig();
}

void PhoneSource::SetActive(bool a)
{
	active = a;
	bool pause;
	{
		std::lock_guard<std::mutex> lock(optMutex);
		pause = opt.pauseHidden;
	}
	if (pause)
		SendConfig();
}

/* ------------------------------------------------------------------ network */

bool PhoneSource::Send(uint8_t type, const void *data, size_t len)
{
	std::lock_guard<std::mutex> lock(sendMutex);
	SOCKET s;
	{
		std::lock_guard<std::mutex> l(clientMutex);
		s = client;
	}
	if (s == INVALID_SOCKET)
		return false;
	uint8_t head[5] = {type, (uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len};
	return SendAll(s, head, 5) && (len == 0 || SendAll(s, (const uint8_t *)data, len));
}

bool PhoneSource::SendJson(uint8_t type, const json &j)
{
	const std::string text = j.dump();
	return Send(type, text.data(), text.size());
}

void PhoneSource::SendConfig()
{
	if (!helloDone)
		return;
	Options o;
	{
		std::lock_guard<std::mutex> lock(optMutex);
		o = opt;
	}
	json j;
	j["camera"] = o.camera;
	j["width"] = o.width;
	j["height"] = o.height;
	j["fps"] = o.fps;
	j["bitrate"] = o.bitrate * 1000000;
	j["codec"] = o.codec;
	j["audio"] = o.audio;
	j["stereo"] = o.stereo;
	j["torch"] = o.torch;
	j["zoom"] = o.zoom;
	j["focus"] = o.focus;
	j["stabilize"] = o.stabilize;
	j["paused"] = o.pauseHidden && !active;
	SendJson(MsgConfig, j);
}

void PhoneSource::DropClient()
{
	std::thread old;
	{
		std::lock_guard<std::mutex> lock(clientMutex);
		if (client != INVALID_SOCKET) {
			shutdown(client, SD_BOTH);
			closesocket(client);
			client = INVALID_SOCKET;
		}
		old = std::move(clientThread);
	}
	if (old.joinable())
		old.join();
}

void PhoneSource::Announce()
{
	SourceInfo info;
	info.id = id;
	info.name = obs_source_get_name(source);
	{
		std::lock_guard<std::mutex> lock(optMutex);
		info.port = opt.port;
	}
	{
		std::lock_guard<std::mutex> lock(infoMutex);
		info.busy = helloDone && !remote.empty();
		info.device = info.busy ? device : "";
		info.usb = remoteUsb;
	}
	RegisterSource(info);
}

void PhoneSource::ServerLoop()
{
	SOCKET listener = INVALID_SOCKET;
	int boundPort = 0;
	uint64_t lastPing = 0, lastAnnounce = 0, lastRetry = 0, lastPlaceholder = 0;
	std::string lastName;

	while (!stop) {
		const uint64_t now = os_gettime_ns();
		if (portChanged || (listener == INVALID_SOCKET && now - lastRetry > 2000000000ULL)) {
			portChanged = false;
			lastRetry = now;
			int port;
			{
				std::lock_guard<std::mutex> lock(optMutex);
				port = opt.port;
			}
			if (port != boundPort || listener == INVALID_SOCKET) {
				if (listener != INVALID_SOCKET) {
					closesocket(listener);
					listener = INVALID_SOCKET;
					DropClient();
				}
				listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
				BOOL exclusive = TRUE;
				setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive,
					   sizeof(exclusive));
				sockaddr_in addr = {};
				addr.sin_family = AF_INET;
				addr.sin_port = htons((u_short)port);
				const std::string bindAddr = Settings().bindAddress;
				addr.sin_addr.s_addr = htonl(INADDR_ANY);
				if (!bindAddr.empty())
					inet_pton(AF_INET, bindAddr.c_str(), &addr.sin_addr);
				std::string error;
				if (bind(listener, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(listener, 4) != 0) {
					closesocket(listener);
					listener = INVALID_SOCKET;
					error = QString::fromUtf8(T("Error.PortInUse")).arg(port).toStdString();
					if (boundError != error)
						obs_log(LOG_WARNING, "'%s': port %d is in use",
							obs_source_get_name(source), port);
				} else {
					boundPort = port;
					obs_log(LOG_INFO, "'%s' listens on port %d", obs_source_get_name(source), port);
				}
				{
					std::lock_guard<std::mutex> lock(infoMutex);
					boundError = error;
				}
				placeholderDirty = true;
				Announce();
			}
		}

		if (listener != INVALID_SOCKET) {
			fd_set set;
			FD_ZERO(&set);
			FD_SET(listener, &set);
			timeval tv = {0, 200000};
			if (select(0, &set, nullptr, nullptr, &tv) > 0) {
				sockaddr_in from = {};
				int fromLen = sizeof(from);
				SOCKET s = accept(listener, (sockaddr *)&from, &fromLen);
				if (s != INVALID_SOCKET) {
					char text[INET_ADDRSTRLEN] = "";
					inet_ntop(AF_INET, &from.sin_addr, text, sizeof(text));
					const bool usb = strcmp(text, "127.0.0.1") == 0;
					DropClient();
					{
						std::lock_guard<std::mutex> lock(infoMutex);
						remote = text;
						remoteUsb = usb;
					}
					obs_log(LOG_INFO, "'%s': phone connected from %s%s",
						obs_source_get_name(source), text, usb ? " (USB)" : "");
					std::lock_guard<std::mutex> lock(clientMutex);
					client = s;
					clientThread = std::thread([this, s, usb] { ClientLoop(s, usb); });
				}
			}
		} else {
			os_sleep_ms(200);
		}

		const uint64_t t = os_gettime_ns();
		if (helloDone && t - lastPing > 2000000000ULL) {
			lastPing = t;
			uint8_t ping[8];
			const uint64_t us = t / 1000;
			for (int i = 0; i < 8; i++)
				ping[i] = (uint8_t)(us >> (56 - i * 8));
			Send(MsgPing, ping, 8);
		}
		const std::string name = obs_source_get_name(source);
		if (name != lastName || t - lastAnnounce > 1000000000ULL) {
			if (name != lastName)
				placeholderDirty = true;
			lastName = name;
			lastAnnounce = t;
			Announce();
		}
		/* Placeholder while no picture comes; addresses may change */
		const bool noVideo = t - lastVideo > 1500000000ULL;
		if (noVideo && (placeholderDirty || !showingPlaceholder || t - lastPlaceholder > 10000000000ULL)) {
			placeholderDirty = false;
			lastPlaceholder = t;
			ShowPlaceholder();
		}
	}
	if (listener != INVALID_SOCKET)
		closesocket(listener);
}

void PhoneSource::ShowPlaceholder()
{
	Options o;
	{
		std::lock_guard<std::mutex> lock(optMutex);
		o = opt;
	}
	showingPlaceholder = true;
	if (!o.placeholder) {
		obs_source_output_video(source, nullptr);
		return;
	}
	PlaceholderInfo info;
	info.source = QString::fromUtf8(obs_source_get_name(source));
	info.pc = QString::fromStdString(PcName());
	info.port = o.port;
	for (const std::string &a : LocalAddresses())
		info.addresses << QString::fromStdString(a);
	std::string err, dev, rem;
	bool connected;
	{
		std::lock_guard<std::mutex> lock(infoMutex);
		err = boundError;
		dev = device;
		rem = remote;
		connected = helloDone;
	}
	if (!err.empty()) {
		info.title = QString::fromUtf8(T("Placeholder.Error"));
		info.detail = QString::fromStdString(err);
	} else if (connected && o.pauseHidden && !active) {
		info.title = QString::fromUtf8(T("Placeholder.Paused")).arg(QString::fromStdString(dev));
	} else if (connected) {
		info.title = QString::fromUtf8(T("Placeholder.Starting")).arg(QString::fromStdString(dev));
		info.detail = QString::fromUtf8(T("Placeholder.StartingDetail"));
	} else {
		info.title = QString::fromUtf8(T("Placeholder.Waiting"));
		info.detail = QString::fromUtf8(T("Placeholder.WaitingDetail"))
				      .arg(info.pc, QString::fromUtf8(obs_source_get_name(source)));
		info.qrText = QString::fromStdString(ConnectUri(obs_source_get_name(source), o.port));
		info.qrCaption = QString::fromUtf8(T("Placeholder.QrCaption"));
	}
	int pw = o.width, ph = o.height;
	{
		/* Keep the size of the last picture (it may be turned) */
		std::lock_guard<std::mutex> lock(infoMutex);
		if (lastW && lastH) {
			pw = lastW;
			ph = lastH;
		}
	}
	const QImage img = RenderPlaceholder(info, pw, ph);
	obs_source_frame f = {};
	f.data[0] = const_cast<uint8_t *>(img.constBits());
	f.linesize[0] = (uint32_t)img.bytesPerLine();
	f.width = (uint32_t)img.width();
	f.height = (uint32_t)img.height();
	f.format = VIDEO_FORMAT_BGRA;
	f.full_range = true;
	f.timestamp = os_gettime_ns();
	video_format_get_parameters_for_format(VIDEO_CS_SRGB, VIDEO_RANGE_FULL, VIDEO_FORMAT_BGRA, f.color_matrix,
					       f.color_range_min, f.color_range_max);
	obs_source_output_video(source, &f);
}

void PhoneSource::ClientLoop(SOCKET s, bool usb)
{
	UNUSED_PARAMETER(usb);
	BOOL noDelay = TRUE;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&noDelay, sizeof(noDelay));
	DWORD recvTimeout = 6000, sendTimeout = 3000;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&recvTimeout, sizeof(recvTimeout));
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&sendTimeout, sizeof(sendTimeout));
	int rcvBuf = 4 * 1024 * 1024;
	setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&rcvBuf, sizeof(rcvBuf));

	clockValid = false;
	windowMin = INT64_MAX;
	fpsFrames = 0;
	fpsWindowStart = 0;
	decoder.Close();
	codecConfig.clear();

	json welcome;
	welcome["proto"] = ProtocolVersion;
	welcome["pc"] = PcName();
	welcome["source"] = obs_source_get_name(source);
	welcome["plugin"] = PLUGIN_VERSION;
	SendJson(MsgWelcome, welcome);

	std::vector<uint8_t> buf;
	for (;;) {
		uint8_t head[5];
		if (!RecvAll(s, head, 5)) {
			obs_log(LOG_DEBUG, "'%s': receive ended (%d)", obs_source_get_name(source), WSAGetLastError());
			break;
		}
		const uint32_t len = Be32(head + 1);
		if (len > MaxPayload) {
			obs_log(LOG_WARNING, "'%s': message too large (%u bytes)", obs_source_get_name(source), len);
			break;
		}
		buf.resize(len);
		if (len && !RecvAll(s, buf.data(), len)) {
			obs_log(LOG_DEBUG, "'%s': receive ended (%d)", obs_source_get_name(source), WSAGetLastError());
			break;
		}
		const uint8_t *p = buf.data();
		switch (head[0]) {
		case MsgHello:
			HandleHello(p, len);
			break;
		case MsgVideoConfig:
			if (len >= 5) {
				codec = p[0] == 1 ? Decoder::HEVC : Decoder::H264;
				codecConfig.assign(p + 5, p + len);
				reopenDecoder = true;
			}
			break;
		case MsgVideo:
			HandleVideo(p, len);
			break;
		case MsgAudioConfig:
			if (len >= 5) {
				audioRate = Be32(p);
				audioChannels = p[4] == 2 ? 2 : 1;
			}
			break;
		case MsgAudio:
			HandleAudio(p, len);
			break;
		case MsgStatus: {
			json j = json::parse(buf.begin(), buf.end(), nullptr, false);
			if (j.is_object()) {
				std::lock_guard<std::mutex> lock(infoMutex);
				status = j;
			}
			break;
		}
		case MsgPong:
			if (len >= 8) {
				const int64_t sent = Be64(p);
				const int64_t rtt = (int64_t)(os_gettime_ns() / 1000) - sent;
				std::lock_guard<std::mutex> lock(infoMutex);
				rttMs = (int)(rtt / 1000);
			}
			break;
		default:
			break; /* newer app: ignore what we do not know */
		}
	}

	/* Disconnected (or replaced) */
	decoder.Close();
	bool stillOurs;
	{
		std::lock_guard<std::mutex> lock(clientMutex);
		stillOurs = client == s;
		if (stillOurs) {
			closesocket(client);
			client = INVALID_SOCKET;
		}
	}
	helloDone = false;
	std::string dev;
	{
		std::lock_guard<std::mutex> lock(infoMutex);
		dev = device;
		if (stillOurs) {
			remote.clear();
			remoteUsb = false;
		}
		videoW = videoH = 0;
		fpsMeasured = 0;
		rttMs = -1;
		status = json::object();
	}
	obs_log(LOG_INFO, "'%s': phone %s disconnected", obs_source_get_name(source), dev.c_str());
	lastVideo = 0;
	placeholderDirty = true;
	Announce();
	if (!stop)
		RefreshProperties();
}

void PhoneSource::HandleHello(const uint8_t *p, size_t n)
{
	json j = json::parse(p, p + n, nullptr, false);
	if (!j.is_object())
		return;
	std::string dev = j.value("device", std::string("Phone"));
	json cams = j.value("cameras", json::array());
	{
		std::lock_guard<std::mutex> lock(infoMutex);
		device = dev;
		if (cams.is_array() && !cams.empty())
			cameras = cams;
	}
	obs_log(LOG_INFO, "'%s': %s, app %s, %d cameras", obs_source_get_name(source), dev.c_str(),
		j.value("app", std::string("?")).c_str(), (int)cams.size());
	helloDone = true;
	placeholderDirty = true;
	SaveCameras(cams.dump(), dev);
	SendConfig();
	Announce();
}

uint64_t PhoneSource::MapTime(int64_t ptsUs)
{
	/* The phone's clock mapped to ours: smallest seen delay, renewed every
	 * few seconds so the two clocks may drift apart */
	const uint64_t now = os_gettime_ns();
	const int64_t diff = (int64_t)now - ptsUs * 1000;
	if (!clockValid) {
		clockValid = true;
		clockOffset = diff;
		windowMin = diff;
		windowStart = now;
	}
	windowMin = std::min(windowMin, diff);
	if (diff < clockOffset)
		clockOffset = diff;
	if (now - windowStart > 5000000000ULL) {
		clockOffset = windowMin;
		windowMin = INT64_MAX;
		windowStart = now;
	}
	return (uint64_t)(ptsUs * 1000 + clockOffset);
}

void PhoneSource::HandleVideo(const uint8_t *p, size_t n)
{
	if (n < 9)
		return;
	const int64_t pts = Be64(p);
	const uint8_t flags = p[8];
	const bool key = flags & 1;
	Options o;
	{
		std::lock_guard<std::mutex> lock(optMutex);
		o = opt;
	}
	if (o.pauseHidden && !active)
		return;
	if (reopenDecoder) {
		reopenDecoder = false;
		decoderLogged = false;
		if (!decoder.Open(codec, codecConfig.data(), codecConfig.size(), o.hwDecode)) {
			obs_log(LOG_WARNING, "'%s': cannot open the %s decoder", obs_source_get_name(source),
				codec == Decoder::HEVC ? "HEVC" : "H.264");
			return;
		}
		obs_log(LOG_INFO, "'%s': %s decoder opened (%s)", obs_source_get_name(source),
			codec == Decoder::HEVC ? "HEVC" : "H.264", o.hwDecode ? "hardware if possible" : "software");
		if (!key)
			Send(MsgKeyframe, nullptr, 0);
	}
	if (!decoder.IsOpen())
		return;
	const uint64_t ts = MapTime(pts);
	const int turns = o.rotation >= 0 ? (o.rotation & 3) : ((flags >> 1) & 3);
	bool shown = false;
	const bool ok = decoder.Decode(p + 9, n - 9, key, pts, turns, o.mirror, [&](const obs_source_frame &f) {
		obs_source_frame out = f;
		out.timestamp = ts;
		obs_source_output_video(source, &out);
		shown = true;
		std::lock_guard<std::mutex> lock(infoMutex);
		if (videoW != (int)f.width || videoH != (int)f.height)
			RefreshProperties();
		videoW = lastW = (int)f.width;
		videoH = lastH = (int)f.height;
		hwDecoding = decoder.Hardware();
	});
	if (!ok)
		Send(MsgKeyframe, nullptr, 0);
	if (shown && !decoderLogged) {
		decoderLogged = true;
		obs_log(LOG_INFO, "'%s': decoding %dx%d in %s", obs_source_get_name(source), lastW, lastH,
			decoder.Hardware() ? "hardware (D3D11)" : "software");
	}
	if (shown) {
		const uint64_t now = os_gettime_ns();
		lastVideo = now;
		showingPlaceholder = false;
		if (!fpsWindowStart)
			fpsWindowStart = now;
		fpsFrames++;
		if (now - fpsWindowStart >= 1000000000ULL) {
			std::lock_guard<std::mutex> lock(infoMutex);
			fpsMeasured = fpsFrames * 1e9 / (double)(now - fpsWindowStart);
			fpsFrames = 0;
			fpsWindowStart = now;
		}
	}
}

void PhoneSource::HandleAudio(const uint8_t *p, size_t n)
{
	if (n < 8 + 2)
		return;
	{
		std::lock_guard<std::mutex> lock(optMutex);
		if (!opt.audio || (opt.pauseHidden && !active))
			return;
	}
	const int64_t pts = Be64(p);
	obs_source_audio a = {};
	a.data[0] = p + 8;
	a.frames = (uint32_t)((n - 8) / (2 * (size_t)audioChannels));
	a.speakers = audioChannels == 2 ? SPEAKERS_STEREO : SPEAKERS_MONO;
	a.format = AUDIO_FORMAT_16BIT;
	a.samples_per_sec = audioRate;
	a.timestamp = MapTime(pts);
	obs_source_output_audio(source, &a);
}

void PhoneSource::SaveCameras(const std::string &cams, const std::string &dev)
{
	struct Task {
		obs_weak_source_t *weak;
		std::string cams, dev;
	};
	auto *task = new Task{obs_source_get_weak_source(source), cams, dev};
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			auto *t = static_cast<Task *>(param);
			obs_source_t *src = obs_weak_source_get_source(t->weak);
			if (src) {
				obs_data_t *s = obs_source_get_settings(src);
				obs_data_set_string(s, "cameras", t->cams.c_str());
				obs_data_set_string(s, "device", t->dev.c_str());
				obs_data_release(s);
				obs_source_update_properties(src);
				obs_source_release(src);
			}
			obs_weak_source_release(t->weak);
			delete t;
		},
		task, false);
}

void PhoneSource::RefreshProperties()
{
	obs_weak_source_t *weak = obs_source_get_weak_source(source);
	obs_queue_task(
		OBS_TASK_UI,
		[](void *param) {
			auto *w = static_cast<obs_weak_source_t *>(param);
			obs_source_t *src = obs_weak_source_get_source(w);
			if (src) {
				obs_source_update_properties(src);
				obs_source_release(src);
			}
			obs_weak_source_release(w);
		},
		weak, false);
}

std::string PhoneSource::StatusText()
{
	std::lock_guard<std::mutex> lock(infoMutex);
	QString text;
	if (!boundError.empty())
		return boundError;
	if (!helloDone) {
		text = QString::fromUtf8(T("Status.Waiting"));
	} else {
		text = QString::fromUtf8(T("Status.Connected"))
			       .arg(QString::fromStdString(device),
				    QString::fromUtf8(remoteUsb ? "USB" : remote.c_str()));
		if (videoW)
			text += QStringLiteral("\n%1 × %2 · %3 fps").arg(videoW).arg(videoH).arg(fpsMeasured, 0, 'f', 1);
		if (videoW)
			text += QStringLiteral(" · ") +
				QString::fromUtf8(hwDecoding ? T("Status.HwDecode") : T("Status.SwDecode"));
		if (rttMs >= 0)
			text += QStringLiteral(" · %1 ms").arg(rttMs);
		if (status.contains("battery")) {
			text += QStringLiteral("\n") +
				QString::fromUtf8(T("Status.Battery")).arg(status.value("battery", 0));
			if (status.value("charging", false))
				text += QStringLiteral(" ⚡");
			if (status.contains("temp"))
				text += QStringLiteral(" · %1 °C").arg(status.value("temp", 0.0), 0, 'f', 1);
		}
	}
	return text.toStdString();
}

void PhoneSource::ShowConnectInfo()
{
	int port;
	{
		std::lock_guard<std::mutex> lock(optMutex);
		port = opt.port;
	}
	const std::string name = obs_source_get_name(source);
	ShowQrDialog(name, ConnectUri(name, port), port);
}

/* --------------------------------------------------------------- properties */

bool AddCameraItems(obs_property_t *list, const json &cams)
{
	obs_property_list_add_string(list, T("Camera.Default"), "");
	if (!cams.is_array())
		return false;
	for (const json &c : cams) {
		if (!c.is_object())
			continue;
		const std::string cid = c.value("id", std::string());
		std::string label = c.value("label", std::string());
		const std::string facing = c.value("facing", std::string());
		if (label.empty())
			label = facing == "front" ? T("Camera.Front") : facing == "back" ? T("Camera.Back") : cid;
		obs_property_list_add_string(list, label.c_str(), cid.c_str());
	}
	return true;
}

obs_properties_t *PhoneSource::Properties()
{
	obs_properties_t *props = obs_properties_create();

	obs_data_t *settings = obs_source_get_settings(source);
	obs_data_set_string(settings, "status_info", StatusText().c_str());
	obs_data_release(settings);
	obs_properties_add_text(props, "status_info", T("Status"), OBS_TEXT_INFO);

	obs_properties_add_button2(
		props, "connect_info", T("ShowConnect"),
		[](obs_properties_t *, obs_property_t *, void *data) {
			static_cast<PhoneSource *>(data)->ShowConnectInfo();
			return false;
		},
		this);
	obs_property_t *port = obs_properties_add_int(props, "port", T("Port"), 1024, 65535, 1);
	obs_property_set_long_description(port, T("Port.Tip"));

	/* Camera */
	obs_properties_t *cam = obs_properties_create();
	json cams;
	{
		std::lock_guard<std::mutex> lock(infoMutex);
		cams = cameras;
	}
	obs_property_t *camList =
		obs_properties_add_list(cam, "camera", T("Camera"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	AddCameraItems(camList, cams);

	obs_property_t *res = obs_properties_add_list(cam, "resolution", T("Resolution"), OBS_COMBO_TYPE_LIST,
						      OBS_COMBO_FORMAT_STRING);
	const char *sizes[][2] = {{"640x480", "640 × 480"},
				  {"1280x720", "1280 × 720 (720p)"},
				  {"1920x1080", "1920 × 1080 (1080p)"},
				  {"2560x1440", "2560 × 1440 (1440p)"},
				  {"3840x2160", "3840 × 2160 (4K)"}};
	for (auto &s : sizes)
		obs_property_list_add_string(res, s[1], s[0]);
	obs_property_t *fps = obs_properties_add_list(cam, "fps", T("Fps"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	for (int f : {24, 25, 30, 50, 60})
		obs_property_list_add_int(fps, std::to_string(f).c_str(), f);
	obs_property_t *br = obs_properties_add_int_slider(cam, "bitrate", T("Bitrate"), 1, 80, 1);
	obs_property_int_set_suffix(br, " Mbit/s");
	obs_property_t *codecList =
		obs_properties_add_list(cam, "codec", T("Codec"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(codecList, "H.264", "h264");
	obs_property_list_add_string(codecList, T("Codec.Hevc"), "hevc");
	/* Wide cameras zoom out below 1x (e.g. 0.6x ultra-wide) */
	double zoomMin = 1.0, zoomMax = 10.0;
	for (const json &c : cams)
		if (c.is_object()) {
			zoomMax = std::max(zoomMax, c.value("zoomMax", 1.0));
			zoomMin = std::min(zoomMin, std::max(0.1, c.value("zoomMin", 1.0)));
		}
	obs_property_t *zoom = obs_properties_add_float_slider(cam, "zoom", T("Zoom"), zoomMin, zoomMax, 0.1);
	obs_property_float_set_suffix(zoom, "×");
	obs_properties_add_bool(cam, "torch", T("Torch"));
	obs_property_t *focus =
		obs_properties_add_list(cam, "focus", T("Focus"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(focus, T("Focus.Auto"), "auto");
	obs_property_list_add_string(focus, T("Focus.Infinity"), "infinity");
	obs_properties_add_bool(cam, "stabilize", T("Stabilize"));
	obs_properties_add_group(props, "group_camera", T("Group.Camera"), OBS_GROUP_NORMAL, cam);

	/* Audio */
	obs_properties_t *aud = obs_properties_create();
	obs_properties_add_bool(aud, "audio", T("Audio"));
	obs_properties_add_bool(aud, "stereo", T("Stereo"));
	obs_properties_add_group(props, "group_audio", T("Group.Audio"), OBS_GROUP_NORMAL, aud);

	/* Picture */
	obs_properties_t *pic = obs_properties_create();
	obs_property_t *rot =
		obs_properties_add_list(pic, "rotation", T("Rotation"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(rot, T("Rotation.Auto"), -1);
	obs_property_list_add_int(rot, "0°", 0);
	obs_property_list_add_int(rot, "90°", 1);
	obs_property_list_add_int(rot, "180°", 2);
	obs_property_list_add_int(rot, "270°", 3);
	obs_properties_add_bool(pic, "mirror", T("Mirror"));
	obs_property_t *ll = obs_properties_add_bool(pic, "low_latency", T("LowLatency"));
	obs_property_set_long_description(ll, T("LowLatency.Tip"));
	obs_properties_add_bool(pic, "hw_decode", T("HwDecode"));
	obs_properties_add_bool(pic, "placeholder", T("Placeholder"));
	obs_property_t *ph = obs_properties_add_bool(pic, "pause_hidden", T("PauseHidden"));
	obs_property_set_long_description(ph, T("PauseHidden.Tip"));
	obs_properties_add_group(props, "group_picture", T("Group.Picture"), OBS_GROUP_NORMAL, pic);

	const QString footer = QString::fromUtf8(T("Footer.Copyright")).arg(QString::fromUtf8(PLUGIN_VERSION));
	obs_properties_add_text(props, "footer", footer.toUtf8().constData(), OBS_TEXT_INFO);
	return props;
}

/* ------------------------------------------------------------- source info */

const char *GetName(void *)
{
	return T("SourceName");
}

void *Create(obs_data_t *settings, obs_source_t *source)
{
	return new PhoneSource(settings, source);
}

void Destroy(void *data)
{
	delete static_cast<PhoneSource *>(data);
}

void Defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "port", 0);
	obs_data_set_default_string(s, "camera", "");
	obs_data_set_default_string(s, "resolution", "1920x1080");
	obs_data_set_default_int(s, "fps", 30);
	obs_data_set_default_int(s, "bitrate", 12);
	obs_data_set_default_string(s, "codec", "h264");
	obs_data_set_default_bool(s, "audio", true);
	obs_data_set_default_bool(s, "stereo", false);
	obs_data_set_default_bool(s, "torch", false);
	obs_data_set_default_double(s, "zoom", 1.0);
	obs_data_set_default_string(s, "focus", "auto");
	obs_data_set_default_bool(s, "stabilize", false);
	obs_data_set_default_int(s, "rotation", -1);
	obs_data_set_default_bool(s, "mirror", false);
	obs_data_set_default_bool(s, "low_latency", true);
	obs_data_set_default_bool(s, "hw_decode", true);
	obs_data_set_default_bool(s, "placeholder", true);
	obs_data_set_default_bool(s, "pause_hidden", false);
}

} // namespace

void RegisterPhoneSource()
{
	obs_source_info info = {};
	info.id = "dragoncam_source";
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_DO_NOT_DUPLICATE;
	info.icon_type = OBS_ICON_TYPE_CAMERA;
	info.get_name = GetName;
	info.create = Create;
	info.destroy = Destroy;
	info.get_defaults = Defaults;
	info.get_properties = [](void *data) {
		return static_cast<PhoneSource *>(data)->Properties();
	};
	info.update = [](void *data, obs_data_t *s) {
		static_cast<PhoneSource *>(data)->Update(s);
	};
	info.activate = [](void *data) {
		static_cast<PhoneSource *>(data)->SetActive(true);
	};
	info.deactivate = [](void *data) {
		static_cast<PhoneSource *>(data)->SetActive(false);
	};
	obs_register_source(&info);
}
