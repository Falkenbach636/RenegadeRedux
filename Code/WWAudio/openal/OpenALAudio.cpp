/*
**	Command & Conquer Renegade(tm)
**	Copyright 2025 OpenW3D Contributors.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "OpenALAudio.h"
#include "FFMpegBuffer.h"
#include "OpenALHandle.h"
#include "SoundScene.h"
#include "Threads.h"
#include "Utils.h"
#include "ffactory.h"
#include "realcrc.h"
#include "wwfile.h"

#include <algorithm>
#include <cstring>
#include <cstdio>

#define LOAD_ALC_PROC(N) N = reinterpret_cast<decltype(N)>(alcGetProcAddress(m_alcDevice, #N))

// Duration of the cross-fade between reverb environments (and of the fade-in when enabled).
static constexpr float REVERB_FADE_SECONDS = 0.5F;

// Debug callback for OpenAL errors
static void AL_APIENTRY Debug_Callback(ALenum /* source */, ALenum /* type */, ALuint /* id */,
	ALenum severity, ALsizei /* length */, [[maybe_unused]] const ALchar* message, void* /* userParam */ ) AL_API_NOEXCEPT17
{
	switch (severity)
	{
	case AL_DEBUG_SEVERITY_HIGH_EXT:
		WWDEBUG_SAY(("OpenAL Error: %s\n", message));
		break;
	case AL_DEBUG_SEVERITY_MEDIUM_EXT:
		WWDEBUG_SAY(("OpenAL Warning: %s\n", message));
		break;
	case AL_DEBUG_SEVERITY_LOW_EXT:
		WWDEBUG_SAY(("OpenAL Info: %s\n", message));
		break;
	default:
		WWDEBUG_SAY(("OpenAL Message: %s\n", message));
		break;
	}
}

WWAudioClass *WWAudioClass::Create_Instance(bool lite)
{
	return new OpenALAudioClass(lite);
}

OpenALAudioClass::OpenALAudioClass(bool lite)
	:
		WWAudioClass(lite),
		m_DriverName("OpenAL 3D Audio"),
		m_alcDevice(nullptr),
		m_alcContext(nullptr),
		m_SpeakerType(W3D_3D_2_SPEAKER),
		m_CurrentCacheSize(0),
		m_alGenEffects(nullptr),
		m_alDeleteEffects(nullptr),
		m_alEffecti(nullptr),
		m_alEffectf(nullptr),
		m_alEffectfv(nullptr),
		m_alGenAuxiliaryEffectSlots(nullptr),
		m_alDeleteAuxiliaryEffectSlots(nullptr),
		m_alAuxiliaryEffectSloti(nullptr),
		m_alAuxiliaryEffectSlotf(nullptr),
		m_ReverbEffect(0),
		m_ReverbSlot(0),
		m_ReverbCreated(false),
		m_ReverbFailed(false),
		m_ReverbIsEAX(false),
		m_ReverbConnected(false),
		m_ReverbTarget(REVERB_ENV_OUTDOOR),
		m_ReverbFrom(Get_Reverb_Preset(REVERB_ENV_OUTDOOR)),
		m_ReverbCurrent(Get_Reverb_Preset(REVERB_ENV_OUTDOOR)),
		m_ReverbFadeElapsed(0.0F),
		m_ReverbFadeTime(0.0F),
		m_ReverbGainFrom(0.0F),
		m_ReverbGainCurrent(0.0F)
{
	_theInstance = this;
}
	
OpenALAudioClass::~OpenALAudioClass()
{
	//
	//	Stop the background music
	//
	Set_Background_Music (nullptr);

	//
	//	Make sure the delayed-release thread is terminated
	// before we exit (otherwise the process will crash).
	//
	WWAudioThreadsClass::End_Delayed_Release_Thread();

	Shutdown();
}


void OpenALAudioClass::Initialize(bool stereo, int bits, int hertz)
{
	if (!Is_Disabled()) {
		Open_2D_Device(stereo, bits, hertz);
		m_SoundScene->Initialize();
	}
	
	m_RealMusicVolume = m_MusicVolume;
	m_RealSoundVolume = m_SoundVolume;
}

void OpenALAudioClass::Initialize(const char *registry_subkey_name)
{
	StringClass device_name;
	bool is_stereo = true;
	int bits = 16;
	int hertz = 44100;
	int speaker_type = m_SpeakerType;

	if (WWAudioClass::Load_From_Registry (registry_subkey_name, device_name, is_stereo, bits, hertz,
			m_AreSoundEffectsEnabled, m_IsMusicEnabled, m_IsDialogEnabled, m_IsCinematicSoundEnabled,
			m_SoundVolume, m_MusicVolume, m_DialogVolume, m_CinematicVolume, speaker_type))
	{
		Set_Speaker_Type(speaker_type);
		Initialize(is_stereo, bits, hertz);
	}
}

void OpenALAudioClass::Shutdown()
{
	//
	//	Stop the background music
	//
	Set_Background_Music(nullptr);

	//
	// Stop all sounds from playing
	//
	Flush_Playlist();
	if (m_SoundScene != nullptr) {
		m_SoundScene->Flush_Scene();
	}

	//
	// Free all our cached sound buffers
	//
	Flush_Cache();

	//
	// Close-out our hold on any driver resources
	//
	Remove_Handles();
	Release_Handles();
	delete m_SoundScene;
	m_SoundScene = nullptr;
	Close_2D_Device();
}

