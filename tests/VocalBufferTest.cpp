// SPDX-License-Identifier: GPL-2.0-or-later
#include <QTemporaryDir>
#include <QtTest>
#include <SDL2/SDL_version.h>
#include <cmath>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

#include "SampleDecoder.h"
#include "VocalRecorder.h"

namespace lmms {

class VocalBufferTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_temp;

	// Unique, exactly representable samples make gaps, duplicates, reordering
	// and mistaken channel selection observable after decoding the actual WAV.
	static float marker(int frame) { return (frame + 1) / 1048576.f; }

	static void send(VocalRecorder& recorder, int first, int count)
	{
		std::vector<float> packet(2 * count);
		for (int i = 0; i < count; ++i)
		{
			packet[2 * i] = marker(first + i);
			packet[2 * i + 1] = -0.5f;
		}
		VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(packet.data()), count * 2 * sizeof(float));
	}

	static void checkPrefix(const VocalRecorder::Result& result, int count, int rejected)
	{
		QCOMPARE(result.receivedFrames, quint64(count + rejected));
		QCOMPARE(result.acceptedFrames, quint64(count));
		QCOMPARE(result.rejectedFrames, quint64(rejected));
		QCOMPARE(result.frames, count);
		QVERIFY(!result.path.isEmpty());
		const auto wav = SampleDecoder::decode(result.path);
		QVERIFY(wav);
		QCOMPARE(wav->data.size(), std::size_t(count));
		for (int i = 0; i < count; ++i)
		{
			if (wav->data[i].left() != marker(i)) { QFAIL(qPrintable(QString("Mismatch at frame %1").arg(i))); }
		}
	}

	VocalRecorder::Result record(std::span<float> samples, int channels, VocalRecorder::Input input)
	{
		VocalRecorder recorder;
		recorder.m_channels.store(channels);
		VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(samples.data()), static_cast<int>(samples.size_bytes()));
		recorder.m_stopped.store(true);
		recorder.writeTake(m_temp.path(), input, {});
		return recorder.stop();
	}

