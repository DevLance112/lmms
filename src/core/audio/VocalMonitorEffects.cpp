// SPDX-License-Identifier: GPL-2.0-or-later
#include "VocalMonitorEffects.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <new>

#include <QCoreApplication>
#include <QDomDocument>

#include "DspEffectLibrary.h"
#include "Effect.h"
#include "Mixer.h"
#include "VocalMonitor.h"

// Use the same Soundpipe algorithm and delay layout as the native ReverbSC
// plug-in. Its DSP state belongs only to this monitor.
extern "C" {
#include "../../../plugins/ReverbSC/base.h"
#include "../../../plugins/ReverbSC/dcblock.h"
#include "../../../plugins/ReverbSC/revsc.h"
}

namespace lmms {
namespace {

QString tr(const char* message)
{
	return QCoreApplication::translate("VocalMonitor", message);
}

bool dynamicValue(const AutomatableModel& model)
{
	return model.isLinked() || model.isAutomatedOrControlled();
}

bool read(const QDomElement& controls, const char* name, float low, float high, float& value)
{
	bool ok = false;
	value = controls.attribute(name).toFloat(&ok);
	return ok && std::isfinite(value) && value >= low && value <= high;
}

struct Stage
{
	enum class Type { Amplifier, BassBooster, Reverb };
	Type type = Type::Amplifier;
	float wet = 1.f;
	float leftGain = 1.f;
	float rightGain = 1.f;
	using Boost = DspEffectLibrary::FastBassBoost;
	Boost initialBoost{100.f, 1.f, 2.f};
	DspEffectLibrary::MonoToStereoAdaptor<Boost> boost{initialBoost};
	sp_revsc reverb{};
	sp_dcblock leftBlock{}, rightBlock{};

	Stage() = default;
	Stage(const Stage&) = delete;
	Stage& operator=(const Stage&) = delete;
	~Stage()
	{
		if (reverb.aux.ptr) { sp_auxdata_free(&reverb.aux); }
	}

	void amplifier(float volume, float pan, float left, float right)
	{
		type = Type::Amplifier;
		// AmplifierEffect::processImpl with the constant controls folded.
		leftGain = left * 0.01f * std::min(1.f, 1.f - pan * 0.01f) * (volume * 0.01f);
		rightGain = right * 0.01f * std::min(1.f, 1.f + pan * 0.01f) * (volume * 0.01f);
	}

	bool reverbSC(sp_data& context, float inputDb, float size, float color, float outputDb)
	{
		type = Type::Reverb;
		if (sp_revsc_init(&context, &reverb) != SP_OK) { return false; }
		sp_dcblock_init(&context, &leftBlock, 1);
		sp_dcblock_init(&context, &rightBlock, 1);
		leftGain = fastPow10f(inputDb / 20.f);
		rightGain = fastPow10f(outputDb / 20.f);
		reverb.feedback = size;
		reverb.lpfreq = color;
		return true;
	}

	bool load(sp_data& context, const QString& name, const QDomElement& settings)
	{
		// Read scalar controls only. Never restore a serialized plug-in or
		// import journal IDs, controller links, automation or opaque data.
		if (!read(settings, "wet", -1.f, 1.f, wet)) { return false; }
		if (name == "amplifier")
		{
			const auto controls = settings.firstChildElement("AmplifierControls");
			float volume, pan, left, right;
			if (!read(controls, "volume", 0, 200, volume) || !read(controls, "pan", -100, 100, pan)
				|| !read(controls, "left", 0, 200, left) || !read(controls, "right", 0, 200, right)) { return false; }
			amplifier(volume, pan, left, right);
			return true;
		}
		if (name == "bassbooster")
		{
			const auto controls = settings.firstChildElement("bassboostercontrols");
			float frequency, gain, ratio;
			if (!read(controls, "freq", 50, 200, frequency) || !read(controls, "gain", 0.1f, 5, gain)
				|| !read(controls, "ratio", 0.1f, 10, ratio)) { return false; }
			type = Type::BassBooster;
			initialBoost = Boost(frequency * (context.sr / 44100.f), gain, ratio);
			boost.leftFX() = boost.rightFX() = initialBoost;
			return true;
		}
		if (name == "reverbsc")
		{
			const auto controls = settings.firstChildElement("ReverbSCControls");
			float inputDb, size, color, outputDb;
			if (!read(controls, "input_gain", -60, 15, inputDb) || !read(controls, "size", 0, 1, size)
				|| !read(controls, "color", 100, 15000, color) || !read(controls, "output_gain", -60, 15, outputDb))
			{
				return false;
			}
			return reverbSC(context, inputDb, size, color, outputDb);
		}
		return false;
	}

	void reset() noexcept
	{
		if (type == Type::BassBooster) { boost.leftFX() = boost.rightFX() = initialBoost; }
		if (type != Type::Reverb) { return; }
		// Clear previous microphone samples without reinitializing Soundpipe
		// (the initializer allocates memory). Preserve delay modulation phase.
		std::memset(reverb.aux.ptr, 0, reverb.aux.size);
		for (auto& line : reverb.delayLines) { line.filterState = 0.f; }
		leftBlock.inputs = leftBlock.outputs = rightBlock.inputs = rightBlock.outputs = 0.f;
	}

