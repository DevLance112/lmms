// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise ordinary LMMS playback with no recorder or hardware. This test
// can also be built against the unmodified LMMS engine for comparison.
#include <QtTest>
#include <QTemporaryDir>
#include <atomic>
#include <cmath>

#include "AudioEngine.h"
#include "ConfigManager.h"
#include "PluginFactory.h"
#include "PresetPreviewPlayHandle.h"
#include "SampleClip.h"
#include "SamplePlayHandle.h"
#include "Song.h"

namespace lmms {

class VocalPlaybackTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_temp;
	std::atomic<float> m_peak{0};
	bool m_ready = false;

private slots:
	void initTestCase()
	{
		QVERIFY(m_temp.isValid());
		QDir::addSearchPath("plugins", QCoreApplication::applicationDirPath() + "/../plugins");
		ConfigManager::inst()->loadConfigFile(m_temp.filePath("test.xml"));
		ConfigManager::inst()->setWorkingDir(m_temp.path() + "/");
		NotePlayHandleManager::init();
		Engine::init(true);
		m_ready = true;
		auto engine = Engine::audioEngine();
		connect(engine, &AudioEngine::nextAudioBuffer, this, [this, engine](const SampleFrame* frames) {
			float peak = m_peak.load();
			for (f_cnt_t i = 0; i < engine->framesPerPeriod(); ++i)
			{
				peak = std::max(peak, std::abs(frames[i].left()));
			}
			m_peak.store(peak);
		}, Qt::DirectConnection);
	}

	void cleanupTestCase()
	{
		if (m_ready)
		{
			Engine::destroy();
			NotePlayHandleManager::free();
		}
	}

	void ordinarySampleBundle()
	{
		auto song = Engine::getSong();
		song->clearProject();
		auto file = m_temp.filePath("original drum.ogg");
		QVERIFY(QFile::copy(QFINDTESTDATA("../data/samples/drums/bassdrum01.ogg"), file));
		auto track = Track::create(Track::Type::Sample, song);
		auto clip = static_cast<SampleClip*>(track->createClip(151));
		clip->setSampleFile(file);
		const auto length = clip->sample().sampleSize();
		QVERIFY(length > 100 && clip->sampleThumbnailCache());
		const auto expected = clip->sample().buffer().toBase64();
		song->getSaveOptions().saveAsProjectBundle.setValue(true);
		QVERIFY(song->guiSaveProjectAs(m_temp.filePath("factory.mmpz")));
		song->clearProject();
		QVERIFY(QFile::remove(file));
		QVERIFY(QDir(m_temp.path()).rename("factory", "moved project"));
		song->loadProject(m_temp.filePath("moved project/factory.mmpz"));
		QVERIFY2(!song->hasErrors(), qPrintable(song->errorSummary()));
		QCOMPARE(song->countTracks(), 1);
		auto restored = dynamic_cast<SampleClip*>(song->tracks().front()->getClip(0));
		QVERIFY(restored && restored->sampleThumbnailCache());
		QCOMPARE(restored->sample().sampleSize(), length);
		QCOMPARE(restored->startPosition().getTicks(), 151);
		QVERIFY(restored->sample().buffer().toBase64() == expected);
		song->clearProject();
	}

	void factoryPreviews()
	{
		auto engine = Engine::audioEngine();
		auto song = Engine::getSong();
		const auto count = song->countTracks();
		const auto sample = QFINDTESTDATA("../data/samples/drums/bassdrum01.ogg");
		const auto preset = QFINDTESTDATA("../data/presets/TripleOscillator/AnalogBell.xpf");
		QVERIFY(!sample.isEmpty() && !preset.isEmpty());
		auto play = [&](bool instrument) {
			PlayHandle* handle;
			{
				const auto guard = engine->requestChangesGuard();
				m_peak = 0;
				if (instrument) { handle = new PresetPreviewPlayHandle(preset); }
				else
				{
					auto preview = new SamplePlayHandle(sample);
					preview->setDoneMayReturnTrue(false);
					handle = preview;
				}
				QVERIFY(engine->addPlayHandle(handle));
			}
			QTest::qWait(500);
			engine->removePlayHandle(handle);
			const float peak = m_peak.load();
			qInfo() << (instrument ? "Preset" : "Sample") << "preview peak" << peak;
			QVERIFY(std::isfinite(peak) && peak > 0.001f);
			QCOMPARE(song->countTracks(), count);
			QVERIFY(song->isStopped());
		};
		play(false);
		QTest::qWait(250);
		QVERIFY2(getPluginFactory()->pluginInfo("tripleoscillator").descriptor, "Build the Triple Oscillator plugin first");
		play(true);
	}
};

} // namespace lmms

QTEST_GUILESS_MAIN(lmms::VocalPlaybackTest)
#include "VocalPlaybackTest.moc"