private slots:
	void initTestCase() { QVERIFY(m_temp.isValid()); }

	void inputFormatValidation()
	{
		using Input = VocalRecorder::Input;
		SDL_AudioSpec spec{};
		spec.freq = VocalRecorder::SampleRate;
		spec.format = AUDIO_F32SYS;
		spec.samples = 512;
		spec.channels = 1;
		QVERIFY(VocalRecorder::validateFormat(spec, Input::Mix).isEmpty());
		QVERIFY(VocalRecorder::validateFormat(spec, Input::Left).isEmpty());
		QVERIFY(!VocalRecorder::validateFormat(spec, Input::Right).isEmpty());
		for (int channels : {0, 3, 4, 6, 8})
		{
			spec.channels = channels;
			QVERIFY(!VocalRecorder::validateFormat(spec, Input::Mix).isEmpty());
			QVERIFY(!VocalRecorder::validateFormat(spec, Input::Left).isEmpty());
		}
		spec.channels = 2;
		QVERIFY(VocalRecorder::validateFormat(spec, Input::Right).isEmpty());
		QVERIFY(!VocalRecorder::validateFormat(spec, static_cast<Input>(99)).isEmpty());
		// Native rates may differ, but the callback must already be 48 kHz.
		for (int rate : {0, 44100, 96000})
		{
			spec.freq = rate;
			QVERIFY(!VocalRecorder::validateFormat(spec, Input::Mix).isEmpty());
		}
		spec.freq = VocalRecorder::SampleRate;
		spec.format = AUDIO_S16SYS;
		QVERIFY(!VocalRecorder::validateFormat(spec, Input::Mix).isEmpty());
		spec.format = AUDIO_F32SYS;
		spec.samples = 0;
		QVERIFY(!VocalRecorder::validateFormat(spec, Input::Mix).isEmpty());
	}

	void trueMono()
	{
		std::vector<float> signal(4099); // An odd number of mono frames is a complete packet.
		for (int i = 0; i < 4099; ++i) { signal[i] = (i - 2048) / 4096.f; }
		for (auto input : {VocalRecorder::Input::Mix, VocalRecorder::Input::Left})
		{
			const auto result = record(signal, 1, input);
			QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
			QVERIFY(result.channelWarning.isEmpty());
			QCOMPARE(result.receivedFrames, quint64{4099});
			QCOMPARE(result.acceptedFrames, result.receivedFrames);
			QCOMPARE(result.frames, 4099);
			const auto wav = SampleDecoder::decode(result.path);
			QVERIFY(wav);
			QCOMPARE(wav->data.size(), signal.size());
			for (std::size_t i = 0; i < signal.size(); ++i)
			{
				QCOMPARE(wav->data[i].left(), signal[i]);
				QCOMPARE(wav->data[i].right(), signal[i]);
			}
		}
	}

	void stereoSeparation()
	{
		using Input = VocalRecorder::Input;
		const auto check = [&](Input input, float left, float right, float expected, bool warn) {
			float signal[]{left, right, -left, -right};
			const auto result = record(signal, 2, input);
			QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
			QCOMPARE(!result.channelWarning.isEmpty(), warn);
			QCOMPARE(result.peak, std::abs(expected));
			const auto wav = SampleDecoder::decode(result.path);
			QVERIFY(wav);
			QCOMPARE(wav->data.size(), std::size_t{2});
			QCOMPARE(wav->data[0].left(), expected);
			QCOMPARE(wav->data[1].right(), -expected);
		};
		check(Input::Mix, 0.5f, 0.5f, 0.5f, false);
		check(Input::Mix, 0.5f, -0.5f, 0.f, true);
		check(Input::Left, 0.5f, -0.5f, 0.5f, false);
		check(Input::Right, 0.5f, -0.5f, -0.5f, false);
		check(Input::Mix, 0.5f, 0.f, 0.25f, true);
		check(Input::Mix, 0.f, 0.5f, 0.25f, true);
		check(Input::Left, 0.5f, 0.f, 0.5f, false);
		check(Input::Right, 0.f, 0.5f, 0.5f, false);
		check(Input::Right, 0.5f, 0.f, 0.f, true);
		check(Input::Mix, 0.f, 0.f, 0.f, false);
	}

	void liveChannelAdvice()
	{
		VocalRecorder recorder;
		std::promise<bool> ready;
		auto opened = ready.get_future();
		recorder.m_worker = std::thread(&VocalRecorder::writeTake, &recorder, m_temp.path(),
			VocalRecorder::Input::Mix, std::move(ready));
		QVERIFY(opened.get());
		float inverted[]{0.5f, -0.5f};
		VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(inverted), sizeof(inverted));
		QTRY_VERIFY_WITH_TIMEOUT(!recorder.channelWarning().isEmpty(), 3000);
		float aligned[]{0.5f, 0.5f};
		VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(aligned), sizeof(aligned));
		QTRY_VERIFY_WITH_TIMEOUT(recorder.frames() == 2, 3000);
		QVERIFY(recorder.channelWarning().isEmpty());
		const auto result = recorder.stop();
		QVERIFY(result.error.isEmpty() && result.channelWarning.isEmpty());
		const auto wav = SampleDecoder::decode(result.path);
		QVERIFY(wav && wav->data.size() == 2);
		QCOMPARE(wav->data[0].left(), 0.f);
		QCOMPARE(wav->data[1].left(), 0.5f);
	}

