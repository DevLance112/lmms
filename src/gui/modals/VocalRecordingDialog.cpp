// SPDX-License-Identifier: GPL-2.0-or-later
#include "VocalRecordingDialog.h"

#include <QCheckBox>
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
#include <QPainter>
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
#include "Mixer.h"
#include "SampleCache.h"
#include "SampleClip.h"
#include "SampleDecoder.h"
#include "SamplePlayHandle.h"
#include "Song.h"
#include "TextFloat.h"
#include "VocalMonitor.h"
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
// The preview paints a bounded history of peak values. A resize never touches
// the recorder's audio ring, the sample cache or a recording file.
class VocalPreview : public QWidget
{
public:
	explicit VocalPreview(QWidget* parent) : QWidget(parent)
	{
		setObjectName("vocalPreview");
		setAccessibleName(tr("Input waveform, last ten seconds"));
		setMinimumHeight(72);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}

	void refresh(const VocalRecorder& recorder, bool split, const VocalRecorder* second)
	{
		m_pair = second != nullptr;
		m_split = split || m_pair;
		m_left = recorder.preview();
		if (m_pair) { m_right = second->preview(); }
		else if (split) { m_right = recorder.preview(1); }
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter painter(this);
		painter.fillRect(rect(), QColor(25, 29, 34));
		const int heightPerRow = height() / (m_split ? 2 : 1);
		const int margin = m_split ? 24 : 4;
		const int pixels = width() - margin - 4;
		if (pixels <= 0 || heightPerRow < 6) { return; }
		const auto draw = [&](const QVector<float>& bins, int y, const QString& label, QColor color) {
			painter.setPen(color);
			if (m_split) { painter.drawText(0, y - heightPerRow / 2, margin, heightPerRow, Qt::AlignCenter, label); }
			painter.setPen(QColor(76, 85, 94));
			painter.drawLine(margin, y, margin + pixels, y);
			// Collapse narrow columns with maximum magnitude so peaks survive resizing.
			const int count = static_cast<int>(bins.size());
			for (int i = 0; i < count; )
			{
				const int x = (500 - count + i) * pixels / 500;
				float peak = bins[i++];
				while (i < count && (500 - count + i) * pixels / 500 == x)
				{
					peak = std::max(peak, bins[i++]);
				}
				if (!(peak > 0.001f)) { continue; }
				const int radius = qRound(std::sqrt(std::min(peak, 1.f)) * (heightPerRow / 2 - 2));
				const int end = (500 - count + i) * pixels / 500;
				painter.fillRect(margin + x, y - radius, std::max(1, end - x), 2 * radius + 1,
					peak >= 1.f ? QColor(255, 114, 98) : color);
			}
		};
		draw(m_left, heightPerRow / 2, m_pair ? tr("A") : tr("L"), QColor(110, 222, 171));
		if (m_split) { draw(m_right, heightPerRow + heightPerRow / 2, m_pair ? tr("B") : tr("R"), QColor(121, 192, 255)); }
	}

private:
	bool m_split = false;
	bool m_pair = false;
	QVector<float> m_left, m_right;
};

SampleClip* importTake(const QString& path, int frames, TimePos position, int compensationMs,
	const QString& suffix, bool muted, int loopTicks)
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
	track->setName(tr("Vocal take %1").arg(song->countTracks(Track::Type::Sample)) + suffix);
	// Initial mute belongs to the new track. It must not insert an extra Undo
	// action between the clips of two consecutive passes.
	if (muted)
	{
		track->getMutedModel()->setInitValue(true);
		track->setMutedBeforeSolo(true);
	}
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
	clip->changeLength(loopTicks ? std::min(loopTicks, length - trim) : length - trim);
	song->setModified();
	return clip;
}

} // namespace

SampleClip* addVocalTake(const QString& path, int frames, TimePos position, int compensationMs)
{
	return importTake(path, frames, position, compensationMs, {}, false, 0);
}