WWAudioClass::DRIVER_TYPE_2D OpenALAudioClass::Open_2D_Device(bool stereo, int bits, int hertz)
{
	//
	// Only OpenAL driver can be used by this backend though this return is never checked by the engine.
	//
	DRIVER_TYPE_2D type = DRIVER2D_OPENAL;

	// First close the current 2D device and take
	// all the sound handles away from the sound objects.
	Close_2D_Device();

	m_PlaybackStereo = stereo;
	m_PlaybackBits = bits;
	m_PlaybackRate = hertz;

	m_alcDevice = alcOpenDevice(nullptr);
	if (m_alcDevice == nullptr) {
		WWDEBUG_SAY(("Failed to open ALC device"));
		return DRIVER2D_ERROR;
	}
	
	ALCint attributes[8];
	Build_Context_Attributes(attributes, 8);
	m_alcContext = alcCreateContext(m_alcDevice, attributes);

	if (m_alcContext == nullptr) {
		WWDEBUG_SAY(("Failed to create ALC context"));
		type = DRIVER2D_ERROR;
	}

	if (!alcMakeContextCurrent(m_alcContext)) {
		WWDEBUG_SAY(("Failed to make ALC context current"));
		type = DRIVER2D_ERROR;
	}

	// Allocate all the available handles if we were successful
	if (type != DRIVER2D_ERROR) {
		if (alcIsExtensionPresent(m_alcDevice, "ALC_EXT_debug")) {
			LPALDEBUGMESSAGECALLBACKEXT alDebugMessageCallbackEXT;
			LOAD_ALC_PROC(alDebugMessageCallbackEXT);
			alEnable(AL_DEBUG_OUTPUT_EXT);
			alDebugMessageCallbackEXT(Debug_Callback, nullptr);
		}

		alDistanceModel(AL_LINEAR_DISTANCE_CLAMPED);
		if (alGetError() != AL_NO_ERROR) {
			WWDEBUG_SAY(("Failed to set OpenAL distance model.\n"));
		}

		// Only report HRTF when it was asked for in some way (speaker type or headphone mode).
		if (Get_Headphone_Mode_Setting() >= 0 || m_SpeakerType == W3D_3D_HEADPHONE) {
			Log_HRTF_Status();
		}

		Allocate_Handles();

		// Optional environmental reverb (does nothing unless enabled).
		Update_Reverb_State();

		ReAssign_Handles();
	} else {
		Close_2D_Device();
		WWDEBUG_SAY (("WWAudio: Error initializing 2D device.\r\n"));
	}

	return type;
}

void OpenALAudioClass::Close_2D_Device()
{
	//
	//	Free any sound handles
	//
	Remove_Handles();
	Release_Handles();

	// EFX objects belong to the context, free them before it goes away.
	Destroy_Reverb();
	m_ReverbFailed = false;

	alcMakeContextCurrent(nullptr);

	if (m_alcContext) {
		alcDestroyContext(m_alcContext);
		m_alcContext = nullptr;
	}

	if (m_alcDevice) {
		alcCloseDevice(m_alcDevice);
		m_alcDevice = nullptr;
	}
}

void OpenALAudioClass::Allocate_Handles()
{
	m_2DSampleHandles.Resize(DEF_2D_SAMPLE_COUNT);
	alGenSources(DEF_2D_SAMPLE_COUNT, &m_2DSampleHandles[0]);

	if(alGetError() == AL_NO_ERROR) {
		m_2DSampleHandles.Set_Active(DEF_2D_SAMPLE_COUNT);

		for (int i = 0; i < m_2DSampleHandles.Count(); ++i) {
			alSourcei(m_2DSampleHandles[i], AL_SOURCE_RELATIVE, AL_TRUE);
			alSourcef(m_2DSampleHandles[i], AL_ROLLOFF_FACTOR, 0.0F);
			alSourcef(m_2DSampleHandles[i], AL_REFERENCE_DISTANCE, 1.0F);
			alSourcef(m_2DSampleHandles[i], AL_MAX_DISTANCE, 1.0F);

			if (alGetError() != AL_NO_ERROR) {
				WWDEBUG_SAY(("Configuring 2D OpenAL source failed for sample %d.", i));
			}
		}
	} else {
		WWDEBUG_SAY(("Allocate_2D_Handles failed."));
	}

	m_3DSampleHandles.Resize(DEF_3D_SAMPLE_COUNT);
	alGenSources(DEF_3D_SAMPLE_COUNT, &m_3DSampleHandles[0]);

	if(alGetError() == AL_NO_ERROR) {
		m_3DSampleHandles.Set_Active(DEF_3D_SAMPLE_COUNT);
		
		for (int i = 0; i < m_3DSampleHandles.Count(); ++i) {
			alSourcei(m_3DSampleHandles[i], AL_SOURCE_RELATIVE, AL_FALSE);
			alSourcef(m_3DSampleHandles[i], AL_ROLLOFF_FACTOR, 1.0F);

			if (alGetError() != AL_NO_ERROR) {
				WWDEBUG_SAY(("Configuring 3D OpenAL source failed for sample %d.", i));
			}
		}
	} else {
		WWDEBUG_SAY(("Allocate_2D_Handles failed."));
	}
}

void OpenALAudioClass::Set_Speaker_Type(int speaker_type)
{
	switch (speaker_type) {
		case W3D_3D_2_SPEAKER:
		case W3D_3D_HEADPHONE:
		case W3D_3D_SURROUND:
		case W3D_3D_4_SPEAKER:
			m_SpeakerType = speaker_type;
			break;

		default:
			m_SpeakerType = W3D_3D_2_SPEAKER;
			break;
	}
}

void OpenALAudioClass::Release_Handles()
{
	if (m_2DSampleHandles.Count() != 0) {
		for (int index = 0; index < m_2DSampleHandles.Count(); ++index) {
			OpenALHandleClass::Set_Sample_User(m_2DSampleHandles[index], nullptr);
		}
		alDeleteSources(m_2DSampleHandles.Count(), &m_2DSampleHandles[0]);

		if(alGetError() != AL_NO_ERROR) {
			WWDEBUG_SAY(("Release_2D_Handles an error occured while freeing handles."));
		}
		
		m_2DSampleHandles.Delete_All();
	}

	if (m_3DSampleHandles.Count() != 0) {
		for (int index = 0; index < m_3DSampleHandles.Count(); ++index) {
			OpenALHandleClass::Set_Sample_User(m_3DSampleHandles[index], nullptr);
		}
		alDeleteSources(m_3DSampleHandles.Count(), &m_3DSampleHandles[0]);

		if(alGetError() != AL_NO_ERROR) {
			WWDEBUG_SAY(("Release_2D_Handles an error occured while freeing handles."));
		}
		
		m_3DSampleHandles.Delete_All();
	}
}

