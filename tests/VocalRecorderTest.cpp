// SPDX-License-Identifier: GPL-2.0-or-later
#include <QtTest>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <random>
#include <vector>

#include "ConfigManager.h"
#include "ProjectJournal.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "Song.h"
#include "VocalRecorder.h"
#include "VocalRecordingDialog.h"
#include "VocalTiming.h"

#ifdef Q_OS_WIN
#include <QtCore/qt_windows.h>
#endif

namespace lmms {

class VocalRecorderTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_temp;

private slots:
	void initTestCase()
	{
		QVERIFY(m_temp.isValid());
		ConfigManager::inst()->loadConfigFile(m_temp.filePath("test.xml"));
		ConfigManager::inst()->setWorkingDir(m_temp.path() + "/");
		Engine::init(true); // render only, never open the user's audio devices
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	void timingKnownDelay()
	{
		constexpr int delayFrames = 37 * 48 + 13; // Odd offset between the two-frame search steps.
		const auto reference = VocalTiming::reference();
		std::vector<SampleFrame> audio(reference.size() + delayFrames);
		std::mt19937 noise{193};
		for (auto& frame : audio) { frame = SampleFrame{(int(noise() % 65536) - 32768) * 0.00000001f}; }
		for (std::size_t i = 0; i < reference.size(); ++i)
		{
			audio[i + delayFrames] += reference[i] * -0.25f; // Attenuated and polarity-inverted.
		}
		const auto measured = VocalTiming::measure(audio);
		QVERIFY(measured.valid());
		QVERIFY(measured.confidence > 0.90);
		QVERIFY(std::abs(measured.delayMs - delayFrames / 48.) < 0.05);
		QVERIFY(measured.spreadMs < 0.05);
		QCOMPARE(qRound(measured.delayMs), 37);
	}

	void timingSpread()
	{
		const auto pulse = VocalTiming::sweep();
		for (int spread : {8, 9})
		{
			// Non-monotonic delays distinguish the median from the mean.
			const std::array delays{46, 46 - spread, 40};
			std::vector<SampleFrame> audio(VocalTiming::DurationMs * 48);
			for (std::size_t i = 0; i < delays.size(); ++i)
			{
				const int start = (VocalTiming::Starts[i] + delays[i]) * 48;
				for (std::size_t j = 0; j < pulse.size(); ++j) { audio[start + j] = SampleFrame{pulse[j]}; }
			}
			const auto measured = VocalTiming::measure(audio);
			QVERIFY(measured.confidence > 0.99);
			QCOMPARE(measured.delayMs, 40.);
			QCOMPARE(measured.spreadMs, double(spread));
			QCOMPARE(measured.valid(), spread == 8);
		}
	}

	void timingRejectsUnmatchedInput()
	{
		auto audio = VocalTiming::reference();
		const auto middle = audio.begin() + VocalTiming::Starts[1] * 48;
		std::fill_n(middle, VocalTiming::sweep().size(), SampleFrame{});
		// The other two chirps are perfectly aligned and the median delay is
		// zero, so this must fail specifically on the weakest correlation.
		const auto missing = VocalTiming::measure(audio);
		QCOMPARE(missing.confidence, 0.);
		QVERIFY(!missing.valid());
		std::fill(audio.begin(), audio.end(), SampleFrame{});
		QVERIFY(!VocalTiming::measure(audio).valid());
		std::mt19937 noise{587};
		for (auto& frame : audio) { frame = SampleFrame{(int(noise() % 65536) - 32768) / 65536.f}; }
		QVERIFY(!VocalTiming::measure(audio).valid());
	}

	void timingLaterReference()
	{
		// Use a shorter interval than the five-minute hardware check, with
		// different delays at the two ends so searching the first set twice fails.
		constexpr int repeatMs = 3200;
		constexpr int firstDelay = 23 * 48 + 24;
		constexpr int lastDelay = 35 * 48 + 12;
		const auto reference = VocalTiming::reference(repeatMs);
		std::vector<SampleFrame> audio(reference.size() + lastDelay);
		const auto split = reference.begin() + repeatMs * 48;
		std::copy(reference.begin(), split, audio.begin() + firstDelay);
		std::copy(split, reference.end(), audio.begin() + repeatMs * 48 + lastDelay);
		const auto first = VocalTiming::measure(audio);
		const auto last = VocalTiming::measure(audio, repeatMs);
		QVERIFY(first.valid() && last.valid());
		QCOMPARE(first.delayMs, 23.5);
		QCOMPARE(last.delayMs, 35.25);
		QCOMPARE(last.delayMs - first.delayMs, 11.75);
		QVERIFY(!VocalTiming::measure(audio, repeatMs + VocalTiming::DurationMs).valid());
	}

	void dummyCapture()
	{
		QVERIFY2(SDL_AudioInit("dummy") == 0, SDL_GetError());
		QCOMPARE(QByteArray(SDL_GetCurrentAudioDriver()), QByteArray("dummy"));
		for (int i = 0; i < 3; ++i)
		{
			VocalRecorder recorder;
			QVERIFY(recorder.start({}, VocalRecorder::Input::Mix, m_temp.path()));
			QVERIFY(!recorder.start({}, VocalRecorder::Input::Mix, m_temp.path()));
			QTRY_VERIFY_WITH_TIMEOUT(recorder.frames() > 0, 3000);
			const auto result = recorder.stop();
			QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
			QCOMPARE(result.path, recorder.stop().path);
			const auto decoded = SampleDecoder::decode(result.path);
			QVERIFY(decoded);
			QCOMPARE(decoded->data.size(), std::size_t(result.frames));
			QCOMPARE(decoded->sampleRate, VocalRecorder::SampleRate);
		}
		VocalRecorder missing;
		QVERIFY(!missing.start("Unavailable microphone", VocalRecorder::Input::Mix, m_temp.path()));
		QVERIFY(!missing.stop().error.isEmpty());
		SDL_AudioQuit();
	}

	void rapidStartStop()
	{
		QTemporaryDir directory;
		QVERIFY(directory.isValid());
		QVERIFY2(SDL_AudioInit("dummy") == 0, SDL_GetError());
		QCOMPARE(QByteArray(SDL_GetCurrentAudioDriver()), QByteArray("dummy"));

		// An immediate Stop can race with a real callback. Exercise the
		// zero-packet case deterministically as well as racing it below.
		{
			VocalRecorder empty;
			empty.m_stopped.store(true);
			empty.writeTake(directory.path(), VocalRecorder::Input::Mix, {});
			const auto take = empty.stop();
			QCOMPARE(take.frames, 0);
			QVERIFY(take.path.isEmpty());
			QVERIFY(!take.error.isEmpty());
			QCOMPARE(empty.stop().error, take.error);
		}

#ifdef Q_OS_WIN
		DWORD initialHandles = 0;
#endif
		QSet<QString> files;
		for (int cycle = 0; cycle < 100; ++cycle)
		{
#ifdef Q_OS_WIN
			// Warm up SDL, the decoder and Qt before counting process handles.
			if (cycle == 10) { QVERIFY(GetProcessHandleCount(GetCurrentProcess(), &initialHandles)); }
#endif
			VocalRecorder recorder;
			QVERIFY(recorder.start({}, VocalRecorder::Input::Mix, directory.path()));
			QVERIFY(!recorder.start({}, VocalRecorder::Input::Mix, directory.path()));
			const bool waitForAudio = cycle % 2 != 0;
			if (waitForAudio) { QTRY_VERIFY_WITH_TIMEOUT(recorder.frames() > 0, 3000); }
			const auto take = recorder.stop();
			const auto repeated = recorder.stop();
			QCOMPARE(repeated.path, take.path);
			QCOMPARE(repeated.frames, take.frames);
			QCOMPARE(repeated.error, take.error);
			QCOMPARE(recorder.m_device, SDL_AudioDeviceID{0});
			QVERIFY(!recorder.m_worker.joinable());
			QVERIFY(!recorder.start({}, VocalRecorder::Input::Mix, directory.path()));
			QCOMPARE(take.receivedFrames, take.acceptedFrames);
			QCOMPARE(take.acceptedFrames, quint64(take.frames));
			QCOMPARE(take.rejectedFrames, quint64{0});
			if (take.frames == 0)
			{
				QVERIFY(!waitForAudio);
				QVERIFY(take.path.isEmpty());
				QVERIFY(!take.error.isEmpty());
				continue;
			}
			QVERIFY2(take.error.isEmpty(), qPrintable(take.error));
			QVERIFY(!files.contains(take.path));
			files.insert(take.path);
			const auto decoded = SampleDecoder::decode(take.path);
			QVERIFY(decoded);
			QCOMPARE(decoded->data.size(), std::size_t(take.frames));
			QCOMPARE(decoded->sampleRate, VocalRecorder::SampleRate);
		}
#ifdef Q_OS_WIN
		DWORD finalHandles = 0;
		QVERIFY(GetProcessHandleCount(GetCurrentProcess(), &finalHandles));
		// Allow minor background fluctuation, but detect even one leak per take.
		QVERIFY2(finalHandles <= initialHandles + 5, qPrintable(QString("Handle count grew from %1 to %2")
			.arg(initialHandles).arg(finalHandles)));
#endif
		// Closing the owner while a packet is in flight must also finalize once.
		{
			VocalRecorder recorder;
			QVERIFY(recorder.start({}, VocalRecorder::Input::Mix, directory.path()));
			QTRY_VERIFY_WITH_TIMEOUT(recorder.frames() > 0, 3000);
		}
		SDL_AudioQuit();
		const QDir output(directory.path());
		QCOMPARE(output.entryList({"*.wav"}, QDir::Files).size(), files.size() + 1);
		QVERIFY(output.entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
	}

	void channelsAndTail()
	{
		for (auto input : {VocalRecorder::Input::Mix, VocalRecorder::Input::Left, VocalRecorder::Input::Right})
		{
			VocalRecorder recorder;
			// One packet and an uneven tail. Force overflow without needing a slow real disk.
			std::vector<float> signal(2 * 4099);
			for (int i = 0; i < 4099; ++i)
			{
				signal[2 * i] = i / 8192.f;
				signal[2 * i + 1] = -0.25f;
			}
			auto bytes = reinterpret_cast<Uint8*>(signal.data());
			constexpr int block = 2 * 4096 * sizeof(float);
			VocalRecorder::capture(&recorder, bytes, block);
			VocalRecorder::capture(&recorder, bytes + block, 6 * sizeof(float));
			std::vector<float> oversized(1 << 19);
			VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(oversized.data()), oversized.size() * sizeof(float));
			VocalRecorder::capture(&recorder, bytes, block);
			QVERIFY(recorder.interrupted());
			recorder.writeTake(m_temp.path(), input, {});
			const auto take = recorder.stop();
			QVERIFY(!take.error.isEmpty());
			QCOMPARE(take.frames, 4099);
			const auto decoded = SampleDecoder::decode(take.path);
			QVERIFY(decoded);
			QCOMPARE(decoded->data.size(), std::size_t{4099});
			for (int i = 0; i < 4099; ++i)
			{
				const float expected = input == VocalRecorder::Input::Left ? signal[2 * i] :
					input == VocalRecorder::Input::Right ? -0.25f : (signal[2 * i] - 0.25f) * 0.5f;
				QCOMPARE(decoded->data[i].left(), expected);
				QCOMPARE(decoded->data[i].right(), expected);
			}
		}
	}

	void saveAndReopen()
	{
		auto song = Engine::getSong();
		song->setTempo(120);
		QVERIFY(song->projectFileName().isEmpty());
		const auto count = song->countTracks();
		const auto record = [](const QString& directory, VocalRecorder::Input input) {
			VocalRecorder recorder;
			std::vector<float> signal(2 * 48001);
			for (int i = 0; i < 48001; ++i)
			{
				signal[2 * i] = i / 65536.f;
				signal[2 * i + 1] = -0.5f;
			}
			VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(signal.data()), signal.size() * sizeof(float));
			recorder.m_stopped.store(true);
			recorder.writeTake(directory, input, {});
			return recorder.stop();
		};

		// The first vocal predates the project. A retake at the same position
		// uses a different channel and a directory next to the saved song.
		const auto first = record(QDir(ConfigManager::inst()->userSamplesDir()).filePath("Recordings"),
			VocalRecorder::Input::Left);
		QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
		QVERIFY(!addVocalTake(first.path, 0, 0, 0));
		QVERIFY(!addVocalTake(first.path, first.frames + 1, 0, 0));
		QCOMPARE(song->countTracks(), count);
		auto original = addVocalTake(first.path, first.frames, 203, 50);
		QVERIFY(original);
		const auto project = m_temp.filePath("song.mmp");
		QVERIFY(song->guiSaveProjectAs(project));
		QVERIFY(!song->isModified());
		const auto second = record(m_temp.filePath("Recordings"), VocalRecorder::Input::Right);
		QVERIFY2(second.error.isEmpty(), qPrintable(second.error));
		QVERIFY(first.path != second.path);
		auto retake = addVocalTake(second.path, second.frames, 203, 0);
		QVERIFY(retake);
		QCOMPARE(song->countTracks(), count + 2);
		QVERIFY(song->isModified());
		auto track = retake->getTrack();
		Engine::projectJournal()->undo();
		QCOMPARE(track->numOfClips(), 0);
		QCOMPARE(original->getTrack()->numOfClips(), 1);
		QVERIFY(QFile::exists(second.path));
		Engine::projectJournal()->redo();
		QCOMPARE(track->numOfClips(), 1);
		QVERIFY(song->guiSaveProject());
		const auto alternate = m_temp.filePath(QStringLiteral("Save As \u97f3/second mix.mmpz"));
		QVERIFY(QDir().mkpath(QFileInfo(alternate).absolutePath()));
		QVERIFY(song->guiSaveProjectAs(alternate));

		const auto verifyProject = [song, count](const QString& path, bool bundle) {
			DataFile document{path};
			const auto entries = document.elementsByTagName("sampleclip");
			QCOMPARE(entries.count(), 2);
			for (int i = 0; i < 2; ++i)
			{
				const auto item = entries.item(i).toElement();
				QVERIFY(!item.hasAttribute("data"));
				QVERIFY(!item.attribute("src").isEmpty());
				if (bundle) { QVERIFY(item.attribute("src").startsWith("local:resources/")); }
			}
			song->loadProject(path);
			QVERIFY2(!song->hasErrors(), qPrintable(song->errorSummary()));
			QCOMPARE(song->countTracks(), count + 2);
			for (int i = 0; i < 2; ++i)
			{
				auto track = song->tracks().at(count + i);
				QCOMPARE(track->numOfClips(), 1);
				auto clip = dynamic_cast<SampleClip*>(track->getClip(0));
				QVERIFY(clip && clip->sampleThumbnailCache());
				QCOMPARE(clip->startPosition().getTicks(), 203);
				QCOMPARE(clip->startTimeOffset().getTicks(), i == 0 ? -5 : 0);
				QCOMPARE(clip->length().getTicks(), i == 0 ? 92 : 97); // ceil(48001 / 500) minus trim
				const auto& sample = clip->sample();
				QCOMPARE(sample.sampleRate(), 48000);
				QCOMPARE(sample.sampleSize(), std::size_t{48001});
				for (int j = 0; j < 48001; ++j)
				{
					const auto expected = i == 0 ? j / 65536.f : -0.5f;
					QCOMPARE(sample.data()[j].left(), expected);
					QCOMPARE(sample.data()[j].right(), expected);
				}
			}
		};
		verifyProject(project, false);
		verifyProject(alternate, false);
		song->getSaveOptions().saveAsProjectBundle.setValue(true);
		QVERIFY(song->guiSaveProjectAs(m_temp.filePath("portable.mmpz")));
		QCOMPARE(song->projectFileName(), alternate);
		song->clearProject();
		QVERIFY(QFile::remove(first.path));
		QVERIFY(QFile::remove(second.path));
		const auto moved = m_temp.filePath(QStringLiteral("Moved \u58f0 \u00e9"));
		QVERIFY(QDir().rename(m_temp.filePath("portable"), moved));
		verifyProject(moved + "/portable.mmpz", true);
	}

