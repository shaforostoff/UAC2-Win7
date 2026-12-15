/*
 * asiotest: drives an ASIO driver DLL as a host would, without registering
 * it: the DLL is loaded directly and its class object asked for the driver.
 *
 *   asiotest [--dll path] [--rate HZ] [--buffer FRAMES] [--seconds N]
 *            [--tone HZ] [--level DBFS] [--slow MS] [--no-timeinfo] [--panel]
 *
 * Plays a sine on every output for the given time, then stops. --slow keeps
 * every bufferSwitch busy for that long, as a host with heavy processing would. --panel
 * opens the driver's control panel while playing. The driver's own log
 * (%TEMP%\asiouac2.log for asiouac2) has the stream's counters.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include "asiosys.h"
#include "asio.h"
#include "iasiodrv.h"

namespace {

// {CCB9056B-7B74-4677-8BDE-65E42ADB7A6A}: asiouac2
const CLSID kAsioUac2 = { 0xccb9056b, 0x7b74, 0x4677, { 0x8b, 0xde, 0x65, 0xe4, 0x2a, 0xdb, 0x7a, 0x6a } };

IASIO* g_drv = NULL;
std::vector<ASIOBufferInfo> g_buffers;
ASIOSampleType g_type = ASIOSTInt32LSB;
long g_block = 0;
double g_phase = 0, g_step = 0, g_amp = 0;
int g_slowMs = 0;
volatile LONG g_switches = 0;
volatile LONG g_resetRequests = 0;
bool g_timeInfo = true;
LARGE_INTEGER g_freq, g_lastSwitch;
double g_maxGapMs = 0;

void Fill(long index)
{
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	if (g_lastSwitch.QuadPart)
	{
		double gap = (now.QuadPart - g_lastSwitch.QuadPart) * 1000.0 / g_freq.QuadPart;
		if (gap > g_maxGapMs)
			g_maxGapMs = gap;
	}
	g_lastSwitch = now;

	const double twoPi = 6.283185307179586;
	double phase = 0;
	for (size_t c = 0; c < g_buffers.size(); c++)
	{
		phase = g_phase;
		unsigned char* p = (unsigned char*)g_buffers[c].buffers[index];
		for (long f = 0; f < g_block; f++)
		{
			int v = (int)(sin(phase) * g_amp * 2147483647.0);
			phase += g_step;
			if (phase >= twoPi)
				phase -= twoPi;
			switch (g_type)
			{
			case ASIOSTInt16LSB: ((short*)p)[f] = (short)(v >> 16); break;
			case ASIOSTInt24LSB: p[3 * f] = (unsigned char)(v >> 8); p[3 * f + 1] = (unsigned char)(v >> 16); p[3 * f + 2] = (unsigned char)(v >> 24); break;
			default: ((int*)p)[f] = v; break;
			}
		}
	}
	g_phase = phase;
	if (g_slowMs)
	{
		// busy, like real processing; Sleep would round up to the 15.6 ms timer tick
		LARGE_INTEGER start, t;
		QueryPerformanceCounter(&start);
		do
			QueryPerformanceCounter(&t);
		while ((t.QuadPart - start.QuadPart) * 1000 < g_slowMs * g_freq.QuadPart);
	}
	InterlockedIncrement(&g_switches);
}

void __cdecl BufferSwitch(ASIOInt32 index, ASIOBool)
{
	Fill(index);
}

ASIOTime* __cdecl BufferSwitchTimeInfo(ASIOTime*, ASIOInt32 index, ASIOBool)
{
	Fill(index);
	return NULL;
}

void __cdecl SampleRateChanged(ASIOSampleRate rate)
{
	printf("driver: sample rate changed to %.0f\n", rate);
}

ASIOInt32 __cdecl AsioMessage(ASIOInt32 selector, ASIOInt32 value, void*, double*)
{
	switch (selector)
	{
	case kAsioSelectorSupported:
		return value == kAsioResetRequest || value == kAsioEngineVersion || value == kAsioSupportsTimeInfo;
	case kAsioEngineVersion:
		return 2;
	case kAsioResetRequest:
		InterlockedIncrement(&g_resetRequests);
		return 1;
	case kAsioSupportsTimeInfo:
		return g_timeInfo ? 1 : 0;
	}
	return 0;
}

const char* TypeName(ASIOSampleType t)
{
	switch (t)
	{
	case ASIOSTInt16LSB: return "Int16LSB";
	case ASIOSTInt24LSB: return "Int24LSB";
	case ASIOSTInt32LSB: return "Int32LSB";
	}
	return "other";
}

int Usage()
{
	fputs("usage: asiotest [--dll path] [--rate HZ] [--buffer FRAMES] [--seconds N] [--tone HZ] [--level DBFS]\n"
		"                [--slow MS] [--no-timeinfo] [--panel]\n", stderr);
	return 2;
}

} // namespace

int main(int argc, char** argv)
{
	const char* dllPath = NULL;
	double rate = 44100, toneHz = 440, levelDb = -30;
	long block = 0;
	int seconds = 10;
	bool panel = false;
	for (int i = 1; i < argc; i++)
	{
		const char* a = argv[i];
		bool v = i + 1 < argc;
		if (!strcmp(a, "--dll") && v) dllPath = argv[++i];
		else if (!strcmp(a, "--rate") && v) rate = atof(argv[++i]);
		else if (!strcmp(a, "--buffer") && v) block = atol(argv[++i]);
		else if (!strcmp(a, "--seconds") && v) seconds = atoi(argv[++i]);
		else if (!strcmp(a, "--tone") && v) toneHz = atof(argv[++i]);
		else if (!strcmp(a, "--level") && v) levelDb = atof(argv[++i]);
		else if (!strcmp(a, "--slow") && v) g_slowMs = atoi(argv[++i]);
		else if (!strcmp(a, "--no-timeinfo")) g_timeInfo = false;
		else if (!strcmp(a, "--panel")) panel = true;
		else return Usage();
	}
	char defaultDll[MAX_PATH];
	if (!dllPath)
	{
		GetModuleFileNameA(NULL, defaultDll, MAX_PATH);
		char* slash = strrchr(defaultDll, '\\');
		strcpy_s(slash ? slash + 1 : defaultDll, MAX_PATH - (slash ? slash + 1 - defaultDll : 0), sizeof(void*) == 8 ? "asiouac264.dll" : "asiouac2.dll");
		dllPath = defaultDll;
	}

	CoInitialize(NULL);
	HMODULE dll = LoadLibraryA(dllPath);
	if (!dll)
	{
		fprintf(stderr, "cannot load %s (error %lu)\n", dllPath, GetLastError());
		return 1;
	}
	typedef HRESULT (STDAPICALLTYPE *GetClassObjectFn)(REFCLSID, REFIID, LPVOID*);
	GetClassObjectFn getClassObject = (GetClassObjectFn)GetProcAddress(dll, "DllGetClassObject");
	IClassFactory* factory = NULL;
	if (!getClassObject || FAILED(getClassObject(kAsioUac2, IID_IClassFactory, (void**)&factory)) || !factory)
	{
		fprintf(stderr, "%s has no ASIO UAC2 class object\n", dllPath);
		return 1;
	}
	HRESULT hr = factory->CreateInstance(NULL, kAsioUac2, (void**)&g_drv);
	factory->Release();
	if (FAILED(hr) || !g_drv)
	{
		fprintf(stderr, "cannot create the driver (0x%08lX)\n", hr);
		return 1;
	}

	char name[64] = { 0 }, err[128] = { 0 };
	g_drv->getDriverName(name);
	if (!g_drv->init(GetConsoleWindow()))
	{
		g_drv->getErrorMessage(err);
		fprintf(stderr, "%s: init failed: %s\n", name, err);
		g_drv->Release();
		return 1;
	}
	ASIOInt32 ins = 0, outs = 0, minB = 0, maxB = 0, prefB = 0, gran = 0;
	ASIOSampleRate current = 0;
	g_drv->getChannels(&ins, &outs);
	g_drv->getBufferSize(&minB, &maxB, &prefB, &gran);
	g_drv->getSampleRate(&current);
	printf("%s, version %d: %d in, %d out; buffers %d-%d, preferred %d, granularity %d; rate %.0f\n",
		name, g_drv->getDriverVersion(), ins, outs, minB, maxB, prefB, gran, current);
	static const double kRates[] = { 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000, 768000 };
	printf("canSampleRate:");
	for (int i = 0; i < 9; i++)
		printf(" %.0f=%s", kRates[i], g_drv->canSampleRate(kRates[i]) == ASE_OK ? "yes" : "no");
	printf("\n");

	ASIOError e = g_drv->setSampleRate(rate);
	if (e != ASE_OK)
	{
		fprintf(stderr, "setSampleRate %.0f: error %d\n", rate, e);
		g_drv->Release();
		return 1;
	}
	g_drv->getBufferSize(&minB, &maxB, &prefB, &gran);
	g_block = block ? block : prefB;

	g_buffers.resize(outs);
	for (ASIOInt32 c = 0; c < outs; c++)
	{
		g_buffers[c].isInput = ASIOFalse;
		g_buffers[c].channelNum = c;
		g_buffers[c].buffers[0] = g_buffers[c].buffers[1] = NULL;
	}
	static ASIOCallbacks cb = { BufferSwitch, SampleRateChanged, AsioMessage, BufferSwitchTimeInfo };
	e = g_drv->createBuffers(&g_buffers[0], outs, g_block, &cb);
	if (e != ASE_OK)
	{
		g_drv->getErrorMessage(err);
		fprintf(stderr, "createBuffers: error %d %s\n", e, err);
		g_drv->Release();
		return 1;
	}
	ASIOChannelInfo ci;
	memset(&ci, 0, sizeof(ci));
	ci.channel = 0;
	ci.isInput = ASIOFalse;
	g_drv->getChannelInfo(&ci);
	g_type = ci.type;
	ASIOInt32 inLat = 0, outLat = 0;
	g_drv->getLatencies(&inLat, &outLat);
	printf("channel 0 \"%s\", %s; buffer %ld frames; output latency %d frames (%.1f ms)\n",
		ci.name, TypeName(g_type), g_block, outLat, outLat * 1000.0 / rate);

	g_step = 6.283185307179586 * toneHz / rate;
	g_amp = pow(10.0, levelDb / 20.0);
	QueryPerformanceFrequency(&g_freq);
	g_lastSwitch.QuadPart = 0;

	e = g_drv->start();
	if (e != ASE_OK)
	{
		g_drv->getErrorMessage(err);
		fprintf(stderr, "start: error %d %s\n", e, err);
		g_drv->disposeBuffers();
		g_drv->Release();
		return 1;
	}
	printf("playing %.0f Hz at %.0f dBFS for %d s%s%s\n", toneHz, levelDb, seconds,
		g_slowMs ? ", slow host" : "", g_timeInfo ? "" : ", plain bufferSwitch");
	DWORD t0 = GetTickCount();
	if (panel)
		g_drv->controlPanel();
	while ((int)(GetTickCount() - t0) < seconds * 1000 && !g_resetRequests)
		Sleep(100);
	double elapsed = (GetTickCount() - t0) / 1000.0;
	g_drv->stop();
	g_drv->disposeBuffers();
	g_drv->Release();

	double expected = elapsed * rate / g_block;
	printf("%.1f s: %ld buffer switches (%.0f expected), longest gap %.1f ms (a buffer is %.1f ms)%s\n",
		elapsed, g_switches, expected, g_maxGapMs, g_block * 1000.0 / rate,
		g_resetRequests ? "; the driver asked for a reset" : "");
	return g_resetRequests ? 1 : 0;
}
