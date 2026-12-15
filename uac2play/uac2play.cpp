/*
 * uac2play: plays a test tone to a UAC2 device through libusbK, without
 * ASIO, and reports how the stream behaves once a second.
 *
 *   uac2play [VID:PID] [--rate HZ] [--bits N] [--tone HZ] [--level DBFS]
 *            [--seconds N] [--ms N] [--transfers N] [--log file.csv] [--no-mmcss]
 *            [--kick SECONDS] [--no-recover]
 *
 * --seconds 0 plays until Ctrl+C. Each status line shows the rate the
 * frames were actually sent at, the device's feedback rate and its range
 * over that second, and the running counts of underruns (audible gaps),
 * packet errors and transfer errors.
 *
 * When the stream fails, uac2play brings it back as the ASIO driver does: it restarts the stream,
 * then resets the USB port and reopens the device, then waits for the device to come back, for up
 * to 30 s. --kick resets the USB port every SECONDS seconds to test that; --no-recover stops at
 * the first failure instead.
 *
 * Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see
 * LICENSE-bsd.txt.
 */
#include "uac2device.h"
#include "uac2stream.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

namespace {

volatile LONG g_stop = 0;

BOOL WINAPI OnCtrl(DWORD type)
{
	if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT)
	{
		InterlockedExchange(&g_stop, 1);
		return TRUE;
	}
	return FALSE;
}

struct Tone {
	double phase;
	double step;
	double amplitude;
};

// Writes a sine to every channel, MSB-justified in each subslot as UAC2 Type I PCM expects.
void RenderTone(void* context, unsigned char* dst, int frames, const uac2::PlaybackFormat& fmt)
{
	Tone* tone = (Tone*)context;
	const double twoPi = 6.283185307179586;
	for (int f = 0; f < frames; f++)
	{
		double x = sin(tone->phase) * tone->amplitude;
		tone->phase += tone->step;
		if (tone->phase >= twoPi)
			tone->phase -= twoPi;
		int v = (int)(x * 2147483647.0);
		if (fmt.bits > 0 && fmt.bits < 32)
			v &= ~((1u << (32 - fmt.bits)) - 1);   // keep only the valid bits
		for (int c = 0; c < fmt.channels; c++)
		{
			for (int b = 0; b < fmt.subslotBytes; b++)
				*dst++ = (unsigned char)((unsigned)v >> (8 * (4 - fmt.subslotBytes + b)));
		}
	}
}

int Usage()
{
	fputs("usage: uac2play [VID:PID] [--rate HZ] [--bits N] [--tone HZ] [--level DBFS]\n"
		"                [--seconds N] [--ms N] [--transfers N] [--log file.csv] [--no-mmcss]\n"
		"                [--kick SECONDS] [--no-recover]\n"
		"defaults: 44100 Hz, 24-bit, 1000 Hz at -20 dBFS, 10 s, 4 ms x 8 transfers; --seconds 0 runs until Ctrl+C\n", stderr);
	return 2;
}

} // namespace

