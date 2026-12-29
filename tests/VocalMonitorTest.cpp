// SPDX-License-Identifier: GPL-2.0-or-later
#include <QtTest>

#include <array>
#include <cmath>
#include <numbers>
#include <vector>

#include "VocalMonitor.h"

namespace lmms {

class VocalMonitorTest : public QObject
{
	Q_OBJECT
	using Input = VocalRecorder::Input;

private slots:
	void routingAndLowCut()
	{
		std::array<float, 4096> stereo;
		for (int i = 0; i < 2048; ++i)
		{
			stereo[2 * i] = 0.5f * std::sin(440 * 2 * std::numbers::pi * i / 48000);
			stereo[2 * i + 1] = 0.25f * std::sin(1297 * 2 * std::numbers::pi * i / 48000);
		}
		for (auto input : {Input::Mix, Input::Left, Input::Right, Input::Split})
		{
			VocalMonitor monitor(input);
			std::array<float, 512> output;
			output.fill(-0.125f);
			monitor.push(stereo.data(), 2048, 2);
			monitor.mix(output.data(), 256, 48000);
			QVERIFY(monitor.delayMs() >= 0.);
			for (int i = 100; i < 256; ++i) // after the fade-in
			{
				const auto left = stereo[i * 2];
				const auto right = stereo[i * 2 + 1];
				const auto mono = input == Input::Left ? left : input == Input::Right ? right : (left + right) / 2;
				QCOMPARE(output[i * 2], -0.125f + (input == Input::Split ? left : mono) / 8);
				QCOMPARE(output[i * 2 + 1], -0.125f + (input == Input::Split ? right : mono) / 8);
			}
		}
		VocalMonitor filtered(Input::Mix, true);
		std::array<float, 2048> mono;
		mono.fill(1.f);
		std::array<float, 512> output{};
		filtered.push(mono.data(), mono.size(), 1);
		filtered.mix(output.data(), 256, 48000);
		QVERIFY(output[100] > 0.01f);
		output.fill(0.f);
		filtered.mix(output.data(), 256, 48000);
		QVERIFY(std::abs(output.back()) < 0.0002f);
	}

	void timingOnlyPreservesPlayback()
	{
		std::array<float, 4096> stereo;
		for (int i = 0; i < 2048; ++i)
		{
			stereo[2 * i] = (i % 7) < 4 ? 1.f : -1.f;
			stereo[2 * i + 1] = (i % 11) < 5 ? -2.f : 2.f;
		}
		for (auto input : {Input::Mix, Input::Left, Input::Right, Input::Split})
		for (bool lowCut : {false, true})
		for (float gain : {0.f, 0.25f, 0.99f, 1.f, 1.5f})
		{
			VocalMonitor monitor(input, lowCut, VocalMonitor::Output::TimingOnly);
			std::array<float, 512> backing;
			for (int i = 0; i < 512; ++i) { backing[i] = gain * (i % 2 ? -1.f : 1.f); }
			auto output = backing;
			monitor.push(stereo.data(), 2048, 2);
			monitor.mix(output.data(), 256, 44100);
			QVERIFY(monitor.delayMs() >= 0.);
			QVERIFY(output == backing);
		}
	}

	void muteAndOutputLoss()
	{
		VocalMonitor monitor(Input::Mix);
		std::array<float, 2048> mono;
		mono.fill(1.f);
		std::array<float, 512> backing;
		backing.fill(0.25f);
		auto output = backing;
		monitor.push(mono.data(), mono.size(), 1);
		monitor.setEnabled(false);
		monitor.push(mono.data(), mono.size(), 1);
		monitor.setEnabled(true); // even a very quick toggle must discard queued audio
		monitor.mix(output.data(), 256, 48000);
		QVERIFY(output == backing);
		mono.fill(-0.5f);
		monitor.push(mono.data(), mono.size(), 1);
		monitor.mix(output.data(), 256, 48000);
		QCOMPARE(output.back(), 0.1875f);
		output = backing;
		monitor.setEnabled(false);
		monitor.mix(output.data(), 256, 48000);
		QVERIFY(output == backing);
		monitor.setEnabled(true);
		monitor.push(mono.data(), mono.size(), 1);
		SDL_Event event{};
		event.type = SDL_AUDIODEVICEREMOVED;
		event.adevice.iscapture = 1;
		VocalMonitor::watchOutput(&monitor, &event);
		QVERIFY(!monitor.lostOutput());
		event.adevice.iscapture = 0;
		VocalMonitor::watchOutput(&monitor, &event);
		QVERIFY(monitor.lostOutput());
		monitor.mix(output.data(), 256, 48000);
		QVERIFY(output == backing);
	}

