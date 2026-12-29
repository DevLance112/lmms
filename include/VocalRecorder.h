// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef LMMS_VOCAL_RECORDER_H
#define LMMS_VOCAL_RECORDER_H

#include <array>
#include <atomic>
#include <future>
#include <thread>

#include <QString>
#include <QStringList>
#include <QVector>
#include <SDL2/SDL_audio.h>
#include <SDL2/SDL_events.h>

#include "LocklessRingBuffer.h"

namespace lmms {

class VocalMonitor;

// One instance per take. Only the SDL callback writes to the ring and only the
// file worker reads it. All public methods run on the owning (GUI) thread.
class VocalRecorder
{
public:
	enum class Input { Mix, Left, Right, Split };
	struct Take
	{
		QString path;
		int frames;
		int pass; // Zero-based, including the final partial pass.
		int channel; // Zero for a mono take. Split creates two files (0 = left, 1 = right).
	};
	// SDL callback arrival times, not hardware timestamps. Only the capture
	// thread updates these counters. The owner gets a snapshot after Stop.
	struct Timing
	{
		qint64 firstPacketUs = 0;
		qint64 lastPacketUs = 0;
		quint64 firstPacketFrames = 0;
		quint64 lastPacketFrames = 0;
		quint64 packets = 0;
		void observe(qint64 arrivalUs, quint64 frames, quint64 cumulativeFrames) noexcept;
		double driftRate() const { return m_variance > 0 ? m_covariance / m_variance : 0.; }

	private:
		double m_meanTime = 0, m_meanError = 0, m_variance = 0, m_covariance = 0;
	};
	struct PairTiming
	{
		bool available = false;
		bool driftAvailable = false;
		double startSkewMs = 0; // B's first packet time minus A's
		double durationDeltaMs = 0; // B's saved duration minus A's
		double driftMs = 0; // Estimated excess audio delivered by B over the common observation span
		QString warning;
	};
	struct Result
	{
		QString path; // First published WAV, for single-file callers.
		QVector<Take> takes; // In pass order, then channel order.
		QString error;
		int frames = 0; // Total input frames written to every selected channel across all passes.
		float peak = 0;
		// Whole input frames. A disk failure can leave frames < acceptedFrames.
		quint64 receivedFrames = 0;
		quint64 acceptedFrames = 0;
		quint64 rejectedFrames = 0;
		QString channelWarning; // Advice for a new take. The recorded gain is never changed automatically.
		Timing timing;
	};

	static constexpr int SampleRate = 48000;
	static constexpr int MaxSeconds = 600;
	static constexpr int MaxPasses = 100;
	// A muted USB microphone can deliver dither instead of literal zeros.
	static constexpr float QuietPeak = 0.000032f; // about -90 dBFS

	VocalRecorder() = default;
	~VocalRecorder();
	VocalRecorder(const VocalRecorder&) = delete;
	VocalRecorder& operator=(const VocalRecorder&) = delete;

	// Configure before start(). The monitor must outlive stop(). Only the first
	// pass includes the extra input latency, for a non-destructive clip trim.
	void setMonitor(VocalMonitor* monitor) { if (!m_started && !m_stopped) { m_monitor = monitor; } }
	// Zero passes records until manual Stop or the session limit.
	void setLoop(double framesPerPass, int leadFrames = 0, int passes = 0);
	// Recent 20 ms peak bins, oldest first. Channel 1 is only available in Split.
	QVector<float> preview(int channel = 0) const;

