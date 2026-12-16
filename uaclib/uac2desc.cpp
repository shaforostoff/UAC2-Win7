/*
 * UAC2 descriptor parser for the generic UAC2 ASIO driver. See uac2desc.h.
 *
 * Copyright (c) 2026, Nick Shaforostov. BSD licence, see
 * LICENSE-bsd.txt.
 */
#include "uac2desc.h"

#include <stdio.h>
#include <stdarg.h>

namespace uac2 {

namespace {

// Standard descriptor types
const u8 DESC_DEVICE = 0x01;
const u8 DESC_CONFIGURATION = 0x02;
const u8 DESC_INTERFACE = 0x04;
const u8 DESC_ENDPOINT = 0x05;
const u8 DESC_INTERFACE_ASSOCIATION = 0x0B;
const u8 DESC_CS_INTERFACE = 0x24;
const u8 DESC_CS_ENDPOINT = 0x25;

const u8 CLASS_AUDIO = 0x01;
const u8 SUBCLASS_AUDIOCONTROL = 0x01;
const u8 SUBCLASS_AUDIOSTREAMING = 0x02;

// AudioControl interface descriptor subtypes (UAC2)
const u8 AC_HEADER = 0x01;
const u8 AC_INPUT_TERMINAL = 0x02;
const u8 AC_OUTPUT_TERMINAL = 0x03;
const u8 AC_MIXER_UNIT = 0x04;
const u8 AC_SELECTOR_UNIT = 0x05;
const u8 AC_FEATURE_UNIT = 0x06;
const u8 AC_EFFECT_UNIT = 0x07;
const u8 AC_PROCESSING_UNIT = 0x08;
const u8 AC_EXTENSION_UNIT = 0x09;
const u8 AC_CLOCK_SOURCE = 0x0A;
const u8 AC_CLOCK_SELECTOR = 0x0B;
const u8 AC_CLOCK_MULTIPLIER = 0x0C;
const u8 AC_SAMPLE_RATE_CONVERTER = 0x0D;

// AudioStreaming interface descriptor subtypes
const u8 AS_GENERAL = 0x01;
const u8 AS_FORMAT_TYPE = 0x02;

const u8 EP_GENERAL = 0x01;

const u16 TERMINAL_USB_STREAMING = 0x0101;

u16 Le16(const u8* p) { return (u16)(p[0] | (p[1] << 8)); }
u32 Le32(const u8* p) { return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24); }

std::string Format(const char* fmt, ...)
{
	char buf[512];
	va_list args;
	va_start(args, fmt);
	_vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, args);
	va_end(args);
	return buf;
}

class Parser
{
public:
	explicit Parser(Configuration& cfg) : m_cfg(cfg), m_inAudioControl(false), m_alt(-1), m_endpoint(-1), m_assocFirst(0), m_assocCount(0), m_assocIsAudio(false) {}

	void Descriptor(const u8* d, u8 len, size_t offset)
	{
		u8 type = d[1];
		switch (type)
		{
		case DESC_CONFIGURATION:
			if (len >= 9)
				m_cfg.configurationValue = d[5];
			break;
		case DESC_INTERFACE_ASSOCIATION:
			if (len >= 8)
			{
				m_assocFirst = d[2];
				m_assocCount = d[3];
				m_assocIsAudio = d[4] == CLASS_AUDIO;
			}
			break;
		case DESC_INTERFACE:
			Interface(d, len, offset);
			break;
		case DESC_CS_INTERFACE:
			if (len >= 3)
			{
				if (m_inAudioControl)
					ControlEntity(d, len, offset);
				else if (CurrentAlt())
					StreamingClass(d, len, offset);
			}
			break;
		case DESC_ENDPOINT:
			m_endpoint = -1;
			if (len >= 7 && CurrentAlt())
			{
				Endpoint ep;
				ep.address = d[2];
				ep.attributes = d[3];
				ep.maxPacketSize = Le16(d + 4);
				ep.interval = d[6];
				CurrentAlt()->endpoints.push_back(ep);
				m_endpoint = (int)CurrentAlt()->endpoints.size() - 1;
			}
			break;
		case DESC_CS_ENDPOINT:
			if (len >= 8 && d[2] == EP_GENERAL && CurrentAlt() && m_endpoint >= 0)
			{
				Endpoint& ep = CurrentAlt()->endpoints[m_endpoint];
				ep.hasClassDescriptor = true;
				ep.csAttributes = d[3];
				ep.csControls = d[4];
				ep.lockDelayUnits = d[5];
				ep.lockDelay = Le16(d + 6);
			}
			break;
		default:
			break;
		}
	}

private:
	Configuration& m_cfg;
	bool m_inAudioControl;
	int m_alt;        // index into the current function's altSettings, -1 when not in an AS interface
	int m_endpoint;   // index into the current alt's endpoints
	u8 m_assocFirst, m_assocCount;
	bool m_assocIsAudio;

