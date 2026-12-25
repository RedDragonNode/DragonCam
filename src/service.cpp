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

#include "service.hpp"

#include <obs-module.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

namespace dragoncam {

namespace {

std::mutex mutex;
GlobalSettings settings;
std::map<uint64_t, SourceInfo> sources;
UsbState usbState;

std::thread discoveryThread, usbThread;
std::atomic<bool> running{false};
std::mutex wakeMutex;
std::condition_variable wake;

std::string Utf8(const std::wstring &w)
{
	if (w.empty())
		return {};
	const int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string out((size_t)len, '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), out.data(), len, nullptr, nullptr);
	return out;
}

std::wstring Wide(const std::string &s)
{
	if (s.empty())
		return {};
	const int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
	std::wstring out((size_t)len, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), len);
	return out;
}

std::string SettingsPath()
{
	char *path = obs_module_config_path("settings.json");
	std::string result = path ? path : "";
	bfree(path);
	return result;
}

void SaveSettingsLocked()
{
	char *dir = obs_module_config_path("");
	if (dir) {
		os_mkdirs(dir);
		bfree(dir);
	}
	obs_data_t *data = obs_data_create();
	obs_data_set_bool(data, "usb", settings.usb);
	obs_data_set_string(data, "adb_path", settings.adbPath.c_str());
	obs_data_set_string(data, "bind_address", settings.bindAddress.c_str());
	obs_data_set_bool(data, "discovery", settings.discovery);
	obs_data_save_json_safe(data, SettingsPath().c_str(), "tmp", "bak");
	obs_data_release(data);
}

/* ---------------------------------------------------------------- discovery */

std::string DiscoveryReply()
{
	nlohmann::json j;
	j["dragoncam"] = 1;
	j["pc"] = PcName();
	nlohmann::json list = nlohmann::json::array();
	for (const SourceInfo &s : Sources())
		list.push_back({{"name", s.name}, {"port", s.port}, {"busy", s.busy}});
	j["sources"] = list;
	return j.dump();
}

SOCKET BindSocket(int type, const std::string &address, int port)
{
	SOCKET s = socket(AF_INET, type, type == SOCK_DGRAM ? IPPROTO_UDP : IPPROTO_TCP);
	if (s == INVALID_SOCKET)
		return s;
	BOOL exclusive = TRUE;
	setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive, sizeof(exclusive));
	sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons((u_short)port);
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	if (!address.empty())
		inet_pton(AF_INET, address.c_str(), &addr.sin_addr);
	if (bind(s, (sockaddr *)&addr, sizeof(addr)) != 0 || (type == SOCK_STREAM && listen(s, 8) != 0)) {
		closesocket(s);
		return INVALID_SOCKET;
	}
	return s;
}

void DiscoveryLoop()
{
	const GlobalSettings gs = Settings();
	SOCKET udp = gs.discovery ? BindSocket(SOCK_DGRAM, gs.bindAddress, DiscoveryPort) : INVALID_SOCKET;
	/* Over USB the phone reaches the PC as 127.0.0.1 through adb reverse */
	SOCKET tcp = BindSocket(SOCK_STREAM, "127.0.0.1", DiscoveryPort);
	if (gs.discovery && udp == INVALID_SOCKET)
		obs_log(LOG_WARNING, "Network search port UDP %d is in use, the app will not find this PC by itself",
			DiscoveryPort);
	if (tcp == INVALID_SOCKET)
		obs_log(LOG_WARNING, "USB search port TCP %d is in use", DiscoveryPort);

	while (running) {
		fd_set set;
		FD_ZERO(&set);
		if (udp != INVALID_SOCKET)
			FD_SET(udp, &set);
		if (tcp != INVALID_SOCKET)
			FD_SET(tcp, &set);
		if (udp == INVALID_SOCKET && tcp == INVALID_SOCKET) {
			std::unique_lock<std::mutex> lock(wakeMutex);
			wake.wait_for(lock, std::chrono::milliseconds(500));
			continue;
		}
		timeval tv = {0, 300000};
		if (select(0, &set, nullptr, nullptr, &tv) <= 0)
			continue;
		if (udp != INVALID_SOCKET && FD_ISSET(udp, &set)) {
			char buf[64];
			sockaddr_in from = {};
			int fromLen = sizeof(from);
			const int n = recvfrom(udp, buf, sizeof(buf), 0, (sockaddr *)&from, &fromLen);
			if (n >= 10 && memcmp(buf, "DRAGONCAM?", 10) == 0) {
				const std::string reply = DiscoveryReply();
				sendto(udp, reply.data(), (int)reply.size(), 0, (sockaddr *)&from, fromLen);
			}
		}
		if (tcp != INVALID_SOCKET && FD_ISSET(tcp, &set)) {
			SOCKET c = accept(tcp, nullptr, nullptr);
			if (c != INVALID_SOCKET) {
				DWORD timeout = 1000;
				setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout));
				char buf[64];
				const int n = recv(c, buf, sizeof(buf), 0);
				if (n >= 10 && memcmp(buf, "DRAGONCAM?", 10) == 0) {
					const std::string reply = DiscoveryReply() + "\n";
					send(c, reply.data(), (int)reply.size(), 0);
				}
				shutdown(c, SD_SEND);
				closesocket(c);
			}
		}
	}
	if (udp != INVALID_SOCKET)
		closesocket(udp);
	if (tcp != INVALID_SOCKET)
		closesocket(tcp);
}

