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
#include "uac2device.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

int CmdUsb(int argc, char** argv);
bool SaveDumpFile(const char* path, uac2::UsbSpeed speed, const std::vector<unsigned char>& device,
	const std::vector<unsigned char>& config);   // uac2probe.cpp

namespace {

std::string RateList(const std::vector<uac2::RateRange>& ranges)
{
	std::string s;
	for (size_t i = 0; i < ranges.size(); i++)
	{
		char item[64];
		if (ranges[i].min == ranges[i].max)
			sprintf_s(item, "%u", ranges[i].min);
		else
			sprintf_s(item, "%u-%u step %u", ranges[i].min, ranges[i].max, ranges[i].step);
		if (!s.empty())
			s += ", ";
		s += item;
	}
	return s.empty() ? "(none)" : s;
}

void ProbeClock(uac2::Device& dev, const uac2::Function& f, const uac2::Entity& clock, unsigned setRate)
{
	printf("  clock source %u (AC interface %u):\n", clock.id, f.controlInterface);

	unsigned rate = 0;
	if (dev.GetSampleRate(f, clock.id, rate))
		printf("    current rate: %u Hz\n", rate);
	else
		printf("    current rate: %s\n", dev.LastError().c_str());

	std::vector<uac2::RateRange> ranges;
	if (dev.GetSampleRates(f, clock.id, ranges))
		printf("    supported rates: %s\n", RateList(ranges).c_str());
	else
		printf("    supported rates: %s\n", dev.LastError().c_str());

	if (setRate)
	{
		if (!dev.SetSampleRate(f, clock.id, setRate))
			printf("    set %u Hz: %s\n", setRate, dev.LastError().c_str());
		else
		{
			Sleep(50);
			unsigned now = 0;
			if (dev.GetSampleRate(f, clock.id, now))
				printf("    set %u Hz: device now reports %u Hz%s\n", setRate, now, now == setRate ? "" : " (NOT the requested rate)");
			else
				printf("    set %u Hz: sent, but reading it back failed: %s\n", setRate, dev.LastError().c_str());
		}
	}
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

	std::vector<uac2::DeviceInfo> devices = uac2::Device::List(vid, pid);
	int shown = 0;
	for (size_t di = 0; di < devices.size(); di++)
	{
		uac2::Device dev;
		if (!dev.Open(devices[di].instanceId))
		{
			fprintf(stderr, "%s: %s\n", devices[di].instanceId.c_str(), dev.LastError().c_str());
			continue;
		}
		if (!dev.HasUac2() && !filter)
			continue;

		const uac2::Configuration& cfg = dev.Config();
		if (shown++)
			fputs("\n------------------------------------------------------------\n\n", stdout);
		printf("libusbK device %s (%s), driver %s\n", dev.Info().instanceId.c_str(), dev.Info().description.c_str(), dev.Info().service.c_str());
		fputs(uac2::Describe(cfg).c_str(), stdout);
		if (outPath)
		{
			if (!SaveDumpFile(outPath, dev.Speed(), dev.RawDeviceDescriptor(), dev.RawConfigDescriptor()))
			{
				fprintf(stderr, "cannot write %s\n", outPath);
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
			for (size_t ei = 0; ei < f.entities.size(); ei++)
				if (f.entities[ei].kind == uac2::EntityClockSource)
					ProbeClock(dev, f, f.entities[ei], setRate);
		}
	}

	if (!shown)
	{
		if (filter)
			fprintf(stderr, "device %04X:%04X is not bound to libusbK (%u libusbK devices found). Use Zadig to install libusbK on its audio interface.\n",
				vid, pid, (unsigned)uac2::Device::List().size());
		else
			fprintf(stderr, "no UAC2 devices bound to libusbK (%u libusbK devices found)\n", (unsigned)uac2::Device::List().size());
		return 1;
	}
	return 0;
}