	Function* CurrentFunction() { return m_cfg.functions.empty() ? NULL : &m_cfg.functions.back(); }
	AltSetting* CurrentAlt()
	{
		Function* f = CurrentFunction();
		return (f && m_alt >= 0) ? &f->altSettings[m_alt] : NULL;
	}

	void Warn(size_t offset, const std::string& text)
	{
		m_cfg.warnings.push_back(Format("offset %u: ", (unsigned)offset) + text);
	}

	bool InAssociation(u8 iface) const
	{
		return m_assocCount != 0 && m_assocIsAudio && iface >= m_assocFirst && iface < m_assocFirst + m_assocCount;
	}

	void Interface(const u8* d, u8 len, size_t offset)
	{
		m_inAudioControl = false;
		m_alt = -1;
		m_endpoint = -1;
		if (len < 9)
			return;
		u8 number = d[2], alt = d[3], cls = d[5], sub = d[6], proto = d[7];
		if (cls != CLASS_AUDIO)
			return;

		if (sub == SUBCLASS_AUDIOCONTROL)
		{
			Function f;
			f.controlInterface = number;
			f.controlProtocol = proto;
			if (InAssociation(number))
			{
				f.hasAssociation = true;
				f.firstInterface = m_assocFirst;
				f.interfaceCount = m_assocCount;
			}
			else
				f.firstInterface = number;
			m_cfg.functions.push_back(f);
			m_inAudioControl = true;
		}
		else if (sub == SUBCLASS_AUDIOSTREAMING)
		{
			Function* f = CurrentFunction();
			if (!f)
			{
				Warn(offset, Format("AudioStreaming interface %u comes before any AudioControl interface; ignored", number));
				return;
			}
			if (f->hasAssociation && !InAssociation(number))
				Warn(offset, Format("AudioStreaming interface %u is outside its function's interface association", number));
			AltSetting a;
			a.interfaceNumber = number;
			a.alternateSetting = alt;
			a.interfaceProtocol = proto;
			f->altSettings.push_back(a);
			m_alt = (int)f->altSettings.size() - 1;
		}
	}