void OpenALAudioClass::ReAssign_Handles()
{
	for (int index = 0; index < m_Playlist[m_CurrPage].Count (); index ++) {
		AudibleSoundClass *sound_obj = m_Playlist[m_CurrPage][index];

		// If this is a 2D sound effect, then force it to 'get' a new
		// sound handle.
		if ((sound_obj->Get_Class_ID () == CLASSID_2D) ||
			 (sound_obj->Get_Class_ID () == CLASSID_PSEUDO3D) ||
			 (sound_obj->Get_Class_ID () == CLASSID_2DTRIGGER) ||
			 (sound_obj->Get_Class_ID () == CLASSID_3D))
		{
			sound_obj->Free_Miles_Handle();
			sound_obj->Allocate_Miles_Handle();
		}
	}
}

void OpenALAudioClass::Remove_Handles()
{
	for (int index = 0; index < m_2DSampleHandles.Count (); index ++) {
		ALint state;
		ALuint sample = m_2DSampleHandles[index];
		alGetSourcei(sample, AL_SOURCE_STATE, &state);
		
		if (alGetError() == AL_NO_ERROR) {
			//
			// Get a pointer to the object that is currently using this sample
			//
			AudibleSoundClass *sound_obj = OpenALHandleClass::Get_Sample_User(sample);
			if (sound_obj != nullptr) {
				sound_obj->Free_Miles_Handle ();
			}
		}
	}

	for (int index = 0; index < m_3DSampleHandles.Count (); index ++) {
		ALint state;
		ALuint sample = m_3DSampleHandles[index];
		alGetSourcei(sample, AL_SOURCE_STATE, &state);

		if (alGetError() == AL_NO_ERROR) {
			AudibleSoundClass *sound_obj = OpenALHandleClass::Get_Sample_User(sample);
			if (sound_obj != nullptr) {
				sound_obj->Free_Miles_Handle ();
			}
		}
	}
}

void OpenALAudioClass::Flush_Cache()
{
	for (int hash_index = 0; hash_index < MAX_CACHE_HASH; hash_index ++) {
		for (int index = 0; index < m_CachedBuffers[hash_index].Count (); index ++) {
			CACHE_ENTRY_STRUCT &info = m_CachedBuffers[hash_index][index];
			SAFE_FREE(info.string_id);
			REF_PTR_RELEASE(info.buffer);
		}
		m_CachedBuffers[hash_index].Delete_All ();
	}

	m_CurrentCacheSize = 0;
}

AudibleSoundClass *OpenALAudioClass::Peek_2D_Sample (int index)
{
	if (index < 0 || index > m_2DSampleHandles.Count ()) {
		return nullptr;
	}

	AudibleSoundClass *retval = nullptr;

	//
	// Try to get the sound object associated with this handle
	//
	ALint state;
	ALuint sample = m_2DSampleHandles[index];
	alGetSourcei(sample, AL_SOURCE_STATE, &state);
	if (alGetError() == AL_NO_ERROR) {
		retval = OpenALHandleClass::Get_Sample_User(sample);
	}

	return retval;
}

AudibleSoundClass *OpenALAudioClass::Peek_3D_Sample (int index)
{
	if (index < 0 || index > m_3DSampleHandles.Count ()) {
		return nullptr;
	}

	AudibleSoundClass *retval = nullptr;

	//
	// Try to get the sound object associated with this handle
	//
	ALint state;
	ALuint sample = m_3DSampleHandles[index];
	alGetSourcei(sample, AL_SOURCE_STATE, &state);
	if (alGetError() == AL_NO_ERROR) {
		retval = OpenALHandleClass::Get_Sample_User(sample);
	}

	return retval;
}

SoundHandleClass *OpenALAudioClass::Get_2D_Handle (const AudibleSoundClass &sound_obj, bool /* streaming */)
{
	if (!WWAudioClass::Is_OK_To_Give_Handle(sound_obj)) {
		return nullptr;
	}

	float lowest_priority = sound_obj.Get_Priority ();
	float lowest_runtime_priority = sound_obj.Get_Runtime_Priority ();
	AudibleSoundClass *lowest_pri_sound = nullptr;
	ALuint lowest_pri_sample = OpenALHandleClass::INVALID_OAL_HANDLE;
	ALuint free_sample = OpenALHandleClass::INVALID_OAL_HANDLE;

	// Loop through all the available sample handles and try to find
	// one that isn't being used to play a sound.
	bool found = false;
	for (int index = 0; (index < m_2DSampleHandles.Count ()) && !found; index ++) {
		ALint state;
		ALuint sample = m_2DSampleHandles[index];
		alGetSourcei(sample, AL_SOURCE_STATE, &state);

		if (alGetError() == AL_NO_ERROR && state != AL_PLAYING) {
			// Get a pointer to the object that is currently using this sample
			AudibleSoundClass *sample_obj = OpenALHandleClass::Get_Sample_User(sample);

			if (sample_obj == nullptr) {
				// Return this sample handle to the caller
				free_sample = sample;
				found = true;
			} else {
				//
				//	Determine if this sound's priority is lesser then the sound we want to play.
				// This is done by comparing both the designer-specified priority and the current
				// runtime priority (which is calculated by distance to the listener).
				//
				float priority = sample_obj->Get_Priority ();
				float runtime_priority = sample_obj->Get_Runtime_Priority ();
				if ((priority < lowest_priority) || (priority == lowest_priority && runtime_priority <= lowest_runtime_priority)) {
					lowest_priority = priority;
					lowest_pri_sound = sample_obj;
					lowest_pri_sample = sample;
					lowest_runtime_priority = runtime_priority;
				}
			}
		}
	}

	// Steal the sample handle from the lower priority
	// sound and return the handle to the caller.
	if ((!found) && (lowest_pri_sound != nullptr)) {
		lowest_pri_sound->Free_Miles_Handle ();
		free_sample = lowest_pri_sample;
	}

	if (free_sample == OpenALHandleClass::INVALID_OAL_HANDLE) {
		return nullptr;
	}

	SoundHandleClass *retval = new OpenALHandleClass;
	retval->Set_Miles_Handle(reinterpret_cast<void *>(uintptr_t(free_sample)));

	// Return the free sample handle if we found one
	return retval;
}

