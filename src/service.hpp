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

#include <cstdint>
#include <string>
#include <vector>

namespace dragoncam {

constexpr int DiscoveryPort = 47479;
constexpr int FirstSourcePort = 47480;

/* Plugin-wide settings (plugin_config/dragoncam/settings.json) */
struct GlobalSettings {
	bool usb = true;         /* run adb reverse for connected phones */
	std::string adbPath;     /* empty: search */
	std::string bindAddress; /* empty: all interfaces */
	bool discovery = true;   /* answer the app's network search */
};

GlobalSettings Settings();
void SetSettings(const GlobalSettings &s);
void LoadSettings();

/* Network helpers */
bool NetInit();
std::string PcName();
std::vector<std::string> LocalAddresses();

/* Sources announce themselves here; discovery and USB read the list */
struct SourceInfo {
	uint64_t id;
	std::string name;
	int port;
	bool busy;
	std::string device; /* connected phone, empty if none */
	bool usb;           /* connected over adb reverse */
};

void RegisterSource(const SourceInfo &info);
void UnregisterSource(uint64_t id);
std::vector<SourceInfo> Sources();
/* A port no other DragonCam source uses and that can be bound now */
int FindFreePort(uint64_t self, int preferred);
bool PortTaken(uint64_t self, int port);

/* The connect text for the app's QR code scanner */
std::string ConnectUri(const std::string &source, int port);

void StartServices();
void StopServices();

/* USB state for the settings dialog */
struct UsbState {
	std::string adb;                  /* adb that is used, empty if none found */
	std::vector<std::string> devices; /* "serial (model)" */
	std::string error;
};
UsbState Usb();

} // namespace dragoncam
