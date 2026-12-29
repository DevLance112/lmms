// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef LMMS_VOCAL_RECORDING_DIALOG_H
#define LMMS_VOCAL_RECORDING_DIALOG_H

#include "VocalRecorder.h"

class QWidget;
class QString;

namespace lmms {

class SampleClip;
class TimePos;

//! Imports a finalized take. Compensation is a non-destructive trim in song ticks.
SampleClip* addVocalTake(const QString& path, int frames, TimePos position, int compensationMs);

//! Add independent device files at one song position, keeping either usable side on failure.
int addVocalPair(const VocalRecorder::Result& a, const VocalRecorder::Result& b, TimePos position,
	int correctionA, int correctionB);

namespace gui {
void recordVocals(QWidget* parent, bool playSong);
}

} // namespace lmms
#endif