	// Empty device name explicitly requests the system default.
	bool start(const QString& device, Input input, const QString& directory);
	// Two single-use recorders, one named endpoint each. Only A can monitor.
	// stop() on either also stops the pair. Each retains its own dry result.
	bool startPair(const QString& device, Input input, const QString& directory,
		VocalRecorder& other, const QString& otherDevice, Input otherInput);
	void stopPair(VocalRecorder& other);
	static PairTiming pairTiming(const Result& a, const Result& b);
	Result stop();
	bool interrupted() const;
	int inputChannels() const { return m_started ? static_cast<int>(m_channels.load()) : 0; }
	QString channelWarning() const;
	int frames() const { return m_frames.load(); }
	float takePeak() { return m_peak.exchange(0.f); }

private:
	friend class VocalRecorderTest;
	friend class VocalBufferTest;
	friend class VocalLongTakeTest;
	explicit VocalRecorder(std::size_t frameLimit) : m_frameLimit(frameLimit) {}
	enum class CaptureEnd { None, Overrun, Malformed, Limit };
	enum class Gate { Priming, Live, Closed };
	enum class ChannelIssue { None, LeftOnly, RightOnly, Cancellation, SilentLeft, SilentRight };
	static_assert(std::atomic<Gate>::is_always_lock_free && std::atomic<CaptureEnd>::is_always_lock_free && std::atomic<bool>::is_always_lock_free
		&& std::atomic<std::size_t>::is_always_lock_free);

	static void SDLCALL capture(void* user, Uint8* bytes, int length) noexcept;
	static int SDLCALL watchDevice(void* user, SDL_Event* event) noexcept;
	static QString validateDevice(const QString& name, const QStringList& inputs);
	static QString validatePair(const QString& a, const QString& b, const QStringList& inputs);
	static QString validateFormat(const SDL_AudioSpec& spec, Input input);
	bool prepare(const QString& device, Input input, const QString& directory);
	bool begin();
	void closeInput();
	void linkPair(VocalRecorder& other);
	void closeGate() const noexcept { if (m_gate) { m_gate->store(Gate::Closed); } }
	void endCapture(CaptureEnd end) noexcept { m_captureEnd.store(end); closeGate(); }
	std::size_t endOfPass(int pass) const;
	void writeTake(QString directory, Input input, std::promise<bool> ready);

	VocalMonitor* m_monitor = nullptr;
	// Set before either writer starts, cleared only after both callbacks and
	// workers have stopped. Only GUI code follows the non-owning peer link.
	VocalRecorder* m_peer = nullptr;
	std::atomic<Gate> m_pairGate{Gate::Priming};
	std::atomic<Gate>* m_gate = nullptr;
	double m_framesPerPass = 0;
	int m_leadFrames = 0;
	int m_requestedPasses = 0;
	// One spare slot protects the oldest visible bin while publishing the next.
	static constexpr int PreviewBins = 500;
	struct Preview
	{
		void add(float magnitude);
		float peak = 0.f; // Only the writer touches the unfinished bin.
		int frames = 0;
		std::array<std::atomic<float>, PreviewBins + 1> bins{};
		std::atomic<int> count{0};
	};
	std::array<Preview, 2> m_preview;

	// Mono or interleaved stereo. The format is fixed before unpausing capture.
	std::atomic<std::size_t> m_channels{2};
	LocklessRingBuffer<float> m_audio{1 << 19};
	LocklessRingBufferReader<float> m_reader{m_audio};
	const std::size_t m_frameLimit = SampleRate * MaxSeconds;
	std::size_t m_sessionLimit = m_frameLimit;
	// Only the producer touches these until SDL_CloseAudioDevice returns.
	quint64 m_received = 0;
	std::size_t m_accepted = 0;
	Timing m_timing;
	std::atomic<CaptureEnd> m_captureEnd{CaptureEnd::None};
	mutable std::atomic<bool> m_deviceLost{false};
	SDL_AudioDeviceID m_device = 0;
	bool m_started = false;
	bool m_finalized = false;
	std::atomic<bool> m_stopped{false};
	std::atomic<bool> m_finished{false};
	std::atomic<ChannelIssue> m_channelIssue{ChannelIssue::None};
	std::atomic<int> m_frames{0};
	std::atomic<float> m_peak{0};
	std::thread m_worker;
	Result m_result; // Read only after the writer has joined.
};

} // namespace lmms

#endif
