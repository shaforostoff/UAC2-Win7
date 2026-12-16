/*
 * UAC2 descriptor parser for the generic UAC2 ASIO driver.
 *
 * Parses a raw USB configuration descriptor into a model of its USB Audio
 * functions: clock entities, terminals, units, streaming alt settings and
 * endpoints. It has no libusbK or Windows dependency, so it can be tested
 * offline against saved descriptor dumps.
 *
 * Copyright (c) 2026, Nick Shaforostov. BSD licence, see
 * LICENSE-bsd.txt.
 */
#pragma once
#ifndef __UAC2DESC_H__
#define __UAC2DESC_H__

#include <string>
#include <vector>

namespace uac2 {

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;

enum UsbSpeed { SpeedUnknown = 0, SpeedLow = 1, SpeedFull = 2, SpeedHigh = 3, SpeedSuper = 4 };

enum EntityKind {
	EntityInputTerminal,
	EntityOutputTerminal,
	EntityMixerUnit,
	EntitySelectorUnit,
	EntityFeatureUnit,
	EntityEffectUnit,
	EntityProcessingUnit,
	EntityExtensionUnit,
	EntityClockSource,
	EntityClockSelector,
	EntityClockMultiplier,
	EntitySampleRateConverter,
	EntityOther
};

// One entity from the AudioControl interface (terminal, unit or clock entity).
struct Entity {
	EntityKind kind;
	u8  subtype;            // descriptor subtype as found
	u8  id;
	std::vector<u8> sources;  // audio sources (bSourceID / baSourceID)
	u8  clockSource;          // bCSourceID for terminals, clock multipliers and selectors use sources
	u16 terminalType;         // terminals only
	u8  assocTerminal;        // terminals and clock sources
	u8  nrChannels;           // input terminals only
	u32 channelConfig;        // input terminals only
	u8  clockAttributes;      // clock sources only: bits 0-1 type, bit 2 synced to SOF
	u32 controls;             // bmControls (first channel for feature units)
	Entity() : kind(EntityOther), subtype(0), id(0), clockSource(0), terminalType(0), assocTerminal(0),
		nrChannels(0), channelConfig(0), clockAttributes(0), controls(0) {}
};

enum SyncType { SyncNone = 0, SyncAsync = 1, SyncAdaptive = 2, SyncSynchronous = 3 };
enum UsageType { UsageData = 0, UsageFeedback = 1, UsageImplicitFeedbackData = 2, UsageReserved = 3 };

struct Endpoint {
	u8  address;            // bit 7 = IN
	u8  attributes;         // bits 0-1 transfer type, 2-3 sync type, 4-5 usage type
	u16 maxPacketSize;      // raw wMaxPacketSize (bits 11-12 = extra transactions per microframe)
	u8  interval;           // bInterval
	bool hasClassDescriptor;
	u8  csAttributes;       // CS_ENDPOINT EP_GENERAL bmAttributes
	u8  csControls;
	u8  lockDelayUnits;
	u16 lockDelay;
	Endpoint() : address(0), attributes(0), maxPacketSize(0), interval(0), hasClassDescriptor(false),
		csAttributes(0), csControls(0), lockDelayUnits(0), lockDelay(0) {}

	bool IsIn() const { return (address & 0x80) != 0; }
	bool IsIsochronous() const { return (attributes & 0x03) == 1; }
	SyncType Sync() const { return (SyncType)((attributes >> 2) & 0x03); }
	UsageType Usage() const { return (UsageType)((attributes >> 4) & 0x03); }
	int PacketBytes() const { return maxPacketSize & 0x7FF; }
	int TransactionsPerMicroframe() const { return 1 + ((maxPacketSize >> 11) & 0x03); }
	// Service interval in microseconds for the given bus speed.
	int IntervalMicroseconds(UsbSpeed speed) const;
};

// One alternate setting of an AudioStreaming interface.
struct AltSetting {
	u8  interfaceNumber;
	u8  alternateSetting;
	u8  interfaceProtocol;    // 0x20 for UAC2
	bool hasGeneral;          // AS_GENERAL seen
	u8  terminalLink;
	u8  formatType;           // from AS_GENERAL (UAC2) or FORMAT_TYPE
	u32 formats;              // bmFormats (bit 0 = PCM)
	u8  nrChannels;
	u32 channelConfig;
	bool hasFormat;           // FORMAT_TYPE seen
	u8  subslotSize;          // bytes per sample slot
	u8  bitResolution;        // valid bits per sample
	std::vector<Endpoint> endpoints;
	AltSetting() : interfaceNumber(0), alternateSetting(0), interfaceProtocol(0), hasGeneral(false), terminalLink(0),
		formatType(0), formats(0), nrChannels(0), channelConfig(0), hasFormat(false), subslotSize(0), bitResolution(0) {}

