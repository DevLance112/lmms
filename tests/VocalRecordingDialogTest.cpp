// SPDX-License-Identifier: GPL-2.0-or-later
#include <QtTest>
#include <QApplication>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>

#include "AudioSdl.h"
#include "ConfigManager.h"
#include "MidiDummy.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "Song.h"
#include "VocalRecordingDialog.h"
#include "VocalTakeWriter.h"
#include "VocalTiming.h"

namespace lmms {

class VocalRecordingDialogTest : public QObject
{
	Q_OBJECT
	QTemporaryDir m_temp;
	QString m_oldDirectory;
	bool m_initialized = false;

	// Actions which can launch another modal window are posted to the event
	// loop so this same driver can service the file picker and any warnings.
	template<typename Step>
	void driveRecordingDialog(bool backing, Step step)
	{
		QTimer driver;
		QElapsedTimer elapsed;
		elapsed.start();
		connect(&driver, &QTimer::timeout, this, [&] {
			auto dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
			if (!dialog) { return; }
			// A Windows file picker can spend several seconds enumerating
			// drives, especially during a parallel build. This is a deadlock
			// watchdog, not a deadline on opening an audio device.
			if (elapsed.elapsed() > 30000 || QTest::currentTestFailed())
			{
				dialog->reject();
				if (!QTest::currentTestFailed()) { QFAIL("Recording dialog timed out"); }
				return;
			}
			step(dialog);
		});
		driver.start(25);
		gui::recordVocals(nullptr, backing);
	}

private slots:
	void initTestCase()
	{
		QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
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

	void projectChangeDuringTake()
	{
		auto song = Engine::getSong();
		song->clearProject();
		const auto next = m_temp.filePath("replacement.mmp");
		Track::create(Track::Type::Sample, song)->setName("Replacement track");
		QVERIFY(song->guiSaveProjectAs(next));
		song->clearProject();
		const QDir current(m_temp.filePath("active project"));
		QVERIFY(QDir().mkpath(current.path()));
		QVERIFY(song->guiSaveProjectAs(current.filePath("original.mmp")));
		const QDir takes(current.filePath("Recordings"));
		bool started = false;
		bool switched = false;
		QString warning;
		driveRecordingDialog(true, [&](QDialog* dialog) {
			if (auto message = qobject_cast<QMessageBox*>(dialog))
			{
				warning = message->text();
				message->accept();
				return;
			}
			auto action = dialog->findChild<QPushButton*>("recordVocalTake");
			auto meter = dialog->findChild<QProgressBar*>();
			QVERIFY(action && meter);
			if (!started)
			{
				started = true;
				QTimer::singleShot(0, action, &QPushButton::click);
				return;
			}
			if (!switched && meter->value() > 0)
			{
				QVERIFY(song->isPlaying());
				switched = true;
				song->loadProject(next);
			}
		});
		QVERIFY2(switched, qPrintable(warning));
		QVERIFY(song->isStopped());
		QCOMPARE(song->projectFileName(), next);
		QVERIFY(!song->isModified());
		QCOMPARE(song->countTracks(), 1);
		QCOMPARE(song->tracks().front()->name(), QString("Replacement track"));
		QCOMPARE(song->tracks().front()->numOfClips(), 0);
		const auto files = takes.entryList({"*.wav"}, QDir::Files);
		QCOMPARE(files.size(), 1);
		QVERIFY(warning.contains(files.first()));
		const auto saved = SampleDecoder::decode(takes.filePath(files.first()));
		QVERIFY(saved && !saved->data.empty());
		QCOMPARE(saved->data.front().left(), 0.25f);
		QVERIFY(takes.entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
	}

	void reentryAndDoubleStop()
	{
		auto song = Engine::getSong();
		song->clearProject();
		const QDir current(m_temp.filePath("double stop"));
		QVERIFY(QDir().mkpath(current.path()));
		QVERIFY(song->guiSaveProjectAs(current.filePath("song.mmp")));
		bool started = false;
		bool stopping = false;
		driveRecordingDialog(false, [&](QDialog* dialog) {
			if (auto message = qobject_cast<QMessageBox*>(dialog)) { QFAIL(qPrintable(message->text())); }
			auto action = dialog->findChild<QPushButton*>("recordVocalTake");
			auto meter = dialog->findChild<QProgressBar*>();
			QVERIFY(action && meter);
			QVERIFY2(!stopping, "A nested recorder opened or Stop left the first dialog active");
			if (!started)
			{
				started = true;
				QTimer::singleShot(0, action, &QPushButton::click);
			}
			else if (meter->value() > 0)
			{
				stopping = true;
				QTimer::singleShot(0, action, [action] {
					gui::recordVocals(nullptr, false); // Reentrant shortcut during a live take.
					action->click();
					action->click();
				});
			}
		});
		QVERIFY(stopping);
		QVERIFY(song->isStopped());
		QCOMPARE(song->countTracks(), 1);
		QCOMPARE(song->tracks().front()->numOfClips(), 1);
		const QDir takes(current.filePath("Recordings"));
		QCOMPARE(takes.entryList({"*.wav"}, QDir::Files).size(), 1);
		QVERIFY(takes.entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
	}

	void externalExportAndWindowClose()
	{
		auto song = Engine::getSong();
		for (bool exporting : {true, false})
		{
			song->clearProject();
			const QDir current(m_temp.filePath(exporting ? "external export" : "window close"));
			QVERIFY(QDir().mkpath(current.path()));
			QVERIFY(song->guiSaveProjectAs(current.filePath("song.mmp")));
			bool started = false;
			bool interrupted = false;
			QString warning;
			driveRecordingDialog(!exporting, [&](QDialog* dialog) {
				if (auto message = qobject_cast<QMessageBox*>(dialog))
				{
					warning = message->text();
					message->accept();
					return;
				}
				auto action = dialog->findChild<QPushButton*>("recordVocalTake");
				auto meter = dialog->findChild<QProgressBar*>();
				QVERIFY(action && meter);
				if (!started)
				{
					started = true;
					QTimer::singleShot(0, action, &QPushButton::click);
				}
				else if (!interrupted && meter->value() > 0)
				{
					interrupted = true;
					if (exporting) { song->startExport(); }
					else { dialog->close(); }
				}
			});
			const bool exportPreserved = song->isExporting();
			if (exportPreserved) { song->stopExport(); }
			QVERIFY(interrupted);
			QCOMPARE(exportPreserved, exporting);
			QVERIFY(song->isStopped());
			QCOMPARE(song->countTracks(), exporting ? 0 : 1);
			const QDir takes(current.filePath("Recordings"));
			const auto files = takes.entryList({"*.wav"}, QDir::Files);
			QCOMPARE(files.size(), 1);
			QVERIFY(takes.entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
			if (exporting) { QVERIFY(warning.contains(files.first())); }
			else { QVERIFY2(warning.isEmpty(), qPrintable(warning)); }
		}
	}

	void recoverThroughDialog()
	{
		auto song = Engine::getSong();
		song->clearProject();
		const QDir current(m_temp.filePath("recovery"));
		const QDir takes(current.filePath("Recordings"));
		QVERIFY(QDir().mkpath(takes.path()));
		QVERIFY(song->guiSaveProjectAs(current.filePath("song.mmp")));
		song->setPlayPos(163, Song::PlayMode::Song);

		// Simulate a crash after writing samples but before updating the sizes.
		VocalTakeWriter writer;
		QVERIFY(writer.open(takes.path(), 48000));
		const std::vector<float> samples(2049, -0.375f);
		QVERIFY(writer.write(samples.data(), static_cast<int>(samples.size())));
		QVERIFY(writer.finish());
		const auto source = takes.filePath("Vocal-interrupted.part");
		QVERIFY(QFile::rename(writer.filePath(), source));
		QFile file(source);
		QVERIFY(file.open(QIODevice::ReadWrite));
		for (const int offset : {4, 46, 54})
		{
			QVERIFY(file.seek(offset));
			QCOMPARE(file.write(QByteArray(4, '\0')), qint64{4});
		}
		QVERIFY(file.seek(0));
		const auto before = file.readAll();
		file.close();

		bool clicked = false;
		bool selected = false;
		QString confirmation;
		driveRecordingDialog(false, [&](QDialog* dialog) {
			if (auto message = qobject_cast<QMessageBox*>(dialog))
			{
				QVERIFY2(message->icon() == QMessageBox::Information, qPrintable(message->text()));
				confirmation = message->text();
				message->accept();
				return;
			}
			if (auto picker = qobject_cast<QFileDialog*>(dialog))
			{
				picker->selectFile(source);
				selected = true;
				dialog->accept();
				return;
			}
			if (clicked) { return; }
			auto buttons = dialog->findChild<QDialogButtonBox*>();
			QVERIFY(buttons);
			for (auto button : buttons->buttons())
			{
				if (buttons->buttonRole(button) != QDialogButtonBox::HelpRole) { continue; }
				clicked = true;
				QTimer::singleShot(0, button, &QAbstractButton::click);
				return;
			}
			QFAIL("Missing Recover take button");
		});
		QVERIFY(selected);
		QVERIFY(song->isStopped());
		QCOMPARE(song->countTracks(), 1);
		QCOMPARE(song->tracks().front()->numOfClips(), 1);
		const auto clip = dynamic_cast<SampleClip*>(song->tracks().front()->getClip(0));
		QVERIFY(clip);
		QCOMPARE(clip->startPosition().getTicks(), 163);
		QCOMPARE(clip->sample().sampleSize(), samples.size());
		QCOMPARE(clip->sample().data()[2048].left(), -0.375f);
		const auto files = takes.entryList({"*.wav"}, QDir::Files);
		QCOMPARE(files.size(), 1);
		QVERIFY(confirmation.contains(files.first()));
		QVERIFY(file.open(QIODevice::ReadOnly));
		QCOMPARE(file.readAll(), before);
	}

	void calibrationDoesNotChangeProject()
	{
		auto song = Engine::getSong();
		song->clearProject();
		auto engine = Engine::audioEngine();
		enum class Trial { Cancel, NoMatch, Match };
		for (auto trial : {Trial::Cancel, Trial::NoMatch, Trial::Match})
		{
			if (trial == Trial::Match)
			{
				// The SDL disk driver reopens this synthetic input on each take.
				auto audio = VocalTiming::reference();
				audio.insert(audio.begin(), 81 * 48, SampleFrame{});
				QFile file("sdlaudio-in.raw");
				QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
				const qint64 size = audio.size() * sizeof(SampleFrame);
				QCOMPARE(file.write(reinterpret_cast<const char*>(audio.data()), size), size);
			}
			bool started = false;
			bool prompted = false;
			bool capturing = false;
			bool rejected = false;
			bool matched = false;
			driveRecordingDialog(true, [&](QDialog* dialog) {
				if (auto message = qobject_cast<QMessageBox*>(dialog))
				{
					if (message->icon() == QMessageBox::Question)
					{
						if (prompted)
						{
							QVERIFY(trial == Trial::Match);
							QVERIFY2(message->text().contains("81 ms"), qPrintable(message->text()));
							matched = true;
						}
						prompted = true;
						message->button(QMessageBox::Yes)->click();
					}
					else
					{
						// The constant SDL disk input contains no matching chirps.
						QVERIFY(message->text().contains("chirps"));
						rejected = true;
						message->accept();
					}
					return;
				}
				auto measure = dialog->findChild<QPushButton*>("measureVocalDelay");
				if (!measure)
				{
					QVERIFY(prompted);
					capturing = true;
					if (trial == Trial::Cancel) { dialog->reject(); }
					return;
				}
				auto correction = dialog->findChild<QSpinBox*>();
				QVERIFY(correction);
				if (!started)
				{
					started = true;
					correction->setValue(63);
					QTimer::singleShot(0, measure, &QPushButton::click);
					return;
				}
				QCOMPARE(correction->value(), trial == Trial::Match ? 81 : 63);
				dialog->reject();
			});
			QVERIFY(prompted && capturing);
			QCOMPARE(rejected, trial == Trial::NoMatch);
			QCOMPARE(matched, trial == Trial::Match);
			QVERIFY(song->isStopped());
			QCOMPARE(song->countTracks(), 0);
			const auto guard = engine->requestChangesGuard();
			QVERIFY(engine->playHandles().empty());
		}
	}
};

} // namespace lmms

QTEST_MAIN(lmms::VocalRecordingDialogTest)
#include "VocalRecordingDialogTest.moc"
