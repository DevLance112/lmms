/*
 * VocalTakeWriterTest.cpp - recording persistence and failure handling
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VocalTakeWriter.h"

#include <QDataStream>
#include <QImage>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>
#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>

#ifdef Q_OS_WIN
#include <io.h>
#include <qt_windows.h>
#endif

#include "SampleDecoder.h"
#include "SampleThumbnailCache.h"
#include "SampleThumbnailRenderer.h"

using lmms::VocalTakeWriter;

namespace {

constexpr int CrashFrames = 13 * 4096 + 7; // At least one OS flush and one short block afterwards.

float syntheticFrame(int i)
{
	return ((i % 17) - 8) / 16.f;
}

// The test parent terminates this process without running Stop or any destructors.
int writeUntilTerminated(const QString& folder)
{
	VocalTakeWriter take;
	if (!take.open(folder, 48000)) { return 1; }
	std::array<float, 4096> block;
	for (int offset = 0; offset < CrashFrames; offset += 4096)
	{
		const int n = std::min(4096, CrashFrames - offset);
		for (int i = 0; i < n; ++i) { block[i] = syntheticFrame(offset + i); }
		if (!take.write(block.data(), n)) { return 1; }
	}
	std::puts("ready");
	std::fflush(stdout);
	std::getchar();
	return 1;
}

} // namespace

class VocalTakeWriterTest : public QObject
{
	Q_OBJECT

private slots:
	void sharedThumbnailLevels()
	{
		using namespace lmms;
		for (int n : {0, 1, 2, 3, 4, 5, 7, 15, 16, 17, 18, 19, 20, 65, 4099})
		{
			std::vector<SampleFrame> signal;
			for (int i = 0; i < n; ++i) { signal.emplace_back(syntheticFrame(i), syntheticFrame(i * 7)); }
			auto source = std::make_shared<SampleBuffer>(std::move(signal), 48000);
			std::weak_ptr<const SampleBuffer> weak = source;
			const SampleThumbnailCache reference{*source};
			const SampleThumbnailCache compact{source};
			source.reset();
			QVERIFY(!weak.expired());
			QCOMPARE(compact.sampleCount(), f_cnt_t(n));
			if (n == 0)
			{
				QVERIFY(!compact.nearestThumbnailForWidth(1));
				continue;
			}
			const auto first = compact.nearestThumbnailForWidth(1);
			for (int width : {1, n / 16, n / 4 - 1, n / 4, n / 4 + 1, n - 1, n})
			{
				if (width < 1 || width > n) { continue; }
				const auto a = reference.nearestThumbnailForWidth(width);
				const auto b = compact.nearestThumbnailForWidth(width);
				QVERIFY(a && b);
				QCOMPARE(b->size(), a->size());
				for (f_cnt_t i = 0; i < b->size(); ++i)
				{
					QCOMPARE((*b)[i].min, (*a)[i].min);
					QCOMPARE((*b)[i].max, (*a)[i].max);
				}
			}
			QVERIFY(compact.nearestThumbnailForWidth(1) == first);
			const auto full = compact.nearestThumbnailForWidth(n);
			QCOMPARE(full->size(), f_cnt_t(n));
			QVERIFY(compact.nearestThumbnailForWidth(n) == full);
			if (n < 4) { continue; }
			// Independently check the original bin formula, including uneven final windows.
			const auto reduced = compact.nearestThumbnailForWidth(n / 4);
			QCOMPARE(reduced->size(), f_cnt_t(n / 4));
			for (int i = 0; i < n / 4; ++i)
			{
				SampleThumbnailCache::Thumbnail::Peak expected;
				for (int j = i * n / (n / 4); j < (i + 1) * n / (n / 4); ++j) { expected += (*full)[j]; }
				QCOMPARE((*reduced)[i].min, expected.min);
				QCOMPARE((*reduced)[i].max, expected.max);
			}
		}
	}

	void sharedThumbnailPainting()
	{
		using namespace lmms;
		std::vector<SampleFrame> signal;
		for (int i = 0; i < 4099; ++i) { signal.emplace_back(syntheticFrame(i)); }
		const auto source = std::make_shared<SampleBuffer>(std::move(signal), 48000);
		const SampleThumbnailCache reference{*source};
		const SampleThumbnailCache compact{source};
		const auto render = [](const SampleThumbnailCache& cache, double start, double end, bool reversed) {
			QImage image{256, 64, QImage::Format_RGB32};
			image.fill(Qt::black);
			QPainter painter{&image};
			painter.setPen(Qt::white);
			gui::SampleThumbnailRenderer::visualize(painter, {&cache, QRectF(image.rect()), start, end, 1.f, reversed});
			painter.end();
			return image;
		};
		for (bool reverse : {false, true})
		{
			QVERIFY(render(compact, 0., 1., reverse) == render(reference, 0., 1., reverse));
			QVERIFY(render(compact, 0.25, 0.375, reverse) == render(reference, 0.25, 0.375, reverse));
		}
	}

	void roundTrip()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		const auto folder = temp.filePath(QStringLiteral("Vocals/\u5f55\u97f3 - \u00e9"));
		constexpr std::array samples{0.f, -0.25f, 0.75f, -1.f, 1.f, 0.001f, -0.5f};
		QString path;
		{
			VocalTakeWriter take;
			QVERIFY(take.open(folder, 48000));
			QVERIFY(take.write(samples.data(), 2));
			QVERIFY(take.write(samples.data() + 2, 5));
			QCOMPARE(take.framesWritten(), qint64(samples.size()));
			QVERIFY(take.filePath().isEmpty());
			QVERIFY(QDir(folder).entryList({"*.wav"}, QDir::Files).isEmpty());
			QVERIFY2(take.finish(), qPrintable(take.errorString()));
			path = take.filePath();
			QVERIFY(path.endsWith(".wav"));
		}
		const auto decoded = lmms::SampleDecoder::decode(path);
		QVERIFY(decoded.has_value());
		QCOMPARE(decoded->sampleRate, 48000);
		QCOMPARE(decoded->data.size(), samples.size());
		for (std::size_t i = 0; i < samples.size(); ++i)
		{
			QCOMPARE(decoded->data[i].left(), samples[i]);
			QCOMPARE(decoded->data[i].right(), samples[i]);
		}
	}

	void repeatedTakesDoNotOverwrite()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		constexpr float sample = 0.5f;
		for (int i = 0; i < 3; ++i)
		{
			VocalTakeWriter take;
			QVERIFY(take.open(temp.path(), 44100));
			QVERIFY(take.write(&sample, 1));
			QVERIFY(take.finish());
			QVERIFY(!take.finish());
			QVERIFY(!take.write(&sample, 1));
		}
		QCOMPARE(QDir(temp.path()).entryList({"*.wav"}, QDir::Files).size(), 3);
	}

	void boundedTakeImport()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		VocalTakeWriter writer;
		QVERIFY(writer.open(temp.path(), 48000));
		std::array<float, 8195> signal; // Cross the interleaved read buffer boundary.
		for (int i = 0; i < int(signal.size()); ++i) { signal[i] = syntheticFrame(i); }
		constexpr int frames = 8195;
		QVERIFY(writer.write(signal.data(), frames));
		QVERIFY(writer.finish());
		const auto path = writer.filePath();
		const auto result = lmms::SampleDecoder::decodeVocalTake(path, frames, 48000);
		QVERIFY(result.has_value());
		QCOMPARE(result->data.size(), signal.size());
		for (std::size_t i = 0; i < signal.size(); ++i)
		{
			QCOMPARE(result->data[i].left(), signal[i]);
			QCOMPARE(result->data[i].right(), signal[i]);
		}

		for (int count : {-1, 0, frames - 1, frames + 1, 600 * 48000 + 1, std::numeric_limits<int>::max()})
		{
			QVERIFY(!lmms::SampleDecoder::decodeVocalTake(path, count, 48000));
		}
		QVERIFY(!lmms::SampleDecoder::decodeVocalTake(path, frames, 44100));
		QFile file{path};
		QVERIFY(file.open(QIODevice::ReadOnly));
		const auto original = file.readAll();
		file.close();
		for (int offset : {4, 24, 46, 54})
		{
			// A huge RIFF length, sample rate, fact count or data length in a small real file.
			auto damaged = original;
			damaged.replace(offset, 4, QByteArray(4, char(0xff)));
			QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
			QCOMPARE(file.write(damaged), qint64(damaged.size()));
			file.close();
			QVERIFY(!lmms::SampleDecoder::decodeVocalTake(path, frames, 48000));
		}
	}

	void ordinaryStereoImport()
	{
		// Other project samples retain the standard unbounded-by-duration decoder.
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		QFile file{temp.filePath("stereo.wav")};
		QVERIFY(file.open(QIODevice::WriteOnly));
		constexpr int frames = 4099;
		QDataStream stream{&file};
		stream.setByteOrder(QDataStream::LittleEndian);
		stream.writeRawData("RIFF", 4);
		stream << quint32(36 + frames * 4);
		stream.writeRawData("WAVEfmt ", 8);
		stream << quint32(16) << quint16(1) << quint16(2) << quint32(44100) << quint32(176400)
			<< quint16(4) << quint16(16);
		stream.writeRawData("data", 4);
		stream << quint32(frames * 4);
		for (int i = 0; i < frames; ++i) { stream << qint16(i) << qint16(-i); }
		QVERIFY(stream.status() == QDataStream::Ok);
		file.close();
		const auto result = lmms::SampleDecoder::decode(file.fileName());
		QVERIFY(result.has_value());
		QCOMPARE(result->sampleRate, 44100);
		QCOMPARE(result->data.size(), std::size_t{frames});
		for (int i = 0; i < frames; ++i)
		{
			QCOMPARE(result->data[i].left(), i / 32768.f);
			QCOMPARE(result->data[i].right(), -i / 32768.f);
		}
	}

#ifdef Q_OS_WIN
	void abruptTermination()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		const auto folder = temp.filePath(QStringLiteral("Recovery \u5f55\u97f3"));
		QProcess child;
		child.start(QCoreApplication::applicationFilePath(), {"--synthetic-interruption", folder});
		QVERIFY(child.waitForReadyRead(10000));
		QCOMPARE(child.readLine().trimmed(), QByteArray("ready"));
		const auto parts = QDir(folder).entryList({"*.part"}, QDir::Files | QDir::Hidden | QDir::System);
		QCOMPARE(parts.size(), 1);
		const auto path = QDir(folder).filePath(parts.first());
		QString error;
		int frames = -1;
		QVERIFY(VocalTakeWriter::recover(path, error, &frames).isEmpty());
		QVERIFY(!error.isEmpty());
		QCOMPARE(frames, 0);
		child.kill();
		QVERIFY(child.waitForFinished(10000));

		QFile original{path};
		QVERIFY(original.open(QIODevice::ReadOnly));
		const auto before = original.readAll();
		original.close();
		QCOMPARE(before.size(), 58 + 4 * CrashFrames);
		const auto restored = VocalTakeWriter::recover(path, error, &frames);
		QVERIFY2(!restored.isEmpty(), qPrintable(error));
		QVERIFY(error.isEmpty());
		QCOMPARE(frames, CrashFrames);
		const auto decoded = lmms::SampleDecoder::decode(restored);
		QVERIFY(decoded.has_value());
		QCOMPARE(decoded->sampleRate, 48000);
		QCOMPARE(decoded->data.size(), std::size_t{CrashFrames});
		for (int i = 0; i < frames; ++i) { QCOMPARE(decoded->data[i].left(), syntheticFrame(i)); }
		const auto again = VocalTakeWriter::recover(path, error);
		QVERIFY(!again.isEmpty() && again != restored);
		QVERIFY(original.open(QIODevice::ReadOnly));
		QCOMPARE(original.readAll(), before);
	}

	void blockedWriteKeepsAcknowledgedFrames()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		VocalTakeWriter take;
		QVERIFY(take.open(temp.path(), 48000));
		constexpr std::array block{0.f, 0.5f, -0.5f};
		QVERIFY(take.write(block.data(), 3));
		const auto parts = QDir(temp.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden | QDir::System);
		QCOMPARE(parts.size(), 1);
		QFile blocker{temp.filePath(parts.first())};
		QVERIFY(blocker.open(QIODevice::ReadOnly));
		// A second handle locks just the next frame, causing a real write failure on Windows.
		const auto handle = reinterpret_cast<HANDLE>(_get_osfhandle(blocker.handle()));
		OVERLAPPED position{};
		position.Offset = static_cast<DWORD>(blocker.size());
		QVERIFY(LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 4, 0, &position));
		QVERIFY(!take.write(block.data(), 3));
		QVERIFY(UnlockFileEx(handle, 0, 4, 0, &position));
		blocker.close();
		QVERIFY(!take.finish());
		QVERIFY(!take.errorString().isEmpty());
		QCOMPARE(take.framesWritten(), qint64{3});
		const auto decoded = lmms::SampleDecoder::decode(take.filePath());
		QVERIFY(decoded.has_value());
		QCOMPARE(decoded->data.size(), block.size());
		for (std::size_t i = 0; i < block.size(); ++i) { QCOMPARE(decoded->data[i].left(), block[i]); }
	}

	void nameCollisionKeepsBothFiles()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		constexpr float sample = 0.5f;
		VocalTakeWriter take;
		QVERIFY(take.open(temp.path(), 48000));
		QVERIFY(take.write(&sample, 1));
		const auto parts = QDir(temp.path()).entryList({"*.part"}, QDir::Files | QDir::Hidden | QDir::System);
		QCOMPARE(parts.size(), 1);
		const auto partial = temp.filePath(parts.first());
		QFile existing{partial.chopped(5) + ".wav"};
		QVERIFY(existing.open(QIODevice::WriteOnly | QIODevice::NewOnly));
		QCOMPARE(existing.write("existing"), qint64{8});
		existing.close();
		QVERIFY(!take.finish());
		QVERIFY(take.errorString().contains(partial));
		QVERIFY(existing.open(QIODevice::ReadOnly));
		QCOMPARE(existing.readAll(), QByteArray("existing"));
		const auto recovered = lmms::SampleDecoder::decode(partial);
		QVERIFY(recovered.has_value());
		QCOMPARE(recovered->data.size(), std::size_t{1});
		QCOMPARE(recovered->data.front().left(), sample);
	}
#endif

	void recoverTornHeaderAndTail()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		constexpr std::array block{0.f, -0.25f, 0.125f};
		VocalTakeWriter take;
		QVERIFY(take.open(temp.path(), 44100));
		QVERIFY(take.write(block.data(), 3));
		QVERIFY(take.finish());
		const auto path = temp.filePath("Vocal-interrupted.part");
		QVERIFY(QFile::copy(take.filePath(), path));
		QFile original{path};
		QVERIFY(original.open(QIODevice::ReadWrite));
		auto damaged = original.readAll();
		// Torn updates to each size field and a final incomplete float.
		for (int offset : {4, 46, 54}) { damaged[offset] = static_cast<char>(0xff); }
		damaged += "abc";
		QVERIFY(original.seek(0));
		QCOMPARE(original.write(damaged), qint64(damaged.size()));
		original.close();
		QString error;
		const auto restored = VocalTakeWriter::recover(path, error);
		QVERIFY2(!restored.isEmpty(), qPrintable(error));
		const auto decoded = lmms::SampleDecoder::decode(restored);
		QVERIFY(decoded.has_value());
		QCOMPARE(decoded->sampleRate, 44100);
		QCOMPARE(decoded->data.size(), block.size());
		for (std::size_t i = 0; i < block.size(); ++i) { QCOMPARE(decoded->data[i].left(), block[i]); }
		QVERIFY(original.open(QIODevice::ReadOnly));
		QCOMPARE(original.readAll(), damaged);
	}

	void rejectInvalidRecoverySources()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		QString error;
		QVERIFY(VocalTakeWriter::recover(temp.path(), error).isEmpty());
		QFile file{temp.filePath("Vocal-bad.part")};
		for (int size : {0, 58, 61, 1024})
		{
			QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
			QCOMPARE(file.write(QByteArray(size, 'x')), qint64(size));
			file.close();
			QVERIFY(VocalTakeWriter::recover(file.fileName(), error).isEmpty());
			QVERIFY(!error.isEmpty());
			QCOMPARE(file.size(), qint64(size));
		}
		QVERIFY(QDir(temp.path()).entryList({"*.wav"}, QDir::Files).isEmpty());
	}

	void emptyAndAbandonedTakesAreRemoved()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		{
			VocalTakeWriter empty;
			QVERIFY(empty.open(temp.path(), 44100));
			QVERIFY(!empty.finish());
			QVERIFY(empty.filePath().isEmpty());
			QVERIFY(!empty.errorString().isEmpty());

			VocalTakeWriter abandoned;
			constexpr float sample = 0.f;
			QVERIFY(abandoned.open(temp.path(), 44100));
			QVERIFY(abandoned.write(&sample, 1));
		}
		QVERIFY(QDir(temp.path()).entryList(QDir::Files).isEmpty());
	}

	void rejectsBadDestinationsAndRates()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		QFile blocker{temp.filePath("file")};
		QVERIFY(blocker.open(QIODevice::WriteOnly));
		blocker.close();
		VocalTakeWriter invalidDir;
		QVERIFY(!invalidDir.open(blocker.fileName() + "/Vocals", 48000));
		QVERIFY(!invalidDir.errorString().isEmpty());
		VocalTakeWriter invalidRate;
		QVERIFY(!invalidRate.open(temp.path(), 0));
		QVERIFY(!invalidRate.errorString().isEmpty());
	}

	void failedBlockPreservesEarlierAudio()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		constexpr float sample = -0.25f;
		VocalTakeWriter take;
		QVERIFY(take.open(temp.path(), 44100));
		QVERIFY(take.write(&sample, 1));
		QVERIFY(!take.write(&sample, std::numeric_limits<int>::max()));
		QVERIFY(!take.write(&sample, 1));
		QVERIFY(!take.finish());
		QVERIFY(!take.errorString().isEmpty());
		QCOMPARE(take.framesWritten(), qint64{1});
		QVERIFY(QFile::exists(take.filePath()));
		const auto decoded = lmms::SampleDecoder::decode(take.filePath());
		QVERIFY(decoded.has_value());
		QCOMPARE(decoded->sampleRate, 44100);
		QCOMPARE(decoded->data.size(), std::size_t{1});
		QCOMPARE(decoded->data.front().left(), sample);
	}
};

int main(int argc, char** argv)
{
	QCoreApplication app{argc, argv};
	const auto args = app.arguments();
	if (args.size() == 3 && args[1] == "--synthetic-interruption") { return writeUntilTerminated(args[2]); }
	VocalTakeWriterTest test;
	return QTest::qExec(&test, argc, argv);
}

#include "VocalTakeWriterTest.moc"