	void ControlEntity(const u8* d, u8 len, size_t offset)
	{
		Function* f = CurrentFunction();
		u8 sub = d[2];
		if (sub == AC_HEADER)
		{
			if (len >= 5)
				f->bcdADC = Le16(d + 3);
			return;
		}
		if (!f->IsUac2())
			return;   // UAC 1.0 entities are laid out differently; Windows' own driver handles UAC 1.0

		Entity e;
		e.subtype = sub;
		bool ok = true;
		switch (sub)
		{
		case AC_INPUT_TERMINAL:
			ok = len >= 17;
			if (ok)
			{
				e.kind = EntityInputTerminal;
				e.id = d[3];
				e.terminalType = Le16(d + 4);
				e.assocTerminal = d[6];
				e.clockSource = d[7];
				e.nrChannels = d[8];
				e.channelConfig = Le32(d + 9);
				e.controls = Le16(d + 14);
			}
			break;
		case AC_OUTPUT_TERMINAL:
			ok = len >= 12;
			if (ok)
			{
				e.kind = EntityOutputTerminal;
				e.id = d[3];
				e.terminalType = Le16(d + 4);
				e.assocTerminal = d[6];
				e.sources.push_back(d[7]);
				e.clockSource = d[8];
				e.controls = Le16(d + 9);
			}
			break;
		case AC_MIXER_UNIT:
		case AC_SELECTOR_UNIT:
			ok = len >= 5 && len >= 5 + d[4];
			if (ok)
			{
				e.kind = sub == AC_MIXER_UNIT ? EntityMixerUnit : EntitySelectorUnit;
				e.id = d[3];
				for (int i = 0; i < d[4]; i++)
					e.sources.push_back(d[5 + i]);
			}
			break;
		case AC_FEATURE_UNIT:
			ok = len >= 9;
			if (ok)
			{
				e.kind = EntityFeatureUnit;
				e.id = d[3];
				e.sources.push_back(d[4]);
				e.controls = Le32(d + 5);
			}
			break;
		case AC_EFFECT_UNIT:
			ok = len >= 7;
			if (ok)
			{
				e.kind = EntityEffectUnit;
				e.id = d[3];
				e.sources.push_back(d[6]);
			}
			break;
		case AC_PROCESSING_UNIT:
		case AC_EXTENSION_UNIT:
			ok = len >= 7 && len >= 7 + d[6];
			if (ok)
			{
				e.kind = sub == AC_PROCESSING_UNIT ? EntityProcessingUnit : EntityExtensionUnit;
				e.id = d[3];
				for (int i = 0; i < d[6]; i++)
					e.sources.push_back(d[7 + i]);
			}
			break;
		case AC_CLOCK_SOURCE:
			ok = len >= 8;
			if (ok)
			{
				e.kind = EntityClockSource;
				e.id = d[3];
				e.clockAttributes = d[4];
				e.controls = d[5];
				e.assocTerminal = d[6];
			}
			break;
		case AC_CLOCK_SELECTOR:
			ok = len >= 5 && len >= 5 + d[4];
			if (ok)
			{
				e.kind = EntityClockSelector;
				e.id = d[3];
				for (int i = 0; i < d[4]; i++)
					e.sources.push_back(d[5 + i]);
				if (len >= 6 + d[4])
					e.controls = d[5 + d[4]];
			}
			break;
		case AC_CLOCK_MULTIPLIER:
			ok = len >= 6;
			if (ok)
			{
				e.kind = EntityClockMultiplier;
				e.id = d[3];
				e.sources.push_back(d[4]);
				e.controls = d[5];
			}
			break;
		case AC_SAMPLE_RATE_CONVERTER:
			ok = len >= 7;
			if (ok)
			{
				e.kind = EntitySampleRateConverter;
				e.id = d[3];
				e.sources.push_back(d[4]);
				e.clockSource = d[5];
			}
			break;
		default:
			Warn(offset, Format("unknown AudioControl descriptor subtype 0x%02X", sub));
			return;
		}
		if (!ok)
		{
			Warn(offset, Format("AudioControl descriptor subtype 0x%02X is too short (%u bytes)", sub, len));
			return;
		}
		if (f->FindEntity(e.id))
			Warn(offset, Format("entity ID %u is used twice", e.id));
		f->entities.push_back(e);
	}