SoundHandleClass *OpenALAudioClass::Get_3D_Handle (const Sound3DClass &sound_obj)
{
	if (!WWAudioClass::Is_OK_To_Give_Handle(sound_obj)) {
		return nullptr;
	}

	float lowest_priority = sound_obj.Get_Priority ();
	float lowest_runtime_priority = sound_obj.Get_Runtime_Priority ();
	AudibleSoundClass *lowest_pri_sound = nullptr;
	ALuint lowest_pri_sample = OpenALHandleClass::INVALID_OAL_HANDLE;
	ALuint free_sample = OpenALHandleClass::INVALID_OAL_HANDLE;


	// Loop through all the available sample handles and try to find
	// one that isn't being used to play a sound.
	bool found = false;
	for (int index = 0; (index < m_3DSampleHandles.Count ()) && !found; index ++) {
		ALint state;
		ALuint sample = m_3DSampleHandles[index];
		alGetSourcei(sample, AL_SOURCE_STATE, &state);

		if (alGetError() == AL_NO_ERROR && state != AL_PLAYING) {
			// Get a pointer to the object that is currently using this sample
			AudibleSoundClass *sample_obj = OpenALHandleClass::Get_Sample_User(sample);
			if (sample_obj == nullptr) {
				// Return this sample handle to the caller
				free_sample = sample;
				found = true;
			} else {
				//
				//	Determine if this sound's priority is lesser then the sound we want to play.
				// This is done by comparing both the designer-specified priority and the current
				// runtime priority (which is calculated by distance to the listener).
				//
				float priority = sample_obj->Get_Priority ();
				float runtime_priority = sample_obj->Get_Runtime_Priority ();
				if ((priority < lowest_priority) || (priority == lowest_priority && runtime_priority <= lowest_runtime_priority)) {
					lowest_priority = priority;
					lowest_pri_sound = sample_obj;
					lowest_pri_sample = sample;
					lowest_runtime_priority = runtime_priority;
				}
			}
		}
	}

	// Steal the sample handle from the lower priority
	// sound and return the handle to the caller.
	if ((!found) && (lowest_pri_sound != nullptr)) {
		lowest_pri_sound->Free_Miles_Handle ();
		free_sample = lowest_pri_sample;
	}

	if (free_sample == OpenALHandleClass::INVALID_OAL_HANDLE) {
		return nullptr;
	}

	SoundHandleClass *retval = new OpenALHandleClass;
	retval->Set_Miles_Handle(reinterpret_cast<void *>(uintptr_t(free_sample)));

	// Return the free sample handle if we found one
	return retval;
}

SoundBufferClass *OpenALAudioClass::Get_Sound_Buffer (const char *filename, bool is_3d)
{
	if (filename == nullptr || *filename == '\0') {
		return nullptr;
	}

	FileClass *file = _TheFileFactory != nullptr ? _TheFileFactory->Get_File(filename) : nullptr;
	if (file == nullptr || !file->Is_Available()) {
		static int count = 0;
		if (++count < 10) {
			WWDEBUG_SAY(("Sound \"%s\" not found\r\n", filename));
		}
		if (file != nullptr) {
			_TheFileFactory->Return_File(file);
		}
		return nullptr;
	}

	const int file_size = file->Size();
	// OPENW3D_AUDIO_LOG=1: _audio.log lists each sound file the first time it loads, and where it came from.
	static const bool log_files = getenv("OPENW3D_AUDIO_LOG") != nullptr;
	if (log_files && Find_Cached_Buffer(filename) == nullptr) {
		if (FILE *log = fopen("_audio.log", "a")) {
			fprintf(log, "%s -> %s (%d bytes)\n", filename, file->File_Name(), file_size);
			fclose(log);
		}
	}
	_TheFileFactory->Return_File(file);

	const int max_size = is_3d ? DEF_MAX_3D_BUFFER_SIZE * 2 : DEF_MAX_2D_BUFFER_SIZE;
	const bool streaming = file_size > max_size;

	if (!streaming) {
		SoundBufferClass *cached_buffer = Find_Cached_Buffer(filename);
		if (cached_buffer != nullptr) {
			return cached_buffer;
		}
	}

	FFMpegBufferClass *sound_buffer = new FFMpegBufferClass;
	SET_REF_OWNER(sound_buffer);

	//
	// Create a new sound buffer from the provided file
	//
	bool success = sound_buffer->Load_From_File (filename, streaming);
	WWASSERT (success);

	// If we were successful in creating the sound buffer, then
	// return it, otherwise free the buffer and return nullptr.
	if (success && !streaming) {
		Cache_Buffer(sound_buffer, filename);
	} else if (!success) {
		REF_PTR_RELEASE (sound_buffer);
	}

	// Return a pointer to the new sound buffer
	return sound_buffer;
}

SoundBufferClass *OpenALAudioClass::Find_Cached_Buffer(const char *string_id)
{
	SoundBufferClass *sound_buffer = nullptr;
	WWASSERT(string_id != nullptr);

	if (string_id != nullptr) {
		const int hash_index = ::CRC_Stringi(string_id) & CACHE_HASH_MASK;
		for (int index = 0; index < m_CachedBuffers[hash_index].Count(); index++) {
			CACHE_ENTRY_STRUCT &info = m_CachedBuffers[hash_index][index];
			if (::stricmp(info.string_id, string_id) == 0) {
				sound_buffer = info.buffer;
				sound_buffer->Add_Ref();
				break;
			}
		}
	}

	return sound_buffer;
}

