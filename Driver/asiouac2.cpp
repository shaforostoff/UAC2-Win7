/*!
#
# Win-Widget. Windows related software for Audio-Widget/SDR-Widget (http://code.google.com/p/sdr-widget/)
# Copyright (C) 2012 Nikolay Kovbasa
#
# Permission to copy, use, modify, sell and distribute this software
# is granted provided this copyright notice appears in all copies.
# This software is provided "as is" without express or implied
# warranty, and with no claim as to its suitability for any purpose.
#
#----------------------------------------------------------------------------
# Contact: nikkov@gmail.com
#----------------------------------------------------------------------------
*/
// Based on samples from ASIO SDK
/*
	Steinberg Audio Stream I/O API
	(c) 1996, Steinberg Soft- und Hardware GmbH
	charlie (May 1996)
*/
// 2026: rebuilt on the uac2 stream engine. Two threads meet in a ring of
// interleaved frames: the engine's streaming thread takes frames out of it
// for each USB transfer, and the driver's ASIO thread calls the host's
// bufferSwitch whenever the ring has room for a block and copies the block
// in. A slow host callback then delays the ring, not the USB queue.

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <algorithm>
#include <string>
#include "asiouac2.h"

#include "mmsystem.h"

namespace {

const long kMinBlock = 64;
const long kMaxBlock = 4096;
const int kStatsLogMs = 10000;
const DWORD kRecoverGiveUpMs = 30000;   // then the host is asked to reset the driver
// Reliability over latency: the ring holds this much more than it strictly needs, so a host that
// is late with a buffer (Windows does stall threads for several ms) does not cause a gap.
const int kRingSlackMs = 20;
const double kPreferredBufferSeconds = 0.024;   // the largest power of two up to this

} // namespace

//------------------------------------------------------------------------------------------

// extern
void getNanoSeconds(ASIOTimeStamp *time);

static const double twoRaisedTo32 = 4294967296.;
static const double twoRaisedTo32Reciprocal = 1. / twoRaisedTo32;

//------------------------------------------------------------------------------------------
// COM

// Hosts show this name, and most of them already say it is an ASIO driver ("ASIO : ..." in foobar2000).
const char driverDescriptionLong[] = "USB Audio Class 2";
// Names older versions registered under SOFTWARE\ASIO: removed so an upgrade doesn't list the driver twice.
static const char* const oldDriverNames[] = { "ASIO USB Audio Class 2 Driver" };
const char driverDescriptionShort[] = "ASIO UAC2";

// class id
// {CCB9056B-7B74-4677-8BDE-65E42ADB7A6A}
CLSID IID_ASIO_DRIVER = { 0xccb9056b, 0x7b74, 0x4677, { 0x8b, 0xde, 0x65, 0xe4, 0x2a, 0xdb, 0x7a, 0x6a } };

CFactoryTemplate g_Templates[1] = {
    {L"ASIOUAC2", &IID_ASIO_DRIVER, AsioUAC2::CreateInstance}
};
int g_cTemplates = sizeof(g_Templates) / sizeof(g_Templates[0]);

CUnknown* AsioUAC2::CreateInstance (LPUNKNOWN pUnk, HRESULT *phr)
{
	return (CUnknown*)new AsioUAC2 (pUnk,phr);
};

STDMETHODIMP AsioUAC2::NonDelegatingQueryInterface (REFIID riid, void ** ppv)
{
	if (riid == IID_ASIO_DRIVER)
	{
		return GetInterface (this, ppv);
	}
	return CUnknown::NonDelegatingQueryInterface (riid, ppv);
}

// ++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++
//		Register ASIO Driver
// ++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++
// Our own registration, not the ASIO SDK's register.cpp: that one frees a key name twice when it
// removes an existing registration (findAllSubKeys hands deleteRegPath a name it has already
// deleted), which crashes regsvr32 with heap corruption whenever the driver is registered again
// from another folder, and on unregistering. It also showed a message box on failure, which
// hangs a silent install. 32-bit Windows' registry redirection puts the 32-bit driver's keys
// under Wow6432Node on 64-bit Windows by itself.

static std::string ClsidString()
{
	WCHAR w[40];
	char a[40];
	StringFromGUID2(IID_ASIO_DRIVER, w, 40);
	WideCharToMultiByte(CP_ACP, 0, w, -1, a, sizeof(a), NULL, NULL);
	return a;
}

static LONG SetRegString(HKEY root, const std::string& path, const char* name, const std::string& value)
{
	HKEY key;
	LONG rc = RegCreateKeyExA(root, path.c_str(), 0, NULL, 0, KEY_WRITE, NULL, &key, NULL);
	if (rc != ERROR_SUCCESS)
		return rc;
	rc = RegSetValueExA(key, name, 0, REG_SZ, (const BYTE*)value.c_str(), (DWORD)value.size() + 1);
	RegCloseKey(key);
	return rc;
}