	void StreamingClass(const u8* d, u8 len, size_t offset)
	{
		AltSetting* a = CurrentAlt();
		u8 sub = d[2];
		if (sub == AS_GENERAL)
		{
			if (a->interfaceProtocol == 0x20)
			{
				if (len < 16)
				{
					Warn(offset, Format("AS_GENERAL is too short (%u bytes)", len));
					return;
				}
				a->hasGeneral = true;
				a->terminalLink = d[3];
				a->formatType = d[5];
				a->formats = Le32(d + 6);
				a->nrChannels = d[10];
				a->channelConfig = Le32(d + 11);
			}
			else if (len >= 4)
			{
				a->hasGeneral = true;
				a->terminalLink = d[3];
			}
		}
		else if (sub == AS_FORMAT_TYPE)
		{
			if (a->interfaceProtocol == 0x20)
			{
				if (len < 6)
				{
					Warn(offset, Format("FORMAT_TYPE is too short (%u bytes)", len));
					return;
				}
				a->hasFormat = true;
				if (d[3] == 1 || d[3] == 3)  // Type I and Type III: bSubslotSize, bBitResolution
				{
					a->subslotSize = d[4];
					a->bitResolution = d[5];
				}
				else
					Warn(offset, Format("format type %u is not handled", d[3]));
			}
		}
	}
};

void AddPlans(const Configuration& cfg, bool playback, std::vector<StreamPlan>& out)
{
	for (size_t fi = 0; fi < cfg.functions.size(); fi++)
	{
		const Function& f = cfg.functions[fi];
		if (!f.IsUac2())
			continue;
		for (size_t ai = 0; ai < f.altSettings.size(); ai++)
		{
			const AltSetting& a = f.altSettings[ai];
			const Endpoint* data = a.DataEndpoint();
			if (!data || data->IsIn() == playback)
				continue;
			StreamPlan p;
			p.function = &f;
			p.alt = &a;
			p.data = data;
			p.terminal = f.FindEntity(a.terminalLink);
			p.clock = p.terminal ? f.ClockSourceFor(*p.terminal) : NULL;
			p.feedback = a.FeedbackEndpoint();
			if (p.feedback)
				p.feedbackMode = StreamPlan::FeedbackExplicit;
			else if (playback && data->Sync() == SyncAsync)
			{
				// Asynchronous without its own feedback endpoint: the rate comes from an input stream.
				p.feedbackMode = StreamPlan::FeedbackImplicit;
			}
			else
				p.feedbackMode = StreamPlan::FeedbackNone;
			out.push_back(p);
		}
	}
}

} // namespace

int Endpoint::IntervalMicroseconds(UsbSpeed speed) const
{
	int exp = interval >= 1 && interval <= 16 ? interval - 1 : 0;
	if (speed >= SpeedHigh)
		return 125 << exp;
	if (IsIsochronous())
		return 1000 << exp;
	return 1000 * (interval ? interval : 1);
}

const Endpoint* AltSetting::DataEndpoint() const
{
	for (size_t i = 0; i < endpoints.size(); i++)
		if (endpoints[i].IsIsochronous() && endpoints[i].Usage() != UsageFeedback)
			return &endpoints[i];
	return NULL;
}

const Endpoint* AltSetting::FeedbackEndpoint() const
{
	for (size_t i = 0; i < endpoints.size(); i++)
		if (endpoints[i].IsIsochronous() && endpoints[i].IsIn() && endpoints[i].Usage() == UsageFeedback)
			return &endpoints[i];
	return NULL;
}

const Entity* Function::FindEntity(u8 id) const
{
	for (size_t i = 0; i < entities.size(); i++)
		if (entities[i].id == id)
			return &entities[i];
	return NULL;
}

const Entity* Function::ClockSourceFor(const Entity& terminal) const
{
	const Entity* e = FindEntity(terminal.clockSource);
	for (int guard = 0; e && guard < 16; guard++)
	{
		if (e->kind == EntityClockSource)
			return e;
		if ((e->kind == EntityClockSelector || e->kind == EntityClockMultiplier) && !e->sources.empty())
			e = FindEntity(e->sources[0]);
		else
			return NULL;
	}
	return NULL;
}

std::vector<StreamPlan> Configuration::PlaybackPlans() const
{
	std::vector<StreamPlan> plans;
	AddPlans(*this, true, plans);
	return plans;
}