	// Type I PCM (bmFormats bit 0). Bit 31 is TYPE_I_RAW_DATA, which devices use for DSD.
	bool IsPcm() const { return (formats & 0x00000001) != 0; }
	bool IsRaw() const { return (formats & 0x80000000) != 0; }

	const Endpoint* DataEndpoint() const;      // the isochronous data endpoint, if any
	const Endpoint* FeedbackEndpoint() const;  // an explicit feedback endpoint, if any
};

// One USB Audio function: an AudioControl interface plus its AudioStreaming interfaces.
struct Function {
	u8  firstInterface;       // from the interface association, or the AC interface number
	u8  interfaceCount;       // 0 when there is no interface association
	bool hasAssociation;
	u8  controlInterface;
	u8  controlProtocol;
	u16 bcdADC;               // 0x0200 for UAC2
	std::vector<Entity> entities;
	std::vector<AltSetting> altSettings;  // every AS alt setting, in descriptor order (alt 0 included)

	Function() : firstInterface(0), interfaceCount(0), hasAssociation(false), controlInterface(0), controlProtocol(0), bcdADC(0) {}

	bool IsUac2() const { return bcdADC >= 0x0200; }
	const Entity* FindEntity(u8 id) const;
	// Follows a terminal's clock to the first clock source, through selectors (first input) and multipliers.
	const Entity* ClockSourceFor(const Entity& terminal) const;
};

// Description of how one playback (or recording) alt setting would be streamed.
struct StreamPlan {
	const Function* function;          // the audio function the alt setting belongs to
	const AltSetting* alt;
	const Endpoint* data;
	const Endpoint* feedback;          // explicit feedback endpoint, or NULL
	const Entity* terminal;            // the terminal the AS interface links to
	const Entity* clock;               // the clock source behind it
	enum FeedbackMode { FeedbackExplicit, FeedbackImplicit, FeedbackNone } feedbackMode;
	StreamPlan() : function(NULL), alt(NULL), data(NULL), feedback(NULL), terminal(NULL), clock(NULL), feedbackMode(FeedbackNone) {}
};

struct Configuration {
	u16 vendorId;
	u16 productId;
	u16 bcdUSB;
	UsbSpeed speed;
	u8  configurationValue;
	std::vector<Function> functions;
	std::vector<std::string> warnings;  // problems found while parsing

	Configuration() : vendorId(0), productId(0), bcdUSB(0), speed(SpeedUnknown), configurationValue(0) {}

	// Playback alt settings (isochronous OUT data endpoint) of every UAC2 function.
	std::vector<StreamPlan> PlaybackPlans() const;
	std::vector<StreamPlan> RecordingPlans() const;
};

// Parses a configuration descriptor (wTotalLength bytes). deviceDescriptor may be NULL.
bool Parse(const u8* config, size_t length, const u8* deviceDescriptor, UsbSpeed speed, Configuration& out);

// Chooses the playback alt setting to stream: PCM only (raw/DSD alt settings are skipped),
// the one with exactly `bits` valid bits if there is one, otherwise the deepest. Ties go to
// the alt setting listed first. With a rate, alt settings whose packets cannot carry that
// rate are skipped. The plan points into cfg, which must outlive it.
bool ChoosePlayback(const Configuration& cfg, int bits, StreamPlan& out, unsigned rate = 0);

// Whether the plan's data packets are big enough for `rate` (one frame above nominal, for feedback).
// PlaybackStream::Start refuses what this refuses.
bool CanCarryRate(const StreamPlan& plan, UsbSpeed speed, unsigned rate);

// Human-readable report of everything parsed, plus the playback/recording plans.
std::string Describe(const Configuration& cfg);

const char* SyncTypeName(SyncType t);
const char* UsageTypeName(UsageType t);
const char* EntityKindName(EntityKind k);
const char* SpeedName(UsbSpeed s);

} // namespace uac2

#endif // __UAC2DESC_H__