	void pairedImportAndUndo()
	{
		auto song = Engine::getSong();
		song->clearProject();
		song->setTempo(120);
		Engine::projectJournal()->setJournalling(true);
		const auto record = [&](int count, float sample) {
			VocalRecorder recorder;
			recorder.m_channels.store(1);
			std::vector<float> data(count, sample);
			VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(data.data()), count * sizeof(float));
			recorder.m_stopped.store(true);
			recorder.writeTake(m_temp.path(), VocalRecorder::Input::Mix, {});
			return recorder.stop();
		};
		const auto a = record(48000, 0.25f);
		const auto b = record(46789, -0.125f);
		QVERIFY2(a.error.isEmpty(), qPrintable(a.error));
		QVERIFY2(b.error.isEmpty(), qPrintable(b.error));
		QCOMPARE(addVocalPair(a, b, 307, 50, 125), 2);
		const auto verify = [&] {
			QCOMPARE(song->countTracks(), 2);
			for (int i = 0; i < 2; ++i)
			{
				const auto track = song->tracks().at(i);
				QVERIFY(track->name().contains(i ? "Input B" : "Input A"));
				QCOMPARE(track->numOfClips(), 1);
				const auto clip = dynamic_cast<SampleClip*>(track->getClip(0));
				QVERIFY(clip);
				QCOMPARE(clip->startPosition().getTicks(), 307);
				QCOMPARE(clip->startTimeOffset().getTicks(), i ? -12 : -5);
				QCOMPARE(clip->sample().sampleSize(), i ? 46789u : 48000u);
				QCOMPARE(clip->sample().data()[0].left(), i ? -0.125f : 0.25f);
			}
		};
		verify();
		Engine::projectJournal()->undo();
		QCOMPARE(song->tracks().at(0)->numOfClips(), 1);
		QCOMPARE(song->tracks().at(1)->numOfClips(), 0);
		QVERIFY(QFile::exists(a.path) && QFile::exists(b.path));
		Engine::projectJournal()->redo();
		verify();
		const auto project = m_temp.filePath("paired.mmpz");
		song->getSaveOptions().saveAsProjectBundle.setValue(false);
		QVERIFY(song->guiSaveProjectAs(project));
		song->clearProject();
		song->loadProject(project);
		verify();
		song->clearProject();
		// Losing A must not prevent importing B with its own label and correction.
		QVERIFY(QFile::remove(a.path));
		QCOMPARE(addVocalPair(a, b, 307, 50, 125), 1);
		QCOMPARE(song->countTracks(), 1);
		QVERIFY(song->tracks().front()->name().contains("Input B"));
		QCOMPARE(song->tracks().front()->getClip(0)->startTimeOffset().getTicks(), -12);
		song->clearProject();
	}

	void missingTakeDoesNotChangeProject()
	{
		auto song = Engine::getSong();
		const auto count = song->countTracks();
		const auto modified = song->isModified();
		const auto missing = m_temp.filePath("removed.wav");
		QVERIFY(!addVocalTake(missing, 48000, 203, 0));
		QCOMPARE(song->countTracks(), count);
		QCOMPARE(song->isModified(), modified);

		// Simulate a disappearance after the initial file check. The cache
		// must report a miss instead of throwing from last_write_time.
		auto track = Track::create(Track::Type::Sample, song);
		auto clip = static_cast<SampleClip*>(track->createClip(0));
		clip->setSampleFile(missing);
		QVERIFY(clip->sampleFile().isEmpty());
		QVERIFY(!clip->sampleThumbnailCache());
	}
};

} // namespace lmms

QTEST_GUILESS_MAIN(lmms::VocalRecorderTest)
#include "VocalRecorderTest.moc"
