/*
 * VocalTakeWriter.h - streaming mono WAV file for one microphone take
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef LMMS_VOCAL_TAKE_WRITER_H
#define LMMS_VOCAL_TAKE_WRITER_H

#include <QCoreApplication>
#include <QTemporaryFile>

namespace lmms {

//! Single-use. Keep the entire lifetime on the writer thread, outside the audio callback.
class VocalTakeWriter
{
	Q_DECLARE_TR_FUNCTIONS(VocalTakeWriter)

public:
	// Optional zero-based pass, channel or paired source identify files even before Stop.
	bool open(const QString& directory, int sampleRate, int pass = -1, int channel = -1, int source = -1);
	bool write(const float* mono, int frames);

	//! Call even after write() fails. A nonempty filePath() then identifies a recovered prefix.
	bool finish();

	//! Rebuild an interrupted take in a new WAV alongside the read-only source. Empty path on failure.
	static QString recover(const QString& partialPath, QString& error, int* recoveredFrames = nullptr);

	QString filePath() const { return m_path; }
	QString errorString() const { return m_error; }
	qint64 framesWritten() const { return m_frames; }

private:
	bool writeHeader();
	bool fail(const QString& error);

	QTemporaryFile m_file;
	QString m_path;
	QString m_error;
	qint64 m_frames = 0;
	qint64 m_syncedFrames = 0;
	int m_sampleRate = 0;
};

} // namespace lmms

#endif // LMMS_VOCAL_TAKE_WRITER_H
