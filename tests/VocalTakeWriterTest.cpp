/*
 * VocalTakeWriterTest.cpp - recording persistence and failure handling
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VocalTakeWriter.h"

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
