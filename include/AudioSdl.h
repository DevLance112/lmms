/*
 * AudioSdl.h - device-class that performs PCM-output via SDL
 *
 * Copyright (c) 2004-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 *
 * This file is part of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#ifndef LMMS_AUDIO_SDL_H
#define LMMS_AUDIO_SDL_H

#include "lmmsconfig.h"

#ifdef LMMS_HAVE_SDL

#include <SDL2/SDL_audio.h>

#include "AudioDevice.h"
#include "AudioDeviceSetupWidget.h"

class QComboBox;

namespace lmms
{

class VocalMonitor;

class AudioSdl : public AudioDevice
{
public:
	AudioSdl( bool & _success_ful, AudioEngine* audioEngine );
	~AudioSdl() override;

	bool usedPlaybackFallback() const { return m_playbackFallback; }

#ifdef LMMS_HAVE_VOCAL_RECORDER
	// GUI thread only. Monitoring always requires a named, available output.
	QString monitorOutputName() const { return m_playbackFallback ? QString{} : m_playbackName; }
	bool canMonitorVocals() const;
	bool startVocalMonitor(VocalMonitor& monitor);
	void stopVocalMonitor(VocalMonitor& monitor);
#endif

	inline static QString name()
	{
		return QT_TRANSLATE_NOOP( "AudioDeviceSetupWidget",
					"SDL (Simple DirectMedia Layer)" );
	}


	class setupWidget : public gui::AudioDeviceSetupWidget
	{
	public:
		setupWidget( QWidget * _parent );
		~setupWidget() override = default;

		void saveSettings() override;
	
	private:
		void populatePlaybackDeviceComboBox();
		void populateInputDeviceComboBox();

	private:
		QComboBox* m_playbackDeviceComboBox = nullptr;
		QComboBox* m_inputDeviceComboBox = nullptr;

		static QString s_systemDefaultDevice;
	} ;


private:
	void startProcessingImpl() override;
	void stopProcessingImpl() override;

	static void sdlAudioCallback(void* _udata, Uint8* _buf, int _len) noexcept;
	void sdlAudioCallback( Uint8 * _buf, int _len );

	static void sdlInputAudioCallback(void* _udata, Uint8* _buf, int _len) noexcept;
	void sdlInputAudioCallback( Uint8 * _buf, int _len );

	SDL_AudioSpec m_audioHandle{};
	SDL_AudioDeviceID m_outputDevice = 0;
	bool m_playbackFallback = false;
#ifdef LMMS_HAVE_VOCAL_RECORDER
	QString m_playbackName;
	VocalMonitor* m_monitor = nullptr; // Changed only with the output callback locked out.
#endif

	SDL_AudioSpec m_inputAudioHandle{};
	SDL_AudioDeviceID m_inputDevice = 0;
} ;


} // namespace lmms

#endif // LMMS_HAVE_SDL

#endif // LMMS_AUDIO_SDL_H
