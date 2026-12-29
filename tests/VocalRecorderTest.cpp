// SPDX-License-Identifier: GPL-2.0-or-later
#include <QtTest>
#include <QTemporaryDir>

#include "ConfigManager.h"
#include "ProjectJournal.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "Song.h"
#include "VocalRecorder.h"
#include "VocalRecordingDialog.h"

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
		const auto project = m_temp.filePath("song.mmp");
		QVERIFY(song->guiSaveProjectAs(project));
		const auto count = song->countTracks();
		VocalRecorder recorder;
		std::vector<float> signal(2 * 48001, 0.25f);
		VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(signal.data()), signal.size() * sizeof(float));
		recorder.m_stopped.store(true);
		recorder.writeTake(m_temp.filePath("Recordings"), VocalRecorder::Input::Mix, {});
		const auto take = recorder.stop();
		QVERIFY2(take.error.isEmpty(), qPrintable(take.error));
		QVERIFY(!addVocalTake(take.path, 0, 0, 0));
		QVERIFY(!addVocalTake(take.path, take.frames + 1, 0, 0));
		QCOMPARE(song->countTracks(), count);
		const auto clip = addVocalTake(take.path, take.frames, 203, 50);
		QVERIFY(clip);
		QCOMPARE(song->countTracks(), count + 1);
		QVERIFY(song->isModified());
		QCOMPARE(clip->startPosition().getTicks(), 203);
		QCOMPARE(clip->startTimeOffset().getTicks(), -5);
		QCOMPARE(clip->length().getTicks(), 92); // ceil(48001 / 500) - 5
		QVERIFY(!clip->sampleFile().isEmpty());
		auto track = clip->getTrack();
		Engine::projectJournal()->undo();
		QCOMPARE(track->numOfClips(), 0);
		QVERIFY(QFile::exists(take.path));
		Engine::projectJournal()->redo();
		QCOMPARE(track->numOfClips(), 1);
		QVERIFY(song->saveProjectFile(project));
		QVERIFY(song->saveProjectFile(m_temp.filePath("portable.mmpz"), true));
		song->loadProject(project);
		QCOMPARE(song->countTracks(), count + 1);
		auto restored = dynamic_cast<SampleClip*>(song->tracks().back()->getClip(0));
		QVERIFY(restored);
		QCOMPARE(restored->sample().sampleSize(), std::size_t{48001});
		QCOMPARE(restored->startPosition().getTicks(), 203);
		QCOMPARE(restored->startTimeOffset().getTicks(), -5);
		QCOMPARE(restored->length().getTicks(), 92);
		song->clearProject();
		QVERIFY(QFile::remove(take.path)); // force loading the bundled copy
		song->loadProject(m_temp.filePath("portable/portable.mmpz"));
		QCOMPARE(song->countTracks(), count + 1);
		auto bundled = dynamic_cast<SampleClip*>(song->tracks().back()->getClip(0));
		QVERIFY(bundled);
		QCOMPARE(bundled->sample().sampleSize(), std::size_t{48001});
		QCOMPARE(bundled->sample().buffer().data()[48000].right(), 0.25f);
	}
};

} // namespace lmms

QTEST_GUILESS_MAIN(lmms::VocalRecorderTest)
#include "VocalRecorderTest.moc"