std::vector<StreamPlan> Configuration::RecordingPlans() const
{
	std::vector<StreamPlan> plans;
	AddPlans(*this, false, plans);
	return plans;
}

bool CanCarryRate(const StreamPlan& plan, UsbSpeed speed, unsigned rate)
{
	if (!plan.alt || !plan.data || plan.alt->subslotSize == 0 || plan.alt->nrChannels == 0)
		return false;
	// A packet carries the nominal frames rounded down or up, and one more while feedback runs above
	// nominal: at most the nominal rounded down, plus one.
	unsigned long long perPacket = (unsigned long long)rate * plan.data->IntervalMicroseconds(speed);
	unsigned frames = (unsigned)(perPacket / 1000000) + 1;
	unsigned capacity = plan.data->PacketBytes() * plan.data->TransactionsPerMicroframe()
		/ (plan.alt->subslotSize * plan.alt->nrChannels);
	return frames <= capacity;
}

bool ChoosePlayback(const Configuration& cfg, int bits, StreamPlan& out, unsigned rate)
{
	std::vector<StreamPlan> plans = cfg.PlaybackPlans();
	int best = -1;
	for (size_t i = 0; i < plans.size(); i++)
	{
		const AltSetting& a = *plans[i].alt;
		if (!a.IsPcm() || !a.hasFormat || a.subslotSize < 2 || a.subslotSize > 4 || a.nrChannels == 0)
			continue;
		if (rate && !CanCarryRate(plans[i], cfg.speed, rate))
			continue;
		if (best < 0)
		{
			best = (int)i;
			continue;
		}
		const AltSetting& b = *plans[best].alt;
		bool aExact = a.bitResolution == bits, bExact = b.bitResolution == bits;
		if ((aExact && !bExact) || (aExact == bExact && !bExact && a.bitResolution > b.bitResolution))
			best = (int)i;
	}
	if (best < 0)
		return false;
	out = plans[best];
	return true;
}

bool Parse(const u8* config, size_t length, const u8* deviceDescriptor, UsbSpeed speed, Configuration& out)
{
	out = Configuration();
	out.speed = speed;
	if (deviceDescriptor && deviceDescriptor[0] >= 18 && deviceDescriptor[1] == DESC_DEVICE)
	{
		out.bcdUSB = Le16(deviceDescriptor + 2);
		out.vendorId = Le16(deviceDescriptor + 8);
		out.productId = Le16(deviceDescriptor + 10);
	}
	if (!config || length < 9 || config[1] != DESC_CONFIGURATION)
	{
		out.warnings.push_back("not a configuration descriptor");
		return false;
	}
	size_t total = Le16(config + 2);
	if (total > length)
	{
		out.warnings.push_back(Format("configuration says %u bytes but only %u were read", (unsigned)total, (unsigned)length));
		total = length;
	}

	Parser parser(out);
	size_t offset = 0;
	while (offset + 2 <= total)
	{
		u8 len = config[offset];
		if (len < 2 || offset + len > total)
		{
			out.warnings.push_back(Format("offset %u: bad descriptor length %u", (unsigned)offset, len));
			break;
		}
		parser.Descriptor(config + offset, len, offset);
		offset += len;
	}
	return true;
}

const char* SyncTypeName(SyncType t)
{
	switch (t)
	{
	case SyncNone: return "no sync";
	case SyncAsync: return "asynchronous";
	case SyncAdaptive: return "adaptive";
	case SyncSynchronous: return "synchronous";
	}
	return "?";
}

const char* UsageTypeName(UsageType t)
{
	switch (t)
	{
	case UsageData: return "data";
	case UsageFeedback: return "feedback";
	case UsageImplicitFeedbackData: return "implicit feedback data";
	case UsageReserved: return "reserved";
	}
	return "?";
}

