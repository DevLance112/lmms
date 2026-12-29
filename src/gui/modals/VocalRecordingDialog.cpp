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
#include <QSpinBox>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "AudioSdl.h"
#include "ConfigManager.h"
#include "SampleCache.h"
#include "SampleClip.h"
#include "Song.h"
#include "VocalRecorder.h"

namespace lmms {

namespace {
QString tr(const char* text)
{
	return QCoreApplication::translate("VocalRecordingDialog", text);
}
} // namespace

SampleClip* addVocalTake(const QString& path, int frames, TimePos position, int compensationMs)
{
	if (frames <= 0 || !QFileInfo(path).isFile()) { return nullptr; }

	// Decode and prepare the waveform before creating any track or taking the
	// audio engine's model lock. Keep both cache entries alive until attached.
	const auto file = PathUtil::stringToPath(path);
	auto& cache = SampleCache::instance();
	const auto buffer = cache.fetchBuffer(file);
	if (!buffer || buffer->audioFile().isEmpty() || buffer->size() != static_cast<std::size_t>(frames)
		|| buffer->sampleRate() != VocalRecorder::SampleRate) { return nullptr; }
	const auto thumbnail = cache.fetchThumbnailCache(file);
	if (!thumbnail) { return nullptr; }

	auto song = Engine::getSong();
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	auto track = Track::create(Track::Type::Sample, song);
	track->setName(tr("Vocal take %1").arg(song->countTracks(Track::Type::Sample)));
	track->addJournalCheckPoint();
	auto clip = static_cast<SampleClip*>(track->createClip(position));
	clip->setSampleFile(path);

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
	auto song = Engine::getSong();
	const auto title = playSong ? tr("Record vocals with song") : tr("Record vocals");
	const auto warn = [&](const QString& message) { QMessageBox::warning(parent, title, message); };
	if (!dynamic_cast<AudioSdl*>(Engine::audioEngine()->audioDev()))
	{
		warn(tr("Select SDL in Edit > Settings > Audio and restart LMMS to record vocals."));
		return;
	}
	if (!song->isStopped() || song->isExporting() || song->isLoadingProject())
	{
		warn(tr("Stop playback or finish exporting before recording."));
		return;
	}
	const auto& timeline = song->getTimeline(Song::PlayMode::Song);
	if (playSong && timeline.loopEnabled())
	{
		warn(tr("Turn off loop points before recording with the song."));
		return;
	}

	const auto position = timeline.pos();
	auto config = ConfigManager::inst();
	const QDir base = song->projectFileName().isEmpty() ? QDir(config->userSamplesDir())
		: QFileInfo(song->projectFileName()).absoluteDir();
	auto directory = base.absoluteFilePath("Recordings");

	// Modal while capturing: no project edits, seek, device changes or export
	// can race with the take. Closing or pressing Escape also finishes the take.
	QDialog dialog{parent};
	dialog.setWindowTitle(title);
	dialog.setMinimumWidth(420);
	auto form = new QFormLayout(&dialog);
	auto devices = new QComboBox(&dialog);
	devices->addItem(tr("Windows default input"), QString{});
	const auto configured = config->value("audiosdl", "inputdevice");
	const int count = SDL_GetNumAudioDevices(1);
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
	form->addRow(tr("Microphone"), devices);

	auto channels = new QComboBox(&dialog);
	using Input = VocalRecorder::Input;
	channels->addItem(tr("Mono mix"), static_cast<int>(Input::Mix));
	channels->addItem(tr("Left only"), static_cast<int>(Input::Left));
	channels->addItem(tr("Right only"), static_cast<int>(Input::Right));
	form->addRow(tr("Input channel"), channels);

	auto compensation = new QSpinBox(&dialog);
	compensation->setRange(0, 1000);
	compensation->setSuffix(tr(" ms"));
	compensation->setToolTip(tr("Advance a late vocal by trimming its start to the nearest song tick. The WAV is unchanged."));
	compensation->setValue(config->value("vocalrecorder", "latencyMs", "0").toInt());
	if (playSong) { form->addRow(tr("Latency correction"), compensation); }
	else { compensation->hide(); }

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

	auto status = new QLabel(tr("A new track will start at the playhead. Use headphones to avoid bleed.\n"
		"48 kHz mono  ·  10 minutes per take  ·  No mic monitoring"), &dialog);
	status->setWordWrap(true);
	form->addRow(status);
	auto meter = new QProgressBar(&dialog);
	meter->setRange(0, 60);
	meter->setValue(0);
	meter->setFormat(tr("Microphone off"));
	form->addRow(tr("Input level"), meter);
	auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
	auto action = buttons->addButton(tr("Start recording"), QDialogButtonBox::ActionRole);
	action->setDefault(true);
	form->addRow(buttons);
	if (missing)
	{
		action->setEnabled(false);
		QObject::connect(devices, qOverload<int>(&QComboBox::currentIndexChanged), action,
			[action, selected](int index) { action->setEnabled(index != selected); });
	}

	VocalRecorder recorder;
	bool active = false;
	bool projectChanged = false;
	QString interruption;
	QTimer timer;
	QElapsedTimer progress;
	int previousFrames = 0;
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	QObject::connect(song, &Song::projectLoaded, &dialog, [&] {
		projectChanged = true;
		dialog.reject();
	});
	QObject::connect(action, &QPushButton::clicked, &dialog, [&] {
		if (active) { dialog.accept(); return; }
		if (!recorder.start(devices->currentData().toString(), static_cast<Input>(channels->currentData().toInt()), directory))
		{
			dialog.reject();
			warn(recorder.stop().error);
			return;
		}
		active = true;
		if (playSong) { song->playSong(); }
		devices->setEnabled(false);
		channels->setEnabled(false);
		browse->setEnabled(false);
		compensation->setEnabled(false);
		buttons->button(QDialogButtonBox::Cancel)->hide();
		action->setText(tr("Stop and keep take"));
		action->setFocus();
		status->setText(tr("Recording…"));
		progress.start();
		timer.start(50);
	});
	QObject::connect(&timer, &QTimer::timeout, &dialog, [&] {
		const auto frames = recorder.frames();
		if (frames != previousFrames) { previousFrames = frames; progress.restart(); }
		if (progress.elapsed() > 3000) { interruption = tr("The microphone stopped delivering audio."); }
		if (playSong && (!song->isPlaying() || song->playMode() != Song::PlayMode::Song))
		{
			interruption = tr("Song playback was interrupted.");
		}
		if (recorder.interrupted() || !interruption.isEmpty()) { dialog.accept(); return; }

		const int seconds = frames / VocalRecorder::SampleRate;
		status->setText(tr("Recording  %1:%2  /  10:00\nPress Space to stop and keep this take.")
			.arg(seconds / 60, 2, 10, QChar('0')).arg(seconds % 60, 2, 10, QChar('0')));
		const auto peak = recorder.takePeak();
		const int db = qRound(20.f * std::log10(std::max(0.001f, peak)));
		meter->setValue(std::clamp(db + 60, 0, 60));
		meter->setFormat(peak >= 1.f ? tr("Clipping") : db <= -60 ? tr("Below -60 dBFS") : tr("%1 dBFS").arg(db));
	});

	dialog.exec();
	if (!active) { return; }
	timer.stop();
	if (playSong && !projectChanged && song->playMode() == Song::PlayMode::Song) { song->stop(); }
	const auto result = recorder.stop();
	if (!result.error.isEmpty()) { interruption = result.error; }
	if (!result.path.isEmpty())
	{
		const auto ms = playSong ? compensation->value() : 0;
		if (playSong) { config->setValue("vocalrecorder", "latencyMs", QString::number(ms)); }
		if (projectChanged || !addVocalTake(result.path, result.frames, position, ms))
		{
			interruption += tr("\nThe take could not be added to this project.");
		}
		else if (result.peak == 0.f)
		{
			interruption += tr("\nThe take is silent. Check your input channel, mute switch and Windows microphone permissions.");
		}
		if (!interruption.isEmpty()) { interruption += tr("\nWAV saved to %1").arg(QDir::toNativeSeparators(result.path)); }
	}
	if (!interruption.isEmpty()) { warn(interruption.trimmed()); }
}

} // namespace gui
} // namespace lmms