/* ---------------------------------------------------------------------- USB */

/* Runs a console program without a window and returns its output */
bool RunHidden(const std::wstring &exe, const std::wstring &args, std::string &out, DWORD timeoutMs,
	       bool capture = true)
{
	out.clear();
	SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
	HANDLE readPipe = nullptr, writePipe = nullptr;
	if (capture) {
		if (!CreatePipe(&readPipe, &writePipe, &sa, 0))
			return false;
		SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
	}
	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW | (capture ? STARTF_USESTDHANDLES : 0);
	si.wShowWindow = SW_HIDE;
	si.hStdOutput = writePipe;
	si.hStdError = writePipe;
	si.hStdInput = nullptr;
	PROCESS_INFORMATION pi = {};
	std::wstring cmd = L"\"" + exe + L"\" " + args;
	const BOOL ok = CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, capture, CREATE_NO_WINDOW, nullptr,
				       nullptr, &si, &pi);
	if (writePipe)
		CloseHandle(writePipe);
	if (!ok) {
		if (readPipe)
			CloseHandle(readPipe);
		return false;
	}
	const ULONGLONG end = GetTickCount64() + timeoutMs;
	bool exited = false;
	for (;;) {
		if (readPipe) {
			DWORD avail = 0;
			while (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
				char buf[4096];
				DWORD got = 0;
				if (!ReadFile(readPipe, buf, std::min<DWORD>(avail, sizeof(buf)), &got, nullptr) ||
				    !got)
					break;
				out.append(buf, got);
			}
		}
		if (exited)
			break;
		if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0)
			exited = true; /* one more read for what is left */
		else if (GetTickCount64() > end) {
			TerminateProcess(pi.hProcess, 1);
			break;
		}
	}
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);
	if (readPipe)
		CloseHandle(readPipe);
	return exited && code == 0;
}

bool FileExists(const std::wstring &path)
{
	const DWORD attr = GetFileAttributesW(path.c_str());
	return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring EnvPath(const wchar_t *var, const wchar_t *rest)
{
	wchar_t buf[MAX_PATH];
	const DWORD n = GetEnvironmentVariableW(var, buf, MAX_PATH);
	if (!n || n >= MAX_PATH)
		return {};
	return std::wstring(buf) + rest;
}

std::wstring FindAdb(const std::string &configured)
{
	if (!configured.empty()) {
		std::wstring p = Wide(configured);
		if (FileExists(p))
			return p;
		if (FileExists(p + L"\\adb.exe"))
			return p + L"\\adb.exe";
	}
	wchar_t found[MAX_PATH];
	if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, found, nullptr))
		return found;
	const std::wstring candidates[] = {
		EnvPath(L"ANDROID_HOME", L"\\platform-tools\\adb.exe"),
		EnvPath(L"ANDROID_SDK_ROOT", L"\\platform-tools\\adb.exe"),
		EnvPath(L"LOCALAPPDATA", L"\\Android\\Sdk\\platform-tools\\adb.exe"),
		EnvPath(L"LOCALAPPDATA", L"\\Microsoft\\WinGet\\Links\\adb.exe"),
		EnvPath(L"ProgramFiles", L"\\Android\\platform-tools\\adb.exe"),
		L"C:\\Android\\Sdk\\platform-tools\\adb.exe",
		L"C:\\platform-tools\\adb.exe",
	};
	for (const std::wstring &c : candidates)
		if (!c.empty() && FileExists(c))
			return c;
	return {};
}

std::vector<std::string> SplitLines(const std::string &text)
{
	std::vector<std::string> lines;
	std::istringstream in(text);
	std::string line;
	while (std::getline(in, line)) {
		while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
			line.pop_back();
		if (!line.empty())
			lines.push_back(line);
	}
	return lines;
}

