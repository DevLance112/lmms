// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef LMMS_VOCAL_MONITOR_EFFECTS_H
#define LMMS_VOCAL_MONITOR_EFFECTS_H

#include <memory>

class QString;

namespace lmms {

// Monitor-owned DSP. No live mixer, plug-in, controller or project references
// are retained after preparation. The output callback owns all mutable state.
class VocalMonitorEffects
{
public:
	VocalMonitorEffects();
	~VocalMonitorEffects();

	bool prepare(int mixerIndex, int rate, QString& error);
	bool prepareReference(int rate, QString& error);

	int rate() const noexcept { return m_rate; } // zero = straight through
	void process(float& left, float& right) noexcept;
	void reset() noexcept;

private:
	struct State;
	std::unique_ptr<State> m_state;
	int m_rate = 0;
};

} // namespace lmms
#endif
