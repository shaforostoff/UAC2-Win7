/*
 * uac2probe: reads and reports the UAC2 descriptors of USB audio devices.
 *
 *   uac2probe hub [VID:PID] [-o file]   read descriptors through the USB hub
 *                                       (works whatever driver the device has)
 *   uac2probe file <dump>               parse a saved dump offline
 *   uac2probe usb [VID:PID] [--rate HZ] [-o file]
 *                                       open the device through libusbK and
 *                                       query its clock sources
 *
 * A dump file is "UAC2DUMP", a version byte (1), a speed byte (uac2::UsbSpeed),
 * two reserved bytes, the 18-byte device descriptor, then the whole
 * configuration descriptor.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#include <windows.h>
#include <initguid.h>
#include <setupapi.h>
#include <usbioctl.h>
#include <usbiodef.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

#include "../uaclib/uac2desc.h"

namespace {

const char kMagic[8] = { 'U', 'A', 'C', '2', 'D', 'U', 'M', 'P' };

struct DeviceDump {
	std::wstring hubPath;
	ULONG port;
	uac2::UsbSpeed speed;
	std::vector<unsigned char> device;   // 18 bytes
	std::vector<unsigned char> config;   // wTotalLength bytes
};

uac2::UsbSpeed SpeedFromHub(UCHAR speed)
{
	switch (speed)
	{
	case UsbLowSpeed: return uac2::SpeedLow;
	case UsbFullSpeed: return uac2::SpeedFull;
	case UsbHighSpeed: return uac2::SpeedHigh;
	case UsbSuperSpeed: return uac2::SpeedSuper;
	default: return uac2::SpeedUnknown;
	}
}

bool GetConfigDescriptor(HANDLE hub, ULONG port, std::vector<unsigned char>& out)
{
	for (USHORT wanted = 9; ; )
	{
		std::vector<unsigned char> buf(sizeof(USB_DESCRIPTOR_REQUEST) + wanted);
		USB_DESCRIPTOR_REQUEST* req = (USB_DESCRIPTOR_REQUEST*)&buf[0];
		req->ConnectionIndex = port;
		req->SetupPacket.bmRequest = 0x80;
		req->SetupPacket.bRequest = USB_REQUEST_GET_DESCRIPTOR;
		req->SetupPacket.wValue = (USB_CONFIGURATION_DESCRIPTOR_TYPE << 8) | 0;
		req->SetupPacket.wIndex = 0;
		req->SetupPacket.wLength = wanted;
		DWORD returned = 0;
		if (!DeviceIoControl(hub, IOCTL_USB_GET_DESCRIPTOR_FROM_NODE_CONNECTION, &buf[0], (DWORD)buf.size(),
				&buf[0], (DWORD)buf.size(), &returned, NULL))
			return false;
		if (returned < sizeof(USB_DESCRIPTOR_REQUEST) + 9)
			return false;
		const unsigned char* data = &buf[sizeof(USB_DESCRIPTOR_REQUEST)];
		USHORT total = (USHORT)(data[2] | (data[3] << 8));
		if (wanted >= total)
		{
			out.assign(data, data + (returned - sizeof(USB_DESCRIPTOR_REQUEST)));
			return true;
		}
		wanted = total;
	}
}

// Reads the descriptors of every connected device on every hub.
std::vector<DeviceDump> ReadAllFromHubs()
{
	std::vector<DeviceDump> result;
	HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_USB_HUB, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (set == INVALID_HANDLE_VALUE)
		return result;

	SP_DEVICE_INTERFACE_DATA ifData;
	ifData.cbSize = sizeof(ifData);
	for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, NULL, &GUID_DEVINTERFACE_USB_HUB, i, &ifData); i++)
	{
		DWORD size = 0;
		SetupDiGetDeviceInterfaceDetailW(set, &ifData, NULL, 0, &size, NULL);
		if (!size)
			continue;
		std::vector<unsigned char> detailBuf(size);
		SP_DEVICE_INTERFACE_DETAIL_DATA_W* detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W*)&detailBuf[0];
		detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
		if (!SetupDiGetDeviceInterfaceDetailW(set, &ifData, detail, size, NULL, NULL))
			continue;

		HANDLE hub = CreateFileW(detail->DevicePath, GENERIC_WRITE, FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		if (hub == INVALID_HANDLE_VALUE)
			continue;

		USB_NODE_INFORMATION node;
		memset(&node, 0, sizeof(node));
		DWORD returned = 0;
		if (DeviceIoControl(hub, IOCTL_USB_GET_NODE_INFORMATION, &node, sizeof(node), &node, sizeof(node), &returned, NULL))
		{
			int ports = node.u.HubInformation.HubDescriptor.bNumberOfPorts;
			for (ULONG port = 1; port <= (ULONG)ports; port++)
			{
				std::vector<unsigned char> connBuf(sizeof(USB_NODE_CONNECTION_INFORMATION_EX) + 32 * sizeof(USB_PIPE_INFO));
				USB_NODE_CONNECTION_INFORMATION_EX* conn = (USB_NODE_CONNECTION_INFORMATION_EX*)&connBuf[0];
				conn->ConnectionIndex = port;
				if (!DeviceIoControl(hub, IOCTL_USB_GET_NODE_CONNECTION_INFORMATION_EX, conn, (DWORD)connBuf.size(),
						conn, (DWORD)connBuf.size(), &returned, NULL))
					continue;
				if (conn->ConnectionStatus != DeviceConnected || conn->DeviceIsHub)
					continue;

				DeviceDump d;
				d.hubPath = detail->DevicePath;
				d.port = port;
				d.speed = SpeedFromHub(conn->Speed);
				const unsigned char* dd = (const unsigned char*)&conn->DeviceDescriptor;
				d.device.assign(dd, dd + sizeof(USB_DEVICE_DESCRIPTOR));
				if (GetConfigDescriptor(hub, port, d.config))
					result.push_back(d);
			}
		}
		CloseHandle(hub);
	}
	SetupDiDestroyDeviceInfoList(set);
	return result;
}

bool SaveDump(const char* path, const DeviceDump& d)
{
	FILE* f = NULL;
	if (fopen_s(&f, path, "wb") || !f)
		return false;
	unsigned char header[4] = { 1, (unsigned char)d.speed, 0, 0 };
	bool ok = fwrite(kMagic, 1, 8, f) == 8 && fwrite(header, 1, 4, f) == 4 &&
		fwrite(&d.device[0], 1, d.device.size(), f) == d.device.size() &&
		fwrite(&d.config[0], 1, d.config.size(), f) == d.config.size();
	fclose(f);
	return ok;
}

bool LoadDump(const char* path, DeviceDump& d)
{
	FILE* f = NULL;
	if (fopen_s(&f, path, "rb") || !f)
		return false;
	std::vector<unsigned char> all;
	unsigned char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		all.insert(all.end(), buf, buf + n);
	fclose(f);
	if (all.size() < 12 + 18 + 9 || memcmp(&all[0], kMagic, 8) != 0 || all[8] != 1)
		return false;
	d.speed = (uac2::UsbSpeed)all[9];
	d.device.assign(all.begin() + 12, all.begin() + 30);
	d.config.assign(all.begin() + 30, all.end());
	return true;
}

void Report(const DeviceDump& d)
{
	uac2::Configuration cfg;
	uac2::Parse(&d.config[0], d.config.size(), &d.device[0], d.speed, cfg);
	fputs(uac2::Describe(cfg).c_str(), stdout);
}

bool ParseVidPid(const char* s, unsigned& vid, unsigned& pid)
{
	return sscanf_s(s, "%x:%x", &vid, &pid) == 2;
}

int Usage()
{
	fputs("usage:\n"
		"  uac2probe hub [VID:PID] [-o file]   read descriptors through the USB hub\n"
		"  uac2probe file <dump>               parse a saved dump\n"
		"  uac2probe usb [VID:PID] [--rate HZ] [-o file]\n"
		"                                      query clock sources through libusbK\n", stderr);
	return 2;
}

int CmdHub(int argc, char** argv)
{
	unsigned vid = 0, pid = 0;
	bool filter = false;
	const char* outPath = NULL;
	for (int i = 2; i < argc; i++)
	{
		if (!strcmp(argv[i], "-o") && i + 1 < argc)
			outPath = argv[++i];
		else if (ParseVidPid(argv[i], vid, pid))
			filter = true;
		else
			return Usage();
	}

	std::vector<DeviceDump> devices = ReadAllFromHubs();
	int shown = 0;
	for (size_t i = 0; i < devices.size(); i++)
	{
		const DeviceDump& d = devices[i];
		unsigned dv = d.device[8] | (d.device[9] << 8), dp = d.device[10] | (d.device[11] << 8);
		uac2::Configuration cfg;
		uac2::Parse(&d.config[0], d.config.size(), &d.device[0], d.speed, cfg);
		if (filter ? (dv != vid || dp != pid) : cfg.functions.empty())
			continue;
		if (shown++)
			fputs("\n------------------------------------------------------------\n\n", stdout);
		printf("Hub port %lu\n", d.port);
		fputs(uac2::Describe(cfg).c_str(), stdout);
		if (outPath)
		{
			if (!SaveDump(outPath, d))
			{
				fprintf(stderr, "cannot write %s\n", outPath);
				return 1;
			}
			fprintf(stderr, "saved %s\n", outPath);
			outPath = NULL;   // only the first match is saved
		}
	}
	if (!shown)
	{
		fprintf(stderr, filter ? "device %04X:%04X not found\n" : "no USB audio devices found\n", vid, pid);
		return 1;
	}
	return 0;
}

int CmdFile(int argc, char** argv)
{
	if (argc != 3)
		return Usage();
	DeviceDump d;
	if (!LoadDump(argv[2], d))
	{
		fprintf(stderr, "cannot read dump %s\n", argv[2]);
		return 1;
	}
	Report(d);
	return 0;
}

} // namespace

// Used by uac2probe_usb.cpp to save what it read through libusbK.
bool SaveDumpFile(const char* path, uac2::UsbSpeed speed, const std::vector<unsigned char>& device,
	const std::vector<unsigned char>& config)
{
	DeviceDump d;
	d.port = 0;
	d.speed = speed;
	d.device = device;
	d.config = config;
	return SaveDump(path, d);
}

int CmdUsb(int argc, char** argv);   // uac2probe_usb.cpp

int main(int argc, char** argv)
{
	if (argc < 2)
		return Usage();
	if (!strcmp(argv[1], "hub"))
		return CmdHub(argc, argv);
	if (!strcmp(argv[1], "file"))
		return CmdFile(argc, argv);
	if (!strcmp(argv[1], "usb"))
		return CmdUsb(argc, argv);
	return Usage();
}
