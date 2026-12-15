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
	(c) 1999, Steinberg Soft- und Hardware GmbH
*/
// 2026: rebuilt on the uac2 stream engine (uac2device, uac2stream, uac2ring)
// for any UAC2 device bound to libusbK. Playback only for now.

#ifndef _asiosmpl_
#define _asiosmpl_

#include "asiosys.h"

#define DRIVER_VERSION		0x00000003L

#include "rpc.h"
#include "rpcndr.h"
#ifndef COM_NO_WINDOWS_H
#include <windows.h>
#include "ole2.h"
#endif

#include "combase.h"
#include "iasiodrv.h"

#include <vector>

#include "uac2device.h"
#include "uac2stream.h"
#include "uac2ring.h"

class AsioUAC2 : public IASIO, public CUnknown
{
public:
	AsioUAC2(LPUNKNOWN pUnk, HRESULT *phr);
	~AsioUAC2();

	DECLARE_IUNKNOWN

	// Factory method
	static CUnknown *CreateInstance(LPUNKNOWN pUnk, HRESULT *phr);
	// IUnknown
	virtual HRESULT STDMETHODCALLTYPE NonDelegatingQueryInterface(REFIID riid,void **ppvObject);

	ASIOBool init (void* sysRef);
	void getDriverName (char *name);	// max 32 bytes incl. terminating zero
	ASIOInt32 getDriverVersion ();
	void getErrorMessage (char *string);	// max 128 bytes incl.

	ASIOError start ();
	ASIOError stop ();

	ASIOError getChannels (ASIOInt32 *numInputChannels, ASIOInt32 *numOutputChannels);
	ASIOError getLatencies (ASIOInt32 *inputLatency, ASIOInt32 *outputLatency);
	ASIOError getBufferSize (ASIOInt32 *minSize, ASIOInt32 *maxSize,
		ASIOInt32 *preferredSize, ASIOInt32 *granularity);

	ASIOError canSampleRate (ASIOSampleRate sampleRate);
	ASIOError getSampleRate (ASIOSampleRate *sampleRate);
	ASIOError setSampleRate (ASIOSampleRate sampleRate);
	ASIOError getClockSources (ASIOClockSource *clocks, ASIOInt32 *numSources);
	ASIOError setClockSource (ASIOInt32 index);

	ASIOError getSamplePosition (ASIOSamples *sPos, ASIOTimeStamp *tStamp);
	ASIOError getChannelInfo (ASIOChannelInfo *info);

	ASIOError createBuffers (ASIOBufferInfo *bufferInfos, ASIOInt32 numChannels,
		ASIOInt32 bufferSize, ASIOCallbacks *callbacks);
	ASIOError disposeBuffers ();

	ASIOError controlPanel ();
	ASIOError future (ASIOInt32 selector, void *opt);
	ASIOError outputReady ();

private:
	// USB side: the render callback of the stream engine, on its streaming thread
	static void Render(void* context, unsigned char* dst, int frames, const uac2::PlaybackFormat& format);

	// ASIO side: a thread that calls the host's bufferSwitch whenever the ring has room for a block
	static DWORD WINAPI AsioThreadProc(void* self);
	void AsioLoop();
	void SwitchBuffers();
	void CheckStream();
	void Interleave(long half);
	void RecoverStream(const std::string& why);

	bool RateSupported(unsigned hz) const;
	long RingBlocks() const;
	bool ChoosePlan(unsigned hz, uac2::StreamPlan& plan) const;
	void RequestReset(const char* why);
	void StopThread();
	void Log(const char* format, ...);
	void SetError(const char* format, ...);
	int FrameBytes() const { return m_numOutputs * m_sampleBytes; }

	// device
	uac2::Device m_dev;
	uac2::StreamPlan m_plan;
	uac2::PlaybackStream m_stream;
	std::vector<uac2::RateRange> m_ranges;
	int m_preferredBits;
	bool m_initialized;

	// ASIO state
	ASIOCallbacks *callbacks;
	ASIOTime asioTime;
	ASIOTimeStamp theSystemTime;
	double samplePosition;
	double sampleRate;
	int m_numOutputs;
	int m_sampleBytes;                  // bytes per sample, the same in the ASIO buffers and on the wire
	std::vector<char*> m_outBuffers;    // per output channel: its double buffer, or NULL if inactive
	long blockFrames;
	long toggle;
	bool timeInfoMode, tcRead;
	bool m_buffersCreated;
	bool m_started;
	char errorMessage[128];

	// the bridge between the two sides
	uac2::ByteRing m_ring;               // interleaved frames in the stream's format, RingBlocks() blocks
	std::vector<unsigned char> m_staging;
	HANDLE m_asioThread;
	DWORD m_asioThreadId;
	HANDLE m_wake;                      // set by Render after it takes data from the ring
	volatile LONG m_threadStop;
	volatile LONG m_primed;             // the ring has been filled once
	volatile LONG m_ringUnderruns;      // Render found the ring short after priming
	volatile LONG m_resetRequested;
	volatile LONG m_recoveries;         // streams brought back since start
	DWORD m_lastStatsLog;

	CRITICAL_SECTION m_logLock;
	CRITICAL_SECTION m_devLock;         // m_dev and m_plan, between host calls and a recovery
};

#endif