int main(int argc, char** argv)
{
	unsigned vid = 0, pid = 0, rate = 44100;
	int bits = 24, seconds = 10, kickEvery = 0;
	bool recover = true;
	double toneHz = 1000, levelDb = -20;
	const char* logPath = NULL;
	uac2::StreamOptions options;

	for (int i = 1; i < argc; i++)
	{
		const char* a = argv[i];
		bool hasValue = i + 1 < argc;
		if (!strcmp(a, "--rate") && hasValue) rate = strtoul(argv[++i], NULL, 10);
		else if (!strcmp(a, "--bits") && hasValue) bits = atoi(argv[++i]);
		else if (!strcmp(a, "--tone") && hasValue) toneHz = atof(argv[++i]);
		else if (!strcmp(a, "--level") && hasValue) levelDb = atof(argv[++i]);
		else if (!strcmp(a, "--seconds") && hasValue) seconds = atoi(argv[++i]);
		else if (!strcmp(a, "--ms") && hasValue) options.msPerTransfer = atoi(argv[++i]);
		else if (!strcmp(a, "--transfers") && hasValue) options.transfers = atoi(argv[++i]);
		else if (!strcmp(a, "--log") && hasValue) logPath = argv[++i];
		else if (!strcmp(a, "--no-mmcss")) options.mmcss = false;
		else if (!strcmp(a, "--kick") && hasValue) kickEvery = atoi(argv[++i]);
		else if (!strcmp(a, "--no-recover")) recover = false;
		else if (sscanf_s(a, "%x:%x", &vid, &pid) == 2) {}
		else return Usage();
	}
	if (levelDb > 0)
		levelDb = 0;

	uac2::Device dev;
	if (!dev.Open(vid, pid))
	{
		fprintf(stderr, "%s\n", dev.LastError().c_str());
		return 1;
	}
	uac2::StreamPlan plan;
	if (!uac2::ChoosePlayback(dev.Config(), bits, plan))
	{
		fprintf(stderr, "the device has no PCM playback alt setting\n");
		return 1;
	}
	printf("%s (%04X:%04X), %s\n", dev.Info().description.c_str(), dev.Info().vid, dev.Info().pid, uac2::SpeedName(dev.Speed()));
	printf("interface %u alt %u: %u ch, %u-bit in %u-byte slots, endpoint 0x%02X %s, %s\n",
		plan.alt->interfaceNumber, plan.alt->alternateSetting, plan.alt->nrChannels, plan.alt->bitResolution,
		plan.alt->subslotSize, plan.data->address, uac2::SyncTypeName(plan.data->Sync()),
		plan.feedbackMode == uac2::StreamPlan::FeedbackExplicit ? "explicit feedback" :
		plan.feedbackMode == uac2::StreamPlan::FeedbackImplicit ? "implicit feedback" : "no feedback");

	Tone tone;
	tone.phase = 0;
	tone.step = 6.283185307179586 * toneHz / rate;
	tone.amplitude = pow(10.0, levelDb / 20.0);

	uac2::PlaybackStream stream;
	if (!stream.Start(dev, plan, rate, RenderTone, &tone, options))
	{
		fprintf(stderr, "cannot start: %s\n", stream.LastError().c_str());
		return 1;
	}
	printf("playing %.0f Hz at %.0f dBFS, %u Hz, %d ms x %d transfers%s; Ctrl+C stops\n",
		toneHz, levelDb, rate, options.msPerTransfer, options.transfers, options.mmcss ? ", MMCSS" : "");

	FILE* log = NULL;
	if (logPath)
	{
		if (fopen_s(&log, logPath, "w") || !log)
			fprintf(stderr, "cannot write %s\n", logPath);
		else
			fputs("seconds,sent_hz,feedback_hz,feedback_min_hz,feedback_max_hz,underruns,packet_errors,transfer_errors,feedback_rejected\n", log);
	}

	SetConsoleCtrlHandler(OnCtrl, TRUE);
	LARGE_INTEGER freq, start, last, now;
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&start);
	last = start;
	unsigned long long lastFrames = 0;
	int elapsed = 0, lastKick = 0, recoveries = 0;
	bool failed = false;
	uac2::StreamStats s;
	const uac2::PlaybackFormat want = stream.Format();
	while (!g_stop && (seconds <= 0 || elapsed < seconds))
	{
		Sleep(1000);
		QueryPerformanceCounter(&now);
		s = stream.Stats();
		stream.ResetFeedbackRange();
		double dt = (double)(now.QuadPart - last.QuadPart) / freq.QuadPart;
		double sentHz = dt > 0 ? (s.frames - lastFrames) / dt : 0;
		lastFrames = s.frames;
		last = now;
		if (s.frames < lastFrames)
			lastFrames = 0;   // a recovered stream counts from zero
		elapsed = (int)((now.QuadPart - start.QuadPart) / freq.QuadPart);
		printf("%5ds  sent %9.2f Hz  feedback %9.3f Hz (%9.3f-%9.3f)  underruns %u  packet errors %u  transfer errors %u%s\n",
			elapsed, sentHz, s.feedbackHz, s.feedbackMinHz, s.feedbackMaxHz, s.underruns, s.packetErrors, s.transferErrors,
			s.feedbackRejected ? "  (some feedback rejected)" : "");
		if (log)
		{
			fprintf(log, "%d,%.2f,%.3f,%.3f,%.3f,%u,%u,%u,%u\n", elapsed, sentHz, s.feedbackHz, s.feedbackMinHz, s.feedbackMaxHz,
				s.underruns, s.packetErrors, s.transferErrors, s.feedbackRejected);
			fflush(log);
		}
		if (s.failed)
		{
			fprintf(stderr, "stream failed: %s\n", s.error.c_str());
			if (!recover)
			{
				failed = true;
				break;
			}
			LARGE_INTEGER t0, t1;
			QueryPerformanceCounter(&t0);
			bool ok = false;
			for (int attempt = 0; !g_stop && !ok; attempt++)
			{
				std::string what;
				bool formatChanged = false;
				ok = uac2::RecoverPlayback(dev, stream, plan, want, RenderTone, &tone, options, attempt, what, formatChanged);
				QueryPerformanceCounter(&t1);
				double took = (double)(t1.QuadPart - t0.QuadPart) / freq.QuadPart;
				fprintf(stderr, "  recovery attempt %d (%.1f s): %s\n", attempt + 1, took, what.c_str());
				if (!ok && (formatChanged || took >= 30))
					break;
				if (!ok)
					Sleep(1000);
			}
			if (!ok)
			{
				fprintf(stderr, "giving up\n");
				failed = true;
				break;
			}
			recoveries++;
			lastFrames = 0;
			QueryPerformanceCounter(&last);
		}
		else if (kickEvery > 0 && elapsed - lastKick >= kickEvery)
		{
			lastKick = elapsed;
			fprintf(stderr, "kick: resetting the USB port\n");
			if (!dev.ResetPort())
				fprintf(stderr, "  %s\n", dev.LastError().c_str());
		}
	}
	s = stream.Stats();
	stream.Stop();
	if (log)
		fclose(log);

	printf("\n%d s, %d recoveries; since the last start: %llu frames, %llu packets; underruns %u, packet errors %u, "
		"transfer errors %u; feedback values %u accepted, %u rejected, shift %d\n",
		elapsed, recoveries, s.frames, s.packets, s.underruns, s.packetErrors, s.transferErrors, s.feedbackValues,
		s.feedbackRejected, s.feedbackShift);
	return failed ? 1 : 0;
}
