// SPDX-License-Identifier: GPL-2.0-or-later
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QtTest>
#include <SDL2/SDL_version.h>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

#include "SampleDecoder.h"
#include "VocalMonitor.h"
#include "VocalRecorder.h"
#include "VocalTakeWriter.h"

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

	static bool startSyntheticWriter(VocalRecorder& recorder, const QString& directory)
	{
		recorder.m_channels.store(1);
		std::promise<bool> ready;
		auto opened = ready.get_future();
		recorder.m_worker = std::thread(&VocalRecorder::writeTake, &recorder, directory,
			VocalRecorder::Input::Mix, std::move(ready));
		return opened.get();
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
		QVERIFY(!VocalRecorder::validateFormat(spec, Input::Split).isEmpty());
		for (int channels : {0, 3, 4, 6, 8})
		{
			spec.channels = channels;
			QVERIFY(!VocalRecorder::validateFormat(spec, Input::Mix).isEmpty());
			QVERIFY(!VocalRecorder::validateFormat(spec, Input::Left).isEmpty());
		}
		spec.channels = 2;
		QVERIFY(VocalRecorder::validateFormat(spec, Input::Right).isEmpty());
		QVERIFY(VocalRecorder::validateFormat(spec, Input::Split).isEmpty());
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

	void monitorKeepsBothInputsDry()
	{
		constexpr auto input = VocalRecorder::Input::Split;
		VocalMonitor monitor{input, true}; // Enable the monitor's low cut.
		monitor.setEnabled(true);
		VocalRecorder recorder;
		recorder.setMonitor(&monitor);
		std::array<float, 2 * 1024> signal;
		for (int i = 0; i < 1024; ++i)
		{
			signal[2 * i] = (i % 17 < 9) ? 0.5f : 0.125f;
			signal[2 * i + 1] = (i % 29 < 10) ? -0.25f : -0.75f;
		}
		const auto expected = signal;
		VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(signal.data()), sizeof(signal));
		VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(signal.data()), sizeof(signal));
		std::array<float, 2 * 256> backing;
		backing.fill(0.375f);
		monitor.mix(backing.data(), 256, 48000);
		QVERIFY(backing[2] > 0.375f && backing[3] < 0.375f);
		// Starve the monitor reader. The dry files must remain gap-free.
		for (int block = 2; block < 12; ++block)
		{
			VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(signal.data()), sizeof(signal));
		}
		recorder.m_stopped.store(true);
		recorder.writeTake(m_temp.path(), input, {});
		const auto result = recorder.stop();
		QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
		QCOMPARE(result.frames, 12 * 1024);
		QCOMPARE(result.takes.size(), 2);
		for (int ch = 0; ch < 2; ++ch)
		{
			const auto wav = SampleDecoder::decode(result.takes[ch].path);
			QVERIFY(wav && wav->data.size() == 12 * 1024);
			for (int i = 0; i < 12 * 1024; ++i)
			{
				QCOMPARE(wav->data[i].left(), expected[2 * (i % 1024) + ch]);
			}
		}
	}

	void splitPassesAndTail()
	{
		// Nonintegral frame boundaries and irregular packets exercise both kinds
		// of split. Only pass zero has the extra frames for input latency.
		constexpr double duration = 12345.375;
		constexpr int lead = 1203;
		for (int tail : {0, 17})
		{
			const int total = lead + qRound(10 * duration) + tail;
			VocalRecorder recorder;
			recorder.setLoop(duration, lead);
			for (int sent = 0; sent < total;)
			{
				const auto count = std::min(1709, total - sent);
				send(recorder, sent, count);
				sent += count;
			}
			recorder.m_stopped.store(true);
			recorder.writeTake(m_temp.path(), VocalRecorder::Input::Split, {});
			const auto result = recorder.stop();
			QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
			QCOMPARE(result.frames, total);
			QCOMPARE(result.acceptedFrames, quint64(total));
			QCOMPARE(result.rejectedFrames, quint64{0});
			QCOMPARE(result.takes.size(), tail ? 22 : 20);
			QCOMPARE(result.path, result.takes.first().path);
			QCOMPARE(result.peak, 0.5f);
			QVERIFY(result.channelWarning.isEmpty());
			QSet<QString> paths;
			int at = 0;
			for (int pass = 0; pass < result.takes.size() / 2; ++pass)
			{
				const auto end = std::min(total, lead + qRound((pass + 1) * duration));
				for (int ch = 0; ch < 2; ++ch)
				{
					const auto& take = result.takes[pass * 2 + ch];
					QCOMPARE(take.pass, pass);
					QCOMPARE(take.channel, ch);
					QCOMPARE(take.frames, end - at);
					QVERIFY(!paths.contains(take.path));
					paths.insert(take.path);
					const auto tag = QString("-P%1-%2-").arg(pass + 1, 3, 10, QLatin1Char('0')).arg(ch ? "R" : "L");
					QVERIFY(QFileInfo(take.path).fileName().contains(tag));
					const auto wav = SampleDecoder::decode(take.path);
					QVERIFY(wav && wav->data.size() == std::size_t(take.frames));
					for (int i = 0; i < take.frames; ++i)
					{
						const auto sample = ch ? -0.5f : marker(at + i);
						if (wav->data[i].left() != sample || wav->data[i].right() != sample)
						{
							QFAIL("A frame crossed channels, was lost or was duplicated");
						}
					}
				}
				at = end;
			}
			QCOMPARE(at, total);
		}
	}

	void splitRecovery()
	{
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		VocalRecorder recorder;
		recorder.setLoop(4096);
		std::promise<bool> ready;
		auto opened = ready.get_future();
		recorder.m_worker = std::thread(&VocalRecorder::writeTake, &recorder, directory.path(),
			VocalRecorder::Input::Split, std::move(ready));
		QVERIFY(opened.get());
		send(recorder, 0, 7096);
		QTRY_COMPARE_WITH_TIMEOUT(recorder.frames(), 7096, 3000);
		const QDir folder{directory.path()};
		// Pass one must already be durable while pass two is still active.
		QCOMPARE(folder.entryList({"*-P001-*.wav"}, QDir::Files).size(), 2);
		const auto parts = folder.entryList({"*-P002-R-*.part"}, QDir::Files | QDir::Hidden | QDir::System);
		QCOMPARE(parts.size(), 1);
		const auto partial = directory.filePath(parts.first());
		QFile conflict{partial.chopped(5) + ".wav"};
		QVERIFY(conflict.open(QIODevice::WriteOnly | QIODevice::NewOnly));
		conflict.close();
		const auto result = recorder.stop();
		QVERIFY(result.error.contains(partial));
		QCOMPARE(result.takes.size(), 3);
		QCOMPARE(result.takes.back().pass, 1);
		QCOMPARE(result.takes.back().channel, 0);
		QCOMPARE(result.takes.back().frames, 3000);
		QCOMPARE(conflict.size(), 0);
		QString error;
		const auto recovered = VocalTakeWriter::recover(partial, error);
		QVERIFY2(!recovered.isEmpty(), qPrintable(error));
		const auto wav = SampleDecoder::decode(recovered);
		QVERIFY(wav && wav->data.size() == 3000);
		QCOMPARE(wav->data.front().left(), -0.5f);
		QCOMPARE(wav->data.back().left(), -0.5f);
	}

	void previewWindow()
	{
		VocalRecorder recorder;
		QVERIFY(recorder.preview().isEmpty());
		std::promise<bool> ready;
		auto opened = ready.get_future();
		recorder.m_worker = std::thread(&VocalRecorder::writeTake, &recorder, m_temp.path(),
			VocalRecorder::Input::Split, std::move(ready));
		QVERIFY(opened.get());
		constexpr int bin = 960;
		int sent = 0;
		// Keep each synthetic burst below the ring's guaranteed stereo capacity
		// even as the reader and writer wrap around the end of storage.
		for (int block : {bin - 1, 2, 120000, 120000, 120000, 122000})
		{
			send(recorder, sent, block);
			sent += block;
			QTRY_COMPARE_WITH_TIMEOUT(recorder.frames(), sent, 3000);
			const auto left = recorder.preview();
			const auto right = recorder.preview(1);
			QCOMPARE(left.size(), std::min(sent / bin, 500));
			QCOMPARE(right.size(), left.size());
			for (int i = 0; i < left.size(); ++i)
			{
				QCOMPARE(left[i], marker((sent / bin - left.size() + i + 1) * bin - 1));
				QCOMPARE(right[i], 0.5f);
			}
		}
		QVERIFY(recorder.preview(-1).isEmpty());
		QVERIFY(recorder.preview(2).isEmpty());
		const auto result = recorder.stop();
		QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
		QCOMPARE(result.takes.size(), 2);
		QCOMPARE(result.frames, sent);
		QCOMPARE(result.rejectedFrames, quint64{0});
	}

	void loopLimits()
	{
		for (int passes : {-1, 51, 101})
		{
			VocalRecorder invalid;
			invalid.setLoop(12000, 0, passes);
			QVERIFY(!invalid.start({}, VocalRecorder::Input::Split, m_temp.path()));
			QVERIFY(!invalid.stop().error.isEmpty());
		}
		VocalRecorder tooLong;
		tooLong.setLoop(14400000, 1, 2);
		QVERIFY(!tooLong.start({}, VocalRecorder::Input::Mix, m_temp.path()));
		VocalRecorder requested;
		requested.setLoop(123.75, 350, 10);
		send(requested, 0, 2048);
		QVERIFY(requested.interrupted());
		requested.writeTake(m_temp.path(), VocalRecorder::Input::Left, {});
		const auto ended = requested.stop();
		QVERIFY2(ended.error.isEmpty(), qPrintable(ended.error));
		QCOMPARE(ended.takes.size(), 10);
		QCOMPARE(ended.frames, 1588);
		QCOMPARE(ended.rejectedFrames, quint64{460});
		for (double duration : {-1., 0.9, 28800001., std::numeric_limits<double>::infinity(),
			std::numeric_limits<double>::quiet_NaN()})
		{
			VocalRecorder invalid;
			invalid.setLoop(duration);
			QVERIFY(!invalid.start({}, VocalRecorder::Input::Mix, m_temp.path()));
			QVERIFY(!invalid.stop().error.isEmpty());
		}
		for (int lead : {-1, 48001})
		{
			VocalRecorder invalid;
			invalid.setLoop(24000, lead);
			QVERIFY(!invalid.start({}, VocalRecorder::Input::Mix, m_temp.path()));
		}
		VocalRecorder recorder;
		recorder.setLoop(123.75, 350);
		constexpr int total = 12725;
		send(recorder, 0, total + 20);
		QVERIFY(recorder.interrupted());
		recorder.writeTake(m_temp.path(), VocalRecorder::Input::Left, {});
		const auto result = recorder.stop();
		QVERIFY(!result.error.isEmpty());
		QCOMPARE(result.takes.size(), VocalRecorder::MaxPasses);
		QCOMPARE(result.frames, total);
		QCOMPARE(result.rejectedFrames, quint64{20});
		QCOMPARE(result.takes.back().pass, 99);
		QCOMPARE(result.takes.back().frames, total - 350 - qRound(99 * 123.75));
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

	void pairedDevicesRequireDistinctNames()
	{
		using Input = VocalRecorder::Input;
		const QStringList inputs{"Front mic", "USB mic"};
		QVERIFY(VocalRecorder::validatePair("Front mic", "USB mic", inputs).isEmpty());
		QVERIFY(!VocalRecorder::validatePair({}, "USB mic", inputs).isEmpty());
		QVERIFY(!VocalRecorder::validatePair("Front mic", {}, inputs).isEmpty());
		QVERIFY(!VocalRecorder::validatePair("Front mic", "Front mic", inputs).isEmpty());
		QVERIFY(!VocalRecorder::validatePair("Front mic", "Missing", inputs).isEmpty());
		QVERIFY(!VocalRecorder::validatePair("Front mic", "USB mic", {"Front mic", "USB mic", "USB mic"}).isEmpty());
		QVERIFY(!VocalRecorder::validatePair("Front mic", "USB mic", {"Front mic", "USB mic", " USB  MIC "}).isEmpty());
		QVERIFY(!VocalRecorder::validatePair("Front mic", "front mic", {"Front mic", "front mic"}).isEmpty());

		VocalRecorder a, b;
		QVERIFY(!a.startPair("A", Input::Mix, m_temp.path(), a, "B", Input::Mix));
		QVERIFY(!a.stop().error.isEmpty());
		VocalRecorder loop;
		loop.setLoop(24000);
		QVERIFY(!loop.startPair("A", Input::Mix, m_temp.path(), b, "B", Input::Mix));
		QVERIFY(!loop.stop().error.isEmpty());
		VocalRecorder split;
		QVERIFY(!split.startPair("A", Input::Mix, m_temp.path(), b, "B", Input::Split));
		QVERIFY(!split.stop().error.isEmpty());
		VocalMonitor monitor(Input::Mix);
		VocalRecorder first;
		first.setMonitor(&monitor);
		b.setMonitor(&monitor); // A monitor ring cannot have two producers.
		QVERIFY(!first.startPair("A", Input::Mix, m_temp.path(), b, "B", Input::Mix));
		QVERIFY(!first.stop().error.isEmpty());
	}

	void pairedStartupRollback()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		QVERIFY2(SDL_AudioInit("dummy") == 0, SDL_GetError());
		QCOMPARE(QByteArray(SDL_GetCurrentAudioDriver()), QByteArray("dummy"));
		using Input = VocalRecorder::Input;
		VocalRecorder invalid, unused;
		QVERIFY(!invalid.startPair("Missing A", Input::Mix, dir.path(), unused, "Missing B", Input::Mix));
		QVERIFY(!invalid.stop().error.isEmpty());
		QVERIFY(!unused.m_stopped.load()); // Refused before activating either device.
		// The dummy backend has only one endpoint. Simulate a folder failure
		// during the second preparation, with the first endpoint still paused.
		VocalRecorder a, b;
		a.linkPair(b);
		QVERIFY(a.prepare({}, Input::Mix, dir.path()));
		QCOMPARE(SDL_GetAudioDeviceStatus(a.m_device), SDL_AUDIO_PAUSED);
		QVERIFY(!b.prepare({}, Input::Mix, {}));
		QVERIFY(!b.stop().error.isEmpty());
		QVERIFY(a.stop().path.isEmpty() && b.stop().path.isEmpty());
		QCOMPARE(a.stop().receivedFrames, quint64{0});
		QVERIFY(!a.m_device && !b.m_device && !a.m_worker.joinable() && !b.m_worker.joinable());
		QVERIFY(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).isEmpty());
		SDL_AudioQuit();
	}

	void pairedIndependentDryFiles()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		VocalMonitor monitor(VocalRecorder::Input::Mix, true);
		VocalRecorder a, b;
		a.setMonitor(&monitor);
		a.linkPair(b);
		QVERIFY(startSyntheticWriter(a, dir.path()));
		QVERIFY(startSyntheticWriter(b, dir.path()));
		const QDir files(dir.path());
		QCOMPARE(files.entryList({"Vocal-*-A-*.part"}, QDir::Files | QDir::Hidden).size(), 1);
		QCOMPARE(files.entryList({"Vocal-*-B-*.part"}, QDir::Files | QDir::Hidden).size(), 1);
		const auto feed = [](VocalRecorder& r, int start, int count, float polarity) {
			std::array<float, 512> samples;
			for (int i = 0; i < count; ++i) { samples[i] = polarity * marker(start + i); }
			VocalRecorder::capture(&r, reinterpret_cast<Uint8*>(samples.data()), count * sizeof(float));
		};
		feed(a, 0, 64, -1.f); // A callback before B was ready cannot enter the take.
		QCOMPARE(a.m_received, quint64{0});
		a.m_pairGate.store(VocalRecorder::Gate::Live);
		// Unequal packet sizes, different final lengths, a stalled monitor and
		// more than one full traversal of each independent ring.
		constexpr int packets = 1300;
		for (int i = 0; i < packets; ++i)
		{
			QTRY_VERIFY_WITH_TIMEOUT(a.m_audio.free() >= 512 && b.m_audio.free() >= 511, 3000);
			feed(a, i * 512, 512, 1.f);
			feed(b, i * 511, 511, -1.f);
		}
		b.closeGate();
		feed(a, 0, 123, 1.f);
		feed(b, 0, 456, 1.f);
		a.stopPair(b);
		a.stopPair(b); // Repeated Stop has no effect.
		for (auto recorder : {&a, &b})
		{
			const auto result = recorder->stop();
			const bool first = recorder == &a;
			const auto tag = first ? "-A-" : "-B-";
			const int packet = first ? 512 : 511;
			const int frames = packet * packets;
			QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
			QCOMPARE(result.frames, frames);
			QCOMPARE(result.receivedFrames, quint64(frames));
			QCOMPARE(result.rejectedFrames, quint64{0});
			QCOMPARE(result.timing.packets, quint64(packets));
			QCOMPARE(result.timing.firstPacketFrames, quint64(packet));
			QCOMPARE(result.timing.lastPacketFrames, quint64(packet));
			QVERIFY(result.timing.lastPacketUs >= result.timing.firstPacketUs);
			QCOMPARE(result.takes.size(), 1);
			QVERIFY(QFileInfo(result.path).fileName().contains(tag));
			const auto wav = SampleDecoder::decode(result.path);
			QVERIFY(wav && wav->data.size() == std::size_t(frames));
			for (int i = 0; i < frames; ++i)
			{
				if (wav->data[i].left() != (first ? 1.f : -1.f) * marker(i)) { QFAIL("Pair isolation or order"); }
			}
			const auto part = result.path.chopped(4) + ".part";
			QVERIFY(QFile::copy(result.path, part));
			QString error;
			const auto recovered = VocalTakeWriter::recover(part, error);
			QVERIFY2(QFileInfo(recovered).fileName().contains(tag), qPrintable(error));
		}
	}

	void pairedInputFault()
	{
		VocalRecorder a, b;
		a.linkPair(b);
		QVERIFY(startSyntheticWriter(a, m_temp.path()));
		QVERIFY(startSyntheticWriter(b, m_temp.path()));
		a.m_pairGate.store(VocalRecorder::Gate::Live);
		float sample = 0.5f;
		VocalRecorder::capture(&a, reinterpret_cast<Uint8*>(&sample), sizeof(float));
		VocalRecorder::capture(&b, reinterpret_cast<Uint8*>(&sample), sizeof(float));
		VocalRecorder::capture(&b, nullptr, sizeof(float));
		QVERIFY(a.interrupted() && b.interrupted());
		VocalRecorder::capture(&a, reinterpret_cast<Uint8*>(&sample), sizeof(float));
		const auto healthy = a.stop(); // Stop either recorder, release both.
		QVERIFY(!b.m_worker.joinable());
		QCOMPARE(healthy.frames, 1);
		QVERIFY(healthy.error.isEmpty());
		const auto failed = b.stop();
		QCOMPARE(failed.frames, 1);
		QVERIFY(!failed.error.isEmpty());
		QVERIFY(QFile::exists(healthy.path) && QFile::exists(failed.path));
	}

	void pairedTimingDiagnostics()
	{
		VocalRecorder::Result a, b;
		QVERIFY(!VocalRecorder::pairTiming(a, b).available);
		// 300 seconds of 512-frame packets. Alternate arrival jitter and
		// delay the final packet on B while its clock runs 100 ppm faster.
		for (quint64 n = 1; n <= 28125; ++n)
		{
			const quint64 frames = n * 512;
			const auto time = frames * (1000000. / VocalRecorder::SampleRate);
			const auto jitter = (n % 2) ? 2200 : -2200;
			a.timing.observe(qRound64(time) + jitter, 512, frames);
			b.timing.observe(qRound64(time / 1.0001) + 6000 - jitter + (n == 28125 ? 40000 : 0), 512, frames);
			a.frames = b.frames = static_cast<int>(frames);
			if (n == 90)
			{
				const auto shortRun = VocalRecorder::pairTiming(a, b);
				QVERIFY(shortRun.available && !shortRun.driftAvailable && shortRun.warning.isEmpty());
				QVERIFY(std::abs(shortRun.startSkewMs - 1.6) < 0.01);
			}
		}
		const auto compared = VocalRecorder::pairTiming(a, b);
		QVERIFY(compared.driftAvailable && !compared.warning.isEmpty());
		QVERIFY(std::abs(compared.driftMs - 30.) < 0.1);
		QVERIFY(std::abs(VocalRecorder::pairTiming(b, a).driftMs + 30.) < 0.1);
		QVERIFY(VocalRecorder::pairTiming(a, a).warning.isEmpty());
		b = a;
		b.frames -= 2400;
		const auto differentLengths = VocalRecorder::pairTiming(a, b);
		QCOMPARE(differentLengths.durationDeltaMs, -50.);
		QVERIFY(!differentLengths.warning.isEmpty());
		b = a;
		b.timing.firstPacketUs += 21000;
		QVERIFY(!VocalRecorder::pairTiming(a, b).warning.isEmpty());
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