void UsbLoop()
{
	std::wstring adb;
	bool serverStarted = false;
	std::map<std::string, std::set<int>> reversed; /* per device serial */
	ULONGLONG lastVerify = 0;

	while (running) {
		{
			std::unique_lock<std::mutex> lock(wakeMutex);
			wake.wait_for(lock, std::chrono::milliseconds(2000));
		}
		if (!running)
			break;
		const GlobalSettings gs = Settings();
		const std::vector<SourceInfo> list = Sources();
		UsbState state;
		if (!gs.usb || list.empty()) {
			std::lock_guard<std::mutex> lock(mutex);
			usbState = UsbState();
			usbState.adb = Utf8(adb);
			reversed.clear();
			continue;
		}
		const std::wstring found = FindAdb(gs.adbPath);
		if (found != adb) {
			adb = found;
			serverStarted = false;
			reversed.clear();
		}
		state.adb = Utf8(adb);
		if (adb.empty()) {
			state.error = "adb";
			std::lock_guard<std::mutex> lock(mutex);
			usbState = state;
			continue;
		}
		std::string out;
		if (!serverStarted) {
			/* The adb server keeps running: start it without our pipes */
			RunHidden(adb, L"start-server", out, 15000, false);
			serverStarted = true;
		}
		if (!RunHidden(adb, L"devices -l", out, 5000)) {
			state.error = "devices";
			serverStarted = false;
			std::lock_guard<std::mutex> lock(mutex);
			usbState = state;
			continue;
		}
		std::set<int> wanted = {DiscoveryPort};
		for (const SourceInfo &s : list)
			wanted.insert(s.port);

		const bool verify = GetTickCount64() - lastVerify > 20000;
		if (verify)
			lastVerify = GetTickCount64();
		std::set<std::string> present;
		for (const std::string &line : SplitLines(out)) {
			if (line.rfind("List of", 0) == 0 || line[0] == '*')
				continue;
			std::istringstream in(line);
			std::string serial, status, word, model;
			in >> serial >> status;
			while (in >> word)
				if (word.rfind("model:", 0) == 0)
					model = word.substr(6);
			for (char &c : model)
				if (c == '_')
					c = ' ';
			if (serial.empty())
				continue;
			state.devices.push_back(serial + (model.empty() ? "" : " (" + model + ")") +
						(status == "device" ? "" : " - " + status));
			if (status != "device")
				continue;
			present.insert(serial);
			std::set<int> &done = reversed[serial];
			if (verify && !done.empty()) {
				/* Rules vanish when the phone reconnects or adb restarts */
				std::string listOut;
				if (RunHidden(adb, L"-s " + Wide(serial) + L" reverse --list", listOut, 5000)) {
					std::set<int> actual;
					for (const std::string &l : SplitLines(listOut)) {
						const size_t p = l.find("tcp:");
						if (p != std::string::npos)
							actual.insert(atoi(l.c_str() + p + 4));
					}
					done = actual;
				}
			}
			for (int port : wanted) {
				if (done.count(port))
					continue;
				const std::wstring args = L"-s " + Wide(serial) + L" reverse tcp:" +
							  std::to_wstring(port) + L" tcp:" + std::to_wstring(port);
				std::string r;
				if (RunHidden(adb, args, r, 5000)) {
					done.insert(port);
					obs_log(LOG_INFO, "USB: %s port %d forwarded", serial.c_str(), port);
				}
			}
		}
		for (auto it = reversed.begin(); it != reversed.end();)
			it = present.count(it->first) ? std::next(it) : reversed.erase(it);
		std::lock_guard<std::mutex> lock(mutex);
		usbState = state;
	}
}

} // namespace

/* ----------------------------------------------------------------- settings */

GlobalSettings Settings()
{
	std::lock_guard<std::mutex> lock(mutex);
	return settings;
}

void SetSettings(const GlobalSettings &s)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		settings = s;
		SaveSettingsLocked();
	}
	wake.notify_all();
}

void LoadSettings()
{
	obs_data_t *data = obs_data_create_from_json_file_safe(SettingsPath().c_str(), "bak");
	std::lock_guard<std::mutex> lock(mutex);
	settings = GlobalSettings();
	if (!data)
		return;
	obs_data_set_default_bool(data, "usb", true);
	obs_data_set_default_bool(data, "discovery", true);
	settings.usb = obs_data_get_bool(data, "usb");
	settings.adbPath = obs_data_get_string(data, "adb_path");
	settings.bindAddress = obs_data_get_string(data, "bind_address");
	settings.discovery = obs_data_get_bool(data, "discovery");
	obs_data_release(data);
}

/* ------------------------------------------------------------------ network */