#if SDL_VERSION_ATLEAST(2, 0, 7)
	void convertedRates()
	{
		// Use SDL's stream conversion directly. No device is opened.
		for (int sourceRate : {44100, 48000, 96000})
		{
			std::vector<float> source(10 * sourceRate);
			for (std::size_t i = 0; i < source.size(); ++i)
			{
				source[i] = 0.5f * std::sin(2 * std::numbers::pi * 1000 * i / sourceRate);
			}
			using Stream = std::unique_ptr<SDL_AudioStream, decltype(&SDL_FreeAudioStream)>;
			Stream stream{SDL_NewAudioStream(AUDIO_F32SYS, 1, sourceRate, AUDIO_F32SYS, 1, 48000), SDL_FreeAudioStream};
			QVERIFY2(stream, SDL_GetError());
			QVERIFY2(SDL_AudioStreamPut(stream.get(), source.data(), static_cast<int>(source.size() * sizeof(float))) == 0,
				SDL_GetError());
			QVERIFY2(SDL_AudioStreamFlush(stream.get()) == 0, SDL_GetError());
			const int bytes = SDL_AudioStreamAvailable(stream.get());
			QVERIFY(bytes > 0 && bytes % sizeof(float) == 0);
			std::vector<float> converted(bytes / sizeof(float));
			QCOMPARE(SDL_AudioStreamGet(stream.get(), converted.data(), bytes), bytes);
			const auto result = record(converted, 1, VocalRecorder::Input::Mix);
			QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
			QVERIFY(std::abs(result.frames - 480000) <= 48); // Within 1 ms over ten seconds.
			const auto wav = SampleDecoder::decode(result.path);
			QVERIFY(wav);
			QCOMPARE(wav->sampleRate, 48000);
			QCOMPARE(wav->data.size(), converted.size());
			// Ignore filter start/stop transients. Count rising zero crossings in eight seconds.
			int cycles = 0;
			for (int i = 48000; i < 9 * 48000; ++i)
			{
				if (wav->data[i - 1].left() <= 0.f && wav->data[i].left() > 0.f) { ++cycles; }
			}
			QVERIFY(std::abs(cycles / 8. - 1000.) <= 1.);
		}
	}