	void process(sp_data& context, float& left, float& right) noexcept
	{
		float l = left, r = right;
		switch (type)
		{
		case Type::Amplifier:
			l *= leftGain;
			r *= rightGain;
			break;
		case Type::BassBooster:
			boost.nextSample(l, r);
			break;
		case Type::Reverb:
		{
			float inL = l * leftGain, inR = r * leftGain;
			float wetL{}, wetR{};
			sp_revsc_compute(&context, &reverb, &inL, &inR, &wetL, &wetR);
			sp_dcblock_compute(&context, &leftBlock, &wetL, &l);
			sp_dcblock_compute(&context, &rightBlock, &wetR, &r);
			l *= rightGain;
			r *= rightGain;
			break;
		}
		}
		left = left * (1.f - wet) + l * wet;
		right = right * (1.f - wet) + r * wet;
	}
};

} // namespace

struct VocalMonitorEffects::State
{
	sp_data context{};
	std::array<Stage, 8> stages;
	std::size_t count = 0;
	bool dirty = false;
};

VocalMonitorEffects::VocalMonitorEffects() = default;
VocalMonitorEffects::~VocalMonitorEffects() = default;

bool VocalMonitorEffects::prepare(int mixerIndex, int rate, QString& error)
{
	auto mixer = Engine::mixer();
	if (!mixer || mixerIndex < 0 || mixerIndex >= mixer->numChannels())
	{
		error = tr("The selected mixer channel is unavailable.");
		return false;
	}
	auto& chain = mixer->mixerChannel(mixerIndex)->m_fxChain;
	if (dynamicValue(chain.m_enabledModel) || !chain.m_enabledModel.value())
	{
		error = tr("Choose a mixer channel with effects enabled and a fixed effect rack switch.");
		return false;
	}
	auto state = std::make_unique<State>();
	state->context.sr = rate;
	for (auto effect : chain.m_effects)
	{
		// Reject unavailable or unsupported effects before requesting any
		// plug-in state. Only the three known native effects are serialized.
		if (!effect || !effect->isOkay() || !effect->descriptor() || effect->dontRun())
		{
			error = tr("The selected effects rack contains an unavailable effect.");
			return false;
		}
		const auto name = QString::fromUtf8(effect->descriptor()->name);
		if (name != "reverbsc" && name != "amplifier" && name != "bassbooster")
		{
			error = tr("Monitoring supports racks containing only Amplifier, Bass Booster and ReverbSC.");
			return false;
		}
		for (const auto model : effect->findChildren<AutomatableModel*>())
		{
			if (dynamicValue(*model))
			{
				error = tr("Choose effects without automation, controller connections or linked controls.");
				return false;
			}
		}
		if (!effect->isEnabled()) { continue; }
		if (state->count == state->stages.size())
		{
			error = tr("Monitor up to eight enabled effects at once.");
			return false;
		}
		QDomDocument doc;
		auto settings = doc.createElement("effect");
		effect->saveSettings(doc, settings);
		if (!state->stages[state->count].load(state->context, name, settings))
		{
			error = tr("Cannot prepare %1 for headphone monitoring. Check the effect controls and available memory.").arg(name);
			return false;
		}
		++state->count;
	}
	if (!state->count)
	{
		error = tr("The selected mixer channel has no enabled effects.");
		return false;
	}
	m_state = std::move(state);
	m_rate = rate;
	return true;
}

bool VocalMonitorEffects::prepareReference(int rate, QString& error)
{
	auto state = std::make_unique<State>();
	state->context.sr = rate;
	state->stages[0].amplifier(80, 0, 100, 100);
	state->stages[1].wet = 0.35f;
	if (!state->stages[1].reverbSC(state->context, 0, 0.89f, 10000, 0))
	{
		error = tr("Cannot allocate the reference reverb.");
		return false;
	}
	state->count = 2;
	m_state = std::move(state);
	m_rate = rate;
	return true;
}

void VocalMonitorEffects::process(float& left, float& right) noexcept
{
	m_state->dirty = true;
	for (std::size_t i = 0; i < m_state->count; ++i)
	{
		m_state->stages[i].process(m_state->context, left, right);
	}
}

void VocalMonitorEffects::reset() noexcept
{
	if (!m_state->dirty) { return; }
	for (std::size_t i = 0; i < m_state->count; ++i) { m_state->stages[i].reset(); }
	m_state->dirty = false;
}

bool VocalMonitor::prepareEffects(int mixerIndex, QString& error)
try
{
	error.clear();
	auto engine = Engine::audioEngine();
	if (!engine || m_owner || m_written.load() || m_effects.rate() || !supported(1, engine->outputSampleRate()))
	{
		error = tr("Choose the effects before starting a new monitor session.");
		return false;
	}
	const auto guard = engine->requestChangesGuard();
	return m_effects.prepare(mixerIndex, engine->outputSampleRate(), error);
}
catch (const std::bad_alloc&)
{
	error = tr("Not enough memory for monitoring effects.");
	return false;
}

bool VocalMonitor::prepareReferenceEffects(QString& error)
try
{
	error.clear();
	auto engine = Engine::audioEngine();
	if (!engine || m_output != Output::TimingOnly || m_owner || m_written.load() || m_effects.rate()
		|| !supported(1, engine->outputSampleRate()))
	{
		error = tr("Use a new silent timing monitor for the reference test.");
		return false;
	}
	return m_effects.prepareReference(engine->outputSampleRate(), error);
}
catch (const std::bad_alloc&)
{
	error = tr("Not enough memory for the reference effects.");
	return false;
}

} // namespace lmms
