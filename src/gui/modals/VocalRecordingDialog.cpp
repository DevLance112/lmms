// SPDX-License-Identifier: GPL-2.0-or-later
#include "VocalRecordingDialog.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QShortcut>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <new>

#include "AudioSdl.h"
#include "ConfigManager.h"
#include "GuiApplication.h"
#include "SampleCache.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "SamplePlayHandle.h"
#include "Song.h"
#include "TextFloat.h"
#include "VocalRecorder.h"
#include "VocalTakeWriter.h"
#include "VocalTiming.h"

namespace lmms {

namespace {
QString tr(const char* text)
{
	return QCoreApplication::translate("VocalRecordingDialog", text);
}

// Run the reference through the same playback engine as a sample track,
// without editing the open project or creating a persistent microphone file.
void measureDelay(QDialog* parent, const QString& device, VocalRecorder::Input channel, QSpinBox* correction)
{
	const auto title = tr("Measure recording delay");
	if (QMessageBox::question(parent, title,
			tr("Play three quiet chirps and record the selected microphone for about 2.5 seconds? "
				"The microphone must be able to hear the speakers. The test recording will be deleted."),
			QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) { return; }
	if (!parent->isVisible() || !Engine::getSong()->isStopped() || Engine::getSong()->isExporting()) { return; }

	QTemporaryDir temp;
	if (!temp.isValid()) { QMessageBox::warning(parent, title, temp.errorString()); return; }
	auto sample = std::make_unique<Sample>(std::make_shared<SampleBuffer>(VocalTiming::reference(), VocalTiming::Rate));
	// Only the preview owns this private buffer. A global engine clear may
	// destroy the preview while the nested dialog is running.
	const std::weak_ptr<const SampleBuffer> livePreview = sample->shareBuffer();
	QDialog progress(parent);
	progress.setWindowTitle(title);
	auto layout = new QVBoxLayout(&progress);
	layout->addWidget(new QLabel(tr("Measuring…  Microphone on"), &progress));
	auto cancel = new QPushButton(tr("Cancel"), &progress);
	layout->addWidget(cancel);
	QObject::connect(cancel, &QPushButton::clicked, &progress, &QDialog::reject);
	QObject::connect(Engine::getSong(), &Song::aboutToClearProject, &progress, &QDialog::reject);
	VocalRecorder capture;
	if (!capture.start(device, channel, temp.path()))
	{
		QMessageBox::warning(parent, title, capture.stop().error);
		return;
	}
	auto engine = Engine::audioEngine();
	SamplePlayHandle* preview = nullptr;
	{
		const auto guard = engine->requestChangesGuard();
		preview = new SamplePlayHandle(sample.release());
		preview->setDoneMayReturnTrue(false);
		if (!engine->addPlayHandle(preview)) { preview = nullptr; } // Engine deletes rejected handles.
	}
	if (!preview)
	{
		capture.stop();
		QMessageBox::warning(parent, title, tr("Audio engine busy. Try again after playback stops."));
		return;
	}
	QTimer::singleShot(VocalTiming::DurationMs, &progress, &QDialog::accept);
	const bool accepted = progress.exec() == QDialog::Accepted;
	{
		const auto guard = engine->requestChangesGuard();
		if (!livePreview.expired()) { engine->removePlayHandle(preview); }
	}
	const auto result = capture.stop();
	const auto audio = accepted && result.error.isEmpty() ? SampleDecoder::decode(result.path) : std::nullopt;
	if (!temp.remove()) { QMessageBox::warning(parent, title, tr("Remove the temporary measurement file at %1.").arg(result.path)); }
	if (!accepted || !parent->isVisible()) { return; }
	if (!result.error.isEmpty()) { QMessageBox::warning(parent, title, result.error); return; }
	const auto measured = audio && result.peak > VocalRecorder::QuietPeak
		? VocalTiming::measure(audio->data) : VocalTiming::Measurement{};
	if (!measured.valid() || measured.delayMs < 0)
	{
		QMessageBox::warning(parent, title, tr("Could not match all three chirps consistently. "
			"Check the selected input, microphone mute and speaker placement. The correction is unchanged."));
		return;
	}
	const int ms = qRound(measured.delayMs);
	if (QMessageBox::question(parent, title, tr("Measured delay: %1 ms. Use this correction on the next take? "
			"The clip will be trimmed to the nearest song tick.").arg(ms)) == QMessageBox::Yes)
	{
		correction->setValue(ms);
	}
}
} // namespace

SampleClip* addVocalTake(const QString& path, int frames, TimePos position, int compensationMs)
{
	if (frames <= 0 || frames > VocalRecorder::MaxSeconds * VocalRecorder::SampleRate || !QFileInfo(path).isFile())
	{
		return nullptr;
	}

	// Decode and prepare the waveform before creating any track or taking the
	// audio engine's model lock. Reject a source changed or removed during import.
	const auto file = PathUtil::stringToPath(path);
	auto& cache = SampleCache::instance();
	const auto decode = [&]() -> std::shared_ptr<const SampleBuffer> {
		auto data = SampleDecoder::decodeVocalTake(path, frames, VocalRecorder::SampleRate);
		if (!data) { return {}; }
		return std::make_shared<SampleBuffer>(std::move(data->data), data->sampleRate, PathUtil::toShortestRelative(path));
	};
	std::shared_ptr<const SampleBuffer> buffer;
	std::shared_ptr<const SampleThumbnailCache> thumbnail;
	try
	{
		buffer = cache.fetchBuffer(file, decode);
		if (!buffer || buffer->audioFile().isEmpty() || buffer->size() != static_cast<std::size_t>(frames)
			|| buffer->sampleRate() != VocalRecorder::SampleRate) { return nullptr; }
		thumbnail = cache.fetchThumbnailCache(file, buffer);
		if (!thumbnail || cache.fetchBuffer(file, decode) != buffer) { return nullptr; }
	}
	catch (const std::bad_alloc&)
	{
		// The finalized WAV is still usable. The caller displays its path.
		return nullptr;
	}

	auto song = Engine::getSong();
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	auto track = Track::create(Track::Type::Sample, song);
	track->setName(tr("Vocal take %1").arg(song->countTracks(Track::Type::Sample)));
	track->addJournalCheckPoint();
	auto clip = static_cast<SampleClip*>(track->createClip(position));
	clip->setSampleFileData(buffer, thumbnail);

	// Include the final partial tick. Keep the original WAV intact, including
	// any compensated lead-in, so users can undo the trim in the Song Editor.
	const double framesPerTick = Engine::framesPerTick(buffer->sampleRate());
	const int length = static_cast<int>(std::ceil(frames / framesPerTick));
	const int ticks = qRound(compensationMs * (VocalRecorder::SampleRate / 1000.) / framesPerTick);
	const int trim = ticks > 0 && ticks < length ? ticks : 0;
	if (trim)
	{
		clip->setAutoResize(false);
		clip->setStartTimeOffset(-trim);
	}
	clip->changeLength(length - trim);
	song->setModified();
	return clip;
}

namespace gui {

void recordVocals(QWidget* parent, bool playSong)
{
	// Guard queued shortcuts, including nested event loops in file pickers.
	static bool open = false;
	if (open) { return; }
	const QScopedValueRollback<bool> guard(open, true);
	auto song = Engine::getSong();
	const auto title = playSong ? tr("Record vocals with song") : tr("Record vocals");
	const auto warn = [&](const QString& message) { QMessageBox::warning(parent, title, message); };
	auto sdl = dynamic_cast<AudioSdl*>(Engine::audioEngine()->audioDev());
	if (!song->isStopped() || song->isExporting() || song->isLoadingProject())
	{
		warn(tr("Stop playback or finish exporting before recording."));
		return;
	}
	auto& timeline = song->getTimeline(Song::PlayMode::Song);
	const auto transportProblem = [&]() -> QString {
		if (playSong && timeline.loopEnabled())
		{
			return tr("Turn off loop points before recording with the song.");
		}
		if (playSong && song->tempoModel().isAutomatedOrControlled())
		{
			return tr("Recording with the song needs a steady tempo. Disable tempo automation or its controller, "
				"or use Record vocals without playback.");
		}
		return {};
	};
	if (const auto problem = transportProblem(); !problem.isEmpty())
	{
		warn(problem);
		return;
	}

	TimePos position;
	auto config = ConfigManager::inst();
	const QDir base = song->projectFileName().isEmpty() ? QDir(config->userSamplesDir())
		: QFileInfo(song->projectFileName()).absoluteDir();
	auto directory = base.absoluteFilePath("Recordings");

	// A modal dialog blocks editor input. Transport signals can still arrive
	// from controllers and queued commands while the dialog is open.
	QDialog dialog{parent};
	dialog.setWindowTitle(title);
	dialog.setMinimumWidth(460);
	auto form = new QFormLayout(&dialog);
	form->setRowWrapPolicy(QFormLayout::WrapLongRows);
	auto devices = new QComboBox(&dialog);
	devices->setObjectName("vocalInput");
	devices->addItem(tr("Windows default input"), QString{});
	const auto configured = config->value("audiosdl", "inputdevice");
	const int count = sdl ? SDL_GetNumAudioDevices(1) : 0;
	for (int i = 0; i < count; ++i)
	{
		const auto name = QString::fromUtf8(SDL_GetAudioDeviceName(i, 1));
		if (!name.isEmpty()) { devices->addItem(name, name); }
	}
	int selected = configured.isEmpty() ? 0 : devices->findData(configured);
	const bool missing = selected < 0;
	if (missing)
	{
		// Require an explicit choice if the user's saved microphone is absent.
		devices->addItem(tr("Unavailable — %1").arg(configured), configured);
		selected = devices->count() - 1;
	}
	devices->setCurrentIndex(selected);
	devices->setAccessibleName(tr("Microphone"));
	devices->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	devices->setMinimumContentsLength(24);
	devices->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	form->addRow(tr("&Microphone"), devices);

	auto channels = new QComboBox(&dialog);
	channels->setObjectName("vocalChannel");
	channels->setAccessibleName(tr("Input channel"));
	channels->setToolTip(tr("Mono mix keeps a mono mic at full level and averages stereo input. "
		"Left only and Right only isolate one channel at full level."));
	using Input = VocalRecorder::Input;
	channels->addItem(tr("Mono mix"), static_cast<int>(Input::Mix));
	channels->addItem(tr("Left only"), static_cast<int>(Input::Left));
	channels->addItem(tr("Right only"), static_cast<int>(Input::Right));
	form->addRow(tr("&Input channel"), channels);

	auto compensation = new QSpinBox(&dialog);
	compensation->setAccessibleName(tr("Latency correction"));
	compensation->setRange(0, 1000);
	compensation->setSuffix(tr(" ms"));
	compensation->setToolTip(tr("Advance a late vocal by trimming its start to the nearest song tick. The WAV is unchanged."));
	auto measure = new QPushButton(tr("Measure delay…"), &dialog);
	measure->setObjectName("measureVocalDelay");
	measure->setAutoDefault(false);
	if (playSong)
	{
		auto row = new QHBoxLayout;
		row->addWidget(compensation);
		row->addWidget(measure);
		form->addRow(tr("Latency correction"), row);
	}
	else { compensation->hide(); measure->hide(); }
	const auto output = config->value("audiosdl", "device");
	const bool namedOutput = sdl && !sdl->usedPlaybackFallback() && !output.isEmpty();
	const auto restoreDelay = [&] {
		// The Windows default endpoint can change without a configuration change.
		const bool match = namedOutput && !devices->currentData().toString().isEmpty()
			&& config->value("vocalrecorder", "input") == devices->currentData().toString()
			&& config->value("vocalrecorder", "output") == output;
		compensation->setValue(match ? config->value("vocalrecorder", "latencyMs", "0").toInt() : 0);
	};
	restoreDelay();
	QObject::connect(devices, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, restoreDelay);
	QObject::connect(measure, &QPushButton::clicked, &dialog, [&] {
		measureDelay(&dialog, devices->currentData().toString(), static_cast<Input>(channels->currentData().toInt()), compensation);
	});

	auto location = new QLabel(QDir::toNativeSeparators(directory), &dialog);
	location->setTextFormat(Qt::PlainText);
	location->setWordWrap(true);
	location->setTextInteractionFlags(Qt::TextSelectableByMouse);
	auto folder = new QHBoxLayout;
	auto browse = new QPushButton(tr("Browse…"), &dialog);
	browse->setAutoDefault(false);
	folder->addWidget(location, 1);
	folder->addWidget(browse);
	form->addRow(tr("WAV folder"), folder);
	QObject::connect(browse, &QPushButton::clicked, &dialog, [&] {
		const auto chosen = QFileDialog::getExistingDirectory(&dialog, tr("Choose a recording folder"), directory);
		if (chosen.isEmpty()) { return; }
		directory = chosen;
		location->setText(QDir::toNativeSeparators(directory));
	});

	auto status = new QLabel(&dialog);
	status->setObjectName("vocalStatus");
	status->setTextFormat(Qt::PlainText);
	status->setWordWrap(true);
	form->addRow(status);
	auto meter = new QProgressBar(&dialog);
	meter->setAccessibleName(tr("Microphone input level"));
	meter->setRange(0, 60);
	meter->setValue(0);
	meter->setFormat(tr("Microphone off"));
	form->addRow(tr("Input level"), meter);
	auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
	auto recover = buttons->addButton(tr("Recover take…"), QDialogButtonBox::HelpRole);
	recover->setToolTip(tr("Rebuild a WAV from an interrupted Vocal-*.part file without changing the original."));
	auto action = buttons->addButton(tr("Start recording"), QDialogButtonBox::ActionRole);
	action->setObjectName("recordVocalTake");
	action->setDefault(true);
	form->addRow(buttons);
	const auto updateInput = [&] {
		const bool absent = missing && devices->currentIndex() == selected;
		const bool available = sdl && count != 0 && !absent;
		action->setEnabled(available);
		channels->setEnabled(available);
		measure->setEnabled(available && !sdl->usedPlaybackFallback());
		if (!sdl)
		{
			status->setText(tr("To record, select SDL in Edit > Settings > Audio and restart LMMS. You can still recover a take."));
		}
		else if (count == 0)
		{
			status->setText(tr("No microphone detected. Connect one, check Windows microphone permissions, then reopen this dialog."));
		}
		else if (absent)
		{
			status->setText(tr("Your saved microphone is unavailable. Select another input or reconnect it and reopen this dialog."));
		}
		else
		{
			status->setText(playSong
				? tr("Sing along from the playhead. Only the microphone goes on the new track. Use headphones to prevent bleed.")
				: tr("Record just your microphone on a new track at the playhead. The song will stay stopped."));
			status->setText(status->text() + tr("\n48 kHz mono  ·  10 minutes per take  ·  No mic monitoring"));
		}
	};
	devices->setEnabled(sdl && count != 0);
	QObject::connect(devices, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, updateInput);
	updateInput();
	QWidget::setTabOrder(devices, channels);
	QWidget::setTabOrder(channels, playSong ? static_cast<QWidget*>(compensation) : static_cast<QWidget*>(browse));
	if (devices->isEnabled()) { devices->setFocus(Qt::TabFocusReason); }

	VocalRecorder recorder;
	bool active = false;
	bool projectChanged = false;
	bool signalSeen = false;
	QString interruption;
	QTimer timer;
	QElapsedTimer progress;
	auto stopShortcut = new QShortcut(QKeySequence(Qt::Key_Space), &dialog);
	stopShortcut->setAutoRepeat(false);
	stopShortcut->setEnabled(false);
	QObject::connect(stopShortcut, &QShortcut::activated, &dialog, &QDialog::accept);
	int previousFrames = 0;
	bpm_t initialTempo = 0;
	// Latch even a short-lived jump or pause. Finish on the GUI timer rather
	// than reentering Song::stop while a transport change is still underway.
	QObject::connect(&timeline, &Timeline::positionJumped, &dialog, [&] {
		if (timer.isActive()) { interruption = tr("Recording stopped because the playhead moved."); }
	});
	QObject::connect(&timeline, &Timeline::loopEnabledChanged, &dialog, [&](bool enabled) {
		if (timer.isActive() && playSong && enabled) { interruption = tr("Recording stopped because looping was enabled."); }
	});
	QObject::connect(song, &Song::tempoChanged, &dialog, [&](bpm_t tempo) {
		if (timer.isActive() && tempo != initialTempo) { interruption = tr("Recording stopped because the tempo changed."); }
	});
	QObject::connect(song, &Song::playbackStateChanged, &dialog, [&] {
		if (timer.isActive() && (!playSong || !song->isPlaying() || song->playMode() != Song::PlayMode::Song))
		{
			interruption = tr("Recording stopped because the playback state changed.");
		}
	});
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	QObject::connect(song, &Song::aboutToClearProject, &dialog, [&] {
		projectChanged = true;
		dialog.reject();
	});
	QObject::connect(&dialog, &QDialog::finished, &dialog, [&] {
		timer.stop();
		if (!active) { return; }
		if (playSong && !projectChanged && song->playMode() == Song::PlayMode::Song && !song->isExporting())
		{
			song->stop();
		}
		recorder.stop();
	});
	QObject::connect(recover, &QPushButton::clicked, &dialog, [&] {
		const auto source = QFileDialog::getOpenFileName(&dialog, tr("Recover interrupted vocal"), directory,
			tr("Interrupted vocal takes (Vocal-*.part)"));
		if (source.isEmpty() || projectChanged || !song->isStopped() || song->isExporting()) { return; }
		const auto recoveryPosition = timeline.pos();
		int frames = 0;
		QString error;
		const auto path = VocalTakeWriter::recover(source, error, &frames);
		if (path.isEmpty()) { QMessageBox::warning(&dialog, title, error); return; }
		dialog.accept();
		if (projectChanged || !song->isStopped() || !addVocalTake(path, frames, recoveryPosition, 0))
		{
			warn(tr("A WAV was recovered but could not be added to the song.\n%1").arg(QDir::toNativeSeparators(path)));
		}
		else
		{
			QMessageBox::information(parent, title, tr("The recovered take is on a new track. The original is unchanged.\n%1")
				.arg(QDir::toNativeSeparators(path)));
		}
	});
	QObject::connect(action, &QPushButton::clicked, &dialog, [&] {
		if (active) { dialog.accept(); return; }
		if (projectChanged || !song->isStopped() || song->isExporting() || song->isLoadingProject()) { dialog.reject(); return; }
		if (const auto problem = transportProblem(); !problem.isEmpty())
		{
			dialog.reject();
			warn(problem);
			return;
		}
		// The playhead may have moved since opening the dialog. Anchor each
		// take exactly once, including retakes and starts after the last clip.
		position = timeline.pos();
		initialTempo = song->getTempo();
		if (!recorder.start(devices->currentData().toString(), static_cast<Input>(channels->currentData().toInt()), directory))
		{
			dialog.reject();
			warn(recorder.stop().error);
			return;
		}
		active = true;
		config->setValue("audiosdl", "inputdevice", devices->currentData().toString());
		if (playSong)
		{
			// KeepPosition may have left a partial tick from previous playback.
			if (timeline.frameOffset() != 0) { timeline.setTicks(position.getTicks(), false); }
			song->playSong();
		}
		devices->setEnabled(false);
		channels->setEnabled(false);
		browse->setEnabled(false);
		recover->hide();
		compensation->setEnabled(false);
		measure->setEnabled(false);
		buttons->button(QDialogButtonBox::Cancel)->hide();
		action->setText(tr("Stop and keep take"));
		action->setFocus();
		stopShortcut->setEnabled(true);
		dialog.setWindowTitle(tr("Recording • %1").arg(title));
		status->setText(tr("Recording…"));
		progress.start();
		timer.start(50);
	});
	QObject::connect(&timer, &QTimer::timeout, &dialog, [&] {
		const auto frames = recorder.frames();
		if (frames != previousFrames) { previousFrames = frames; progress.restart(); }
		if (progress.elapsed() > 3000) { interruption = tr("The microphone stopped delivering audio."); }
		if (song->isExporting())
		{
			interruption = tr("Recording stopped when export began.");
		}
		else if (playSong && (!song->isPlaying() || song->playMode() != Song::PlayMode::Song))
		{
			interruption = tr("Song playback was interrupted.");
		}
		if (recorder.interrupted() || !interruption.isEmpty()) { dialog.accept(); return; }

		const int seconds = frames / VocalRecorder::SampleRate;
		status->setText(tr("Recording  %1:%2  /  10:00\nPress Space to stop and keep this take.")
			.arg(seconds / 60, 2, 10, QChar('0')).arg(seconds % 60, 2, 10, QChar('0')));
		const auto peak = recorder.takePeak();
		signalSeen = signalSeen || peak > VocalRecorder::QuietPeak;
		const auto channelWarning = recorder.channelWarning();
		if (seconds >= 1 && !channelWarning.isEmpty())
		{
			status->setText(tr("Recording • %1 s\n%2").arg(seconds).arg(channelWarning));
		}
		else if (!signalSeen && seconds >= 1)
		{
			status->setText(tr("Recording • No audible input for %1 s. Check the microphone mute button and input channel.")
				.arg(seconds));
		}
		const int db = qRound(20.f * std::log10(std::max(0.001f, peak)));
		meter->setValue(std::clamp(db + 60, 0, 60));
		meter->setFormat(peak >= 1.f ? tr("Clipping") : db <= -60 ? tr("Below -60 dBFS") : tr("%1 dBFS").arg(db));
	});

	dialog.exec();
	if (!active) { return; }
	timer.stop();
	const auto result = recorder.stop();
	if (!result.error.isEmpty()) { interruption = result.error; }
	if (!result.path.isEmpty())
	{
		const auto ms = playSong ? compensation->value() : 0;
		if (playSong && namedOutput && !devices->currentData().toString().isEmpty())
		{
			config->setValue("vocalrecorder", "latencyMs", QString::number(ms));
			config->setValue("vocalrecorder", "input", devices->currentData().toString());
			config->setValue("vocalrecorder", "output", output);
		}
		const bool canImport = !projectChanged && song->isStopped() && !song->isExporting() && !song->isLoadingProject();
		auto clip = canImport ? addVocalTake(result.path, result.frames, position, ms) : nullptr;
		if (!clip)
		{
			interruption += tr("\nThe take could not be added to this project.");
		}
		else if (!result.channelWarning.isEmpty()) { interruption += "\n" + result.channelWarning; }
		else if (result.peak <= VocalRecorder::QuietPeak)
		{
			interruption += tr("\nThe take is nearly silent. Check your input channel, mute switch and Windows microphone permissions.");
		}
		if (!interruption.isEmpty()) { interruption += tr("\nWAV saved to %1").arg(QDir::toNativeSeparators(result.path)); }
		else if (getGUI())
		{
			TextFloat::displayMessage(tr("Microphone off • Take saved"),
				tr("Find %1 at the bottom of the Song Editor.").arg(clip->getTrack()->name()), QPixmap{}, 4000);
		}
	}
	if (!interruption.isEmpty()) { warn(interruption.trimmed()); }
}

} // namespace gui
} // namespace lmms