static LONG DeleteRegTree(HKEY root, const std::string& path)
{
	LONG rc = RegDeleteTreeA(root, path.c_str());
	if (rc == ERROR_SUCCESS)
		rc = RegDeleteKeyA(root, path.c_str());
	return rc == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : rc;
}

//
// Server registration, called on REGSVR32.EXE "the dllname.dll"
//
HRESULT _stdcall DllRegisterServer()
{
	HMODULE self = NULL;
	char path[MAX_PATH];
	if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			(LPCSTR)&DllRegisterServer, &self)
		|| !GetModuleFileNameA(self, path, sizeof(path)))
		return HRESULT_FROM_WIN32(GetLastError());

	const std::string clsid = ClsidString();
	const std::string clsidKey = "CLSID\\" + clsid;
	const std::string asioKey = std::string("SOFTWARE\\ASIO\\") + driverDescriptionLong;
	DeleteRegTree(HKEY_CLASSES_ROOT, clsidKey);   // whatever an older registration left there
	for (const char* old : oldDriverNames)
		DeleteRegTree(HKEY_LOCAL_MACHINE, std::string("SOFTWARE\\ASIO\\") + old);
	LONG rc;
	if ((rc = SetRegString(HKEY_CLASSES_ROOT, clsidKey, NULL, driverDescriptionLong)) != ERROR_SUCCESS
		|| (rc = SetRegString(HKEY_CLASSES_ROOT, clsidKey + "\\InprocServer32", NULL, path)) != ERROR_SUCCESS
		|| (rc = SetRegString(HKEY_CLASSES_ROOT, clsidKey + "\\InprocServer32", "ThreadingModel", "Apartment")) != ERROR_SUCCESS
		|| (rc = SetRegString(HKEY_LOCAL_MACHINE, asioKey, "CLSID", clsid)) != ERROR_SUCCESS
		|| (rc = SetRegString(HKEY_LOCAL_MACHINE, asioKey, "Description", driverDescriptionLong)) != ERROR_SUCCESS)
		return HRESULT_FROM_WIN32(rc);
	return S_OK;
}

//
// Server unregistration
//
HRESULT _stdcall DllUnregisterServer()
{
	for (const char* old : oldDriverNames)
		DeleteRegTree(HKEY_LOCAL_MACHINE, std::string("SOFTWARE\\ASIO\\") + old);
	LONG rc1 = DeleteRegTree(HKEY_LOCAL_MACHINE, std::string("SOFTWARE\\ASIO\\") + driverDescriptionLong);
	LONG rc2 = DeleteRegTree(HKEY_CLASSES_ROOT, "CLSID\\" + ClsidString());
	if (rc1 != ERROR_SUCCESS)
		return HRESULT_FROM_WIN32(rc1);
	return rc2 == ERROR_SUCCESS ? S_OK : HRESULT_FROM_WIN32(rc2);
}

//------------------------------------------------------------------------------------------
AsioUAC2::AsioUAC2 (LPUNKNOWN pUnk, HRESULT *phr)
	: CUnknown("ASIOUAC2", pUnk, phr), m_preferredBits(32), m_initialized(false), callbacks(NULL),
	samplePosition(0), sampleRate(44100), m_numOutputs(0), m_sampleBytes(0), blockFrames(512), toggle(0),
	timeInfoMode(false), tcRead(false), m_buffersCreated(false), m_started(false),
	m_asioThread(NULL), m_asioThreadId(0), m_wake(NULL), m_threadStop(0), m_primed(0), m_ringUnderruns(0),
	m_resetRequested(0), m_recoveries(0), m_lastStatsLog(0)
{
	InitializeCriticalSection(&m_logLock);
	InitializeCriticalSection(&m_devLock);
	memset(&asioTime, 0, sizeof(asioTime));
	theSystemTime.lo = theSystemTime.hi = 0;
	errorMessage[0] = 0;
	m_wake = CreateEvent(NULL, FALSE, FALSE, NULL);
}

//------------------------------------------------------------------------------------------
AsioUAC2::~AsioUAC2 ()
{
	stop ();
	disposeBuffers ();
	if (m_initialized)
		Log("driver closed");
	m_dev.Close();
	if (m_wake)
		CloseHandle(m_wake);
	DeleteCriticalSection(&m_devLock);
	DeleteCriticalSection(&m_logLock);
}