#endif

	void stalledConsumerThenWrap()
	{
		VocalRecorder recorder;
		int sent = 0;
		const auto feed = [&](int frames) {
			send(recorder, sent, frames);
			sent += frames;
		};

		// Hold the writer off for over 250 ms with 300 ms of audio queued.
		feed(0);
		feed(14400);
		QTest::qSleep(275);
		QCOMPARE(recorder.frames(), 0);
		QVERIFY(!recorder.interrupted());
		std::promise<bool> ready;
		auto opened = ready.get_future();
		recorder.m_worker = std::thread(&VocalRecorder::writeTake, &recorder, m_temp.path(),
			VocalRecorder::Input::Left, std::move(ready));
		QVERIFY(opened.get());

		// Cross two physical ring boundaries, allowing the consumer to catch
		// up when this faster-than-realtime producer has no remaining space.
		for (int round = 0; round < 64; ++round)
		{
			for (int block : {1, 17, 511, 1023, 128, 4097, 4096, 3})
			{
				QTRY_VERIFY_WITH_TIMEOUT(recorder.m_audio.free() / 2 >= std::size_t(block), 3000);
				feed(block);
			}
		}
		const auto result = recorder.stop(); // Must drain the final partial block.
		QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
		checkPrefix(result, sent, 0);
	}

	void exactCapacityThenOverflow()
	{
		VocalRecorder recorder;
		const int capacity = static_cast<int>(recorder.m_audio.free() / 2);
		QVERIFY(capacity > 0);
		send(recorder, 0, capacity);
		QVERIFY(!recorder.interrupted());
		QCOMPARE(recorder.m_audio.free() / 2, std::size_t{0});
		send(recorder, capacity, 1);
		QVERIFY(recorder.interrupted());
		send(recorder, capacity + 1, 321);
		recorder.writeTake(m_temp.path(), VocalRecorder::Input::Left, {});
		const auto result = recorder.stop();
		QVERIFY(!result.error.isEmpty());
		checkPrefix(result, capacity, 322);
		QCOMPARE(recorder.stop().error, result.error);
	}

	void oversizedFirstPacket()
	{
		VocalRecorder recorder;
		const int tooMany = static_cast<int>(recorder.m_audio.free() / 2) + 1;
		send(recorder, 0, tooMany);
		send(recorder, tooMany, 1);
		QVERIFY(recorder.interrupted());
		const auto result = recorder.stop();
		QVERIFY(!result.error.isEmpty());
		QVERIFY(result.path.isEmpty());
		QCOMPARE(result.receivedFrames, quint64(tooMany + 1));
		QCOMPARE(result.rejectedFrames, result.receivedFrames);
		QCOMPARE(result.acceptedFrames, quint64{0});
		QCOMPARE(result.frames, 0);
	}

	void partialPacketAtLimit()
	{
		VocalRecorder recorder{4101};
		send(recorder, 0, 4096);
		send(recorder, 4096, 17);
		QVERIFY(recorder.interrupted());
		send(recorder, 4113, 3);
		recorder.writeTake(m_temp.path(), VocalRecorder::Input::Left, {});
		const auto result = recorder.stop();
		QVERIFY(!result.error.isEmpty());
		checkPrefix(result, 4101, 15);
	}

	void incompleteStereoPacket()
	{
		VocalRecorder recorder;
		send(recorder, 0, 7);
		float malformed[3]{};
		VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(malformed), sizeof(malformed));
		QVERIFY(recorder.interrupted());
		send(recorder, 8, 1);
		recorder.writeTake(m_temp.path(), VocalRecorder::Input::Left, {});
		const auto result = recorder.stop();
		QVERIFY(!result.error.isEmpty());
		checkPrefix(result, 7, 2); // Only whole input frames enter the accounting.
	}

	void exactDeviceNameRequired()
	{
		const QStringList inputs{"Front mic", "USB microphone", "USB microphone"};
		QVERIFY(VocalRecorder::validateDevice({}, inputs).isEmpty());
		QVERIFY(VocalRecorder::validateDevice("Front mic", inputs).isEmpty());
		QVERIFY(!VocalRecorder::validateDevice("front mic", inputs).isEmpty());
		QVERIFY(!VocalRecorder::validateDevice("USB microphone", inputs).isEmpty());
		QVERIFY(!VocalRecorder::validateDevice("Front mic", {}).isEmpty());
	}

	void deviceInterruption()
	{
		QVERIFY2(SDL_AudioInit("dummy") == 0, SDL_GetError());
		QCOMPARE(QByteArray(SDL_GetCurrentAudioDriver()), QByteArray("dummy"));
		VocalRecorder failed;
		QVERIFY(!failed.start({}, VocalRecorder::Input::Left, {})); // Writer rejects empty destination.
		QVERIFY(!failed.stop().error.isEmpty());
		QVERIFY(!failed.m_worker.joinable());
		QCOMPARE(failed.m_device, SDL_AudioDeviceID{0});

		VocalRecorder recorder;
		QVERIFY(recorder.start({}, VocalRecorder::Input::Left, m_temp.path()));
		QTRY_VERIFY_WITH_TIMEOUT(recorder.frames() > 0, 3000);
		SDL_PauseAudioDevice(recorder.m_device, 1);
		QVERIFY(recorder.interrupted());
		SDL_PauseAudioDevice(recorder.m_device, 0);
		QVERIFY(recorder.interrupted());
		const auto result = recorder.stop();
		QVERIFY(!result.error.isEmpty());
		QCOMPARE(result.acceptedFrames, quint64(result.frames));
		QCOMPARE(result.receivedFrames, result.acceptedFrames + result.rejectedFrames);

#if SDL_VERSION_ATLEAST(2, 0, 4)
		VocalRecorder removed;
		QVERIFY(removed.start({}, VocalRecorder::Input::Left, m_temp.path()));
		QTRY_VERIFY_WITH_TIMEOUT(removed.frames() > 0, 3000);
		SDL_Event event{};
		event.adevice.type = SDL_AUDIODEVICEREMOVED;
		event.adevice.which = removed.m_device;
		VocalRecorder::watchDevice(&removed, &event); // Playback endpoint.
		QVERIFY(!removed.interrupted());
		event.adevice.iscapture = 1;
		event.adevice.which = removed.m_device + 1;
		VocalRecorder::watchDevice(&removed, &event); // Another microphone.
		QVERIFY(!removed.interrupted());
		event.adevice.which = removed.m_device;
		VocalRecorder::watchDevice(&removed, &event);
		QVERIFY(removed.interrupted());
		const auto take = removed.stop();
		QVERIFY(!take.error.isEmpty());
		QVERIFY(!take.path.isEmpty());
		QCOMPARE(take.acceptedFrames, quint64(take.frames));
#endif
		SDL_AudioQuit();
	}
};

} // namespace lmms

QTEST_GUILESS_MAIN(lmms::VocalBufferTest)
#include "VocalBufferTest.moc"
