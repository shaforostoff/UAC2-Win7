/*
 * uac2probe usb: opens UAC2 devices bound to libusbK, reports their
 * descriptors and talks to their clock sources.
 *
 *   uac2probe usb [VID:PID] [--rate HZ] [-o file]
 *
 * For every clock source it reads the current sample rate (CUR) and the
 * supported rates (RANGE). With --rate it sets that rate and reads it back.
 * -o saves the descriptors as libusbK returns them. On a composite device
 * that is the function's own view: its interfaces only, without the
 * interface association.
 *
 * Kept apart from uac2probe.cpp because libusbk.h and the Windows SDK USB
 * headers define the same types.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#include <windows.h>
#include <libusbk.h>

#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "../uaclib/uac2desc.h"

int CmdUsb(int argc, char** argv);
bool SaveDumpFile(const char* path, uac2::UsbSpeed speed, const std::vector<unsigned char>& device,
	const std::vector<unsigned char>& config);   // uac2probe.cpp

namespace {

// UAC2 class-specific requests (UAC2 spec A.14) and the clock source frequency control (A.17.1)
const UCHAR REQ_CUR = 0x01;
const UCHAR REQ_RANGE = 0x02;
const UCHAR CS_SAM_FREQ_CONTROL = 0x01;
const UCHAR TYPE_CLASS_INTERFACE_IN = 0xA1;
const UCHAR TYPE_CLASS_INTERFACE_OUT = 0x21;

bool Control(KUSB_HANDLE h, UCHAR type, UCHAR request, USHORT value, USHORT index, UCHAR* buf, USHORT len, UINT& transferred)
{
	WINUSB_SETUP_PACKET pkt;
	pkt.RequestType = type;
	pkt.Request = request;
	pkt.Value = value;
	pkt.Index = index;
	pkt.Length = len;
	transferred = 0;
	return UsbK_ControlTransfer(h, pkt, buf, len, &transferred, NULL) != FALSE;
}

std::string RateList(const std::vector<UCHAR>& range)
{
	std::string s;
	if (range.size() < 2)
		return "(none)";
	unsigned n = range[0] | (range[1] << 8);
	for (unsigned i = 0; i < n && 2 + 12 * (i + 1) <= range.size(); i++)
	{
		const UCHAR* p = &range[2 + 12 * i];
		unsigned mn = p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24);
		unsigned mx = p[4] | (p[5] << 8) | (p[6] << 16) | (p[7] << 24);
		unsigned res = p[8] | (p[9] << 8) | (p[10] << 16) | (p[11] << 24);
		char item[64];
		if (mn == mx)
			sprintf_s(item, "%u", mn);
		else
			sprintf_s(item, "%u-%u step %u", mn, mx, res);
		if (!s.empty())
			s += ", ";
		s += item;
	}
	return s;
}

bool GetRate(KUSB_HANDLE h, UCHAR clockId, UCHAR acInterface, unsigned& rate)
{
	UCHAR buf[4] = { 0 };
	UINT got = 0;
	if (!Control(h, TYPE_CLASS_INTERFACE_IN, REQ_CUR, CS_SAM_FREQ_CONTROL << 8, (USHORT)((clockId << 8) | acInterface), buf, 4, got) || got != 4)
		return false;
	rate = buf[0] | (buf[1] << 8) | (buf[2] << 16) | (buf[3] << 24);
	return true;
}

void ProbeClock(KUSB_HANDLE h, const uac2::Function& f, const uac2::Entity& clock, unsigned setRate)
{
	UCHAR ac = f.controlInterface;
	USHORT index = (USHORT)((clock.id << 8) | ac);
	printf("  clock source %u (AC interface %u):\n", clock.id, ac);

	unsigned rate = 0;
	if (GetRate(h, clock.id, ac, rate))
		printf("    current rate: %u Hz\n", rate);
	else
		printf("    current rate: GET CUR failed, error %lu\n", GetLastError());

	UCHAR head[2] = { 0 };
	UINT got = 0;
	if (Control(h, TYPE_CLASS_INTERFACE_IN, REQ_RANGE, CS_SAM_FREQ_CONTROL << 8, index, head, 2, got) && got == 2)
	{
		USHORT n = (USHORT)(head[0] | (head[1] << 8));
		std::vector<UCHAR> range(2 + 12 * n);
		if (Control(h, TYPE_CLASS_INTERFACE_IN, REQ_RANGE, CS_SAM_FREQ_CONTROL << 8, index, &range[0], (USHORT)range.size(), got))
		{
			range.resize(got);
			printf("    supported rates: %s\n", RateList(range).c_str());
		}
		else
			printf("    supported rates: GET RANGE failed, error %lu\n", GetLastError());
	}
	else
		printf("    supported rates: GET RANGE (count) failed, error %lu\n", GetLastError());

	if (setRate)
	{
		UCHAR buf[4] = { (UCHAR)setRate, (UCHAR)(setRate >> 8), (UCHAR)(setRate >> 16), (UCHAR)(setRate >> 24) };
		if (Control(h, TYPE_CLASS_INTERFACE_OUT, REQ_CUR, CS_SAM_FREQ_CONTROL << 8, index, buf, 4, got))
		{
			Sleep(50);
			unsigned now = 0;
			if (GetRate(h, clock.id, ac, now))
				printf("    set %u Hz: device now reports %u Hz%s\n", setRate, now, now == setRate ? "" : " (NOT the requested rate)");
			else
				printf("    set %u Hz: sent, but reading it back failed, error %lu\n", setRate, GetLastError());
		}
		else
			printf("    set %u Hz: SET CUR failed, error %lu\n", setRate, GetLastError());
	}
}

bool ReadDescriptors(KUSB_HANDLE h, std::vector<UCHAR>& device, std::vector<UCHAR>& config, uac2::UsbSpeed& speed)
{
	UCHAR speedByte = 0;
	UINT len = 1;
	speed = uac2::SpeedUnknown;
	if (UsbK_QueryDeviceInformation(h, DEVICE_SPEED, &len, &speedByte))
		speed = speedByte == 0x03 ? uac2::SpeedHigh : uac2::SpeedFull;

	device.resize(18);
	UINT got = 0;
	if (!UsbK_GetDescriptor(h, USB_DESCRIPTOR_TYPE_DEVICE, 0, 0, &device[0], (UINT)device.size(), &got) || got < 18)
		return false;

	UCHAR head[9];
	if (!UsbK_GetDescriptor(h, USB_DESCRIPTOR_TYPE_CONFIGURATION, 0, 0, head, sizeof(head), &got) || got < 9)
		return false;
	config.resize(head[2] | (head[3] << 8));
	if (!UsbK_GetDescriptor(h, USB_DESCRIPTOR_TYPE_CONFIGURATION, 0, 0, &config[0], (UINT)config.size(), &got))
		return false;
	config.resize(got);
	return true;
}

} // namespace

int CmdUsb(int argc, char** argv)
{
	unsigned vid = 0, pid = 0, setRate = 0;
	bool filter = false;
	const char* outPath = NULL;
	for (int i = 2; i < argc; i++)
	{
		if (!strcmp(argv[i], "--rate") && i + 1 < argc)
			setRate = strtoul(argv[++i], NULL, 10);
		else if (!strcmp(argv[i], "-o") && i + 1 < argc)
			outPath = argv[++i];
		else if (sscanf_s(argv[i], "%x:%x", &vid, &pid) == 2)
			filter = true;
		else
		{
			fputs("usage: uac2probe usb [VID:PID] [--rate HZ] [-o file]\n", stderr);
			return 2;
		}
	}

	KLST_HANDLE list = NULL;
	if (!LstK_Init(&list, KLST_FLAG_NONE))
	{
		fprintf(stderr, "cannot list libusbK devices, error %lu\n", GetLastError());
		return 1;
	}
	UINT count = 0;
	LstK_Count(list, &count);

	int shown = 0;
	KLST_DEVINFO_HANDLE info = NULL;
	LstK_MoveReset(list);
	while (LstK_MoveNext(list, &info))
	{
		if (!info->Connected)
			continue;
		if (filter && ((unsigned)info->Common.Vid != vid || (unsigned)info->Common.Pid != pid))
			continue;

		KUSB_HANDLE h = NULL;
		if (!UsbK_Init(&h, info))
		{
			fprintf(stderr, "%s: cannot open, error %lu\n", info->Common.InstanceID, GetLastError());
			continue;
		}
		std::vector<UCHAR> device, config;
		uac2::UsbSpeed speed;
		if (!ReadDescriptors(h, device, config, speed))
		{
			fprintf(stderr, "%s: cannot read descriptors, error %lu\n", info->Common.InstanceID, GetLastError());
			UsbK_Free(h);
			continue;
		}
		uac2::Configuration cfg;
		uac2::Parse(&config[0], config.size(), &device[0], speed, cfg);
		bool hasUac2 = false;
		for (size_t i = 0; i < cfg.functions.size(); i++)
			hasUac2 |= cfg.functions[i].IsUac2();
		if (!hasUac2 && !filter)
		{
			UsbK_Free(h);
			continue;
		}

		if (shown++)
			fputs("\n------------------------------------------------------------\n\n", stdout);
		printf("libusbK device %s (%s), driver %s\n", info->Common.InstanceID, info->DeviceDesc, info->Service);
		fputs(uac2::Describe(cfg).c_str(), stdout);
		if (outPath)
		{
			if (!SaveDumpFile(outPath, speed, device, config))
			{
				fprintf(stderr, "cannot write %s\n", outPath);
				UsbK_Free(h);
				LstK_Free(list);
				return 1;
			}
			fprintf(stderr, "saved %s\n", outPath);
			outPath = NULL;   // only the first match is saved
		}

		printf("\nClock requests:\n");
		for (size_t fi = 0; fi < cfg.functions.size(); fi++)
		{
			const uac2::Function& f = cfg.functions[fi];
			if (!f.IsUac2())
				continue;
			if (!UsbK_ClaimInterface(h, f.controlInterface, FALSE))
			{
				printf("  cannot claim AC interface %u, error %lu\n", f.controlInterface, GetLastError());
				continue;
			}
			for (size_t ei = 0; ei < f.entities.size(); ei++)
				if (f.entities[ei].kind == uac2::EntityClockSource)
					ProbeClock(h, f, f.entities[ei], setRate);
			UsbK_ReleaseInterface(h, f.controlInterface, FALSE);
		}
		UsbK_Free(h);
	}
	LstK_Free(list);

	if (!shown)
	{
		if (filter)
			fprintf(stderr, "device %04X:%04X is not bound to libusbK (%u libusbK devices found). Use Zadig to install libusbK on its audio interface.\n", vid, pid, count);
		else
			fprintf(stderr, "no UAC2 devices bound to libusbK (%u libusbK devices found)\n", count);
		return 1;
	}
	return 0;
}
