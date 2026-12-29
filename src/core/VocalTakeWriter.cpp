/*
 * VocalTakeWriter.cpp - streaming mono WAV file for one microphone take
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VocalTakeWriter.h"

#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QtEndian>
#include <limits>

namespace lmms {

namespace {

static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
constexpr qint64 FrameBytes = sizeof(float);
constexpr qint64 HeaderBytes = 58; // RIFF + 18-byte WAVEFORMATEX + fact + data header
constexpr qint64 MaxFrames = (std::numeric_limits<quint32>::max() - (HeaderBytes - 8)) / FrameBytes;

} // namespace

bool VocalTakeWriter::fail(const QString& error)
{
	if (!m_error.isEmpty()) { m_error += '\n'; }
	m_error += error;
	return false;
}

bool VocalTakeWriter::writeHeader()
{
	const auto dataBytes = static_cast<quint32>(m_frames * FrameBytes);
	QDataStream stream{&m_file};
	stream.setByteOrder(QDataStream::LittleEndian);
	stream.writeRawData("RIFF", 4);
	stream << quint32(HeaderBytes - 8 + dataBytes);
	stream.writeRawData("WAVEfmt ", 8);
	stream << quint32(18) << quint16(3) << quint16(1) << quint32(m_sampleRate) // IEEE float, mono
		   << quint32(m_sampleRate * FrameBytes) << quint16(FrameBytes) << quint16(32) << quint16(0);
	stream.writeRawData("fact", 4);
	stream << quint32(4) << quint32(m_frames);
	stream.writeRawData("data", 4);
	stream << dataBytes;
	return stream.status() == QDataStream::Ok && m_file.pos() == HeaderBytes && m_file.flush();
}

bool VocalTakeWriter::open(const QString& directory, int sampleRate)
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
	const auto stamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
	m_file.setFileTemplate(dir.absoluteFilePath("Vocal-" + stamp + "-XXXXXX.part"));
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
	return true;
}

bool VocalTakeWriter::finish()
{
	if (!m_file.isOpen()) { return false; }
	if (m_frames == 0)
	{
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

} // namespace lmms
