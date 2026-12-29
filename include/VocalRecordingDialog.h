// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef LMMS_VOCAL_RECORDING_DIALOG_H
#define LMMS_VOCAL_RECORDING_DIALOG_H

class QWidget;
class QString;

namespace lmms {

class SampleClip;
class TimePos;

//! Imports a finalized take. Compensation is a non-destructive trim in song ticks.
SampleClip* addVocalTake(const QString& path, int frames, TimePos position, int compensationMs);

namespace gui {
void recordVocals(QWidget* parent, bool playSong);
}

} // namespace lmms
#endif