const char* EntityKindName(EntityKind k)
{
	switch (k)
	{
	case EntityInputTerminal: return "input terminal";
	case EntityOutputTerminal: return "output terminal";
	case EntityMixerUnit: return "mixer unit";
	case EntitySelectorUnit: return "selector unit";
	case EntityFeatureUnit: return "feature unit";
	case EntityEffectUnit: return "effect unit";
	case EntityProcessingUnit: return "processing unit";
	case EntityExtensionUnit: return "extension unit";
	case EntityClockSource: return "clock source";
	case EntityClockSelector: return "clock selector";
	case EntityClockMultiplier: return "clock multiplier";
	case EntitySampleRateConverter: return "sample rate converter";
	default: return "other";
	}
}

const char* SpeedName(UsbSpeed s)
{
	switch (s)
	{
	case SpeedLow: return "low speed";
	case SpeedFull: return "full speed";
	case SpeedHigh: return "high speed";
	case SpeedSuper: return "SuperSpeed";
	default: return "unknown speed";
	}
}

static const char* ClockTypeName(u8 attributes)
{
	switch (attributes & 0x03)
	{
	case 0: return "external";
	case 1: return "internal fixed";
	case 2: return "internal variable";
	default: return "internal programmable";
	}
}

static const char* FormatName(const AltSetting& a)
{
	if (a.IsPcm())
		return "PCM";
	if (a.IsRaw())
		return "raw data (DSD?)";
	return "other format";
}

static std::string DescribeEndpoint(const Endpoint& ep, UsbSpeed speed)
{
	std::string s = Format("    endpoint 0x%02X %s, %s, %s, %d bytes", ep.address, ep.IsIn() ? "IN" : "OUT",
		ep.IsIsochronous() ? "isochronous" : "not isochronous", UsageTypeName(ep.Usage()), ep.PacketBytes());
	if (ep.TransactionsPerMicroframe() > 1)
		s += Format(" x %d per microframe", ep.TransactionsPerMicroframe());
	s += Format(", every %d us", ep.IntervalMicroseconds(speed));
	if (ep.Usage() != UsageFeedback)
		s += Format(", %s", SyncTypeName(ep.Sync()));
	s += "\n";
	return s;
}

