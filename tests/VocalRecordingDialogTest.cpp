// SPDX-License-Identifier: GPL-2.0-or-later
#include <QtTest>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <QtCore/qt_windows.h>
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>

#include "AudioSdl.h"
#include "AutomationClip.h"
#include "ConfigManager.h"
#include "MidiDummy.h"
#include "ProjectJournal.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "Song.h"
#include "VocalRecorder.h"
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
		// An explicit synthetic output lets us exercise opt-in monitoring
		// without ever opening the user's playback or recording hardware.
		QVERIFY(SDL_InitSubSystem(SDL_INIT_AUDIO) == 0);
		QCOMPARE(QByteArray(SDL_GetCurrentAudioDriver()), QByteArray("disk"));
		QCOMPARE(SDL_GetNumAudioDevices(0), 1);
		const auto diskName = QString::fromUtf8(SDL_GetAudioDeviceName(0, 0));
		config->setValue("audiosdl", "device", diskName);
		Engine::init(false);
		SDL_QuitSubSystem(SDL_INIT_AUDIO);
		m_initialized = true;
		if (!SDL_GetCurrentAudioDriver()) { QSKIP("SDL disk driver unavailable"); }
		QCOMPARE(QByteArray(SDL_GetCurrentAudioDriver()), QByteArray("disk"));
		auto sdl = dynamic_cast<AudioSdl*>(Engine::audioEngine()->audioDev());
		QVERIFY(sdl);
		QVERIFY2(!sdl->usedPlaybackFallback(), qPrintable(diskName));
		QCOMPARE(sdl->monitorOutputName(), diskName);
		QVERIFY(sdl->canMonitorVocals());
	}

	void cleanupTestCase()
	{
		if (m_initialized) { Engine::destroy(); }
		QDir::setCurrent(m_oldDirectory);
	}

	void keyboardAndUnavailableInput()
	{
		auto song = Engine::getSong();
		auto config = ConfigManager::inst();
		config->setValue("audiosdl", "inputdevice", "Disconnected microphone");
		const int count = song->countTracks();
		int stage = 0;
		QElapsedTimer elapsed;
		driveRecordingDialog(false, [&](QDialog* dialog) {
			if (auto message = qobject_cast<QMessageBox*>(dialog)) { QFAIL(qPrintable(message->text())); }
			auto input = dialog->findChild<QComboBox*>("vocalInput");
			auto channel = dialog->findChild<QComboBox*>("vocalChannel");
			auto status = dialog->findChild<QLabel*>("vocalStatus");
			auto action = dialog->findChild<QPushButton*>("recordVocalTake");
			QVERIFY(input && channel && status && action);
			if (!stage)
			{
				QVERIFY(!action->isEnabled());
				QVERIFY(status->text().contains("unavailable"));
				QVERIFY(!input->accessibleName().isEmpty());
				QVERIFY(!channel->accessibleName().isEmpty());
				if (qEnvironmentVariable("QT_SCALE_FACTOR") == "1.5")
				{
					QVERIFY(dialog->devicePixelRatioF() >= 1.5);
				}
				for (auto widget : dialog->findChildren<QWidget*>())
				{
					if (!widget->isVisible()) { continue; }
					if (!qobject_cast<QAbstractButton*>(widget) && !qobject_cast<QComboBox*>(widget)) { continue; }
					QVERIFY(dialog->rect().contains(QRect(widget->mapTo(dialog, QPoint{}), widget->size())));
				}
				QTest::keyClick(input, Qt::Key_Home);
				QCOMPARE(input->currentIndex(), 0);
				QVERIFY(action->isEnabled());
				QVERIFY(dialog->focusWidget() == input);
				QTest::keyClick(dialog->focusWidget(), Qt::Key_Tab);
				QCOMPARE(dialog->focusWidget(), static_cast<QWidget*>(channel));
				QTest::keyClick(channel, Qt::Key_Return);
				elapsed.start();
				++stage;
			}
			else if (stage == 1 && elapsed.elapsed() > 150)
			{
				QVERIFY(dialog->windowTitle().contains("Recording"));
				QVERIFY(!input->isEnabled());
				QCOMPARE(action->text(), QString("Stop and keep take"));
				QTest::keyClick(action, Qt::Key_Space);
				++stage;
			}
		});
		config->setValue("audiosdl", "inputdevice", "");
		QCOMPARE(stage, 2);
		QCOMPARE(song->countTracks(), count + 1);
		QVERIFY(song->isStopped());
		song->clearProject();
	}

	void secondInputOptIn()
	{
		auto song = Engine::getSong();
		song->clearProject();
		auto& timeline = song->getTimeline(Song::PlayMode::Song);
		timeline.setLoopPoints(0, 192);
		timeline.setLoopEnabled(false);
		const auto directory = m_temp.filePath("pairs");
		QVERIFY(QDir().mkpath(directory));
		QVERIFY(song->guiSaveProjectAs(directory + "/check.mmp"));
		for (bool loop : {false, true})
		{
			timeline.setLoopEnabled(loop);
			bool checked = false;
			driveRecordingDialog(true, [&](QDialog* dialog) {
				auto devices = dialog->findChild<QComboBox*>("vocalInput");
				auto other = dialog->findChild<QComboBox*>("vocalInputB");
				auto channel = dialog->findChild<QComboBox*>("vocalChannel");
				auto channelB = dialog->findChild<QComboBox*>("vocalChannelB");
				auto action = dialog->findChild<QPushButton*>("recordVocalTake");
				auto status = dialog->findChild<QLabel*>("vocalStatus");
				auto correctionB = dialog->findChild<QSpinBox*>("vocalCorrectionB");
				QVERIFY(devices && other && channel && action && channelB && status && correctionB);
				QCOMPARE(other->currentIndex(), 0);
				QCOMPARE(other->isVisible(), !loop);
				QVERIFY(!channelB->isVisible());
				QVERIFY(!correctionB->isVisible());
				if (!loop)
				{
					QVERIFY(other->count() > 1);
					devices->setCurrentIndex(0);
					other->setCurrentIndex(1);
					QVERIFY(!action->isEnabled()); // implicit default is unsafe in a pair
					QVERIFY(status->text().contains("different"));
					devices->setCurrentIndex(devices->findData(other->currentData()));
					QVERIFY(!action->isEnabled()); // same named device twice
					QVERIFY(channelB->isVisible() && correctionB->isVisible());
					QCOMPARE(channelB->findData(static_cast<int>(VocalRecorder::Input::Split)), -1);
					// Model a second selection without ever opening a second
					// device. The real recorder rechecks names on Start.
					other->addItem("Simulated second device", "Second");
					other->setCurrentIndex(other->count() - 1);
					QVERIFY(action->isEnabled());
					correctionB->setValue(92);
					channel->setCurrentIndex(channel->findData(static_cast<int>(VocalRecorder::Input::Split)));
					QVERIFY(!action->isEnabled());
					other->setCurrentIndex(0);
					QCOMPARE(correctionB->value(), 0);
					QVERIFY(action->isEnabled());
				}
				checked = true;
				dialog->reject();
			});
			QVERIFY(checked);
		}
		timeline.setLoopEnabled(false);
		QVERIFY(!QDir(directory).exists("Recordings"));
		QCOMPARE(song->countTracks(), 0);
	}

	void monitorEffectPreflight()
	{
		auto song = Engine::getSong();
		song->clearProject();
		const auto directory = m_temp.filePath("fx");
		QVERIFY(QDir().mkpath(directory));
		QVERIFY(song->guiSaveProjectAs(directory + "/check.mmp"));
		int stage = 0;
		driveRecordingDialog(false, [&](QDialog* dialog) {
			if (auto msg = qobject_cast<QMessageBox*>(dialog))
			{
				QCOMPARE(stage, 1);
				QVERIFY(msg->text().contains("effect", Qt::CaseInsensitive));
				++stage;
				msg->accept();
				return;
			}
			auto monitor = dialog->findChild<QCheckBox*>("vocalMonitor");
			auto fx = dialog->findChild<QComboBox*>("vocalMonitorEffects");
			auto start = dialog->findChild<QPushButton*>("recordVocalTake");
			QVERIFY(monitor && fx && start);
			if (stage == 0)
			{
				QVERIFY(!monitor->isChecked() && !fx->isEnabled());
				QCOMPARE(fx->currentData().toInt(), -1);
				monitor->click();
				QVERIFY(fx->isEnabled());
				QVERIFY(fx->count() > 1);
				fx->setCurrentIndex(1); // Master of empty song
				++stage;
				QTimer::singleShot(0, start, &QPushButton::click);
				return;
			}
			QCOMPARE(stage, 2);
			QCOMPARE(start->text(), QString("Start recording"));
			monitor->click();
			QVERIFY(!fx->isEnabled());
			dialog->reject();
		});
		QCOMPARE(stage, 2);
		QCOMPARE(song->countTracks(), 0);
		QVERIFY(!QDir(directory).exists("Recordings"));
	}

	void masterVolumeDoesNotAffectMic()
	{
		auto song = Engine::getSong();
		song->clearProject();
		auto track = Track::create(Track::Type::Sample, song);
		auto backing = static_cast<SampleClip*>(track->createClip(0));
		backing->setSampleBuffer(std::make_shared<SampleBuffer>(
			std::vector<SampleFrame>(96000, SampleFrame{-0.375f}), 48000));
		int stage = 0;
		QElapsedTimer elapsed;
		driveRecordingDialog(true, [&](QDialog* dialog) {
			if (auto message = qobject_cast<QMessageBox*>(dialog)) { QFAIL(qPrintable(message->text())); }
			auto action = dialog->findChild<QPushButton*>("recordVocalTake");
			QVERIFY(action);
			if (!stage) { action->click(); elapsed.start(); ++stage; }
			else if (elapsed.elapsed() > 150)
			{
				if (stage == 1) { song->setMasterVolume(0); }
				else if (stage == 2) { song->setMasterVolume(125); }
				else { action->click(); }
				++stage;
				elapsed.restart();
			}
		});
		song->setMasterVolume(100);
		QCOMPARE(stage, 4);
		QCOMPARE(song->countTracks(), 2);
		const auto clip = dynamic_cast<SampleClip*>(song->tracks().back()->getClip(0));
		QVERIFY(clip && clip->sample().sampleSize() > 4800);
		for (const auto& frame : clip->sample().buffer())
		{
			QCOMPARE(frame.left(), 0.25f);
			QCOMPARE(frame.right(), 0.25f);
		}
		song->clearProject();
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

	void unsupportedAccompaniment()
	{
		auto song = Engine::getSong();
		song->clearProject();
		const QDir current(m_temp.filePath("preflight"));
		QVERIFY(QDir().mkpath(current.path()));
		QVERIFY(song->guiSaveProjectAs(current.filePath("song.mmp")));
		auto& timeline = song->getTimeline(Song::PlayMode::Song);
		auto automation = AutomationClip::globalAutomationClip(&song->tempoModel());
		enum class Trial { TooShort, AutomatedTempo, LoopAfterOpening };
		for (auto trial : {Trial::TooShort, Trial::AutomatedTempo, Trial::LoopAfterOpening})
		{
			timeline.setLoopPoints(1, 2);
			timeline.setLoopEnabled(trial == Trial::TooShort);
			if (trial == Trial::AutomatedTempo)
			{
				automation->putValue(0, 120.f, false);
				automation->putValue(96, 150.f, false);
			}
			QString warning;
			bool clicked = false;
			driveRecordingDialog(true, [&](QDialog* dialog) {
				if (auto message = qobject_cast<QMessageBox*>(dialog))
				{
					warning = message->text();
					message->accept();
					return;
				}
				QVERIFY(trial == Trial::LoopAfterOpening && !clicked);
				auto action = dialog->findChild<QPushButton*>("recordVocalTake");
				QVERIFY(action);
				timeline.setLoopEnabled(true);
				clicked = true;
				QTimer::singleShot(0, action, &QPushButton::click);
			});
			timeline.setLoopEnabled(false);
			automation->clear();
			QCOMPARE(clicked, trial == Trial::LoopAfterOpening);
			QVERIFY(warning.contains(trial == Trial::AutomatedTempo ? "tempo" : "loop"));
			QVERIFY(song->isStopped());
			QCOMPARE(song->countTracks(), 0);
			QVERIFY(!current.exists("Recordings"));
		}
	}

	void transportChangeDuringTake()
	{
		auto song = Engine::getSong();
		auto& timeline = song->getTimeline(Song::PlayMode::Song);
		enum class Trial { Seek, Loop, Tempo, Pause, EditLoop, SeekInsideLoop };
		for (auto trial : {Trial::Seek, Trial::Loop, Trial::Tempo, Trial::Pause, Trial::EditLoop, Trial::SeekInsideLoop})
		{
			song->clearProject();
			song->setTempo(120);
			const QDir current(m_temp.filePath(QString("interrupt %1").arg(static_cast<int>(trial))));
			QVERIFY(QDir().mkpath(current.path()));
			QVERIFY(song->guiSaveProjectAs(current.filePath("song.mmp")));
			song->setPlayPos(233, Song::PlayMode::Song);
			timeline.setLoopPoints(233, 425);
			timeline.setLoopEnabled(trial == Trial::EditLoop || trial == Trial::SeekInsideLoop);
			bool started = false;
			bool changed = false;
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
				if (changed || meter->value() <= 0) { return; }
				QVERIFY(song->isPlaying());
				changed = true;
				// Keep brief changes entirely between timer polls. The dialog
				// must latch the signal even when the setting is restored.
				const auto guard = Engine::audioEngine()->requestChangesGuard();
				switch (trial)
				{
				case Trial::Seek: song->setPlayPos(39, Song::PlayMode::Song); break;
				case Trial::SeekInsideLoop: song->setPlayPos(277, Song::PlayMode::Song); break;
				case Trial::EditLoop: timeline.setLoopBegin(211); timeline.setLoopBegin(233); break;
				case Trial::Loop: timeline.setLoopEnabled(true); timeline.setLoopEnabled(false); break;
				case Trial::Tempo: song->setTempo(136); song->setTempo(120); break;
				case Trial::Pause: song->togglePause(); song->togglePause(); break;
				}
			});
			QVERIFY2(changed, qPrintable(warning));
			timeline.setLoopEnabled(false);
			QVERIFY(song->isStopped());
			QCOMPARE(song->countTracks(), 1);
			QCOMPARE(song->tracks().front()->numOfClips(), 1);
			auto clip = dynamic_cast<SampleClip*>(song->tracks().front()->getClip(0));
			QVERIFY(clip && clip->sample().sampleSize() > 0);
			QCOMPARE(clip->startPosition().getTicks(), 233);
			const auto files = QDir(current.filePath("Recordings")).entryList({"*.wav"}, QDir::Files);
			QCOMPARE(files.size(), 1);
			QVERIFY(warning.contains(files.first()));
		}
	}

	void earlierRetakeAndBeyondLastClip()
	{
		auto song = Engine::getSong();
		song->clearProject();
		const QDir current(m_temp.filePath("retakes"));
		QVERIFY(QDir().mkpath(current.path()));
		QVERIFY(song->guiSaveProjectAs(current.filePath("song.mmp")));
		QStringList paths;
		int latestEnd = 0;
		for (int pass = 0; pass < 3; ++pass)
		{
			const int start = pass == 0 ? 607 : pass == 1 ? 113 : latestEnd + 37;
			bool started = false;
			driveRecordingDialog(true, [&](QDialog* dialog) {
				if (auto message = qobject_cast<QMessageBox*>(dialog)) { QFAIL(qPrintable(message->text())); }
				auto action = dialog->findChild<QPushButton*>("recordVocalTake");
				auto meter = dialog->findChild<QProgressBar*>();
				QVERIFY(action && meter);
				if (!started)
				{
					// Position is selected after opening and before pressing Start.
					song->setPlayPos(start, Song::PlayMode::Song);
					started = true;
					QTimer::singleShot(0, action, &QPushButton::click);
				}
				else if (meter->value() > 0)
				{
					QVERIFY(song->isPlaying());
					action->click();
				}
			});
			QVERIFY(song->isStopped());
			QCOMPARE(song->countTracks(), pass + 1);
			for (int i = 0; i <= pass; ++i)
			{
				auto track = song->tracks().at(i);
				QCOMPARE(track->numOfClips(), 1);
				auto clip = dynamic_cast<SampleClip*>(track->getClip(0));
				QVERIFY(clip && clip->sample().sampleSize() > 0);
				QCOMPARE(clip->startPosition().getTicks(), i == 0 ? 607 : i == 1 ? 113 : start);
				QCOMPARE(clip->startTimeOffset().getTicks(), 0);
				if (i < pass) { QCOMPARE(clip->sampleFile(), paths.at(i)); }
				else
				{
					QVERIFY(!paths.contains(clip->sampleFile()));
					paths.append(clip->sampleFile());
					latestEnd = std::max(latestEnd, clip->endPosition().getTicks());
				}
			}
		}
		QCOMPARE(QDir(current.filePath("Recordings")).entryList({"*.wav"}, QDir::Files).size(), 3);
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
	void loopPasses_data()
	{
		QTest::addColumn<bool>("preview");
		QTest::newRow("meter") << false;
		QTest::newRow("waveform") << true;
	}

	void loopPasses()
	{
		QFETCH(bool, preview);
		auto song = Engine::getSong();
		song->clearProject();
		song->setTempo(120);
		auto& timeline = song->getTimeline(Song::PlayMode::Song);
		timeline.setLoopPoints(307, 331); // 250 ms, exactly 12000 input frames
		timeline.setLoopEnabled(true);
		timeline.setTicks(380);
		const QDir project(m_temp.filePath(preview ? "with preview" : "meter only"));
		QVERIFY(QDir().mkpath(project.path()));
		const auto path = project.filePath("loop.mmp");
		QVERIFY(song->guiSaveProjectAs(path));
		Engine::projectJournal()->setJournalling(true);
		const QDir directory(project.filePath("Recordings"));
		QFile input("sdlaudio-in.raw");
		QVERIFY(input.open(QIODevice::WriteOnly | QIODevice::Truncate));
		std::vector<float> signal(2 * 48000 * 6);
		for (int i = 0; i < 48000 * 6; ++i)
		{
			signal[2 * i] = (i % 1024 + 1) / 2048.f;
			signal[2 * i + 1] = -(i % 503 + 1) / 512.f;
		}
		const qint64 bytes = signal.size() * sizeof(float);
		QCOMPARE(input.write(reinterpret_cast<const char*>(signal.data()), bytes), bytes);
		input.close();

		const auto cpuMs = [] {
			FILETIME created{}, exited{}, kernel{}, user{};
			GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user);
			const auto ticks = [](FILETIME t) { return (quint64(t.dwHighDateTime) << 32) | t.dwLowDateTime; };
			return (ticks(kernel) + ticks(user)) / 10000.;
		};
		QElapsedTimer elapsed;
		double cpu = 0;
		int resizes = 0;
		int wraps = 0;
		bool live = false;
		bool colored = false;
		QObject counter;
		connect(&timeline, &Timeline::positionJumped, &counter, [&] { ++wraps; }, Qt::QueuedConnection);
		driveRecordingDialog(true, [&](QDialog* dialog) {
			if (auto message = qobject_cast<QMessageBox*>(dialog)) { QFAIL(qPrintable(message->text())); }
			auto action = dialog->findChild<QPushButton*>("recordVocalTake");
			auto channels = dialog->findChild<QComboBox*>("vocalChannel");
			auto monitor = dialog->findChild<QCheckBox*>("vocalMonitor");
			auto monitorStatus = dialog->findChild<QLabel*>("monitorStatus");
			auto show = dialog->findChild<QCheckBox*>("showVocalPreview");
			auto view = dialog->findChild<QWidget*>("vocalPreview");
			auto status = dialog->findChild<QLabel*>("vocalStatus");
			QVERIFY(action && channels && monitor && monitorStatus && show && view && status);
			if (!elapsed.isValid())
			{
				QVERIFY(!monitor->isChecked());
				QVERIFY(monitor->isEnabled());
				monitor->click();
				channels->setCurrentIndex(channels->findData(static_cast<int>(VocalRecorder::Input::Split)));
				QVERIFY(!dialog->findChild<QPushButton*>("measureVocalDelay")->isEnabled());
				dialog->findChild<QSpinBox*>()->setValue(10); // one tick, 500 frames
				auto passes = dialog->findChild<QSpinBox*>("vocalPassCount");
				QVERIFY(passes && passes->isVisible());
				QCOMPARE(passes->maximum(), 50);
				passes->setValue(10);
				show->setChecked(preview);
				cpu = cpuMs();
				elapsed.start();
				QTimer::singleShot(0, action, &QPushButton::click);
				return;
			}
			QVERIFY(song->isPlaying());
			QCOMPARE(view->isVisible(), preview);
			dialog->resize(resizes % 2 ? 660 : 490, resizes % 3 ? 530 : 590);
			++resizes;
			if (resizes == 16 || resizes == 24) { monitor->click(); }
			live |= monitorStatus->text().contains("ms plus device");
			if (preview && !colored && elapsed.elapsed() > 1200)
			{
				const auto pixels = view->grab().toImage();
				bool left = false, right = false;
				for (int y = 0; y < pixels.height(); ++y)
				for (int x = pixels.width() / 2; x < pixels.width(); ++x)
				{
					left |= y < pixels.height() / 2 && pixels.pixelColor(x, y) == QColor(110, 222, 171);
					right |= y > pixels.height() / 2 && pixels.pixelColor(x, y) == QColor(121, 192, 255);
				}
				colored = left && right;
			}
		});
		qInfo() << "ten split passes, preview" << preview << "resizes" << resizes
			<< "wraps" << wraps << "wall_ms" << elapsed.elapsed() << "cpu_ms" << cpuMs() - cpu;
		QVERIFY(live);
		QCOMPARE(colored, preview);
		QVERIFY(resizes >= 10 && wraps > 0);
		QVERIFY(song->isStopped());
		QCOMPARE(song->countTracks(), 20);
		QCOMPARE(directory.entryList({"*.wav"}, QDir::Files).size(), 20);
		QVERIFY(directory.entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty());
		int total[2]{};
		for (int i = 0; i < 20; ++i)
		{
			auto track = song->tracks().at(i);
			QCOMPARE(track->isMuted(), i / 2 != 9);
			QVERIFY(track->name().contains(i % 2 ? "Right" : "Left"));
			auto clip = dynamic_cast<SampleClip*>(track->getClip(0));
			QVERIFY(clip);
			QCOMPARE(clip->startPosition().getTicks(), 307);
			QCOMPARE(clip->startTimeOffset().getTicks(), i < 2 ? -1 : 0);
			QCOMPARE(clip->length().getTicks(), 24);
			QCOMPARE(clip->sample().sampleSize(), i < 2 ? 12500 : 12000);
			for (const auto& frame : clip->sample().buffer())
			{
				const auto expected = signal[2 * total[i % 2]++ + i % 2];
				QCOMPARE(frame.left(), expected);
				QCOMPARE(frame.right(), expected);
			}
		}
		QCOMPARE(total[0], total[1]);
		QCOMPARE(total[0], 120500);
		for (int i = 19; i >= 0; --i)
		{
			Engine::projectJournal()->undo();
			QCOMPARE(song->tracks().at(i)->numOfClips(), 0);
		}
		QCOMPARE(directory.entryList({"*.wav"}, QDir::Files).size(), 20);
		for (int i = 0; i < 20; ++i)
		{
			Engine::projectJournal()->redo();
			QCOMPARE(song->tracks().at(i)->numOfClips(), 1);
		}
		QVERIFY(song->guiSaveProject());
		song->clearProject();
		song->loadProject(path);
		QCOMPARE(song->countTracks(), 20);
		for (int i = 0; i < 20; ++i)
		{
			QCOMPARE(song->tracks().at(i)->isMuted(), i / 2 != 9);
			QCOMPARE(song->tracks().at(i)->numOfClips(), 1);
		}
		timeline.setLoopEnabled(false);
		song->clearProject();
	}
};

} // namespace lmms

QTEST_MAIN(lmms::VocalRecordingDialogTest)
#include "VocalRecordingDialogTest.moc"