//------------------------------------------------------------------------------------------
// Key events go to %TEMP%\asiouac2.log (and the debugger), so a host session can be checked afterwards.
void AsioUAC2::Log(const char* format, ...)
{
	char line[512];
	SYSTEMTIME st;
	GetLocalTime(&st);
	int n = sprintf_s(line, "%04d-%02d-%02d %02d:%02d:%02d.%03d [%lu] ", st.wYear, st.wMonth, st.wDay,
		st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
	va_list args;
	va_start(args, format);
	vsnprintf_s(line + n, sizeof(line) - n - 2, _TRUNCATE, format, args);
	va_end(args);
	strcat_s(line, "\n");
	OutputDebugStringA(line);

	char path[MAX_PATH];
	DWORD len = GetTempPathA(MAX_PATH, path);
	if (!len || len > MAX_PATH - 16)
		return;
	strcat_s(path, "asiouac2.log");
	EnterCriticalSection(&m_logLock);
	FILE* f = NULL;
	if (!fopen_s(&f, path, "a") && f)
	{
		// keep the log small: start over past 1 MB
		fseek(f, 0, SEEK_END);
		if (ftell(f) > 1024 * 1024)
		{
			fclose(f);
			f = NULL;
			fopen_s(&f, path, "w");
		}
		if (f)
		{
			fputs(line, f);
			fclose(f);
		}
	}
	LeaveCriticalSection(&m_logLock);
}

void AsioUAC2::SetError(const char* format, ...)
{
	va_list args;
	va_start(args, format);
	vsnprintf_s(errorMessage, sizeof(errorMessage), _TRUNCATE, format, args);
	va_end(args);
	Log("error: %s", errorMessage);
}

//------------------------------------------------------------------------------------------
void AsioUAC2::getDriverName (char *name)
{
	strcpy (name, driverDescriptionLong);
}

//------------------------------------------------------------------------------------------
ASIOInt32 AsioUAC2::getDriverVersion ()
{
	return DRIVER_VERSION;
}

//------------------------------------------------------------------------------------------
void AsioUAC2::getErrorMessage (char *string)
{
	strcpy (string, errorMessage);
}

//------------------------------------------------------------------------------------------
// The ring holds two host buffers plus room for one USB transfer. The host is asked for a buffer
// as soon as one is free, and a transfer takes its frames all at once, so this leaves the host a
// whole buffer period to fill each buffer, as ASIO promises. On top of that, kRingSlackMs of
// buffers, so a late host is covered too.
long AsioUAC2::RingBlocks() const
{
	uac2::StreamOptions o;
	long transferFrames = (long)(sampleRate * o.msPerTransfer / 1000.0 + 1);
	long slackFrames = (long)(sampleRate * kRingSlackMs / 1000.0);
	return 2 + (transferFrames + blockFrames - 1) / blockFrames + (slackFrames + blockFrames - 1) / blockFrames;
}

bool AsioUAC2::RateSupported(unsigned hz) const
{
	if (m_ranges.empty())
		return hz == 44100 || hz == 48000;   // the clock did not say; assume the two basic rates
	for (size_t i = 0; i < m_ranges.size(); i++)
	{
		const uac2::RateRange& r = m_ranges[i];
		if (hz >= r.min && hz <= r.max && (r.step == 0 || (hz - r.min) % r.step == 0))
			return true;
	}
	return false;
}

bool AsioUAC2::ChoosePlan(unsigned hz, uac2::StreamPlan& plan) const
{
	// Prefer the depth in use, so a rate change keeps the ASIO sample type.
	int bits = m_plan.alt ? m_plan.alt->bitResolution : m_preferredBits;
	return uac2::ChoosePlayback(m_dev.Config(), bits, plan, hz);
}

//------------------------------------------------------------------------------------------
ASIOBool AsioUAC2::init (void* sysRef)
{
	if (m_initialized)
		return ASIOTrue;
	errorMessage[0] = 0;

	if (!m_dev.Open(0, 0))
	{
		SetError("%s", m_dev.LastError().c_str());
		return ASIOFalse;
	}
	uac2::StreamPlan plan;
	if (!uac2::ChoosePlayback(m_dev.Config(), m_preferredBits, plan))
	{
		SetError("%s has no PCM playback alt setting", m_dev.Info().description.c_str());
		m_dev.Close();
		return ASIOFalse;
	}
	if (plan.feedbackMode == uac2::StreamPlan::FeedbackImplicit)
	{
		SetError("%s uses implicit feedback, which is not supported yet", m_dev.Info().description.c_str());
		m_dev.Close();
		return ASIOFalse;
	}

	m_ranges.clear();
	unsigned current = 0;
	if (plan.clock)
	{
		m_dev.GetSampleRates(*plan.function, plan.clock->id, m_ranges);
		m_dev.GetSampleRate(*plan.function, plan.clock->id, current);
	}
	unsigned rate = RateSupported(current) ? current : RateSupported(44100) ? 44100 : (m_ranges.empty() ? 44100 : m_ranges[0].min);
	m_plan = plan;
	if (!ChoosePlan(rate, m_plan))
		m_plan = plan;
	sampleRate = rate;
	m_numOutputs = m_plan.alt->nrChannels;
	m_sampleBytes = m_plan.alt->subslotSize;
	m_initialized = true;

	std::string rates;
	for (size_t i = 0; i < m_ranges.size(); i++)
	{
		char item[48];
		if (m_ranges[i].min == m_ranges[i].max)
			sprintf_s(item, "%s%u", i ? " " : "", m_ranges[i].min);
		else
			sprintf_s(item, "%s%u-%u", i ? " " : "", m_ranges[i].min, m_ranges[i].max);
		rates += item;
	}
	Log("init: %s (%04X:%04X, %s), interface %u alt %u, %u ch %u-bit in %u-byte slots, %s feedback; rates %s; now %u Hz",
		m_dev.Info().description.c_str(), m_dev.Info().vid, m_dev.Info().pid, uac2::SpeedName(m_dev.Speed()),
		m_plan.alt->interfaceNumber, m_plan.alt->alternateSetting, m_plan.alt->nrChannels, m_plan.alt->bitResolution,
		m_plan.alt->subslotSize, m_plan.feedbackMode == uac2::StreamPlan::FeedbackExplicit ? "explicit" : "no",
		rates.empty() ? "unknown" : rates.c_str(), rate);
	return ASIOTrue;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::start()
{
	if (m_started)
		return ASE_OK;
	if (!m_initialized)
		return ASE_NotPresent;
	if (!callbacks || !m_buffersCreated)
		return ASE_InvalidMode;
	// setSampleRate may have changed the channel count or sample size, and asked the host to reset:
	// the buffers are the wrong size for the stream until the host creates them again.
	if (m_outBuffers.size() != (size_t)m_numOutputs || m_staging.size() != (size_t)blockFrames * FrameBytes())
	{
		SetError("the sample format changed with the rate: the buffers have to be created again");
		return ASE_InvalidMode;
	}

	m_ring.Resize((size_t)RingBlocks() * blockFrames * FrameBytes());   // depends on the rate: sized here
	toggle = 0;
	samplePosition = 0;
	theSystemTime.lo = theSystemTime.hi = 0;
	m_primed = 0;
	m_ringUnderruns = 0;
	m_resetRequested = 0;
	m_threadStop = 0;
	m_lastStatsLog = GetTickCount();
	m_recoveries = 0;

	// A recovery that did not finish may have left the device closed.
	if (!m_dev.IsOpen() || !m_plan.alt)
	{
		uac2::StreamPlan plan;
		if (!m_dev.Reopen() || !ChoosePlan((unsigned)sampleRate, plan))
		{
			SetError("the device is not available: %s", m_dev.LastError().c_str());
			return ASE_HWMalfunction;
		}
		if (plan.alt->nrChannels != m_numOutputs || plan.alt->subslotSize != m_sampleBytes)
		{
			SetError("the device came back with another format");
			return ASE_HWMalfunction;
		}
		m_plan = plan;
		Log("start: reopened the device");
	}

	// USB first: it starts with silence until the ASIO thread has filled the ring.
	if (!m_stream.Start(m_dev, m_plan, (unsigned)sampleRate, Render, this))
	{
		SetError("cannot start streaming: %s", m_stream.LastError().c_str());
		return ASE_HWMalfunction;
	}
	m_asioThread = CreateThread(NULL, 0, AsioThreadProc, this, 0, &m_asioThreadId);
	if (!m_asioThread)
	{
		m_stream.Stop();
		SetError("cannot start the ASIO thread (error %lu)", GetLastError());
		return ASE_HWMalfunction;
	}
	m_started = true;
	Log("start: %.0f Hz, %ld-frame buffers, %d outputs active", sampleRate, blockFrames,
		(int)(m_outBuffers.size() - std::count(m_outBuffers.begin(), m_outBuffers.end(), (char*)NULL)));
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
void AsioUAC2::StopThread()
{
	if (!m_asioThread)
		return;
	InterlockedExchange(&m_threadStop, 1);
	SetEvent(m_wake);
	// A host may call stop() from inside bufferSwitch, on the ASIO thread itself: it exits on return.
	// Otherwise wait as long as it takes: a recovery step can outlast any timeout (1.5 s after a port
	// reset, control requests to a device that does not answer), and until the thread is gone it
	// still uses the device, the stream and the ring, and may call bufferSwitch.
	if (GetCurrentThreadId() != m_asioThreadId)
		WaitForSingleObject(m_asioThread, INFINITE);
	CloseHandle(m_asioThread);
	m_asioThread = NULL;
	m_asioThreadId = 0;
}

ASIOError AsioUAC2::stop()
{
	if (!m_started)
		return ASE_OK;
	// The ASIO thread first: it may be recovering the stream. The ring stops being refilled, so
	// shortfalls from here on are not underruns.
	InterlockedExchange(&m_primed, 0);
	StopThread();
	m_stream.Stop();
	uac2::StreamStats s = m_stream.Stats();
	m_started = false;
	Log("stop: %llu frames sent since the last (re)start; underruns: ring %ld, USB queue %u; packet errors %u, transfer errors %u; "
		"feedback %.3f Hz (%.3f-%.3f), %u values, %u rejected; %ld recoveries%s%s",
		s.frames, m_ringUnderruns, s.underruns, s.packetErrors, s.transferErrors, s.feedbackHz, s.feedbackMinHz,
		s.feedbackMaxHz, s.feedbackValues, s.feedbackRejected, m_recoveries, s.failed ? "; stream failed: " : "", s.failed ? s.error.c_str() : "");
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::getChannels (ASIOInt32 *numInputChannels, ASIOInt32 *numOutputChannels)
{
	if (!m_initialized)
		return ASE_NotPresent;
	*numInputChannels = 0;
	*numOutputChannels = m_numOutputs;
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::getLatencies (ASIOInt32 *_inputLatency, ASIOInt32 *_outputLatency)
{
	if (!m_initialized)
		return ASE_NotPresent;
	uac2::StreamOptions o;   // the engine's default USB queue, 64 ms: it adds to the output latency
	long queued = (long)(sampleRate * o.msPerTransfer * o.transfers / 1000.0);
	*_inputLatency = blockFrames;
	*_outputLatency = RingBlocks() * blockFrames + queued;   // the ring is ahead of the USB queue
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::getBufferSize (ASIOInt32 *minSize, ASIOInt32 *maxSize,
	ASIOInt32 *preferredSize, ASIOInt32 *granularity)
{
	long preferred = kMinBlock;
	while (preferred * 2 <= kMaxBlock && preferred * 2 <= (long)(sampleRate * kPreferredBufferSeconds))
		preferred *= 2;
	*minSize = kMinBlock;
	*maxSize = kMaxBlock;
	*preferredSize = preferred;
	*granularity = -1;   // powers of two
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::canSampleRate (ASIOSampleRate rate)
{
	if (!m_initialized)
		return ASE_NotPresent;
	unsigned hz = (unsigned)(rate + 0.5);
	uac2::StreamPlan plan;
	EnterCriticalSection(&m_devLock);
	bool ok = RateSupported(hz) && ChoosePlan(hz, plan);
	LeaveCriticalSection(&m_devLock);
	return ok ? ASE_OK : ASE_NoClock;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::getSampleRate (ASIOSampleRate *rate)
{
	if (!m_initialized)
		return ASE_NotPresent;
	*rate = sampleRate;
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::setSampleRate (ASIOSampleRate rate)
{
	if (!m_initialized)
		return ASE_NotPresent;
	unsigned hz = (unsigned)(rate + 0.5);
	if (m_started && hz == (unsigned)sampleRate)
		return ASE_OK;   // nothing to change; a recovery may own the device right now
	uac2::StreamPlan plan;
	EnterCriticalSection(&m_devLock);
	bool supported = RateSupported(hz) && ChoosePlan(hz, plan);
	LeaveCriticalSection(&m_devLock);
	if (!supported)
	{
		Log("setSampleRate %u Hz: not supported", hz);
		return ASE_NoClock;
	}
	if (!m_started && hz == (unsigned)sampleRate && plan.alt == m_plan.alt)
		return ASE_OK;

	bool wasStarted = m_started;
	if (wasStarted)
	{
		stop();   // also ends any recovery, so the device and plan are ours from here on
		if (!ChoosePlan(hz, plan))
			return ASE_NoClock;
	}
	bool formatChanged = plan.alt->subslotSize != m_sampleBytes || plan.alt->nrChannels != m_numOutputs;
	Log("setSampleRate: %.0f -> %u Hz, interface %u alt %u", sampleRate, hz, plan.alt->interfaceNumber, plan.alt->alternateSetting);
	m_plan = plan;
	sampleRate = hz;
	asioTime.timeInfo.sampleRate = sampleRate;
	asioTime.timeInfo.flags |= kSampleRateChanged;

	if (formatChanged)
	{
		// The ASIO sample type or channel count changes: the host has to start over.
		m_numOutputs = m_plan.alt->nrChannels;
		m_sampleBytes = m_plan.alt->subslotSize;
		if (m_buffersCreated)
			RequestReset("the stream format changes with the rate");
		return ASE_OK;
	}
	if (wasStarted)
		return start();
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::getClockSources (ASIOClockSource *clocks, ASIOInt32 *numSources)
{
	// internal
	clocks->index = 0;
	clocks->associatedChannel = -1;
	clocks->associatedGroup = -1;
	clocks->isCurrentSource = ASIOTrue;
	strcpy(clocks->name, "Internal");
	*numSources = 1;
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::setClockSource (ASIOInt32 index)
{
	if (!index)
	{
		asioTime.timeInfo.flags |= kClockSourceChanged;
		return ASE_OK;
	}
	return ASE_NotPresent;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::getSamplePosition (ASIOSamples *sPos, ASIOTimeStamp *tStamp)
{
	tStamp->lo = theSystemTime.lo;
	tStamp->hi = theSystemTime.hi;
	if (samplePosition >= twoRaisedTo32)
	{
		sPos->hi = (unsigned long)(samplePosition * twoRaisedTo32Reciprocal);
		sPos->lo = (unsigned long)(samplePosition - (sPos->hi * twoRaisedTo32));
	}
	else
	{
		sPos->hi = 0;
		sPos->lo = (unsigned long)samplePosition;
	}
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::getChannelInfo (ASIOChannelInfo *info)
{
	if (!m_initialized)
		return ASE_NotPresent;
	if (info->isInput || info->channel < 0 || info->channel >= m_numOutputs)
		return ASE_InvalidParameter;

	switch (m_sampleBytes)
	{
	case 2: info->type = ASIOSTInt16LSB; break;
	case 3: info->type = ASIOSTInt24LSB; break;
	default: info->type = ASIOSTInt32LSB; break;
	}
	info->channelGroup = 0;
	info->isActive = info->channel < (long)m_outBuffers.size() && m_outBuffers[info->channel] ? ASIOTrue : ASIOFalse;
	if (m_numOutputs == 2)
		strcpy(info->name, info->channel == 0 ? "Left" : "Right");
	else
		sprintf(info->name, "Out %ld", info->channel + 1);
	return ASE_OK;
}

//------------------------------------------------------------------------------------------
ASIOError AsioUAC2::createBuffers (ASIOBufferInfo *bufferInfos, ASIOInt32 numChannels,
	ASIOInt32 bufferSize, ASIOCallbacks *callbacks)
{
	if (!m_initialized)
		return ASE_NotPresent;
	if (m_buffersCreated)
		disposeBuffers();
	if (bufferSize < kMinBlock || bufferSize > kMaxBlock || !callbacks)
		return ASE_InvalidMode;

	blockFrames = bufferSize;
	m_outBuffers.assign(m_numOutputs, (char*)NULL);
	ASIOBufferInfo *info = bufferInfos;
	for (long i = 0; i < numChannels; i++, info++)
	{
		if (info->isInput || info->channelNum < 0 || info->channelNum >= m_numOutputs || m_outBuffers[info->channelNum])
		{
			Log("createBuffers: refused channel %ld (%s)", info->channelNum, info->isInput ? "input" : "output");
			disposeBuffers();
			return ASE_InvalidParameter;
		}
		size_t bytes = (size_t)m_sampleBytes * blockFrames * 2;   // double buffer
		char* buf = new char[bytes];
		memset(buf, 0, bytes);
		m_outBuffers[info->channelNum] = buf;
		info->buffers[0] = buf;
		info->buffers[1] = buf + m_sampleBytes * blockFrames;
	}

	m_staging.assign((size_t)blockFrames * FrameBytes(), 0);

	this->callbacks = callbacks;
	if (callbacks->asioMessage && callbacks->asioMessage (kAsioSupportsTimeInfo, 0, 0, 0))
	{
		timeInfoMode = true;
		asioTime.timeInfo.speed = 1.;
		asioTime.timeInfo.systemTime.hi = asioTime.timeInfo.systemTime.lo = 0;
		asioTime.timeInfo.samplePosition.hi = asioTime.timeInfo.samplePosition.lo = 0;
		asioTime.timeInfo.sampleRate = sampleRate;
		asioTime.timeInfo.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid;

		asioTime.timeCode.speed = 1.;
		asioTime.timeCode.timeCodeSamples.lo = asioTime.timeCode.timeCodeSamples.hi = 0;
		asioTime.timeCode.flags = kTcValid | kTcRunning ;
	}
	else
	{
		timeInfoMode = false;
	}
	m_buffersCreated = true;
	Log("createBuffers: %ld channels, %ld frames, %s", numChannels, blockFrames, timeInfoMode ? "time info" : "plain bufferSwitch");
	return ASE_OK;
}

//---------------------------------------------------------------------------------------------
ASIOError AsioUAC2::disposeBuffers()
{
	stop();
	for (size_t i = 0; i < m_outBuffers.size(); i++)
		delete[] m_outBuffers[i];
	m_outBuffers.clear();
	callbacks = NULL;
	m_buffersCreated = false;
	return ASE_OK;
}

//---------------------------------------------------------------------------------------------
ASIOError AsioUAC2::controlPanel()
{
	// No settings yet: show what the driver is doing.
	char text[1024];
	EnterCriticalSection(&m_devLock);
	if (!m_initialized || !m_plan.alt)
		sprintf_s(text, "No device.\n\n%s", errorMessage);
	else
	{
		int n = sprintf_s(text, "%s\n%04X:%04X, %s, driver %s\n\nInterface %u alt %u: %u channels, %u-bit in %u-byte slots\n"
			"Sample rate %.0f Hz, buffer %ld frames\n",
			m_dev.Info().description.c_str(), m_dev.Info().vid, m_dev.Info().pid, uac2::SpeedName(m_dev.Speed()),
			m_dev.Info().service.c_str(), m_plan.alt->interfaceNumber, m_plan.alt->alternateSetting,
			m_plan.alt->nrChannels, m_plan.alt->bitResolution, m_plan.alt->subslotSize, sampleRate, blockFrames);
		if (m_started)
		{
			uac2::StreamStats s = m_stream.Stats();
			sprintf_s(text + n, sizeof(text) - n, "\nPlaying. Feedback %.3f Hz\nUnderruns: ring %ld, USB queue %u\n"
				"Packet errors %u, transfer errors %u\nRecoveries %ld\n", s.feedbackHz, m_ringUnderruns, s.underruns, s.packetErrors, s.transferErrors, m_recoveries);
		}
		else
			sprintf_s(text + n, sizeof(text) - n, "\nStopped.\n");
	}
	LeaveCriticalSection(&m_devLock);
	MessageBoxA(NULL, text, driverDescriptionLong, MB_OK | MB_ICONINFORMATION);
	return ASE_OK;
}

//---------------------------------------------------------------------------------------------
ASIOError AsioUAC2::future (ASIOInt32 selector, void* opt)
{
	return ASE_NotPresent;
}

//---------------------------------------------------------------------------------------------
ASIOError AsioUAC2::outputReady()
{
	return ASE_NotPresent;
}

//---------------------------------------------------------------------------------------------
void AsioUAC2::RequestReset(const char* why)
{
	if (InterlockedExchange(&m_resetRequested, 1))
		return;
	Log("asking the host to reset the driver: %s", why);
	if (callbacks && callbacks->asioMessage && callbacks->asioMessage(kAsioSelectorSupported, kAsioResetRequest, 0, 0))
		callbacks->asioMessage(kAsioResetRequest, 0, 0, 0);
}

//---------------------------------------------------------------------------------------------
// The streaming thread: takes the frames of one USB transfer out of the ring.
void AsioUAC2::Render(void* context, unsigned char* dst, int frames, const uac2::PlaybackFormat& format)
{
	AsioUAC2* self = (AsioUAC2*)context;
	size_t want = (size_t)frames * format.FrameBytes();
	size_t got = self->m_ring.Read(dst, want);
	if (got < want)
	{
		memset(dst + got, 0, want - got);
		if (self->m_primed)
			InterlockedIncrement(&self->m_ringUnderruns);
	}
	SetEvent(self->m_wake);
}

//---------------------------------------------------------------------------------------------
DWORD WINAPI AsioUAC2::AsioThreadProc(void* self)
{
	((AsioUAC2*)self)->AsioLoop();
	return 0;
}

void AsioUAC2::AsioLoop()
{
	uac2::MmcssScope mmcss(true);
	size_t blockBytes = (size_t)blockFrames * FrameBytes();
	while (!m_threadStop)
	{
		while (!m_threadStop && m_ring.Free() >= blockBytes)
			SwitchBuffers();
		// Count shortfalls only once the ring has been full: the stream starts on silence.
		if (!m_primed)
			InterlockedExchange(&m_primed, 1);
		CheckStream();
		WaitForSingleObject(m_wake, 50);
	}
}

// One host buffer switch: the host fills half `toggle`, which then goes into the ring.
void AsioUAC2::SwitchBuffers()
{
	getNanoSeconds(&theSystemTime);
	if (timeInfoMode)
	{
		getSamplePosition (&asioTime.timeInfo.samplePosition, &asioTime.timeInfo.systemTime);
		callbacks->bufferSwitchTimeInfo (&asioTime, toggle, ASIOTrue);
		asioTime.timeInfo.flags &= ~(kSampleRateChanged | kClockSourceChanged);
	}
	else
		callbacks->bufferSwitch (toggle, ASIOTrue);

	Interleave(toggle);
	m_ring.Write(&m_staging[0], m_staging.size());
	samplePosition += blockFrames;
	toggle = toggle ? 0 : 1;
}

namespace {

// Copies one channel's samples into every `channels`-th slot of the interleaved buffer.
template <typename T>
void Spread(const T* src, T* dst, long frames, int channels)
{
	for (long f = 0; f < frames; f++, dst += channels)
		*dst = src[f];
}

void Spread3(const unsigned char* src, unsigned char* dst, long frames, int channels)
{
	size_t stride = (size_t)channels * 3;
	for (long f = 0; f < frames; f++, src += 3, dst += stride)
	{
		dst[0] = src[0];
		dst[1] = src[1];
		dst[2] = src[2];
	}
}

} // namespace

// Interleaves half `half` of the host's buffers into m_staging, a channel at a time: each source
// buffer is read straight through, with a copy per sample sized for the format. A channel the host
// did not create stays silent.
void AsioUAC2::Interleave(long half)
{
	size_t channelBytes = (size_t)blockFrames * m_sampleBytes;
	unsigned char* out = &m_staging[0];
	for (int c = 0; c < m_numOutputs; c++)
	{
		const unsigned char* b = (const unsigned char*)m_outBuffers[c];
		unsigned char* dst = out + (size_t)c * m_sampleBytes;
		if (!b)
		{
			for (long f = 0; f < blockFrames; f++, dst += (size_t)m_numOutputs * m_sampleBytes)
				memset(dst, 0, m_sampleBytes);
			continue;
		}
		const unsigned char* src = b + (half ? channelBytes : 0);
		switch (m_sampleBytes)
		{
		case 4: Spread((const unsigned __int32*)src, (unsigned __int32*)dst, blockFrames, m_numOutputs); break;
		case 2: Spread((const unsigned __int16*)src, (unsigned __int16*)dst, blockFrames, m_numOutputs); break;
		case 3: Spread3(src, dst, blockFrames, m_numOutputs); break;
		default:
			for (long f = 0; f < blockFrames; f++, src += m_sampleBytes, dst += (size_t)m_numOutputs * m_sampleBytes)
				memcpy(dst, src, m_sampleBytes);
		}
	}
}

// Logs the stream's health now and then, and asks for a reset if the device went away.
void AsioUAC2::CheckStream()
{
	DWORD now = GetTickCount();
	uac2::StreamStats s;
	bool statsDue = now - m_lastStatsLog >= (DWORD)kStatsLogMs;
	if (!statsDue && m_resetRequested)
		return;
	s = m_stream.Stats();
	if (statsDue)
	{
		m_lastStatsLog = now;
		m_stream.ResetFeedbackRange();
		Log("playing: %llu frames; underruns: ring %ld, USB queue %u; packet errors %u, transfer errors %u; feedback %.3f Hz (%.3f-%.3f)",
			s.frames, m_ringUnderruns, s.underruns, s.packetErrors, s.transferErrors, s.feedbackHz, s.feedbackMinHz, s.feedbackMaxHz);
	}
	if (s.failed && !m_resetRequested)
		RecoverStream(s.error);
}

// The stream failed: a device glitch, a port reset, an unplug. Bring it back without the host:
// restart it, then reset the port and reopen the device, then keep looking for the device once a
// second. The host gets no bufferSwitch meanwhile, and carries on where it was. No permission is
// needed: everything goes through the libusbK handle. After kRecoverGiveUpMs, or if the device
// comes back with another format, the host is asked to reset the driver instead.
void AsioUAC2::RecoverStream(const std::string& why)
{
	uac2::PlaybackFormat want = m_stream.Format();
	Log("stream failed: %s; recovering", why.c_str());
	DWORD t0 = GetTickCount();
	for (int attempt = 0; !m_threadStop; attempt++)
	{
		std::string what;
		bool formatChanged = false;
		EnterCriticalSection(&m_devLock);
		bool ok = uac2::RecoverPlayback(m_dev, m_stream, m_plan, want, Render, this, uac2::StreamOptions(),
			attempt, what, formatChanged);
		LeaveCriticalSection(&m_devLock);
		if (ok || attempt < 3 || attempt % 10 == 0)
			Log("recovery attempt %d: %s", attempt + 1, what.c_str());
		if (ok)
		{
			InterlockedIncrement(&m_recoveries);
			Log("recovered after %.1f s", (GetTickCount() - t0) / 1000.0);
			m_lastStatsLog = GetTickCount();
			return;
		}
		if (formatChanged)
		{
			RequestReset(what.c_str());
			return;
		}
		if (GetTickCount() - t0 >= kRecoverGiveUpMs)
		{
			RequestReset("the device did not come back within 30 s");
			return;
		}
		WaitForSingleObject(m_wake, 1000);
	}
}