bool OpenALAudioClass::Cache_Buffer(SoundBufferClass *buffer, const char *string_id)
{
	bool retval = false;
	WWASSERT(buffer != nullptr);
	WWASSERT(string_id != nullptr);

	if (buffer != nullptr && string_id != nullptr && !buffer->Is_Streaming()) {
		const int hash_index = ::CRC_Stringi(string_id) & CACHE_HASH_MASK;
		CACHE_ENTRY_STRUCT info;
		info.string_id = const_cast<char *>(string_id);
		info.buffer = buffer;
		m_CachedBuffers[hash_index].Add(info);
		m_CurrentCacheSize += buffer->Get_Raw_Length();
		retval = true;
	}

	if (!retval) {
		WWDEBUG_SAY(("Unable to cache sound: %s.\r\n", string_id != nullptr ? string_id : "<null>"));
	}

	return retval;
}

////////////////////////////////////////////////////////////////////////////////////////////////
//	Optional spatial enhancements: HRTF headphone mode and EFX environmental reverb.
//	Both are off by default; with neither enabled no EFX object is created and the
//	context attributes are identical to the original speaker-type based behaviour.
////////////////////////////////////////////////////////////////////////////////////////////////

bool OpenALAudioClass::Is_HRTF_Requested() const
{
	const int setting = Get_Headphone_Mode_Setting();
	if (setting >= 0) {
		return setting == 1;
	}

	// Legacy behaviour: the "headphone" speaker type requests HRTF.
	return m_SpeakerType == W3D_3D_HEADPHONE;
}

int OpenALAudioClass::Build_Context_Attributes(ALCint *attributes, [[maybe_unused]] int max_count) const
{
	WWASSERT(max_count >= 5);

	int attr_index = 0;
	attributes[attr_index++] = ALC_FREQUENCY;
	attributes[attr_index++] = m_PlaybackRate;

#ifdef ALC_SOFT_HRTF
	if (m_alcDevice != nullptr && alcIsExtensionPresent(m_alcDevice, "ALC_SOFT_HRTF")) {
		attributes[attr_index++] = ALC_HRTF_SOFT;
		attributes[attr_index++] = Is_HRTF_Requested() ? ALC_TRUE : ALC_FALSE;
	}
#endif

	attributes[attr_index] = 0;
	return attr_index;
}

void OpenALAudioClass::Log_HRTF_Status() const
{
	if (m_alcDevice == nullptr) {
		return;
	}

#ifdef ALC_SOFT_HRTF
	if (!alcIsExtensionPresent(m_alcDevice, "ALC_SOFT_HRTF")) {
		WWRELEASE_SAY(("OpenAL: HRTF %s, but ALC_SOFT_HRTF is not supported by this device.\n",
			Is_HRTF_Requested() ? "requested" : "disabled"));
		return;
	}

	ALCint status = ALC_HRTF_DISABLED_SOFT;
	alcGetIntegerv(m_alcDevice, ALC_HRTF_STATUS_SOFT, 1, &status);

	const char *status_name = "unknown";
	switch (status) {
		case ALC_HRTF_DISABLED_SOFT:				status_name = "disabled"; break;
		case ALC_HRTF_ENABLED_SOFT:				status_name = "enabled"; break;
		case ALC_HRTF_DENIED_SOFT:					status_name = "denied"; break;
		case ALC_HRTF_REQUIRED_SOFT:				status_name = "required"; break;
		case ALC_HRTF_HEADPHONES_DETECTED_SOFT:	status_name = "headphones detected"; break;
		case ALC_HRTF_UNSUPPORTED_FORMAT_SOFT:	status_name = "unsupported format"; break;
		default: break;
	}

	ALCint enabled = ALC_FALSE;
	alcGetIntegerv(m_alcDevice, ALC_HRTF_SOFT, 1, &enabled);

	const ALCchar *hrtf_name = nullptr;
	if (enabled == ALC_TRUE) {
		hrtf_name = alcGetString(m_alcDevice, ALC_HRTF_SPECIFIER_SOFT);
	}

	WWRELEASE_SAY(("OpenAL: HRTF %s, status: %s (%d)%s%s\n",
		Is_HRTF_Requested() ? "requested" : "not requested",
		status_name, static_cast<int>(status),
		hrtf_name != nullptr ? ", using " : "",
		hrtf_name != nullptr ? hrtf_name : ""));
#endif
}

void OpenALAudioClass::On_Headphone_Mode_Changed()
{
	//
	// If no device is open the new setting is simply used the next time one is.
	//
	if (m_alcDevice == nullptr || m_alcContext == nullptr) {
		return;
	}

#ifdef ALC_SOFT_HRTF
	if (!alcIsExtensionPresent(m_alcDevice, "ALC_SOFT_HRTF")) {
		Log_HRTF_Status();
		return;
	}

	LPALCRESETDEVICESOFT alcResetDeviceSOFT = reinterpret_cast<LPALCRESETDEVICESOFT>(alcGetProcAddress(m_alcDevice, "alcResetDeviceSOFT"));
	if (alcResetDeviceSOFT == nullptr) {
		WWRELEASE_SAY(("OpenAL: alcResetDeviceSOFT unavailable, headphone mode applies after the audio device is reopened.\n"));
		return;
	}

	ALCint attributes[8];
	Build_Context_Attributes(attributes, 8);
	if (alcResetDeviceSOFT(m_alcDevice, attributes) != ALC_TRUE) {
		WWRELEASE_SAY(("OpenAL: alcResetDeviceSOFT failed while changing headphone mode.\n"));
	}

	Log_HRTF_Status();
#endif
}

////////////////////////////////////////////////////////////////////////////////////////////////
//	EFX reverb
////////////////////////////////////////////////////////////////////////////////////////////////

