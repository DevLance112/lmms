// SPDX-License-Identifier: GPL-2.0-or-later
// Manual Windows benchmark. No SDL device, microphone, playback or wall-clock pacing.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>
#include <QtCore/qt_windows.h>
#include <psapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>

#include "ConfigManager.h"
#include "SampleClip.h"
#include "SampleThumbnailCache.h"
#include "SampleThumbnailRenderer.h"
#include "Song.h"
#include "VocalRecorder.h"
#include "VocalRecordingDialog.h"

namespace lmms {
namespace {

void check(bool ok, const QString& reason)
{
	if (!ok) { throw std::runtime_error(reason.toStdString()); }
}

struct Usage
{
	double cpuMs;
	double residentMiB;
	double peakMiB;
};

Usage usage()
{
	const auto process = GetCurrentProcess();
	FILETIME created{}, exited{}, kernel{}, user{};
	PROCESS_MEMORY_COUNTERS memory{};
	check(GetProcessTimes(process, &created, &exited, &kernel, &user)
		&& GetProcessMemoryInfo(process, &memory, sizeof(memory)), "Cannot read Windows process counters");
	const auto ticks = [](FILETIME time) { return (quint64(time.dwHighDateTime) << 32) | time.dwLowDateTime; };
	constexpr double MiB = 1024. * 1024.;
	return {(ticks(user) + ticks(kernel)) / 10000., memory.WorkingSetSize / MiB, memory.PeakWorkingSetSize / MiB};
}

float marker(int frame, int total)
{
	return frame == total - 1 ? 0.875f : ((frame % 2048) - 1024) / 2048.f;
}

} // namespace

class VocalLongTakeTest
{
public:
	static QJsonObject run(const QTemporaryDir& temp, int seconds)
	{
		const auto total = seconds * VocalRecorder::SampleRate;
		auto song = Engine::getSong();
		song->setTempo(120);
		const auto initialTracks = song->countTracks();
		const auto project = temp.filePath("long.mmpz");
		const auto baseline = usage();
		QJsonObject metrics{{"seconds", seconds}, {"frames", total}, {"initialMiB", baseline.residentMiB}};
		QElapsedTimer timer;
		timer.start();
		auto previous = baseline;
		qint64 last = 0;
		const auto report = [&](const QString& phase) {
			const auto current = usage();
			const auto now = timer.nsecsElapsed();
			metrics[phase] = QJsonObject{{"wallMs", (now - last) / 1.e6}, {"cpuMs", current.cpuMs - previous.cpuMs},
				{"workingSetMiB", current.residentMiB}, {"peakMiB", current.peakMiB}};
			previous = current;
			last = now;
		};

		VocalRecorder recorder;
		std::promise<bool> ready;
		auto opened = ready.get_future();
		recorder.m_worker = std::thread(&VocalRecorder::writeTake, &recorder, temp.filePath("Recordings"),
			VocalRecorder::Input::Left, std::move(ready));
		check(opened.get(), "Cannot open synthetic recording");
		std::array<float, 2 * 512> packet;
		for (int sent = 0; sent < total;)
		{
			const auto frames = std::min(512, total - sent);
			// Back-pressure belongs to the simulated producer, never the real callback.
			while (recorder.m_audio.free() / 2 < static_cast<std::size_t>(frames))
			{
				check(!recorder.interrupted() && timer.elapsed() < 120000, "Writer stalled or stopped");
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			}
			for (int i = 0; i < frames; ++i)
			{
				packet[2 * i] = marker(sent + i, total);
				packet[2 * i + 1] = -0.75f;
			}
			VocalRecorder::capture(&recorder, reinterpret_cast<Uint8*>(packet.data()), frames * 2 * sizeof(float));
			sent += frames;
		}
		report("capture");
		const auto take = recorder.stop();
		report("stop");
		metrics["captureCpuFraction"] = (previous.cpuMs - baseline.cpuMs) / (1000. * seconds);
		const bool reachedLimit = recorder.m_captureEnd == VocalRecorder::CaptureEnd::Limit;
		check(reachedLimit == (seconds == VocalRecorder::MaxSeconds), "Unexpected recording limit");
		check((take.error.isEmpty() || reachedLimit) && take.frames == total && !take.path.isEmpty()
			&& take.acceptedFrames == quint64(total) && take.rejectedFrames == 0, "Incomplete capture " + take.error);
		const auto bytes = QFileInfo(take.path).size();
		check(bytes == 58 + qint64(total) * 4, "Wrong WAV size");
		metrics["wavBytes"] = static_cast<double>(bytes);
		auto clip = addVocalTake(take.path, total, 203, 0);
		check(clip && clip->sampleThumbnailCache(), "Take import failed");
		report("import");

		// Exercise the editor's actual waveform painter on an offscreen raster.
		QImage image{1280, 96, QImage::Format_RGB32};
		QPainter painter{&image};
		painter.setPen(Qt::white);
		constexpr int passes = 60;
		for (int i = 0; i < passes; ++i)
		{
			painter.fillRect(image.rect(), Qt::black);
			gui::SampleThumbnailRenderer::visualize(painter, {clip->sampleThumbnailCache(), QRectF(image.rect())});
		}
		painter.end();
		check(qRed(image.pixel(640, 48)) > 0, "Missing waveform");
		report("paint60");

		check(song->guiSaveProjectAs(project), "Project save failed");
		report("save");
		metrics["projectBytes"] = static_cast<double>(QFileInfo(project).size());
		song->clearProject();
		report("clear");
		song->loadProject(project);
		report("reload");
		check(!song->hasErrors() && song->countTracks() == initialTracks + 1, "Project reload failed");
		auto track = song->tracks().back();
		check(track->numOfClips() == 1, "Wrong clip count");
		auto restored = dynamic_cast<SampleClip*>(track->getClip(0));
		check(restored && restored->startPosition().getTicks() == 203 && restored->sampleThumbnailCache()
			&& restored->sampleThumbnailCache()->sampleCount() == quint64(total)
			&& restored->sample().sampleSize() == std::size_t(total), "Wrong restored clip");
		const auto data = restored->sample().data();
		for (int i = 0; i < total; ++i)
		{
			const auto expected = marker(i, total);
			if (data[i].left() != expected || data[i].right() != expected)
			{
				throw std::runtime_error("Sample mismatch at frame " + std::to_string(i));
			}
		}
		report("verify");
		return metrics;
	}
};

} // namespace lmms

