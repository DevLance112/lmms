// SPDX-License-Identifier: GPL-2.0-or-later
// Exercise ordinary LMMS playback and optional monitor effects without
// hardware. The ordinary checks can also run against the upstream engine.
#include <QtTest>
#include <QDomDocument>
#include <QTemporaryDir>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>

#include "AudioEngine.h"
#include "ConfigManager.h"
#include "PluginFactory.h"
#include "PresetPreviewPlayHandle.h"
#include "SampleClip.h"
#include "SamplePlayHandle.h"
#include "Song.h"
#ifdef LMMS_HAVE_VOCAL_RECORDER
#include "Effect.h"
#include "Mixer.h"
#include "VocalMonitor.h"
#endif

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

#ifdef LMMS_HAVE_VOCAL_RECORDER
	void nativeMonitorEffects()
	{
		auto engine = Engine::audioEngine();
		const auto guard = engine->requestChangesGuard();
		const int rate = engine->outputSampleRate();
		const auto frames = engine->framesPerPeriod();
		auto mixer = Engine::mixer();
		const int index = mixer->createChannel();
		auto& chain = mixer->mixerChannel(index)->m_fxChain;
		QString error;
		VocalMonitor monitor(VocalRecorder::Input::Split);
		QVERIFY(!monitor.prepareEffects(index + 1, error));
		QVERIFY(!monitor.prepareEffects(index, error)); // empty channel
		QVERIFY(!monitor.prepareReferenceEffects(error)); // no audible probe

		for (auto name : {"amplifier", "bassbooster", "reverbsc"})
		{
			QVERIFY2(getPluginFactory()->pluginInfo(name).descriptor, name);
			auto effect = Effect::instantiate(name, &chain, nullptr);
			QVERIFY(effect && effect->isOkay());
			chain.appendEffect(effect);
			QDomDocument doc;
			auto settings = doc.createElement("effect");
			effect->saveSettings(doc, settings);
			settings.setAttribute("wet", 0.6);
			if (auto amp = settings.firstChildElement("AmplifierControls"); !amp.isNull())
			{
				amp.setAttribute("pan", 25);
				amp.setAttribute("left", 80);
				amp.setAttribute("volume", 160);
			}
			effect->loadSettings(settings);
		}
		const auto savedRack = [&] {
			QDomDocument doc;
			auto root = doc.createElement("fxchain");
			doc.appendChild(root);
			chain.saveSettings(doc, root);
			return doc.toString();
		};
		const auto original = savedRack();
		const bool modified = Engine::getSong()->isModified();
		QVERIFY2(monitor.prepareEffects(index, error), qPrintable(error));
		VocalMonitorEffects snapshot;
		QVERIFY2(snapshot.prepare(index, rate, error), qPrintable(error));
		QCOMPARE(savedRack(), original);
		QCOMPARE(Engine::getSong()->isModified(), modified);

		// Compare the snapshot with actual native plug-ins. The stimulus
		// extends past ReverbSC's first reflections, including a silent tail.
		AudioBuffer reference(frames);
		reference.allocateInterleavedBuffer();
		std::vector<SampleFrame> expected(frames);
		float difference = 0.f;
		float tail = 0.f;
		for (int offset = 0; offset < rate / 3; offset += frames)
		{
			auto native = reference.interleavedBuffer().asSampleFrames();
			for (int i = 0; i < static_cast<int>(frames); ++i)
			{
				const int t = offset + i;
				const float l = t < rate / 20 ? 0.15f * std::sin(t * 0.06f) : 0.f;
				const float r = t < rate / 20 ? 0.12f * std::cos(t * 0.13f) : 0.f;
				native[i] = expected[i] = SampleFrame{l, r};
				snapshot.process(expected[i].left(), expected[i].right());
			}
			toPlanar(reference.interleavedBuffer(), reference.groupBuffers(0));
			reference.updateSilenceFlags(0b11);
			chain.processAudioBuffer(reference);
			for (int i = 0; i < static_cast<int>(frames); ++i)
			for (int channel = 0; channel < 2; ++channel)
			{
				QVERIFY(std::isfinite(expected[i][channel]) && std::isfinite(native[i][channel]));
				difference = std::max(difference, std::abs(expected[i][channel] - native[i][channel]));
				if (offset > rate / 8) { tail = std::max(tail, std::abs(expected[i][channel])); }
			}
		}
		qInfo() << "private monitor versus native chain, maximum difference" << difference << "tail peak" << tail;
		QVERIFY(difference < 0.0001f && tail > 0.0001f);

		// The source channel may disappear. Its state and lifetime are
		// independent of both the microphone and the headphone callback.
		mixer->deleteChannel(index);
		std::array<float, 2048> signal;
		signal.fill(1.f);
		std::array<float, 512> output{};
		monitor.push(signal.data(), signal.size(), 1);
		monitor.mix(output.data(), 256, rate);
		QCOMPARE(monitor.effectFrames(), 256u);
		QVERIFY(std::abs(output.back()) > 0.01f);
		for (auto sample : output) { QVERIFY(std::abs(sample) <= 0.125f); }
		monitor.setEnabled(false);
		monitor.setEnabled(true);
		signal.fill(0.f);
		for (int i = 0; i < rate / 4; i += 256)
		{
			if (i == 0) { monitor.push(signal.data(), signal.size(), 1); }
			else { monitor.push(signal.data(), 256, 1); }
			output.fill(0.125f);
			monitor.mix(output.data(), 256, rate);
			for (auto sample : output) { QCOMPARE(sample, 0.125f); }
		}
		monitor.mix(output.data(), 256, rate + 1);
		QVERIFY(monitor.lostOutput());
	}

	void silentEffectsProbe()
	{
		VocalMonitor timing(VocalRecorder::Input::Mix, false, VocalMonitor::Output::TimingOnly);
		QString error;
		QVERIFY2(timing.prepareReferenceEffects(error), qPrintable(error));
		std::array<float, 2048> signal;
		signal.fill(-1.f);
		std::array<float, 512> output;
		output.fill(0.75f);
		timing.push(signal.data(), signal.size(), 1);
		timing.mix(output.data(), 256, Engine::audioEngine()->outputSampleRate());
		QCOMPARE(timing.effectFrames(), 256u);
		for (auto sample : output) { QCOMPARE(sample, 0.75f); }
	}
#endif
};

} // namespace lmms

QTEST_GUILESS_MAIN(lmms::VocalPlaybackTest)
#include "VocalPlaybackTest.moc"