const EFXEAXREVERBPROPERTIES &OpenALAudioClass::Get_Reverb_Preset(REVERB_ENVIRONMENT env)
{
	static const EFXEAXREVERBPROPERTIES _outdoor = EFX_REVERB_PRESET_PLAIN;
	static const EFXEAXREVERBPROPERTIES _indoor_small = EFX_REVERB_PRESET_FACTORY_SMALLROOM;
	static const EFXEAXREVERBPROPERTIES _indoor_large = EFX_REVERB_PRESET_FACTORY_MEDIUMROOM;
	static const EFXEAXREVERBPROPERTIES _tunnel = EFX_REVERB_PRESET_STONECORRIDOR;

	switch (env) {
		case REVERB_ENV_INDOOR_SMALL:	return _indoor_small;
		case REVERB_ENV_INDOOR_LARGE:	return _indoor_large;
		case REVERB_ENV_TUNNEL:			return _tunnel;
		case REVERB_ENV_OUTDOOR:
		default:								return _outdoor;
	}
}

bool OpenALAudioClass::Load_EFX_Functions()
{
	if (m_alcDevice == nullptr || !alcIsExtensionPresent(m_alcDevice, "ALC_EXT_EFX")) {
		return false;
	}

	m_alGenEffects = reinterpret_cast<LPALGENEFFECTS>(alGetProcAddress("alGenEffects"));
	m_alDeleteEffects = reinterpret_cast<LPALDELETEEFFECTS>(alGetProcAddress("alDeleteEffects"));
	m_alEffecti = reinterpret_cast<LPALEFFECTI>(alGetProcAddress("alEffecti"));
	m_alEffectf = reinterpret_cast<LPALEFFECTF>(alGetProcAddress("alEffectf"));
	m_alEffectfv = reinterpret_cast<LPALEFFECTFV>(alGetProcAddress("alEffectfv"));
	m_alGenAuxiliaryEffectSlots = reinterpret_cast<LPALGENAUXILIARYEFFECTSLOTS>(alGetProcAddress("alGenAuxiliaryEffectSlots"));
	m_alDeleteAuxiliaryEffectSlots = reinterpret_cast<LPALDELETEAUXILIARYEFFECTSLOTS>(alGetProcAddress("alDeleteAuxiliaryEffectSlots"));
	m_alAuxiliaryEffectSloti = reinterpret_cast<LPALAUXILIARYEFFECTSLOTI>(alGetProcAddress("alAuxiliaryEffectSloti"));
	m_alAuxiliaryEffectSlotf = reinterpret_cast<LPALAUXILIARYEFFECTSLOTF>(alGetProcAddress("alAuxiliaryEffectSlotf"));

	return m_alGenEffects != nullptr && m_alDeleteEffects != nullptr && m_alEffecti != nullptr &&
		m_alEffectf != nullptr && m_alEffectfv != nullptr && m_alGenAuxiliaryEffectSlots != nullptr &&
		m_alDeleteAuxiliaryEffectSlots != nullptr && m_alAuxiliaryEffectSloti != nullptr &&
		m_alAuxiliaryEffectSlotf != nullptr;
}

bool OpenALAudioClass::Create_Reverb()
{
	if (m_ReverbCreated) {
		return true;
	}

	if (m_alcContext == nullptr || !Load_EFX_Functions()) {
		WWRELEASE_SAY(("OpenAL: reverb requested but ALC_EXT_EFX is not available.\n"));
		return false;
	}

	ALCint max_sends = 0;
	alcGetIntegerv(m_alcDevice, ALC_MAX_AUXILIARY_SENDS, 1, &max_sends);
	if (max_sends < 1) {
		WWRELEASE_SAY(("OpenAL: reverb requested but the context has no auxiliary sends.\n"));
		return false;
	}

	// Clear any stale error so the checks below are meaningful.
	alGetError();

	m_alGenEffects(1, &m_ReverbEffect);
	if (alGetError() != AL_NO_ERROR) {
		WWRELEASE_SAY(("OpenAL: failed to create reverb effect.\n"));
		m_ReverbEffect = 0;
		return false;
	}

	// Prefer EAX reverb, fall back to the standard reverb.
	m_ReverbIsEAX = false;
	if (alGetEnumValue("AL_EFFECT_EAXREVERB") != 0) {
		m_alEffecti(m_ReverbEffect, AL_EFFECT_TYPE, AL_EFFECT_EAXREVERB);
		m_ReverbIsEAX = (alGetError() == AL_NO_ERROR);
	}

	if (!m_ReverbIsEAX) {
		m_alEffecti(m_ReverbEffect, AL_EFFECT_TYPE, AL_EFFECT_REVERB);
		if (alGetError() != AL_NO_ERROR) {
			WWRELEASE_SAY(("OpenAL: no reverb effect type is supported.\n"));
			m_alDeleteEffects(1, &m_ReverbEffect);
			m_ReverbEffect = 0;
			alGetError();
			return false;
		}
	}

	m_alGenAuxiliaryEffectSlots(1, &m_ReverbSlot);
	if (alGetError() != AL_NO_ERROR) {
		WWRELEASE_SAY(("OpenAL: failed to create auxiliary effect slot.\n"));
		m_alDeleteEffects(1, &m_ReverbEffect);
		m_ReverbEffect = 0;
		m_ReverbSlot = 0;
		alGetError();
		return false;
	}

	m_ReverbCreated = true;
	m_ReverbConnected = false;

	WWRELEASE_SAY(("OpenAL: environmental reverb ready (%s).\n", m_ReverbIsEAX ? "EAX reverb" : "standard reverb"));
	return true;
}

void OpenALAudioClass::Destroy_Reverb()
{
	if (!m_ReverbCreated) {
		return;
	}

	// Sources must stop referencing the slot before it can be deleted.
	Connect_Reverb_Sends(false);

	m_alAuxiliaryEffectSloti(m_ReverbSlot, AL_EFFECTSLOT_EFFECT, AL_EFFECT_NULL);
	m_alDeleteAuxiliaryEffectSlots(1, &m_ReverbSlot);
	m_alDeleteEffects(1, &m_ReverbEffect);
	alGetError();

	m_ReverbSlot = 0;
	m_ReverbEffect = 0;
	m_ReverbCreated = false;
	m_ReverbConnected = false;
	m_ReverbFadeTime = 0.0F;
	m_ReverbFadeElapsed = 0.0F;
	m_ReverbGainCurrent = 0.0F;
}