std::string Describe(const Configuration& cfg)
{
	std::string s;
	s += Format("Device %04X:%04X, USB %X.%02X, %s, configuration %u\n", cfg.vendorId, cfg.productId,
		cfg.bcdUSB >> 8, cfg.bcdUSB & 0xFF, SpeedName(cfg.speed), cfg.configurationValue);

	for (size_t fi = 0; fi < cfg.functions.size(); fi++)
	{
		const Function& f = cfg.functions[fi];
		s += Format("\nAudio function %u: UAC %X.%02X, control interface %u", (unsigned)fi + 1, f.bcdADC >> 8, f.bcdADC & 0xFF, f.controlInterface);
		if (f.hasAssociation)
			s += Format(", interfaces %u-%u in an interface association\n", f.firstInterface, f.firstInterface + f.interfaceCount - 1);
		else
			s += ", no interface association\n";
		if (!f.IsUac2())
		{
			s += "  UAC 1.0 function: not handled by this driver\n";
			continue;
		}
		for (size_t ei = 0; ei < f.entities.size(); ei++)
		{
			const Entity& e = f.entities[ei];
			s += Format("  %s %u", EntityKindName(e.kind), e.id);
			switch (e.kind)
			{
			case EntityInputTerminal:
				s += Format(": type 0x%04X, %u channels, clock %u", e.terminalType, e.nrChannels, e.clockSource);
				break;
			case EntityOutputTerminal:
				s += Format(": type 0x%04X, from %u, clock %u", e.terminalType, e.sources.empty() ? 0 : e.sources[0], e.clockSource);
				break;
			case EntityClockSource:
				s += Format(": %s%s, frequency control %s", ClockTypeName(e.clockAttributes),
					(e.clockAttributes & 0x04) ? ", synced to SOF" : "",
					(e.controls & 0x03) == 3 ? "read/write" : (e.controls & 0x03) == 1 ? "read-only" : "none");
				break;
			default:
				if (!e.sources.empty())
				{
					s += ": from";
					for (size_t i = 0; i < e.sources.size(); i++)
						s += Format(" %u", e.sources[i]);
				}
				break;
			}
			s += "\n";
		}
		for (size_t ai = 0; ai < f.altSettings.size(); ai++)
		{
			const AltSetting& a = f.altSettings[ai];
			s += Format("  streaming interface %u alt %u", a.interfaceNumber, a.alternateSetting);
			if (a.endpoints.empty())
			{
				s += ": idle (no endpoints)\n";
				continue;
			}
			s += Format(": terminal %u, %u channels", a.terminalLink, a.nrChannels);
			if (a.hasFormat)
				s += Format(", %u-byte slots, %u-bit", a.subslotSize, a.bitResolution);
			s += Format(", formats 0x%08X\n", a.formats);
			for (size_t pi = 0; pi < a.endpoints.size(); pi++)
				s += DescribeEndpoint(a.endpoints[pi], cfg.speed);
		}
	}

	std::vector<StreamPlan> plans = cfg.PlaybackPlans();
	s += Format("\nPlayback alt settings: %u\n", (unsigned)plans.size());
	for (size_t i = 0; i < plans.size(); i++)
	{
		const StreamPlan& p = plans[i];
		s += Format("  interface %u alt %u: %s, %u ch, %u-byte slots, %u-bit, endpoint 0x%02X %s, ",
			p.alt->interfaceNumber, p.alt->alternateSetting, FormatName(*p.alt), p.alt->nrChannels, p.alt->subslotSize,
			p.alt->bitResolution, p.data->address, SyncTypeName(p.data->Sync()));
		switch (p.feedbackMode)
		{
		case StreamPlan::FeedbackExplicit:
			s += Format("explicit feedback on 0x%02X (%d bytes)", p.feedback->address, p.feedback->PacketBytes());
			break;
		case StreamPlan::FeedbackImplicit:
			s += "implicit feedback (no feedback endpoint)";
			break;
		default:
			s += "no feedback needed";
			break;
		}
		s += p.clock ? Format(", clock source %u\n", p.clock->id) : ", clock source not found\n";
	}
	static const int kChoiceBits[] = { 16, 24, 32 };
	for (int i = 0; i < 3 && !plans.empty(); i++)
	{
		StreamPlan chosen;
		if (ChoosePlayback(cfg, kChoiceBits[i], chosen))
			s += Format("  chosen for %d-bit: interface %u alt %u (%u-bit)\n", kChoiceBits[i],
				chosen.alt->interfaceNumber, chosen.alt->alternateSetting, chosen.alt->bitResolution);
		else
			s += Format("  chosen for %d-bit: none\n", kChoiceBits[i]);
	}

	plans = cfg.RecordingPlans();
	s += Format("Recording alt settings: %u\n", (unsigned)plans.size());
	for (size_t i = 0; i < plans.size(); i++)
	{
		const StreamPlan& p = plans[i];
		s += Format("  interface %u alt %u: %s, %u ch, %u-byte slots, %u-bit, endpoint 0x%02X %s, %s",
			p.alt->interfaceNumber, p.alt->alternateSetting, FormatName(*p.alt), p.alt->nrChannels, p.alt->subslotSize,
			p.alt->bitResolution, p.data->address, SyncTypeName(p.data->Sync()), UsageTypeName(p.data->Usage()));
		s += p.clock ? Format(", clock source %u\n", p.clock->id) : ", clock source not found\n";
	}

	if (!cfg.warnings.empty())
	{
		s += "\nWarnings:\n";
		for (size_t i = 0; i < cfg.warnings.size(); i++)
			s += "  " + cfg.warnings[i] + "\n";
	}
	return s;
}

} // namespace uac2
