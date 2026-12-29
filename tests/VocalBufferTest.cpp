// SPDX-License-Identifier: GPL-2.0-or-later
#include <QTemporaryDir>
#include <QtTest>
#include <SDL2/SDL_version.h>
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

private slots:
	void initTestCase() { QVERIFY(m_temp.isValid()); }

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