void OpenALAudioClass::Connect_Reverb_Sends(bool connect)
{
	if (!m_ReverbCreated) {
		return;
	}

	//
	// Only the 3D (positional) sources send to the reverb. 2D sources (UI, music,
	// dialog, pseudo-3D) come from m_2DSampleHandles and are never touched.
	//
	const ALint slot = connect ? static_cast<ALint>(m_ReverbSlot) : static_cast<ALint>(AL_EFFECTSLOT_NULL);
	for (int index = 0; index < m_3DSampleHandles.Count(); ++index) {
		alSource3i(m_3DSampleHandles[index], AL_AUXILIARY_SEND_FILTER, slot, 0, AL_FILTER_NULL);
	}

	if (alGetError() != AL_NO_ERROR) {
		WWDEBUG_SAY(("OpenAL: failed to update reverb sends.\n"));
	}

	m_ReverbConnected = connect;
}

void OpenALAudioClass::Apply_Reverb_Properties(const EFXEAXREVERBPROPERTIES &props, float slot_gain)
{
	if (!m_ReverbCreated) {
		return;
	}

	if (m_ReverbIsEAX) {
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_DENSITY, props.flDensity);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_DIFFUSION, props.flDiffusion);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_GAIN, props.flGain);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_GAINHF, props.flGainHF);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_GAINLF, props.flGainLF);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_DECAY_TIME, props.flDecayTime);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_DECAY_HFRATIO, props.flDecayHFRatio);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_DECAY_LFRATIO, props.flDecayLFRatio);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_REFLECTIONS_GAIN, props.flReflectionsGain);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_REFLECTIONS_DELAY, props.flReflectionsDelay);
		m_alEffectfv(m_ReverbEffect, AL_EAXREVERB_REFLECTIONS_PAN, props.flReflectionsPan);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_LATE_REVERB_GAIN, props.flLateReverbGain);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_LATE_REVERB_DELAY, props.flLateReverbDelay);
		m_alEffectfv(m_ReverbEffect, AL_EAXREVERB_LATE_REVERB_PAN, props.flLateReverbPan);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_ECHO_TIME, props.flEchoTime);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_ECHO_DEPTH, props.flEchoDepth);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_MODULATION_TIME, props.flModulationTime);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_MODULATION_DEPTH, props.flModulationDepth);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_AIR_ABSORPTION_GAINHF, props.flAirAbsorptionGainHF);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_HFREFERENCE, props.flHFReference);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_LFREFERENCE, props.flLFReference);
		m_alEffectf(m_ReverbEffect, AL_EAXREVERB_ROOM_ROLLOFF_FACTOR, props.flRoomRolloffFactor);
		m_alEffecti(m_ReverbEffect, AL_EAXREVERB_DECAY_HFLIMIT, props.iDecayHFLimit);
	} else {
		// Standard reverb: same parameters minus the EAX-only ones, clamped to its ranges.
		m_alEffectf(m_ReverbEffect, AL_REVERB_DENSITY, props.flDensity);
		m_alEffectf(m_ReverbEffect, AL_REVERB_DIFFUSION, props.flDiffusion);
		m_alEffectf(m_ReverbEffect, AL_REVERB_GAIN, props.flGain);
		m_alEffectf(m_ReverbEffect, AL_REVERB_GAINHF, props.flGainHF);
		m_alEffectf(m_ReverbEffect, AL_REVERB_DECAY_TIME, props.flDecayTime);
		m_alEffectf(m_ReverbEffect, AL_REVERB_DECAY_HFRATIO, props.flDecayHFRatio);
		m_alEffectf(m_ReverbEffect, AL_REVERB_REFLECTIONS_GAIN, std::min(props.flReflectionsGain, AL_REVERB_MAX_REFLECTIONS_GAIN));
		m_alEffectf(m_ReverbEffect, AL_REVERB_REFLECTIONS_DELAY, props.flReflectionsDelay);
		m_alEffectf(m_ReverbEffect, AL_REVERB_LATE_REVERB_GAIN, std::min(props.flLateReverbGain, AL_REVERB_MAX_LATE_REVERB_GAIN));
		m_alEffectf(m_ReverbEffect, AL_REVERB_LATE_REVERB_DELAY, props.flLateReverbDelay);
		m_alEffectf(m_ReverbEffect, AL_REVERB_AIR_ABSORPTION_GAINHF, props.flAirAbsorptionGainHF);
		m_alEffectf(m_ReverbEffect, AL_REVERB_ROOM_ROLLOFF_FACTOR, props.flRoomRolloffFactor);
		m_alEffecti(m_ReverbEffect, AL_REVERB_DECAY_HFLIMIT, props.iDecayHFLimit);
	}

	// Effect parameters are copied into the slot when it is (re)attached.
	m_alAuxiliaryEffectSloti(m_ReverbSlot, AL_EFFECTSLOT_EFFECT, static_cast<ALint>(m_ReverbEffect));
	m_alAuxiliaryEffectSlotf(m_ReverbSlot, AL_EFFECTSLOT_GAIN, std::max(0.0F, std::min(slot_gain, 1.0F)));

	if (alGetError() != AL_NO_ERROR) {
		WWDEBUG_SAY(("OpenAL: failed to apply reverb properties.\n"));
	}
}