int main(int argc, char** argv)
{
	QCoreApplication app{argc, argv};
	const auto args = app.arguments();
	// Isolate runs so each high-water mark starts with a fresh process.
	constexpr std::array durations{30, 180, 600};
	if (args.size() == 1)
	{
		for (const int seconds : durations)
		{
			QProcess child;
			child.setProcessChannelMode(QProcess::ForwardedChannels);
			child.start(QCoreApplication::applicationFilePath(), {QString::number(seconds)});
			if (!child.waitForFinished(180000) || child.exitStatus() != QProcess::NormalExit || child.exitCode()) { return 1; }
		}
		return 0;
	}
	const int seconds = args[1].toInt();
	if (args.size() != 2 || std::ranges::find(durations, seconds) == durations.end()) { return 2; }
	QTemporaryDir temp;
	if (!temp.isValid()) { return 1; }
	lmms::ConfigManager::inst()->loadConfigFile(temp.filePath("test.xml"));
	lmms::ConfigManager::inst()->setWorkingDir(temp.path() + "/");
	lmms::Engine::init(true); // Offline, no input or output device.
	int status = 0;
	try
	{
		const auto metrics = lmms::VocalLongTakeTest::run(temp, seconds);
		std::puts(QJsonDocument(metrics).toJson(QJsonDocument::Compact).constData());
	}
	catch (const std::exception& error)
	{
		std::fprintf(stderr, "%s\n", error.what());
		status = 1;
	}
	lmms::Engine::destroy();
	return status;
}