bool NetInit()
{
	static bool ok = [] {
		WSADATA wsa;
		return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
	}();
	return ok;
}

std::string PcName()
{
	wchar_t buf[256];
	DWORD len = 256;
	if (GetComputerNameExW(ComputerNamePhysicalDnsHostname, buf, &len))
		return Utf8(std::wstring(buf, len));
	return "PC";
}

std::vector<std::string> LocalAddresses()
{
	std::vector<std::string> wifi, other;
	ULONG size = 16 * 1024;
	std::vector<unsigned char> buf(size);
	auto *addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data());
	ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
	if (GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size) == ERROR_BUFFER_OVERFLOW) {
		buf.resize(size);
		addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buf.data());
	}
	if (GetAdaptersAddresses(AF_INET, flags, nullptr, addrs, &size) != NO_ERROR)
		return {};
	for (auto *a = addrs; a; a = a->Next) {
		if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
			continue;
		/* Virtual adapters (Hyper-V, VPN, VirtualBox) after the real ones */
		const std::wstring desc = a->Description ? a->Description : L"";
		const bool virt = desc.find(L"Virtual") != std::wstring::npos ||
				  desc.find(L"Hyper-V") != std::wstring::npos ||
				  desc.find(L"VPN") != std::wstring::npos || desc.find(L"TAP") != std::wstring::npos;
		for (auto *u = a->FirstUnicastAddress; u; u = u->Next) {
			const auto *sin = reinterpret_cast<const sockaddr_in *>(u->Address.lpSockaddr);
			char text[INET_ADDRSTRLEN];
			inet_ntop(AF_INET, &sin->sin_addr, text, sizeof(text));
			if (strncmp(text, "169.254.", 8) == 0)
				continue;
			(virt ? other : wifi).push_back(text);
		}
	}
	wifi.insert(wifi.end(), other.begin(), other.end());
	return wifi;
}

std::string ConnectUri(const std::string &source, int port)
{
	auto encode = [](const std::string &s) {
		static const char hex[] = "0123456789ABCDEF";
		std::string out;
		for (unsigned char c : s) {
			if (isalnum(c) || c == '-' || c == '_' || c == '.')
				out += (char)c;
			else {
				out += '%';
				out += hex[c >> 4];
				out += hex[c & 15];
			}
		}
		return out;
	};
	std::string hosts;
	for (const std::string &a : LocalAddresses()) {
		if (hosts.size() > 80)
			break;
		if (!hosts.empty())
			hosts += ',';
		hosts += a;
	}
	return "dragoncam://" + hosts + ":" + std::to_string(port) + "/" + encode(source) + "?pc=" + encode(PcName());
}

/* ------------------------------------------------------------------ sources */

void RegisterSource(const SourceInfo &info)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		const auto it = sources.find(info.id);
		const bool portChanged = it == sources.end() || it->second.port != info.port;
		sources[info.id] = info;
		if (!portChanged)
			return;
	}
	wake.notify_all();
}

void UnregisterSource(uint64_t id)
{
	std::lock_guard<std::mutex> lock(mutex);
	sources.erase(id);
}

std::vector<SourceInfo> Sources()
{
	std::lock_guard<std::mutex> lock(mutex);
	std::vector<SourceInfo> list;
	for (const auto &[id, info] : sources)
		list.push_back(info);
	return list;
}

bool PortTaken(uint64_t self, int port)
{
	std::lock_guard<std::mutex> lock(mutex);
	for (const auto &[id, info] : sources)
		if (id != self && info.port == port)
			return true;
	return false;
}

int FindFreePort(uint64_t self, int preferred)
{
	NetInit();
	const std::string address = Settings().bindAddress;
	for (int port = preferred > 0 ? preferred : FirstSourcePort; port < FirstSourcePort + 200; port++) {
		if (PortTaken(self, port))
			continue;
		SOCKET s = BindSocket(SOCK_STREAM, address, port);
		if (s == INVALID_SOCKET)
			continue;
		closesocket(s);
		return port;
	}
	return preferred > 0 ? preferred : FirstSourcePort;
}

UsbState Usb()
{
	std::lock_guard<std::mutex> lock(mutex);
	return usbState;
}

/* ----------------------------------------------------------------- services */

void StartServices()
{
	if (running || !NetInit())
		return;
	running = true;
	discoveryThread = std::thread(DiscoveryLoop);
	usbThread = std::thread(UsbLoop);
}

void StopServices()
{
	if (!running)
		return;
	running = false;
	wake.notify_all();
	if (discoveryThread.joinable())
		discoveryThread.join();
	if (usbThread.joinable())
		usbThread.join();
}

} // namespace dragoncam