void OpenALAudioClass::Update_Reverb_State()
{
	const bool want_reverb = Is_Reverb_Enabled() && m_alcContext != nullptr;

	if (!want_reverb) {
		// Disconnect immediately; keep the objects so re-enabling is cheap.
		if (m_ReverbConnected) {
			Connect_Reverb_Sends(false);
			m_ReverbFadeTime = 0.0F;
			m_ReverbGainCurrent = 0.0F;
		}
		return;
	}

	if (!m_ReverbCreated) {
		if (m_ReverbFailed) {
			return;
		}

		if (!Create_Reverb()) {
			m_ReverbFailed = true;
			return;
		}
	}

	const REVERB_ENVIRONMENT env = Get_Reverb_Environment();

	if (!m_ReverbConnected) {
		// Start directly in the requested environment and fade the reverb in.
		m_ReverbTarget = env;
		m_ReverbCurrent = Get_Reverb_Preset(env);
		m_ReverbFrom = m_ReverbCurrent;
		m_ReverbGainFrom = 0.0F;
		m_ReverbGainCurrent = 0.0F;
		m_ReverbFadeElapsed = 0.0F;
		m_ReverbFadeTime = REVERB_FADE_SECONDS;

		Apply_Reverb_Properties(m_ReverbCurrent, m_ReverbGainCurrent);
		Connect_Reverb_Sends(true);
	} else if (env != m_ReverbTarget) {
		// Cross-fade from wherever we currently are to the new preset.
		m_ReverbFrom = m_ReverbCurrent;
		m_ReverbGainFrom = m_ReverbGainCurrent;
		m_ReverbTarget = env;
		m_ReverbFadeElapsed = 0.0F;
		m_ReverbFadeTime = REVERB_FADE_SECONDS;
	}
}

void OpenALAudioClass::On_Reverb_Settings_Changed()
{
	Update_Reverb_State();
}

void OpenALAudioClass::Update_Environment_Effects(unsigned int milliseconds)
{
	if (!m_ReverbConnected || m_ReverbFadeTime <= 0.0F) {
		return;
	}

	m_ReverbFadeElapsed += static_cast<float>(milliseconds) / 1000.0F;
	const float t = std::min(m_ReverbFadeElapsed / m_ReverbFadeTime, 1.0F);

	const EFXEAXREVERBPROPERTIES &to = Get_Reverb_Preset(m_ReverbTarget);
	const EFXEAXREVERBPROPERTIES &from = m_ReverbFrom;
	auto lerp = [t](float a, float b) { return a + (b - a) * t; };

	EFXEAXREVERBPROPERTIES &cur = m_ReverbCurrent;
	cur.flDensity = lerp(from.flDensity, to.flDensity);
	cur.flDiffusion = lerp(from.flDiffusion, to.flDiffusion);
	cur.flGain = lerp(from.flGain, to.flGain);
	cur.flGainHF = lerp(from.flGainHF, to.flGainHF);
	cur.flGainLF = lerp(from.flGainLF, to.flGainLF);
	cur.flDecayTime = lerp(from.flDecayTime, to.flDecayTime);
	cur.flDecayHFRatio = lerp(from.flDecayHFRatio, to.flDecayHFRatio);
	cur.flDecayLFRatio = lerp(from.flDecayLFRatio, to.flDecayLFRatio);
	cur.flReflectionsGain = lerp(from.flReflectionsGain, to.flReflectionsGain);
	cur.flReflectionsDelay = lerp(from.flReflectionsDelay, to.flReflectionsDelay);
	cur.flLateReverbGain = lerp(from.flLateReverbGain, to.flLateReverbGain);
	cur.flLateReverbDelay = lerp(from.flLateReverbDelay, to.flLateReverbDelay);
	for (int i = 0; i < 3; ++i) {
		cur.flReflectionsPan[i] = lerp(from.flReflectionsPan[i], to.flReflectionsPan[i]);
		cur.flLateReverbPan[i] = lerp(from.flLateReverbPan[i], to.flLateReverbPan[i]);
	}
	cur.flEchoTime = lerp(from.flEchoTime, to.flEchoTime);
	cur.flEchoDepth = lerp(from.flEchoDepth, to.flEchoDepth);
	cur.flModulationTime = lerp(from.flModulationTime, to.flModulationTime);
	cur.flModulationDepth = lerp(from.flModulationDepth, to.flModulationDepth);
	cur.flAirAbsorptionGainHF = lerp(from.flAirAbsorptionGainHF, to.flAirAbsorptionGainHF);
	cur.flHFReference = lerp(from.flHFReference, to.flHFReference);
	cur.flLFReference = lerp(from.flLFReference, to.flLFReference);
	cur.flRoomRolloffFactor = lerp(from.flRoomRolloffFactor, to.flRoomRolloffFactor);
	cur.iDecayHFLimit = (t >= 1.0F) ? to.iDecayHFLimit : from.iDecayHFLimit;

	m_ReverbGainCurrent = lerp(m_ReverbGainFrom, 1.0F);

	Apply_Reverb_Properties(cur, m_ReverbGainCurrent);

	if (t >= 1.0F) {
		m_ReverbFadeTime = 0.0F;
		m_ReverbFadeElapsed = 0.0F;
	}
}

void OpenALAudioClass::Debug_Describe(char *text, int size)
{
	if (size <= 0) {
		return;
	}
	ALfloat listener_gain = -1.0F;
	alGetListenerf(AL_GAIN, &listener_gain);
	int playing = 0, paused = 0, stopped = 0, initial = 0, silent = 0;
	auto count = [&](const DynamicVectorClass<ALuint> &sources) {
		for (int index = 0; index < sources.Count(); ++index) {
			ALint state = 0;
			ALfloat gain = 0.0F;
			alGetSourcei(sources[index], AL_SOURCE_STATE, &state);
			alGetSourcef(sources[index], AL_GAIN, &gain);
			playing += state == AL_PLAYING;
			paused += state == AL_PAUSED;
			stopped += state == AL_STOPPED;
			initial += state == AL_INITIAL;
			silent += (state == AL_PLAYING && gain < 0.001F);
		}
	};
	count(m_2DSampleHandles);
	count(m_3DSampleHandles);
	snprintf(text, size, "al listener %.2f playing %d (silent %d) paused %d stopped %d initial %d err 0x%x", listener_gain, playing, silent,
		paused, stopped, initial, alGetError());
}
