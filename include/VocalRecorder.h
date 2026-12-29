// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef LMMS_VOCAL_RECORDER_H
#define LMMS_VOCAL_RECORDER_H

#include <atomic>
#include <future>
#include <thread>

#include <QString>
#include <SDL2/SDL_audio.h>

#include "LocklessRingBuffer.h"

namespace lmms {

// One instance per take. Only the SDL callback writes to the ring and only the
// file worker reads it. All public methods run on the owning (GUI) thread.
class VocalRecorder
{
public:
	enum class Input { Mix, Left, Right };
	struct Result
	{
		QString path;
		QString error;
		int frames = 0;
		float peak = 0;
	};

	static constexpr int SampleRate = 48000;
	static constexpr int MaxSeconds = 600;

	VocalRecorder() = default;
	~VocalRecorder();
	VocalRecorder(const VocalRecorder&) = delete;
	VocalRecorder& operator=(const VocalRecorder&) = delete;

	// Empty device name explicitly requests the system default.
	bool start(const QString& device, Input input, const QString& directory);
	Result stop();
	bool interrupted() const;
	int frames() const { return m_frames.load(); }
	float takePeak() { return m_peak.exchange(0.f); }

private:
	friend class VocalRecorderTest;
	static void SDLCALL capture(void* user, Uint8* bytes, int length) noexcept;
	void writeTake(QString directory, Input input, std::promise<bool> ready);

	// Interleaved float stereo. Ring has >1 second of headroom at 48 kHz.
	LocklessRingBuffer<float> m_audio{1 << 19};
	LocklessRingBufferReader<float> m_reader{m_audio};
	SDL_AudioDeviceID m_device = 0;
	std::atomic<bool> m_overrun{false};
	std::atomic<bool> m_stopped{false};
	std::atomic<bool> m_finished{false};
	std::atomic<int> m_frames{0};
	std::atomic<float> m_peak{0};
	std::thread m_worker;
	Result m_result; // Read only after the writer has joined.
};

} // namespace lmms

#endif
