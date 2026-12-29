// SPDX-License-Identifier: GPL-2.0-or-later
#include <QtTest>
#include <QApplication>
#include <QDialogButtonBox>
#include <QMessageBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTimer>

#include "AudioSdl.h"
#include "ConfigManager.h"
#include "MidiDummy.h"
#include "SampleClip.h"
#include "Song.h"
#include "VocalRecordingDialog.h"

namespace lmms {

class VocalRecordingDialogTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_temp;
	QString m_oldDirectory;
	bool m_initialized = false;

private slots:
	void initTestCase()
	{
		// SDL's disk driver uses these raw files instead of hardware. Always
		// isolate its working directory, even on older SDL2 installations.
		QVERIFY(m_temp.isValid());
		m_oldDirectory = QDir::currentPath();
		QVERIFY(QDir::setCurrent(m_temp.path()));
		QFile file("sdlaudio-in.raw");
		QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::NewOnly));
		const std::vector<float> signal(2 * 48000 * 5, 0.25f);
		const qint64 size = signal.size() * sizeof(float);
		QCOMPARE(file.write(reinterpret_cast<const char*>(signal.data()), size), size);
		file.close();
		SDL_setenv("SDL_AUDIODRIVER", "disk", 1);
		SDL_setenv("SDL_AUDIO_DRIVER", "disk", 1);
		SDL_setenv("SDL_DISKAUDIOFILEIN", "sdlaudio-in.raw", 1);
		SDL_setenv("SDL_AUDIO_DISK_INPUT_FILE", "sdlaudio-in.raw", 1);
		SDL_setenv("SDL_DISKAUDIOFILE", "sdlaudio.raw", 1);
		SDL_setenv("SDL_AUDIO_DISK_OUTPUT_FILE", "sdlaudio.raw", 1);
		auto config = ConfigManager::inst();
		config->loadConfigFile(m_temp.filePath("test.xml"));
		config->setWorkingDir(m_temp.path() + "/");
		config->setValue("audioengine", "audiodev", AudioSdl::name());
		config->setValue("audioengine", "mididev", MidiDummy::name());
		Engine::init(false);
		m_initialized = true;
		if (!SDL_GetCurrentAudioDriver()) { QSKIP("SDL disk driver unavailable"); }
		QCOMPARE(QByteArray(SDL_GetCurrentAudioDriver()), QByteArray("disk"));
	}

	void cleanupTestCase()
	{
		if (m_initialized) { Engine::destroy(); }
		QDir::setCurrent(m_oldDirectory);
	}

	void recordThroughDialog()
	{
		auto song = Engine::getSong();
		for (bool backing : {false, true})
		{
			const int start = backing ? 279 : 111;
			song->setPlayPos(start, Song::PlayMode::Song);
			const int count = song->countTracks();
			bool started = false;
			bool playing = false;
			QString error;
			QTimer driver;
			QElapsedTimer elapsed;
			elapsed.start();
			connect(&driver, &QTimer::timeout, this, [&] {
				auto dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
				if (!dialog) { return; }
				if (auto message = qobject_cast<QMessageBox*>(dialog))
				{
					error = message->text();
					message->accept();
					return;
				}
				if (elapsed.elapsed() > 5000) { error = "Dialog timed out"; dialog->reject(); return; }
				const auto buttons = dialog->findChild<QDialogButtonBox*>();
				if (!buttons) { return; }
				for (auto button : buttons->buttons())
				{
					if (buttons->buttonRole(button) != QDialogButtonBox::ActionRole) { continue; }
					if (!started)
					{
						started = true;
						button->click();
						playing = song->isPlaying();
						elapsed.restart();
					}
					else if (elapsed.elapsed() > 350)
					{
						if (backing) { QTest::keyClick(button, Qt::Key_Space); }
						else { button->click(); }
					}
					break;
				}
			});
			driver.start(30);
			gui::recordVocals(nullptr, backing);
			driver.stop();
			QVERIFY2(error.isEmpty(), qPrintable(error));
			QVERIFY(started);
			QCOMPARE(playing, backing);
			QVERIFY(song->isStopped());
			QCOMPARE(song->countTracks(), count + 1);
			auto clip = dynamic_cast<SampleClip*>(song->tracks().back()->getClip(0));
			QVERIFY(clip);
			QCOMPARE(clip->startPosition().getTicks(), start);
			QVERIFY(clip->sample().sampleSize() > 0);
			QCOMPARE(clip->sample().buffer().data()[0].left(), 0.25f);
		}
	}
};

} // namespace lmms

QTEST_MAIN(lmms::VocalRecordingDialogTest)
#include "VocalRecordingDialogTest.moc"
