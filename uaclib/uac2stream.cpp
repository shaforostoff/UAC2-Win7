/*
 * Playback stream engine for UAC2 devices bound to libusbK. See uac2stream.h.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#include "uac2stream.h"

#include <stdio.h>

namespace uac2 {

namespace {

const int kFeedbackTransfers = 4;
// A stream is declared failed after this many transfers in a row failed or did not complete
// within kWaitMs: about a second, so recovery can start soon after a device stops answering.
const int kWaitMs = 250;
const int kMaxConsecutiveErrors = 4;
const int kReenumerateMs = 1500;   // after a port reset, before looking for the device again

std::string ErrorText(const char* what)
{
	char buf[256];
	sprintf_s(buf, "%s (error %lu)", what, GetLastError());
	return buf;
}

} // namespace

MmcssScope::MmcssScope(bool enable) : m_lib(NULL), m_task(NULL), m_revert(NULL)
{
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	if (!enable)
		return;
	m_lib = LoadLibraryW(L"avrt.dll");
	if (!m_lib)
		return;
	typedef HANDLE (WINAPI *SetFn)(LPCWSTR, LPDWORD);
	SetFn set = (SetFn)GetProcAddress(m_lib, "AvSetMmThreadCharacteristicsW");
	m_revert = (RevertFn)GetProcAddress(m_lib, "AvRevertMmThreadCharacteristics");
	DWORD index = 0;
	if (set)
		m_task = set(L"Pro Audio", &index);
}

MmcssScope::~MmcssScope()
{
	if (m_task && m_revert)
		m_revert(m_task);
	if (m_lib)
		FreeLibrary(m_lib);
}

PlaybackStream::PlaybackStream() : m_dev(NULL), m_render(NULL), m_context(NULL), m_started(false), m_stop(0),
	m_unitsPerSecond(8000), m_dataPeriod(1), m_packetsPerTransfer(0), m_maxFramesPerPacket(0), m_nominalPerUnit(0),
	m_perPacket(0), m_accumulator(0), m_outPool(NULL), m_fbPool(NULL), m_dataThread(NULL), m_fbThread(NULL),
	m_shiftKnown(false)
{
	InitializeCriticalSection(&m_lock);
}

PlaybackStream::~PlaybackStream()
{
	Stop();
	DeleteCriticalSection(&m_lock);
}

bool PlaybackStream::Fail(const std::string& what)
{
	m_error = what;
	return false;
}

bool PlaybackStream::Start(Device& dev, const StreamPlan& plan, unsigned rate, RenderCallback render, void* context,
	const StreamOptions& options)
{
	Stop();
	m_error.clear();
	if (!dev.IsOpen() || !plan.function || !plan.alt || !plan.data || plan.data->IsIn())
		return Fail("not a playback alt setting");
	const AltSetting& alt = *plan.alt;
	if (!alt.IsPcm() || alt.subslotSize < 2 || alt.subslotSize > 4 || alt.nrChannels == 0)
		return Fail("the alt setting is not 2-, 3- or 4-byte PCM");
	if (plan.feedbackMode == StreamPlan::FeedbackImplicit)
		return Fail("implicit feedback is not supported yet");
	if (!render)
		return Fail("no render callback");

	m_dev = &dev;
	m_plan = plan;
	m_render = render;
	m_context = context;
	m_options = options;
	if (m_options.msPerTransfer < 1)
		m_options.msPerTransfer = 1;
	if (m_options.transfers < 2)
		m_options.transfers = 2;

	m_format.rate = rate;
	m_format.channels = alt.nrChannels;
	m_format.subslotBytes = alt.subslotSize;
	m_format.bits = alt.bitResolution;

	// Timing. A packet is one service interval of the endpoint.
	bool high = dev.Speed() >= SpeedHigh;
	m_unitsPerSecond = high ? 8000 : 1000;
	int exponent = plan.data->interval >= 1 && plan.data->interval <= 16 ? plan.data->interval - 1 : 0;
	m_dataPeriod = 1u << exponent;
	unsigned unitsPerMs = m_unitsPerSecond / 1000;
	if (m_dataPeriod > unitsPerMs)
		return Fail("the data endpoint is serviced less than once per millisecond; not supported");
	m_packetsPerTransfer = (int)(unitsPerMs / m_dataPeriod) * m_options.msPerTransfer;
	m_maxFramesPerPacket = plan.data->PacketBytes() * plan.data->TransactionsPerMicroframe() / m_format.FrameBytes();
	m_nominalPerUnit = (unsigned)(((unsigned long long)rate << 16) / m_unitsPerSecond);
	unsigned nominalPerPacket = m_nominalPerUnit * m_dataPeriod;
	if ((int)(nominalPerPacket >> 16) + 1 > m_maxFramesPerPacket)
	{
		char buf[160];
		sprintf_s(buf, "%u Hz needs more than the %d frames a packet of this alt setting can hold", rate, m_maxFramesPerPacket);
		return Fail(buf);
	}
	m_perPacket = (LONG)nominalPerPacket;
	m_accumulator = 0;
	m_shiftKnown = false;

	// Device setup: idle alt setting, clock, then the streaming alt setting.
	u8 iface = alt.interfaceNumber;
	if (!dev.SetAltSetting(iface, 0))
		return Fail(dev.LastError());
	if (plan.clock)
	{
		if (!dev.SetSampleRate(*plan.function, plan.clock->id, rate))
			return Fail(dev.LastError());
		unsigned now = 0;
		if (dev.GetSampleRate(*plan.function, plan.clock->id, now) && now != rate)
		{
			char buf[128];
			sprintf_s(buf, "the device runs at %u Hz after being set to %u Hz", now, rate);
			return Fail(buf);
		}
	}
	if (!dev.SetAltSetting(iface, alt.alternateSetting))
		return Fail(dev.LastError());

	KUSB_HANDLE h = dev.Handle();
	UCHAR one = 1;
	UsbK_ResetPipe(h, plan.data->address);
	if (!UsbK_SetPipePolicy(h, plan.data->address, ISO_ALWAYS_START_ASAP, 1, &one))
		return Fail(ErrorText("cannot set ISO_ALWAYS_START_ASAP on the data endpoint"));
	if (plan.feedback)
	{
		UsbK_ResetPipe(h, plan.feedback->address);
		if (!UsbK_SetPipePolicy(h, plan.feedback->address, ISO_ALWAYS_START_ASAP, 1, &one))
			return Fail(ErrorText("cannot set ISO_ALWAYS_START_ASAP on the feedback endpoint"));
	}

	// Transfers
	int maxPacketBytes = plan.data->PacketBytes() * plan.data->TransactionsPerMicroframe();
	m_out.resize(m_options.transfers);
	if (!OvlK_Init(&m_outPool, h, m_options.transfers, KOVL_POOL_FLAG_NONE))
	{
		m_outPool = NULL;
		FreeTransfers();
		return Fail(ErrorText("cannot create the OUT overlapped pool"));
	}
	for (size_t i = 0; i < m_out.size(); i++)
	{
		m_out[i].buffer.assign(m_packetsPerTransfer * maxPacketBytes, 0);
		if (!IsoK_Init(&m_out[i].iso, m_packetsPerTransfer, 0) || !OvlK_Acquire(&m_out[i].ovl, m_outPool))
		{
			FreeTransfers();
			return Fail(ErrorText("cannot allocate OUT transfers"));
		}
	}
	if (plan.feedback)
	{
		int fbPackets = high ? 8 : 4;
		int fbBytes = plan.feedback->PacketBytes();
		m_fb.resize(kFeedbackTransfers);
		if (!OvlK_Init(&m_fbPool, h, kFeedbackTransfers, KOVL_POOL_FLAG_NONE))
		{
			m_fbPool = NULL;
			FreeTransfers();
			return Fail(ErrorText("cannot create the feedback overlapped pool"));
		}
		for (size_t i = 0; i < m_fb.size(); i++)
		{
			m_fb[i].buffer.assign(fbPackets * fbBytes, 0);
			if (!IsoK_Init(&m_fb[i].iso, fbPackets, 0) || !OvlK_Acquire(&m_fb[i].ovl, m_fbPool))
			{
				FreeTransfers();
				return Fail(ErrorText("cannot allocate feedback transfers"));
			}
			IsoK_SetPackets(m_fb[i].iso, fbBytes);
		}
	}

	EnterCriticalSection(&m_lock);
	m_stats = StreamStats();
	LeaveCriticalSection(&m_lock);

	m_stop = 0;
	m_started = true;
	if (plan.feedback)
		m_fbThread = CreateThread(NULL, 0, FeedbackThreadProc, this, 0, NULL);
	m_dataThread = CreateThread(NULL, 0, DataThreadProc, this, 0, NULL);
	if (!m_dataThread || (plan.feedback && !m_fbThread))
	{
		std::string error = ErrorText("cannot start the streaming threads");
		Stop();
		return Fail(error);
	}
	return true;
}

void PlaybackStream::Stop()
{
	if (!m_started)
		return;
	InterlockedExchange(&m_stop, 1);
	KUSB_HANDLE h = m_dev->Handle();
	UsbK_AbortPipe(h, m_plan.data->address);
	if (m_plan.feedback)
		UsbK_AbortPipe(h, m_plan.feedback->address);
	HANDLE threads[2];
	DWORD n = 0;
	if (m_dataThread)
		threads[n++] = m_dataThread;
	if (m_fbThread)
		threads[n++] = m_fbThread;
	if (n)
		WaitForMultipleObjects(n, threads, TRUE, 5000);
	if (m_dataThread)
		CloseHandle(m_dataThread);
	if (m_fbThread)
		CloseHandle(m_fbThread);
	m_dataThread = m_fbThread = NULL;
	FreeTransfers();
	m_dev->SetAltSetting(m_plan.alt->interfaceNumber, 0);
	m_started = false;
}

void PlaybackStream::FreeTransfers()
{
	std::vector<Transfer>* sets[2] = { &m_out, &m_fb };
	for (int s = 0; s < 2; s++)
	{
		for (size_t i = 0; i < sets[s]->size(); i++)
		{
			Transfer& t = (*sets[s])[i];
			if (t.ovl)
			{
				UINT len = 0;
				OvlK_WaitOrCancel(t.ovl, 0, &len);
				OvlK_Release(t.ovl);
			}
			if (t.iso)
				IsoK_Free(t.iso);
		}
		sets[s]->clear();
	}
	if (m_outPool)
		OvlK_Free(m_outPool);
	if (m_fbPool)
		OvlK_Free(m_fbPool);
	m_outPool = m_fbPool = NULL;
}

StreamStats PlaybackStream::Stats()
{
	EnterCriticalSection(&m_lock);
	StreamStats s = m_stats;
	LeaveCriticalSection(&m_lock);
	return s;
}

void PlaybackStream::ResetFeedbackRange()
{
	EnterCriticalSection(&m_lock);
	m_stats.feedbackMinHz = m_stats.feedbackMaxHz = m_stats.feedbackHz;
	LeaveCriticalSection(&m_lock);
}

void PlaybackStream::Fatal(const std::string& what)
{
	EnterCriticalSection(&m_lock);
	if (!m_stats.failed)
	{
		m_stats.failed = true;
		m_stats.error = what;
	}
	LeaveCriticalSection(&m_lock);
}

DWORD WINAPI PlaybackStream::DataThreadProc(void* self)
{
	((PlaybackStream*)self)->DataLoop();
	return 0;
}

DWORD WINAPI PlaybackStream::FeedbackThreadProc(void* self)
{
	((PlaybackStream*)self)->FeedbackLoop();
	return 0;
}

bool PlaybackStream::SubmitOut(Transfer& t)
{
	IsoK_ReUse(t.iso);
	unsigned perPacket = (unsigned)InterlockedCompareExchange(&m_perPacket, 0, 0);
	int frameBytes = m_format.FrameBytes();
	int offset = 0, frames = 0;
	for (int p = 0; p < m_packetsPerTransfer; p++)
	{
		m_accumulator += perPacket;
		int n = (int)(m_accumulator >> 16);
		m_accumulator &= 0xFFFF;
		if (n > m_maxFramesPerPacket)
			n = m_maxFramesPerPacket;
		t.iso->IsoPackets[p].Offset = offset;
		t.iso->IsoPackets[p].Length = (USHORT)(n * frameBytes);
		offset += n * frameBytes;
		frames += n;
	}
	m_render(m_context, &t.buffer[0], frames, m_format);
	OvlK_ReUse(t.ovl);
	if (!UsbK_IsoWritePipe(m_dev->Handle(), m_plan.data->address, &t.buffer[0], offset, (LPOVERLAPPED)t.ovl, t.iso))
	{
		DWORD e = GetLastError();
		if (e != ERROR_IO_PENDING)
			return false;
	}
	EnterCriticalSection(&m_lock);
	m_stats.frames += frames;
	LeaveCriticalSection(&m_lock);
	return true;
}

void PlaybackStream::DataLoop()
{
	MmcssScope mmcss(m_options.mmcss);
	int n = (int)m_out.size();
	for (int i = 0; i < n; i++)
	{
		if (!SubmitOut(m_out[i]))
		{
			Fatal(ErrorText("cannot submit an OUT transfer"));
			return;
		}
	}

	int index = 0, consecutiveErrors = 0;
	while (!m_stop)
	{
		Transfer& t = m_out[index];
		UINT transferred = 0;
		BOOL ok = OvlK_WaitOrCancel(t.ovl, kWaitMs, &transferred);
		if (m_stop)
			break;
		int packetErrors = 0;
		if (ok)
		{
			consecutiveErrors = 0;
			for (int p = 0; p < m_packetsPerTransfer; p++)
				if (t.iso->IsoPackets[p].Status != 0)
					packetErrors++;
		}
		// If the newest queued transfer has finished as well, the queue ran empty.
		bool drained = OvlK_IsComplete(m_out[(index + n - 1) % n].ovl) != FALSE;

		EnterCriticalSection(&m_lock);
		if (ok)
		{
			m_stats.transfers++;
			m_stats.packets += m_packetsPerTransfer;
			m_stats.packetErrors += packetErrors;
		}
		else
			m_stats.transferErrors++;
		if (drained)
			m_stats.underruns++;
		LeaveCriticalSection(&m_lock);

		if (!ok && ++consecutiveErrors >= kMaxConsecutiveErrors)
		{
			Fatal(ErrorText("OUT transfers keep failing; the device may be gone"));
			return;
		}
		if (!SubmitOut(t))
		{
			Fatal(ErrorText("cannot submit an OUT transfer"));
			return;
		}
		index = (index + 1) % n;
	}
}

bool PlaybackStream::SubmitFeedback(Transfer& t)
{
	IsoK_ReUse(t.iso);
	OvlK_ReUse(t.ovl);
	if (!UsbK_IsoReadPipe(m_dev->Handle(), m_plan.feedback->address, &t.buffer[0], (UINT)t.buffer.size(), (LPOVERLAPPED)t.ovl, t.iso))
	{
		DWORD e = GetLastError();
		if (e != ERROR_IO_PENDING)
			return false;
	}
	return true;
}

void PlaybackStream::TakeFeedback(const UCHAR* p, int length)
{
	// UAC2 / USB 2.0 5.12.4.2: high speed sends frames per microframe as 16.16 in 4 bytes,
	// full speed frames per frame as 10.14 in 3 bytes. Some devices send other layouts;
	// like Linux, find the shift that brings the first value near the nominal rate and keep it.
	unsigned raw;
	if (length >= 4)
		raw = p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned)p[3] << 24);
	else
		raw = (p[0] | (p[1] << 8) | (p[2] << 16)) << 2;
	unsigned nominal = m_nominalPerUnit;
	unsigned tolerance = nominal / 8;

	EnterCriticalSection(&m_lock);
	if (!m_shiftKnown)
	{
		static const int kShifts[] = { 0, -1, 1, -2, 2, -3, 3, -4, 4 };
		for (int i = 0; i < 9; i++)
		{
			int s = kShifts[i];
			unsigned long long v = s >= 0 ? ((unsigned long long)raw << s) : (raw >> -s);
			if (v + tolerance >= nominal && v <= (unsigned long long)nominal + tolerance)
			{
				m_shiftKnown = true;
				m_stats.feedbackShift = s;
				break;
			}
		}
	}
	bool accepted = false;
	unsigned value = 0;
	if (m_shiftKnown)
	{
		int s = m_stats.feedbackShift;
		unsigned long long v = s >= 0 ? ((unsigned long long)raw << s) : (raw >> -s);
		if (v + tolerance >= nominal && v <= (unsigned long long)nominal + tolerance)
		{
			accepted = true;
			value = (unsigned)v;
		}
	}
	if (accepted)
	{
		m_stats.feedbackValues++;
		double hz = value / 65536.0 * m_unitsPerSecond;
		m_stats.feedbackHz = hz;
		if (m_stats.feedbackMinHz == 0 || hz < m_stats.feedbackMinHz)
			m_stats.feedbackMinHz = hz;
		if (hz > m_stats.feedbackMaxHz)
			m_stats.feedbackMaxHz = hz;
		InterlockedExchange(&m_perPacket, (LONG)(value * m_dataPeriod));
	}
	else
		m_stats.feedbackRejected++;
	LeaveCriticalSection(&m_lock);
}

void PlaybackStream::FeedbackLoop()
{
	MmcssScope mmcss(m_options.mmcss);
	int n = (int)m_fb.size();
	for (int i = 0; i < n; i++)
	{
		if (!SubmitFeedback(m_fb[i]))
		{
			Fatal(ErrorText("cannot submit a feedback transfer"));
			return;
		}
	}
	int index = 0, consecutiveErrors = 0;
	while (!m_stop)
	{
		Transfer& t = m_fb[index];
		UINT transferred = 0;
		BOOL ok = OvlK_WaitOrCancel(t.ovl, kWaitMs, &transferred);
		if (m_stop)
			break;
		if (ok)
		{
			consecutiveErrors = 0;
			// The packets of a longer polling interval can come back empty; use the last one with a value.
			const UCHAR* last = NULL;
			int lastLength = 0;
			for (int p = 0; p < t.iso->NumberOfPackets; p++)
			{
				const KISO_PACKET& pk = t.iso->IsoPackets[p];
				if (pk.Status == 0 && pk.Length >= 3 && pk.Offset + pk.Length <= t.buffer.size())
				{
					last = &t.buffer[pk.Offset];
					lastLength = pk.Length;
				}
			}
			if (last)
				TakeFeedback(last, lastLength);
		}
		else if (++consecutiveErrors >= kMaxConsecutiveErrors)
		{
			Fatal(ErrorText("feedback transfers keep failing; the device may be gone"));
			return;
		}
		if (!SubmitFeedback(t))
		{
			Fatal(ErrorText("cannot submit a feedback transfer"));
			return;
		}
		index = (index + 1) % n;
	}
}

bool RecoverPlayback(Device& dev, PlaybackStream& stream, StreamPlan& plan, const PlaybackFormat& want,
	RenderCallback render, void* context, const StreamOptions& options, int attempt,
	std::string& what, bool& formatChanged)
{
	formatChanged = false;
	stream.Stop();
	if (attempt == 0 && plan.alt && dev.IsOpen())
	{
		if (stream.Start(dev, plan, want.rate, render, context, options))
		{
			what = "restarted the stream";
			return true;
		}
		what = "restarting the stream failed: " + stream.LastError();
		return false;
	}

	std::string step;
	if (attempt <= 1 && dev.IsOpen())
	{
		// A failed reset usually means the device is already gone: no point waiting for it.
		bool reset = dev.ResetPort();
		step = reset ? "reset the USB port, " : "port reset failed (" + dev.LastError() + "), ";
		plan = StreamPlan();
		dev.Close();
		if (reset)
			Sleep(kReenumerateMs);
	}
	plan = StreamPlan();
	if (!dev.Reopen())
	{
		what = step + "device not back yet: " + dev.LastError();
		return false;
	}
	StreamPlan p;
	if (!ChoosePlayback(dev.Config(), want.bits, p, want.rate))
	{
		what = step + "reopened, but no alt setting carries the stream any more";
		formatChanged = true;
		return false;
	}
	if (p.alt->nrChannels != want.channels || p.alt->subslotSize != want.subslotBytes)
	{
		char buf[160];
		sprintf_s(buf, "reopened, but the format changed: %u ch in %u-byte slots, was %d ch in %d-byte slots",
			p.alt->nrChannels, p.alt->subslotSize, want.channels, want.subslotBytes);
		what = step + buf;
		formatChanged = true;
		return false;
	}
	if (!stream.Start(dev, p, want.rate, render, context, options))
	{
		what = step + "reopened, but streaming failed: " + stream.LastError();
		return false;
	}
	plan = p;
	what = step + "reopened the device and restarted the stream";
	return true;
}

} // namespace uac2
