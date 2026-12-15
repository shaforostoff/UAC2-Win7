/*
 * Playback stream engine for UAC2 devices bound to libusbK.
 *
 * Keeps a queue of isochronous OUT transfers on the data endpoint. The
 * number of frames in each packet follows the device's explicit feedback
 * (read on a second thread), or the nominal rate when the endpoint needs no
 * feedback. Samples come from a render callback on the streaming thread.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#pragma once
#ifndef __UAC2STREAM_H__
#define __UAC2STREAM_H__

#include <windows.h>
#include <libusbk.h>

#include <string>
#include <vector>

#include "uac2desc.h"
#include "uac2device.h"

namespace uac2 {

struct PlaybackFormat {
	unsigned rate;
	int channels;
	int subslotBytes;   // bytes per sample in the stream: 2, 3 or 4
	int bits;           // valid bits, MSB-justified in the subslot
	int FrameBytes() const { return channels * subslotBytes; }
	PlaybackFormat() : rate(0), channels(0), subslotBytes(0), bits(0) {}
};

// Fills `frames` interleaved frames at dst, in the stream's format. Runs on the streaming thread.
typedef void (*RenderCallback)(void* context, unsigned char* dst, int frames, const PlaybackFormat& format);

struct StreamOptions {
	int msPerTransfer;   // audio per OUT transfer, in milliseconds
	int transfers;       // OUT transfers kept queued; latency is about msPerTransfer * transfers
	bool mmcss;          // run the streaming threads in the MMCSS "Pro Audio" class
	// 64 ms by default, for reliability over latency: a 16 ms queue ran dry once in 30 minutes on a
	// busy Windows 11 PC, and the KA11 answers a break in its stream by muting for 0.7 s.
	StreamOptions() : msPerTransfer(8), transfers(8), mmcss(true) {}
};

struct StreamStats {
	unsigned long long frames;     // frames sent
	unsigned long long packets;    // OUT packets completed
	unsigned long long transfers;  // OUT transfers completed
	unsigned underruns;            // the queue ran empty before it was refilled: an audible gap
	unsigned packetErrors;         // OUT packets the host controller reported as failed
	unsigned transferErrors;       // OUT transfers that failed or timed out
	unsigned feedbackValues;       // feedback values accepted
	unsigned feedbackRejected;     // feedback values too far from the nominal rate
	int feedbackShift;             // how far the raw values had to be shifted; 0 means as the spec says
	double feedbackHz;             // latest feedback, as a sample rate
	double feedbackMinHz;          // range since Start or ResetFeedbackRange
	double feedbackMaxHz;
	bool failed;                   // the stream stopped on an error; see error
	std::string error;
	StreamStats() : frames(0), packets(0), transfers(0), underruns(0), packetErrors(0), transferErrors(0),
		feedbackValues(0), feedbackRejected(0), feedbackShift(0), feedbackHz(0), feedbackMinHz(0), feedbackMaxHz(0), failed(false) {}
};

// Raises the calling thread to time-critical priority and, when enabled and available
// (Vista and later), moves it into the MMCSS "Pro Audio" class, for the scope's lifetime.
class MmcssScope
{
public:
	explicit MmcssScope(bool enable);
	~MmcssScope();
	bool InMmcss() const { return m_task != NULL; }
private:
	typedef BOOL (WINAPI *RevertFn)(HANDLE);
	HMODULE m_lib;
	HANDLE m_task;
	RevertFn m_revert;
	MmcssScope(const MmcssScope&);
	MmcssScope& operator=(const MmcssScope&);
};

class PlaybackStream
{
public:
	PlaybackStream();
	~PlaybackStream();

	// Selects the alt setting, sets the clock to `rate` and starts streaming.
	bool Start(Device& dev, const StreamPlan& plan, unsigned rate, RenderCallback render, void* context,
		const StreamOptions& options = StreamOptions());
	// Stops streaming and returns the interface to alt setting 0.
	void Stop();

	bool IsStarted() const { return m_started; }
	const PlaybackFormat& Format() const { return m_format; }
	const std::string& LastError() const { return m_error; }
	StreamStats Stats();
	void ResetFeedbackRange();

private:
	struct Transfer {
		std::vector<UCHAR> buffer;
		KISO_CONTEXT* iso;
		KOVL_HANDLE ovl;
		Transfer() : iso(NULL), ovl(NULL) {}
	};

	Device* m_dev;
	StreamPlan m_plan;
	PlaybackFormat m_format;
	StreamOptions m_options;
	RenderCallback m_render;
	void* m_context;
	std::string m_error;
	bool m_started;
	volatile LONG m_stop;

	// timing, from the endpoint descriptors and bus speed
	unsigned m_unitsPerSecond;     // 8000 microframes (high speed) or 1000 frames (full speed)
	unsigned m_dataPeriod;         // units per OUT packet
	int m_packetsPerTransfer;
	int m_maxFramesPerPacket;
	unsigned m_nominalPerUnit;     // frames per unit, 16.16
	volatile LONG m_perPacket;     // frames per OUT packet in use, 16.16
	unsigned m_accumulator;        // fractional frames carried between packets, 16.16

	std::vector<Transfer> m_out;
	std::vector<Transfer> m_fb;
	KOVL_POOL_HANDLE m_outPool;
	KOVL_POOL_HANDLE m_fbPool;
	HANDLE m_dataThread;
	HANDLE m_fbThread;
	bool m_shiftKnown;

	CRITICAL_SECTION m_lock;   // guards m_stats
	StreamStats m_stats;

	static DWORD WINAPI DataThreadProc(void* self);
	static DWORD WINAPI FeedbackThreadProc(void* self);
	void DataLoop();
	void FeedbackLoop();
	bool SubmitOut(Transfer& t);
	bool SubmitFeedback(Transfer& t);
	void TakeFeedback(const UCHAR* p, int length);
	void Fatal(const std::string& what);
	void FreeTransfers();
	bool Fail(const std::string& what);

	PlaybackStream(const PlaybackStream&);
	PlaybackStream& operator=(const PlaybackStream&);
};

// One step of bringing back a playback stream that failed (Stats().failed), for example after a
// device glitch, a port reset or an unplug. Call it with attempt 0, 1, 2, ... about once a second
// until it returns true. Attempt 0 restarts the stream on the same handle; attempt 1 cycles the USB
// port and reopens the device; later attempts only reopen it, which picks the device up again
// once it is plugged back in. After a reopen the alt setting is chosen again for `want` and `plan`
// is updated; until then it is cleared, since it pointed into the closed device's configuration.
// No permission is needed: the reset goes through the handle libusbK already gave us.
// Returns false with formatChanged set when the device now needs another channel count or slot
// size: the caller has to start over. `what` says what was done or what failed.
bool RecoverPlayback(Device& dev, PlaybackStream& stream, StreamPlan& plan, const PlaybackFormat& want,
	RenderCallback render, void* context, const StreamOptions& options, int attempt,
	std::string& what, bool& formatChanged);

} // namespace uac2

#endif // __UAC2STREAM_H__
