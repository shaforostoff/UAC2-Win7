/*
 * A UAC2 device opened through libusbK: its descriptors, parsed with
 * uac2desc, plus the clock and interface requests the streaming code needs.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#pragma once
#ifndef __UAC2DEVICE_H__
#define __UAC2DEVICE_H__

#include <windows.h>
#include <libusbk.h>

#include <string>
#include <vector>

#include "uac2desc.h"

namespace uac2 {

struct DeviceInfo {
	std::string instanceId;
	std::string description;
	std::string service;      // the driver: libusbK, WinUSB, ...
	unsigned vid;
	unsigned pid;
	DeviceInfo() : vid(0), pid(0) {}
};

struct RateRange {
	unsigned min, max, step;
};

class Device
{
public:
	Device();
	~Device();

	// Connected devices bound to libusbK (or another driver libusbK can open), optionally filtered by VID/PID.
	static std::vector<DeviceInfo> List(unsigned vid = 0, unsigned pid = 0);

	// Opens one device by its instance ID and reads its descriptors.
	bool Open(const std::string& instanceId);
	// Opens the first connected device with a UAC2 function, optionally filtered by VID/PID.
	bool Open(unsigned vid, unsigned pid);
	void Close();
	bool IsOpen() const { return m_handle != NULL; }

	KUSB_HANDLE Handle() const { return m_handle; }
	const DeviceInfo& Info() const { return m_info; }
	const Configuration& Config() const { return m_cfg; }
	UsbSpeed Speed() const { return m_cfg.speed; }
	bool HasUac2() const;
	const std::vector<u8>& RawDeviceDescriptor() const { return m_device; }
	const std::vector<u8>& RawConfigDescriptor() const { return m_config; }

	// Clock source requests (UAC2 sampling frequency control). The AC interface is claimed as needed.
	bool GetSampleRate(const Function& f, u8 clockId, unsigned& hz);
	bool GetSampleRates(const Function& f, u8 clockId, std::vector<RateRange>& ranges);
	bool SetSampleRate(const Function& f, u8 clockId, unsigned hz);

	// Cycles the device's USB port: it drops off the bus and enumerates again, as if replugged.
	// The handle is useless afterwards; Close, then Reopen.
	bool ResetPort();
	// Opens again the device last opened, by its VID:PID, so it is found after a port reset or a
	// replug into another port. The configuration is parsed afresh: plans into the old one are stale.
	bool Reopen();

	// Interfaces stay claimed until Release or Close.
	bool Claim(u8 interfaceNumber);
	void Release(u8 interfaceNumber);
	bool SetAltSetting(u8 interfaceNumber, u8 alt);

	// The last error, as text, of whichever call above failed.
	const std::string& LastError() const { return m_error; }

private:
	KUSB_HANDLE m_handle;
	DeviceInfo m_info;
	unsigned m_lastVid, m_lastPid;   // kept across Close, for Reopen
	Configuration m_cfg;
	std::vector<u8> m_device;
	std::vector<u8> m_config;
	std::vector<u8> m_claimed;
	std::string m_error;

	bool OpenInfo(KLST_DEVINFO_HANDLE info);
	bool ReadDescriptors();
	bool ClockRequest(bool in, u8 request, const Function& f, u8 clockId, u8* buf, u16 len, unsigned& transferred);
	bool Fail(const char* what);
	Device(const Device&);
	Device& operator=(const Device&);
};

} // namespace uac2

#endif // __UAC2DEVICE_H__
