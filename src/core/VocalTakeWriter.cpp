/*
 * VocalTakeWriter.cpp - streaming mono WAV file for one microphone take
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VocalTakeWriter.h"

#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>

#ifdef Q_OS_WIN
#include <io.h>
#include <share.h>
#endif

namespace lmms {

namespace {

static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
constexpr qint64 FrameBytes = sizeof(float);
constexpr qint64 HeaderBytes = 58; // RIFF + 18-byte WAVEFORMATEX + fact + data header
constexpr qint64 MaxFrames = (std::numeric_limits<quint32>::max() - (HeaderBytes - 8)) / FrameBytes;

bool syncFile(QFile& file)
{
	if (!file.flush()) { return false; }
#ifdef Q_OS_WIN
	// QFile::flush() hands data to Windows. Also request a flush of the OS file cache.
	const int fd = file.handle();
	return fd >= 0 && _commit(fd) == 0;
#else
	return true;
#endif
}

QByteArray wavHeader(int sampleRate, qint64 frames)
{
	const auto dataBytes = static_cast<quint32>(frames * FrameBytes);
	QByteArray header;
	QDataStream stream{&header, QIODevice::WriteOnly};
	stream.setByteOrder(QDataStream::LittleEndian);
	stream.writeRawData("RIFF", 4);
	stream << quint32(HeaderBytes - 8 + dataBytes);
	stream.writeRawData("WAVEfmt ", 8);
	stream << quint32(18) << quint16(3) << quint16(1) << quint32(sampleRate) // IEEE float, mono
		<< quint32(sampleRate * FrameBytes) << quint16(FrameBytes) << quint16(32) << quint16(0);
	stream.writeRawData("fact", 4);
	stream << quint32(4) << quint32(frames);
	stream.writeRawData("data", 4);
	stream << dataBytes;
	return header;
}

} // namespace

bool VocalTakeWriter::fail(const QString& error)
{
	if (!m_error.isEmpty()) { m_error += '\n'; }
	m_error += error;
	return false;
}

bool VocalTakeWriter::writeHeader()
{
	return m_file.write(wavHeader(m_sampleRate, m_frames)) == HeaderBytes && syncFile(m_file);
}

bool VocalTakeWriter::open(const QString& directory, int sampleRate, int pass, int channel, int source)
{
	if (m_sampleRate != 0 || !m_error.isEmpty()) { return fail(tr("This take has already been used.")); }
	if (sampleRate <= 0 || sampleRate > std::numeric_limits<quint32>::max() / FrameBytes)
	{
		return fail(tr("Invalid recording sample rate."));
	}
	const QDir dir{directory};
	if (directory.isEmpty() || !dir.mkpath("."))
	{
		return fail(tr("Cannot create the recording folder %1.").arg(directory));
	}

	m_sampleRate = sampleRate;
	auto stem = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
	if (pass >= 0) { stem += QStringLiteral("-P%1").arg(pass + 1, 3, 10, QLatin1Char('0')); }
	if (channel >= 0) { stem += channel == 0 ? "-L" : "-R"; }
	if (source >= 0) { stem += source == 0 ? "-A" : "-B"; }
	m_file.setFileTemplate(dir.absoluteFilePath("Vocal-" + stem + "-XXXXXX.part"));
	if (!m_file.open() || !writeHeader())
	{
		const auto error = m_file.errorString();
		m_file.close();
		return fail(tr("Cannot start a recording in %1. %2").arg(directory, error));
	}
	return true;
}

bool VocalTakeWriter::write(const float* mono, int frames)
{
	if (!m_error.isEmpty()) { return false; }
	if (!m_file.isOpen() || !mono || frames <= 0) { return fail(tr("Invalid recording buffer.")); }
	if (frames > MaxFrames - m_frames) { return fail(tr("The recording reached the WAV size limit.")); }

	const auto byteCount = frames * FrameBytes;
#if Q_BYTE_ORDER == Q_LITTLE_ENDIAN
	const auto bytes = reinterpret_cast<const char*>(mono);
#else
	if (byteCount > std::numeric_limits<int>::max()) { return fail(tr("Recording buffer too large.")); }
	QByteArray converted(static_cast<int>(byteCount), Qt::Uninitialized);
	qToLittleEndian<quint32>(mono, frames, converted.data());
	const auto bytes = converted.constData();
#endif
	// Count only whole blocks accepted by the filesystem. In particular, detect a full disk before Stop.
	if (m_file.write(bytes, byteCount) != byteCount || !m_file.flush())
	{
		return fail(tr("Could not write to the recording folder. %1").arg(m_file.errorString()));
	}
	m_frames += frames;
	// No seeks during capture. The recovery reader uses the actual length, even if
	// the app dies before we can replace the provisional header at Stop.
	if (m_frames - m_syncedFrames >= m_sampleRate)
	{
		if (!syncFile(m_file)) { return fail(tr("Windows could not flush the recording to disk.")); }
		m_syncedFrames = m_frames;
	}
	return true;
}

bool VocalTakeWriter::finish()
{
	if (!m_file.isOpen()) { return false; }
	if (m_frames == 0)
	{
		if (!m_error.isEmpty() && m_file.size() >= HeaderBytes + FrameBytes)
		{
			m_file.setAutoRemove(false);
			fail(tr("An incomplete first block remains at %1.").arg(m_file.fileName()));
		}
		m_file.close();
		if (m_error.isEmpty()) { return fail(tr("No audio was recorded.")); }
		return false;
	}

	// The recording and destination share a directory. Never overwrite an existing take.
	const auto partial = m_file.fileName();
	const auto destination = partial.chopped(5) + ".wav"; // Replace .part
	m_file.setAutoRemove(false);
	const auto size = HeaderBytes + m_frames * FrameBytes;
	// Drop any incomplete final write before publishing the previous complete blocks.
	if ((m_file.size() > size && !m_file.resize(size)) || m_file.size() != size || !m_file.seek(0) || !writeHeader())
	{
		m_file.close();
		return fail(tr("Cannot finalize the WAV file. Incomplete audio remains at %1.").arg(partial));
	}
	m_file.close();
	if (!m_file.rename(destination))
	{
		return fail(tr("Cannot rename the recording. The WAV file remains at %1. %2").arg(partial, m_file.errorString()));
	}
	m_path = destination;
	return m_error.isEmpty();
}

QString VocalTakeWriter::recover(const QString& partialPath, QString& error, int* recoveredFrames)
{
	error.clear();
	if (recoveredFrames) { *recoveredFrames = 0; }
	const QFileInfo info{partialPath};
	if (!info.isFile() || info.isSymLink() || !QDir::match("Vocal-*.part", info.fileName()))
	{
		error = tr("Select an interrupted Vocal-*.part file.");
		return {};
	}

	QFile source{info.absoluteFilePath()};
#ifdef Q_OS_WIN
	// Refuse active writers across processes, and keep the source stable throughout the copy.
	const auto name = QDir::toNativeSeparators(info.absoluteFilePath()).toStdWString();
	auto* stream = _wfsopen(name.c_str(), L"rb", _SH_DENYWR);
	if (!stream)
	{
		error = tr("The take is still being recorded or cannot be read. Stop recording before recovery.");
		return {};
	}
	if (!source.open(stream, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
	{
		std::fclose(stream);
		error = source.errorString();
		return {};
	}
#else
	if (!source.open(QIODevice::ReadOnly)) { error = source.errorString(); return {}; }
#endif

	const auto header = source.read(HeaderBytes);
	const auto frames = (source.size() - HeaderBytes) / FrameBytes;
	if (header.size() != HeaderBytes || frames <= 0 || frames > MaxFrames)
	{
		error = tr("The take contains no complete audio frames or exceeds the WAV limit.");
		return {};
	}
	// Only the RIFF size, fact count and data size can be stale or partially rewritten.
	// Reject other formats rather than treating an arbitrary file as audio.
	const auto rate = qFromLittleEndian<quint32>(header.constData() + 24);
	const auto expected = wavHeader(static_cast<int>(rate), 0);
	if (!rate || rate > std::numeric_limits<quint32>::max() / FrameBytes || header.left(4) != expected.left(4)
		|| header.mid(8, 38) != expected.mid(8, 38) || header.mid(50, 4) != expected.mid(50, 4))
	{
		error = tr("The file does not have a valid LMMS vocal take header.");
		return {};
	}

	VocalTakeWriter copy;
	// Paired recordings end in -A-XXXXXX.part or -B-XXXXXX.part. Keep this
	// distinction after recovery without storing a personal device name.
	const auto tag = info.completeBaseName().right(9).left(3);
	const int input = tag == "-A-" ? 0 : tag == "-B-" ? 1 : -1;
	if (!copy.open(info.absolutePath(), static_cast<int>(rate), -1, -1, input)) { error = copy.errorString(); return {}; }
	std::array<float, 8192> block;
	for (auto remaining = frames; remaining > 0;)
	{
		const auto count = static_cast<int>(std::min<qint64>(remaining, block.size()));
		const auto bytes = count * FrameBytes;
		if (source.read(reinterpret_cast<char*>(block.data()), bytes) != bytes)
		{
			error = tr("Could not read the entire take. The original is unchanged.");
			return {};
		}
#if Q_BYTE_ORDER == Q_BIG_ENDIAN
		qFromLittleEndian<quint32>(block.data(), count, block.data());
#endif
		if (!copy.write(block.data(), count)) { error = copy.errorString(); return {}; }
		remaining -= count;
	}
	if (!copy.finish()) { error = copy.errorString(); return {}; }
	if (recoveredFrames) { *recoveredFrames = static_cast<int>(frames); }
	return copy.filePath();
}

} // namespace lmms