	void overrunAndUnderrun()
	{
		VocalMonitor monitor(Input::Mix);
		std::array<float, 2048> mono;
		mono.fill(1.f);
		for (int i = 0; i < 12; ++i) { monitor.push(mono.data(), mono.size(), 1); }
		std::array<float, 512> output{};
		monitor.mix(output.data(), 256, 48000);
		QCOMPARE(monitor.dropouts(), 1u);
		QCOMPARE(output.back(), 0.f);
		monitor.push(mono.data(), mono.size(), 1);
		for (int i = 0; i < 8; ++i)
		{
			output.fill(0.f);
			monitor.mix(output.data(), 256, 48000);
			QCOMPARE(output.back(), i == 7 ? 0.f : 0.125f);
		}
		QCOMPARE(monitor.dropouts(), 2u);
		QCOMPARE(monitor.delayMs(), -1.);
		// The final 256 frames from before the underrun are still queued.
		mono.fill(-1.f);
		monitor.push(mono.data(), mono.size(), 1);
		monitor.mix(output.data(), 256, 48000);
		QCOMPARE(output.back(), 0.125f);
		output.fill(0.f);
		monitor.mix(output.data(), 256, 48000);
		QCOMPARE(output.back(), -0.125f);
	}

	void unsupportedPlaybackFormat()
	{
		std::vector<float> backing(2 * 8192, 0.25f);
		auto output = backing;
		VocalMonitor monitor(Input::Left);
		monitor.push(backing.data(), 1024, 2);
		monitor.mix(output.data(), 8192, 48000);
		QVERIFY(monitor.lostOutput());
		QVERIFY(output == backing);
		VocalMonitor slow(Input::Left);
		slow.mix(output.data(), 256, 8000);
		QVERIFY(slow.lostOutput());
	}

	void impulseDelay_data()
	{
		QTest::addColumn<bool>("burst");
		QTest::newRow("steady") << false;
		QTest::newRow("bursts") << true;
	}

	void impulseDelay()
	{
		QFETCH(bool, burst);
		// Drive the two callbacks with independent sample clocks. Use peaks in
		// rendered samples for a deterministic delay, not the test's wall time.
		constexpr int impulse = 12000;
		for (int rate : {44100, 48000, 88200, 96000, 176400, 192000})
		for (int size : {256, 1024, 4096})
		{
			if (burst && (size == 4096 || rate > 48000)) { continue; }
			VocalMonitor monitor(Input::Mix);
			std::array<float, 512> packet;
			std::vector<float> output(size * 2);
			std::array<int, 2> peakAt{};
			std::array<float, 2> peak{};
			int sent = 0;
			for (int block = 0; block < rate; block += size)
			{
				// Periodically delay playback by up to 10 ms, forcing pairs
				// of 256-frame callbacks back to back. Independently delay one
				// in three input packets until the following packet arrives.
				const auto offset = burst && block > rate / 8 && block / size % 5 == 1
					? std::min(size, rate / 100) : 0;
				const auto arrival = [&] {
					const auto delayed = burst && (sent / 512) % 3 == 1;
					return (sent + (delayed ? 1024LL : 512LL)) * rate;
				};
				while (arrival() <= (block + offset) * 48000LL)
				{
					for (int i = 0; i < 512; ++i)
					{
						packet[i] = (sent + i == impulse || sent + i == 3 * impulse) ? 1.f : 0.f;
					}
					monitor.push(packet.data(), 512, 1);
					sent += 512;
				}
				std::fill(output.begin(), output.end(), 0.f);
				monitor.mix(output.data(), size, rate);
				for (int i = 0; i < size; ++i)
				{
					const auto marker = block + i >= rate / 2 ? 1 : 0;
					if (output[i * 2] > peak[marker])
					{
						peak[marker] = output[i * 2];
						peakAt[marker] = block + i;
					}
				}
			}
			const double delay = (peakAt[0] - rate / 4) * 1000. / rate;
			qInfo() << rate << "Hz," << size << "frames, synthetic delay (ms)" << delay;
			QCOMPARE(monitor.dropouts(), 0u);
			QVERIFY(peak[0] > 0.05f && peak[1] > 0.05f);
			QVERIFY(delay > 0 && delay < (size == 256 ? 40 : size == 1024 ? 65 : 150));
			QVERIFY(std::abs(peakAt[1] - peakAt[0] - rate / 2) <= 1);
		}
	}
};

} // namespace lmms

QTEST_APPLESS_MAIN(lmms::VocalMonitorTest)
#include "VocalMonitorTest.moc"
