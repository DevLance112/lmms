/*
 * VocalTakeWriterTest.cpp - recording persistence and failure handling
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VocalTakeWriter.h"

#include <QTemporaryDir>
#include <QtTest>
#include <array>
#include <limits>

#include "SampleDecoder.h"

using lmms::VocalTakeWriter;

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

QTEST_GUILESS_MAIN(VocalTakeWriterTest)
#include "VocalTakeWriterTest.moc"