int addVocalPair(const VocalRecorder::Result& a, const VocalRecorder::Result& b, TimePos position,
	int correctionA, int correctionB)
{
	// Each endpoint can have a different latency and final length. Neither
	// file has to be present for the other to survive a partial disk failure.
	const auto add = [&](const VocalRecorder::Result& source, int correction, const QString& label) {
		if (source.takes.size() != 1) { return 0; }
		const auto& take = source.takes.front();
		return importTake(take.path, take.frames, position, correction, label, false, 0) ? 1 : 0;
	};
	const int first = add(a, correctionA, tr(" • Input A"));
	return first + add(b, correctionB, tr(" • Input B"));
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
	const bool looping = playSong && timeline.loopEnabled();
	const auto loopBegin = timeline.loopBegin();
	const auto loopEnd = timeline.loopEnd();
	const int loopTicks = looping ? loopEnd.getTicks() - loopBegin.getTicks() : 0;
	const auto loopDuration = [&] { return TimePos::ticksToMilliseconds(loopTicks, song->getTempo()); };
	const auto transportProblem = [&]() -> QString {
		if (playSong && (timeline.loopEnabled() != looping
			|| (looping && (timeline.loopBegin() != loopBegin || timeline.loopEnd() != loopEnd))))
		{
			return tr("The loop changed. Reopen the recorder to use the new settings.");
		}
		if (looping && (loopBegin.getTicks() < 0 || loopDuration() < 250
			|| loopDuration() > VocalRecorder::MaxSeconds * 1000))
		{
			return tr("Choose a loop between 250 ms and ten minutes, or turn off loop points.");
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
		"Split records the two channels of one stereo device as separate mono tracks."));
	using Input = VocalRecorder::Input;
	channels->addItem(tr("Mono mix"), static_cast<int>(Input::Mix));
	channels->addItem(tr("Left only"), static_cast<int>(Input::Left));
	channels->addItem(tr("Right only"), static_cast<int>(Input::Right));
	channels->addItem(tr("Split left and right into two tracks"), static_cast<int>(Input::Split));
	form->addRow(tr("&Input channel"), channels);
	const auto selectedInput = [&] { return static_cast<Input>(channels->currentData().toInt()); };
	const auto split = [&] { return selectedInput() == Input::Split; };
	const auto passLimit = [&] { return VocalRecorder::MaxPasses / (split() ? 2 : 1); };

	// Never restore a second microphone implicitly. Both devices have to be
	// named, since a changed system default could otherwise select A twice.
	auto deviceB = new QComboBox(&dialog);
	deviceB->setObjectName("vocalInputB");
	deviceB->setAccessibleName(tr("Second input"));
	deviceB->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	deviceB->setMinimumContentsLength(24);
	deviceB->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	deviceB->addItem(tr("Off • Record one device"), QString{});
	for (int i = 1; i < devices->count(); ++i)
	{
		if (!missing || i != selected) { deviceB->addItem(devices->itemText(i), devices->itemData(i)); }
	}
	deviceB->setToolTip(tr("Choose a distinct second device for a separate mono track. "
		"Two devices use separate clocks. For loop passes or synchronized stereo, use a single interface."));
	if (!looping) { form->addRow(tr("Second &input"), deviceB); }
	else { deviceB->hide(); }
	const auto paired = [&] { return deviceB->currentIndex() > 0; };

	auto compensation = new QSpinBox(&dialog);
	compensation->setObjectName("vocalCorrection");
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
	auto secondRow = new QWidget(&dialog);
	auto secondLayout = new QHBoxLayout(secondRow);
	secondLayout->setContentsMargins(0, 0, 0, 0);
	auto channelB = new QComboBox(secondRow);
	channelB->setObjectName("vocalChannelB");
	channelB->setAccessibleName(tr("Second input channel"));
	for (int i = 0; i < 3; ++i) { channelB->addItem(channels->itemText(i), channels->itemData(i)); }
	auto correctionB = new QSpinBox(secondRow);
	correctionB->setObjectName("vocalCorrectionB");
	correctionB->setAccessibleName(tr("Second input latency correction"));
	correctionB->setRange(0, 1000);
	correctionB->setSuffix(tr(" ms"));
	auto measureB = new QPushButton(tr("Measure B…"), secondRow);
	measureB->setAutoDefault(false);
	secondLayout->addWidget(new QLabel(tr("Input B"), secondRow));
	secondLayout->addWidget(channelB, 1);
	secondLayout->addWidget(correctionB);
	secondLayout->addWidget(measureB);
	correctionB->setVisible(playSong);
	measureB->setVisible(playSong);
	form->addRow(secondRow);
	const auto selectedB = [&] { return static_cast<Input>(channelB->currentData().toInt()); };
	QObject::connect(measureB, &QPushButton::clicked, &dialog, [&] {
		measureDelay(&dialog, deviceB->currentData().toString(), selectedB(), correctionB);
	});
	auto passes = new QSpinBox(&dialog);
	passes->setObjectName("vocalPassCount");
	passes->setAccessibleName(tr("Number of loop passes"));
	passes->setRange(0, passLimit());
	passes->setSpecialValueText(tr("Until I press Stop"));
	passes->setToolTip(tr("Choose a number to stop exactly at the end of that pass. Space stops early and keeps a partial take."));
	if (looping) { form->addRow(tr("Loop passes"), passes); }
	else { passes->hide(); }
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
		measureDelay(&dialog, devices->currentData().toString(), selectedInput(), compensation);
	});

	auto monitorBox = new QCheckBox(tr("Monitor in headphones"), &dialog);
	monitorBox->setObjectName("vocalMonitor");
	auto lowCut = new QCheckBox(tr("Cut lows (100 Hz)"), &dialog);
	lowCut->setToolTip(tr("Reduce low frequencies in headphones only. Both WAVs and recorded levels stay unchanged."));
	lowCut->setEnabled(false);
	auto monitorRow = new QHBoxLayout;
	monitorRow->addWidget(monitorBox);
	monitorRow->addWidget(lowCut);
	monitorRow->addStretch();
	form->addRow(tr("Playback"), monitorRow);
	auto effectSource = new QComboBox(&dialog);
	effectSource->setObjectName("vocalMonitorEffects");
	effectSource->setAccessibleName(tr("Headphone effects"));
	effectSource->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	effectSource->setMinimumContentsLength(26);
	effectSource->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	effectSource->setToolTip(tr("Copy a mixer channel’s effects into the headphones at Start. "
		"The mic is never sent into the project mixer. Changes to that channel take effect next time."));
	effectSource->addItem(tr("No mixer effects"), -1);
	auto mixer = Engine::mixer();
	for (int i = 0; i < mixer->numChannels(); ++i)
	{
		effectSource->addItem(tr("Copy FX • %1 — %2").arg(i).arg(mixer->mixerChannel(i)->m_name), i);
	}
	effectSource->setEnabled(false);
	form->addRow(tr("Headphone FX"), effectSource);
	auto monitorStatus = new QLabel(&dialog);
	monitorStatus->setObjectName("monitorStatus");
	monitorStatus->setTextFormat(Qt::PlainText);
	monitorStatus->setWordWrap(true);
	form->addRow(monitorStatus);
	const bool canMonitor = sdl && sdl->canMonitorVocals();
	const auto outputName = canMonitor ? sdl->monitorOutputName() : QString{};
	monitorStatus->setText(canMonitor
		? tr("Headphones only. Using speakers can cause feedback.\nOutput • %1").arg(outputName)
		: tr("For monitoring, select headphones by name in SDL playback settings and restart LMMS."));
	auto showPreview = new QCheckBox(tr("Show live waveform"), &dialog);
	showPreview->setObjectName("showVocalPreview");
	showPreview->setChecked(true);
	form->addRow(tr("Display"), showPreview);
	auto waveform = new VocalPreview(&dialog);
	waveform->hide();
	form->addRow(waveform);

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
	auto meterB = new QProgressBar(&dialog);
	meterB->setObjectName("vocalMeterB");
	meterB->setAccessibleName(tr("Second microphone level"));
	meterB->setRange(0, 60);
	meterB->setValue(0);
	meterB->setFormat(tr("Input B off"));
	meterB->hide();
	form->addRow(meterB);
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
		const bool distinct = !devices->currentData().toString().isEmpty() && devices->currentData() != deviceB->currentData();
		const bool validPair = !paired() || (distinct && !split() && !looping);
		action->setEnabled(available && validPair);
		deviceB->setEnabled(!looping && count > 0 && (!split() || paired()));
		secondRow->setVisible(paired());
		measureB->setEnabled(available && validPair && !sdl->usedPlaybackFallback());
		monitorBox->setText(paired() ? tr("Monitor A in headphones") : tr("Monitor in headphones"));
		channels->setEnabled(available);
		passes->setMaximum(passLimit());
		measure->setEnabled(available && !sdl->usedPlaybackFallback() && !split());
		measure->setToolTip(split() ? tr("Measure one side first, then select Split.") : QString{});
		monitorBox->setEnabled(available && canMonitor);
		if (!available) { monitorBox->setChecked(false); }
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
		else if (paired())
		{
			status->setText(split() ? tr("Choose one channel for input A, or turn off the second input to use Split.")
				: !distinct ? tr("Choose two different devices by name. Windows default can change during a take.")
				: tr("Recording A and B as separate 48 kHz mono tracks. Only A can be monitored. "
					"Independent device clocks may drift. Check alignment after recording."));
		}
		else
		{
			status->setText(looping
				? tr("Start at the loop beginning. Each pass gets separate tracks. Only the last full pass plays. "
					"Up to %1 passes.").arg(passLimit())
				: playSong ? tr("Sing along from the playhead. Use headphones to prevent bleed.")
				: tr("Record at the playhead. The song will stay stopped."));
			status->setText(status->text() + (split()
				? tr("\n48 kHz  ·  Two mono WAVs per pass  ·  10 minutes total")
				: tr("\n48 kHz mono  ·  10 minutes total")));
		}
	};
	devices->setEnabled(sdl && count != 0);
	QObject::connect(devices, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, updateInput);
	QObject::connect(channels, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, updateInput);
	QObject::connect(deviceB, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&] {
		correctionB->setValue(0);
		channelB->setCurrentIndex(0);
		updateInput();
	});
	updateInput();
	QWidget::setTabOrder(devices, channels);
	QWidget::setTabOrder(channels, deviceB);
	QWidget::setTabOrder(deviceB, playSong ? static_cast<QWidget*>(compensation) : static_cast<QWidget*>(channelB));
	if (devices->isEnabled()) { devices->setFocus(Qt::TabFocusReason); }

	std::unique_ptr<VocalMonitor> monitor; // Outlives the capture callback.
	VocalRecorder recorder;
	std::unique_ptr<VocalRecorder> second;
	double passFrames = 0;
	int leadFrames = 0;
	bool active = false;
	QObject::connect(monitorBox, &QCheckBox::toggled, &dialog, [&](bool enabled) {
		if (!active)
		{
			lowCut->setEnabled(enabled);
			effectSource->setEnabled(enabled);
		}
		if (monitor) { monitor->setEnabled(enabled); }
	});
	QObject::connect(showPreview, &QCheckBox::toggled, &dialog, [&](bool enabled) {
		waveform->setVisible(active && enabled);
	});
	bool projectChanged = false;
	bool signalSeen = false;
	bool secondSignalSeen = false;
	QString interruption;
	QTimer timer;
	QElapsedTimer progress;
	QElapsedTimer progressB;
	auto stopShortcut = new QShortcut(QKeySequence(Qt::Key_Space), &dialog);
	stopShortcut->setAutoRepeat(false);
	stopShortcut->setEnabled(false);
	QObject::connect(stopShortcut, &QShortcut::activated, &dialog, &QDialog::accept);
	int previousFrames = 0;
	int previousFramesB = 0;
	bpm_t initialTempo = 0;
	// Latch even a short-lived jump or pause. Finish on the GUI timer rather
	// than reentering Song::stop while a transport change is still underway.
	QObject::connect(&timeline, &Timeline::positionSeeked, &dialog, [&] {
		if (timer.isActive()) { interruption = tr("Recording stopped because the playhead moved."); }
	});
	QObject::connect(&timeline, &Timeline::loopEnabledChanged, &dialog, [&](bool enabled) {
		if (timer.isActive() && playSong && enabled != looping) { interruption = tr("Recording stopped because looping changed."); }
	});
	QObject::connect(&timeline, &Timeline::loopPointsChanged, &dialog, [&] {
		if (timer.isActive() && looping) { interruption = tr("Recording stopped because the loop points moved."); }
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
		if (monitor) { monitor->setEnabled(false); }
		if (playSong && !projectChanged && song->playMode() == Song::PlayMode::Song && !song->isExporting())
		{
			song->stop();
		}
		if (second) { recorder.stopPair(*second); }
		else { recorder.stop(); }
		monitor.reset();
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
		position = looping ? loopBegin : timeline.pos();
		initialTempo = song->getTempo();
		if (looping)
		{
			passFrames = loopDuration() * (VocalRecorder::SampleRate / 1000.);
			// Clip trimming is in song ticks. Include this lead-in only once,
			// then split on the corrected clock, preserving every input frame.
			const auto tickMs = TimePos::ticksToMilliseconds(1., initialTempo);
			leadFrames = qRound(qRound(compensation->value() / tickMs) * tickMs * (VocalRecorder::SampleRate / 1000.));
			if (leadFrames >= passFrames || leadFrames > VocalRecorder::SampleRate)
			{
				QMessageBox::warning(&dialog, title, tr("Reduce the delay correction or choose a longer loop."));
				return;
			}
			if (leadFrames + qRound64(passes->value() * passFrames) > VocalRecorder::SampleRate * VocalRecorder::MaxSeconds)
			{
				QMessageBox::warning(&dialog, title, tr("Choose fewer passes. This session would exceed ten minutes."));
				return;
			}
			recorder.setLoop(passFrames, leadFrames, passes->value());
		}
		if (monitorBox->isChecked())
		{
			monitor = std::make_unique<VocalMonitor>(selectedInput(), lowCut->isChecked());
			const int source = effectSource->currentData().toInt();
			QString error;
			if (source >= 0 && !monitor->prepareEffects(source, error))
			{
				monitor.reset();
				QMessageBox::warning(&dialog, title, error);
				return;
			}
			if (Engine::audioEngine()->audioDev() != sdl || !sdl->startVocalMonitor(*monitor))
			{
				monitor.reset();
				monitorBox->setChecked(false);
				QMessageBox::warning(&dialog, title, tr("The headphone output is unavailable. Monitoring is off."));
				return;
			}
			recorder.setMonitor(monitor.get());
		}
		if (paired()) { second = std::make_unique<VocalRecorder>(); }
		const auto name = devices->currentData().toString();
		const bool started = second
			? recorder.startPair(name, selectedInput(), directory, *second, deviceB->currentData().toString(), selectedB())
			: recorder.start(name, selectedInput(), directory);
		if (!started)
		{
			monitor.reset();
			dialog.reject();
			warn(recorder.stop().error);
			return;
		}
		active = true;
		config->setValue("audiosdl", "inputdevice", devices->currentData().toString());
		if (playSong)
		{
			// KeepPosition may have left a partial tick from previous playback.
			if (looping || timeline.frameOffset() != 0) { timeline.setTicks(position.getTicks(), false); }
			song->playSong();
		}
		devices->setEnabled(false);
		channels->setEnabled(false);
		deviceB->setEnabled(false);
		secondRow->setEnabled(false);
		meterB->setVisible(second != nullptr);
		browse->setEnabled(false);
		recover->hide();
		compensation->setEnabled(false);
		passes->setEnabled(false);
		measure->setEnabled(false);
		monitorBox->setEnabled(monitor != nullptr);
		lowCut->setEnabled(false);
		effectSource->setEnabled(false);
		monitorStatus->setVisible(monitor != nullptr);
		waveform->setVisible(showPreview->isChecked());
		buttons->button(QDialogButtonBox::Cancel)->hide();
		action->setText(tr("Stop and keep take"));
		action->setFocus();
		stopShortcut->setEnabled(true);
		dialog.setWindowTitle(tr("Recording • %1").arg(title));
		status->setText(tr("Recording…"));
		progress.start();
		progressB.start();
		timer.start(50);
	});
	QElapsedTimer lastPreview;
	QObject::connect(&timer, &QTimer::timeout, &dialog, [&] {
		const auto frames = recorder.frames();
		if (frames != previousFrames) { previousFrames = frames; progress.restart(); }
		if (progress.elapsed() > 3000) { interruption = tr("The microphone stopped delivering audio."); }
		if (second)
		{
			const int framesB = second->frames();
			if (framesB != previousFramesB) { previousFramesB = framesB; progressB.restart(); }
			if (progressB.elapsed() > 3000) { interruption = tr("Input B stopped delivering audio."); }
		}
		if (song->isExporting())
		{
			interruption = tr("Recording stopped when export began.");
		}
		else if (playSong && (!song->isPlaying() || song->playMode() != Song::PlayMode::Song))
		{
			interruption = tr("Song playback was interrupted.");
		}
		if (recorder.interrupted() || (second && second->interrupted()) || !interruption.isEmpty())
		{
			dialog.accept();
			return;
		}

		if (waveform->isVisible() && (!lastPreview.isValid() || lastPreview.elapsed() >= 100))
		{
			waveform->refresh(recorder, split(), second.get());
			lastPreview.start();
		}
		if (monitor)
		{
			if (monitor->lostOutput())
			{
				monitorBox->setChecked(false);
				monitorBox->setEnabled(false);
				monitorStatus->setText(tr("Output disconnected. Monitoring stopped. Check the microphone level."));
			}
			else if (!monitorBox->isChecked()) { monitorStatus->setText(tr("Headphones muted. Recording continues.")); }
			else
			{
				const auto delay = monitor->delayMs();
				monitorStatus->setText(delay < 0 ? tr("Waiting for headphone audio…")
					: tr("Monitor queue • %1 ms plus device delay  ·  %2 gaps").arg(qRound(delay)).arg(monitor->dropouts()));
			}
		}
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
		if (looping)
		{
			const int pass = 1 + static_cast<int>(std::floor((std::max(0, frames - leadFrames) + .5) / passFrames));
			const int total = passes->value() ? passes->value() : passLimit();
			status->setText(tr("Pass %1 of %2  ·  ").arg(std::min(pass, total)).arg(total) + status->text());
		}
		const auto displayLevel = [](QProgressBar* bar, float level, const QString& prefix) {
			const int db = qRound(20.f * std::log10(std::max(0.001f, level)));
			bar->setValue(std::clamp(db + 60, 0, 60));
			bar->setFormat(prefix + (level >= 1.f ? tr("Clipping") : db <= -60 ? tr("Below -60 dBFS") : tr("%1 dBFS").arg(db)));
		};
		displayLevel(meter, peak, second ? tr("A • ") : QString{});
		if (second)
		{
			const float peakB = second->takePeak();
			secondSignalSeen |= peakB > VocalRecorder::QuietPeak;
			displayLevel(meterB, peakB, tr("B • "));
			if (seconds >= 1 && !secondSignalSeen) { status->setText(status->text() + tr("\nNo audible signal on B.")); }
		}
	});

	dialog.exec();
	if (!active) { return; }
	timer.stop();
	if (second) { recorder.stopPair(*second); }
	const auto result = recorder.stop();
	const auto ms = playSong ? compensation->value() : 0;
	const bool canImport = !projectChanged && song->isStopped() && !song->isExporting() && !song->isLoadingProject();
	if (!result.takes.isEmpty() && playSong && namedOutput && !devices->currentData().toString().isEmpty())
	{
		config->setValue("vocalrecorder", "latencyMs", QString::number(ms));
		config->setValue("vocalrecorder", "input", devices->currentData().toString());
		config->setValue("vocalrecorder", "output", output);
	}
	const auto problems = [](const VocalRecorder::Result& source) {
		if (!source.error.isEmpty()) { return source.error; }
		if (!source.channelWarning.isEmpty()) { return source.channelWarning; }
		if (source.peak <= VocalRecorder::QuietPeak) { return tr("No audible signal. Check the device and input channel."); }
		return QString{};
	};
	QString pairSummary;
	if (second)
	{
		const auto other = second->stop();
		const auto timing = VocalRecorder::pairTiming(result, other);
		const auto firstProblem = problems(result);
		const auto secondProblem = problems(other);
		if (!firstProblem.isEmpty()) { interruption += tr("\nInput A • %1").arg(firstProblem); }
		if (!secondProblem.isEmpty()) { interruption += tr("\nInput B • %1").arg(secondProblem); }
		if (!timing.warning.isEmpty()) { interruption += "\n" + timing.warning; }
		else if (timing.available)
		{
			pairSummary = tr("B relative to A • First packet %1 ms, duration difference %2 ms.")
				.arg(timing.startSkewMs, 0, 'f', 1).arg(timing.durationDeltaMs, 0, 'f', 1);
			if (timing.driftAvailable) { pairSummary += tr(" Estimated drift %1 ms.").arg(timing.driftMs, 0, 'f', 1); }
		}
		const int added = canImport ? addVocalPair(result, other, position, ms, playSong ? correctionB->value() : 0) : 0;
		if (added != 2)
		{
			interruption += tr("\nAdded %1 of 2 tracks to the project.").arg(added);
		}
		if (!interruption.isEmpty())
		{
			if (!result.path.isEmpty()) { interruption += tr("\nA • %1").arg(QDir::toNativeSeparators(result.path)); }
			if (!other.path.isEmpty()) { interruption += tr("\nB • %1").arg(QDir::toNativeSeparators(other.path)); }
			warn(interruption.trimmed());
		}
		else if (getGUI())
		{
			TextFloat::displayMessage(tr("Microphones off • Two tracks saved"), pairSummary, QPixmap{}, 6000);
		}
		return;
	}
	if (!result.error.isEmpty()) { interruption += "\n" + result.error; }
	if (!result.takes.isEmpty())
	{
		int audiblePass = 0;
		const int outputs = split() ? 2 : 1;
		if (looping)
		{
			// Leave a short final pass available, but don't let it replace a
			// complete performance or sum all the takes on top of each other.
			for (int i = 0; i < result.takes.size(); i += outputs)
			{
				const int pass = result.takes[i].pass;
				const int expected = qRound((pass + 1) * passFrames) - qRound(pass * passFrames)
					+ (pass == 0 ? leadFrames : 0);
				if (i + outputs <= result.takes.size() && result.takes[i].frames == expected
					&& result.takes[i + outputs - 1].frames == expected) { audiblePass = pass; }
			}
		}
		int added = 0;
		QString trackName;
		for (const auto& take : result.takes)
		{
			if (!canImport) { break; }
			QString suffix;
			if (looping) { suffix += tr(" • Pass %1").arg(take.pass + 1); }
			if (split()) { suffix += take.channel ? tr(" • Right") : tr(" • Left"); }
			auto clip = importTake(take.path, take.frames, position, take.pass ? 0 : ms,
				suffix, take.pass != audiblePass, loopTicks);
			if (clip)
			{
				++added;
				trackName = clip->getTrack()->name();
			}
		}
		if (added != result.takes.size())
		{
			interruption += tr("\nAdded %1 of %2 recordings to this project. Check the WAV folder.")
				.arg(added).arg(result.takes.size());
		}
		else if (!result.channelWarning.isEmpty()) { interruption += "\n" + result.channelWarning; }
		else if (result.peak <= VocalRecorder::QuietPeak)
		{
			interruption += tr("\nThe take is nearly silent. Check your input channel, mute switch and Windows microphone permissions.");
		}
		if (!interruption.isEmpty())
		{
			interruption += result.takes.size() == 1 ? tr("\nWAV saved to %1").arg(QDir::toNativeSeparators(result.takes.front().path))
				: tr("\n%1 WAVs saved in %2").arg(result.takes.size()).arg(QDir::toNativeSeparators(directory));
		}
		else if (getGUI())
		{
			const auto info = looping ? tr("%1 tracks added. Pass %2 is active.").arg(added).arg(audiblePass + 1)
				: split() ? tr("Left and right are on separate tracks at the bottom of the Song Editor.")
				: tr("Find %1 at the bottom of the Song Editor.").arg(trackName);
			TextFloat::displayMessage(tr("Microphone off • Take saved"), info, QPixmap{}, 4000);
		}
	}
	if (!interruption.isEmpty()) { warn(interruption.trimmed()); }
}

} // namespace gui
} // namespace lmms
