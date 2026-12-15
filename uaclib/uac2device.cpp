/*
 * A UAC2 device opened through libusbK. See uac2device.h.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#include "uac2device.h"

#include <stdio.h>
#include <algorithm>

namespace uac2 {

namespace {

// UAC2 class-specific requests (UAC2 spec A.14) and the clock source frequency control (A.17.1)
const UCHAR REQ_CUR = 0x01;
const UCHAR REQ_RANGE = 0x02;
const UCHAR CS_SAM_FREQ_CONTROL = 0x01;
const UCHAR TYPE_CLASS_INTERFACE_IN = 0xA1;
const UCHAR TYPE_CLASS_INTERFACE_OUT = 0x21;

unsigned Le32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24); }

} // namespace

Device::Device() : m_handle(NULL), m_lastVid(0), m_lastPid(0) {}

Device::~Device()
{
	Close();
}

std::vector<DeviceInfo> Device::List(unsigned vid, unsigned pid)
{
	std::vector<DeviceInfo> result;
	KLST_HANDLE list = NULL;
	if (!LstK_Init(&list, KLST_FLAG_NONE))
		return result;
	KLST_DEVINFO_HANDLE info = NULL;
	LstK_MoveReset(list);
	while (LstK_MoveNext(list, &info))
	{
		if (!info->Connected)
			continue;
		if ((vid || pid) && ((unsigned)info->Common.Vid != vid || (unsigned)info->Common.Pid != pid))
			continue;
		DeviceInfo d;
		d.instanceId = info->Common.InstanceID;
		d.description = info->DeviceDesc;
		d.service = info->Service;
		d.vid = info->Common.Vid;
		d.pid = info->Common.Pid;
		result.push_back(d);
	}
	LstK_Free(list);
	return result;
}

bool Device::Open(const std::string& instanceId)
{
	Close();
	KLST_HANDLE list = NULL;
	if (!LstK_Init(&list, KLST_FLAG_NONE))
		return Fail("cannot list libusbK devices");
	KLST_DEVINFO_HANDLE info = NULL;
	bool found = false, ok = false;
	LstK_MoveReset(list);
	while (LstK_MoveNext(list, &info))
	{
		if (info->Connected && instanceId == info->Common.InstanceID)
		{
			found = true;
			ok = OpenInfo(info);
			break;
		}
	}
	LstK_Free(list);
	if (!found)
		m_error = "device " + instanceId + " is not connected or not bound to libusbK";
	return ok;
}

bool Device::Open(unsigned vid, unsigned pid)
{
	std::vector<DeviceInfo> devices = List(vid, pid);
	for (size_t i = 0; i < devices.size(); i++)
	{
		if (Open(devices[i].instanceId) && HasUac2())
			return true;
		Close();
	}
	char buf[160];
	if (vid || pid)
		sprintf_s(buf, "no UAC2 device %04X:%04X is bound to libusbK", vid, pid);
	else
		sprintf_s(buf, "no UAC2 device is bound to libusbK");
	m_error = buf;
	return false;
}

bool Device::OpenInfo(KLST_DEVINFO_HANDLE info)
{
	if (!UsbK_Init(&m_handle, info))
	{
		m_handle = NULL;
		return Fail("cannot open the device");
	}
	m_info.instanceId = info->Common.InstanceID;
	m_info.description = info->DeviceDesc;
	m_info.service = info->Service;
	m_info.vid = info->Common.Vid;
	m_info.pid = info->Common.Pid;
	m_lastVid = m_info.vid;
	m_lastPid = m_info.pid;
	if (!ReadDescriptors())
	{
		std::string error = m_error;
		Close();
		m_error = error;
		return false;
	}
	return true;
}

bool Device::ReadDescriptors()
{
	UCHAR speedByte = 0;
	UINT len = 1;
	UsbSpeed speed = SpeedUnknown;
	if (UsbK_QueryDeviceInformation(m_handle, DEVICE_SPEED, &len, &speedByte))
		speed = speedByte == 0x03 ? SpeedHigh : SpeedFull;

	m_device.assign(18, 0);
	UINT got = 0;
	if (!UsbK_GetDescriptor(m_handle, USB_DESCRIPTOR_TYPE_DEVICE, 0, 0, &m_device[0], (UINT)m_device.size(), &got) || got < 18)
		return Fail("cannot read the device descriptor");

	UCHAR head[9];
	if (!UsbK_GetDescriptor(m_handle, USB_DESCRIPTOR_TYPE_CONFIGURATION, 0, 0, head, sizeof(head), &got) || got < 9)
		return Fail("cannot read the configuration descriptor");
	m_config.assign(head[2] | (head[3] << 8), 0);
	if (!UsbK_GetDescriptor(m_handle, USB_DESCRIPTOR_TYPE_CONFIGURATION, 0, 0, &m_config[0], (UINT)m_config.size(), &got))
		return Fail("cannot read the configuration descriptor");
	m_config.resize(got);

	Parse(&m_config[0], m_config.size(), &m_device[0], speed, m_cfg);
	return true;
}

void Device::Close()
{
	if (m_handle)
	{
		for (size_t i = 0; i < m_claimed.size(); i++)
			UsbK_ReleaseInterface(m_handle, m_claimed[i], FALSE);
		UsbK_Free(m_handle);
	}
	m_handle = NULL;
	m_claimed.clear();
	m_info = DeviceInfo();
	m_cfg = Configuration();
	m_device.clear();
	m_config.clear();
}

bool Device::ResetPort()
{
	if (!m_handle)
	{
		m_error = "the device is not open";
		return false;
	}
	if (!UsbK_ResetDevice(m_handle))
		return Fail("cannot reset the USB port");
	return true;
}

bool Device::Reopen()
{
	if (!m_lastVid && !m_lastPid)
	{
		m_error = "no device was opened before";
		return false;
	}
	unsigned vid = m_lastVid, pid = m_lastPid;
	Close();
	return Open(vid, pid);
}

bool Device::HasUac2() const
{
	for (size_t i = 0; i < m_cfg.functions.size(); i++)
		if (m_cfg.functions[i].IsUac2())
			return true;
	return false;
}

bool Device::Claim(u8 interfaceNumber)
{
	if (std::find(m_claimed.begin(), m_claimed.end(), interfaceNumber) != m_claimed.end())
		return true;
	if (!UsbK_ClaimInterface(m_handle, interfaceNumber, FALSE))
	{
		char what[64];
		sprintf_s(what, "cannot claim interface %u", interfaceNumber);
		return Fail(what);
	}
	m_claimed.push_back(interfaceNumber);
	return true;
}

void Device::Release(u8 interfaceNumber)
{
	std::vector<u8>::iterator it = std::find(m_claimed.begin(), m_claimed.end(), interfaceNumber);
	if (it == m_claimed.end())
		return;
	UsbK_ReleaseInterface(m_handle, interfaceNumber, FALSE);
	m_claimed.erase(it);
}

bool Device::SetAltSetting(u8 interfaceNumber, u8 alt)
{
	if (!Claim(interfaceNumber))
		return false;
	if (!UsbK_SetAltInterface(m_handle, interfaceNumber, FALSE, alt))
	{
		char what[80];
		sprintf_s(what, "cannot select interface %u alt setting %u", interfaceNumber, alt);
		return Fail(what);
	}
	return true;
}

bool Device::ClockRequest(bool in, u8 request, const Function& f, u8 clockId, u8* buf, u16 len, unsigned& transferred)
{
	if (!Claim(f.controlInterface))
		return false;
	WINUSB_SETUP_PACKET pkt;
	pkt.RequestType = in ? TYPE_CLASS_INTERFACE_IN : TYPE_CLASS_INTERFACE_OUT;
	pkt.Request = request;
	pkt.Value = CS_SAM_FREQ_CONTROL << 8;
	pkt.Index = (USHORT)((clockId << 8) | f.controlInterface);
	pkt.Length = len;
	UINT got = 0;
	BOOL ok = UsbK_ControlTransfer(m_handle, pkt, buf, len, &got, NULL);
	transferred = got;
	return ok != FALSE;
}

bool Device::GetSampleRate(const Function& f, u8 clockId, unsigned& hz)
{
	u8 buf[4] = { 0 };
	unsigned got = 0;
	if (!ClockRequest(true, REQ_CUR, f, clockId, buf, 4, got))
		return Fail("GET CUR sampling frequency failed");
	if (got != 4)
	{
		m_error = "GET CUR sampling frequency returned a short answer";
		return false;
	}
	hz = Le32(buf);
	return true;
}

bool Device::GetSampleRates(const Function& f, u8 clockId, std::vector<RateRange>& ranges)
{
	ranges.clear();
	u8 head[2] = { 0 };
	unsigned got = 0;
	if (!ClockRequest(true, REQ_RANGE, f, clockId, head, 2, got) || got != 2)
		return Fail("GET RANGE sampling frequency (count) failed");
	unsigned n = head[0] | (head[1] << 8);
	std::vector<u8> buf(2 + 12 * n);
	if (!ClockRequest(true, REQ_RANGE, f, clockId, &buf[0], (u16)buf.size(), got))
		return Fail("GET RANGE sampling frequency failed");
	for (unsigned i = 0; i < n && 2 + 12 * (i + 1) <= got; i++)
	{
		RateRange r;
		r.min = Le32(&buf[2 + 12 * i]);
		r.max = Le32(&buf[2 + 12 * i + 4]);
		r.step = Le32(&buf[2 + 12 * i + 8]);
		ranges.push_back(r);
	}
	return true;
}

bool Device::SetSampleRate(const Function& f, u8 clockId, unsigned hz)
{
	u8 buf[4] = { (u8)hz, (u8)(hz >> 8), (u8)(hz >> 16), (u8)(hz >> 24) };
	unsigned got = 0;
	if (!ClockRequest(false, REQ_CUR, f, clockId, buf, 4, got))
		return Fail("SET CUR sampling frequency failed");
	return true;
}

bool Device::Fail(const char* what)
{
	char buf[256];
	sprintf_s(buf, "%s (error %lu)", what, GetLastError());
	m_error = buf;
	return false;
}

} // namespace uac2
