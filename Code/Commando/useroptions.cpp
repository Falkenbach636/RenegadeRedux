/*
**	Command & Conquer Renegade(tm)
**	Copyright 2025 Electronic Arts Inc.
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

//
// Filename:     useroptions.cpp
// Author:       Tom Spencer-Smith
// Date:         Dec 1999
// Description:
//

#include "useroptions.h"
#include "language.h"

#include "_globals.h"
#include "hdtexture.h"
#include "wwdebug.h"
#include "player.h"
#include "cnetwork.h"
#include "registry.h"
#include "player.h"
#include "playertype.h"
#include "bandwidth.h"
#include "bandwidthcheck.h"
#include <stdio.h>
#include <string.h>
#include "trim.h"
#include "singletoninstancekeeper.h"
#include "slavemaster.h"
#include "debug.h"
#include "rawfile.h"
#include "ServerSettings.h"
#include "AutoStart.h"
#include "ConsoleMode.h"
#include "GameSpy_QnR.h"
#include "gamespyadmin.h"
#include "specialbuilds.h"
#include "openw3d.h"
#include "useroptions.h"
#include "pathutil.h"
#include "rendercapture.h"
#include "rhi/rhi.h"
#include "ccamera.h"
#include "pscene.h"
#include "WWAudio.h"
#include "directinput.h"
#include "debrismgr.h"
#include "decalmsh.h"
#include "timemgr.h"
#include "render2d.h"

//
// Class statics
//
cRegistryString cUserOptions::GameDir(					APPLICATION_SUB_KEY_NAME_OPTIONS, "GameDir",           "");

cRegistryBool cUserOptions::ShowNamesOnSoldier(					APPLICATION_SUB_KEY_NAME_NETOPTIONS, "ShowNamesOnSoldier",           true);
cRegistryBool cUserOptions::SkipQuitConfirmDialog(				APPLICATION_SUB_KEY_NAME_OPTIONS,	"SkipQuitConfirmDialog",			false);
cRegistryBool cUserOptions::SkipIngameQuitConfirmDialog(		APPLICATION_SUB_KEY_NAME_OPTIONS,	"SkipIngameQuitConfirmDialog",	false);
cRegistryBool cUserOptions::CameraLockedToTurret(				APPLICATION_SUB_KEY_NAME_OPTIONS,	"CameraLockedToTurret",				false);
cRegistryBool cUserOptions::PermitDiagLogging(					APPLICATION_SUB_KEY_NAME_OPTIONS,	"PermitDiagLogging",					true);

cRegistryInt cUserOptions::Sku(										APPLICATION_SUB_KEY_NAME,				 "SKU",									RENEGADE_BASE_SKU);

cRegistryInt cUserOptions::BandwidthType(							APPLICATION_SUB_KEY_NAME_NETOPTIONS, "BandwidthType",						BANDWIDTH_AUTO);
cRegistryInt cUserOptions::BandwidthBps(							APPLICATION_SUB_KEY_NAME_NETOPTIONS, "BandwidthBps",						33600);

cRegistryInt		cUserOptions::GameSpyBandwidthType(			APPLICATION_SUB_KEY_NAME_GAMESPY,	 "GameSpyBandwidthType",			BANDWIDTH_AUTO);
cRegistryInt		cUserOptions::PreferredGameSpyNic(			APPLICATION_SUB_KEY_NAME_GAMESPY,    "PreferredGameSpyNic",				0);
cRegistryString	cUserOptions::GameSpyNickname(				APPLICATION_SUB_KEY_NAME_GAMESPY,	 "GameSpyNickname",					"");
cRegistryInt		cUserOptions::GameSpyQueryPort(			APPLICATION_SUB_KEY_NAME_GAMESPY,    "GameSpyQueryPort",				25300);
cRegistryInt		cUserOptions::GameSpyGamePort(			APPLICATION_SUB_KEY_NAME_GAMESPY,    "GameSpyGamePort",				4848);
cRegistryInt		cUserOptions::SplashCount(			APPLICATION_SUB_KEY_NAME_GAMESPY,    "SplashCount",				0);
cRegistryBool		cUserOptions::DoneClientBandwidthTest(			APPLICATION_SUB_KEY_NAME_GAMESPY,    "DoneClientBandwidthTest",				false);


cRegistryInt cUserOptions::PreferredLanNic(						APPLICATION_SUB_KEY_NAME_NETOPTIONS, "PreferredLanNic",					0);
cRegistryInt cUserOptions::Upscaler(								APPLICATION_SUB_KEY_NAME_OPTIONS,	"Upscaler",								0);
cRegistryInt cUserOptions::RayTracedShadows(					APPLICATION_SUB_KEY_NAME_OPTIONS,	"RayTracedShadows",					0);
cRegistryInt cUserOptions::RayTracedAO(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"RayTracedAO",						0);
cRegistryInt cUserOptions::RayTracedReflections(					APPLICATION_SUB_KEY_NAME_OPTIONS,	"RayTracedReflections",				0);
cRegistryInt cUserOptions::RayTracedGI(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"RayTracedGI",						0);
cRegistryInt cUserOptions::RayTracedRelight(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"RayTracedRelight",						0);
cRegistryInt cUserOptions::BumpMaps(								APPLICATION_SUB_KEY_NAME_OPTIONS,	"BumpMaps",							0);
cRegistryInt cUserOptions::SmoothSilhouettes(						APPLICATION_SUB_KEY_NAME_OPTIONS,	"SmoothSilhouettes",					0);
cRegistryInt cUserOptions::SoftParticles(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"SoftParticles",						0);
cRegistryInt cUserOptions::VolumetricFog(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"VolumetricFog",						0);
cRegistryInt cUserOptions::VolumetricFogQuality(					APPLICATION_SUB_KEY_NAME_OPTIONS,	"VolumetricFogQuality",				2);
cRegistryInt cUserOptions::VolumetricSmoke(						APPLICATION_SUB_KEY_NAME_OPTIONS,	"VolumetricSmoke",					1);
cRegistryInt cUserOptions::DynamicLights(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"DynamicLights",						0);
cRegistryInt cUserOptions::EmissiveLights(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"EmissiveLights",						0);
cRegistryInt cUserOptions::Water(									APPLICATION_SUB_KEY_NAME_OPTIONS,	"Water",								0);
cRegistryInt cUserOptions::Grass(									APPLICATION_SUB_KEY_NAME_OPTIONS,	"Grass",								1);
cRegistryInt cUserOptions::FieldOfView(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"FieldOfView",							0);
cRegistryInt cUserOptions::HudScale(								APPLICATION_SUB_KEY_NAME_OPTIONS,	"HudScale",								0);		// automatic: 100% up to 720 lines, 200% at 1440
cRegistryInt cUserOptions::MotionBlur(								APPLICATION_SUB_KEY_NAME_OPTIONS,	"MotionBlur",							0);
cRegistryInt cUserOptions::DepthOfField(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"DepthOfField",							0);
cRegistryInt cUserOptions::DrawDistance(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"DrawDistance",							100);
cRegistryInt cUserOptions::MaxLodDetail(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"MaxLodDetail",							0);
cRegistryInt cUserOptions::Reflex(									APPLICATION_SUB_KEY_NAME_OPTIONS,	"Reflex",								0);
cRegistryInt cUserOptions::RawMouse(								APPLICATION_SUB_KEY_NAME_OPTIONS,	"RawMouse",								0);
cRegistryInt cUserOptions::LockMouse(								APPLICATION_SUB_KEY_NAME_OPTIONS,	"LockMouse",							1);	// OpenW3D: lock mouse to window in menus
cRegistryInt cUserOptions::HeadphoneAudio(							APPLICATION_SUB_KEY_NAME_OPTIONS,	"HeadphoneAudio",						0);
cRegistryInt cUserOptions::Reverb(									APPLICATION_SUB_KEY_NAME_OPTIONS,	"Reverb",								0);
cRegistryInt cUserOptions::Debris(									APPLICATION_SUB_KEY_NAME_OPTIONS,	"Debris",								0);
cRegistryInt cUserOptions::LitDecals(								APPLICATION_SUB_KEY_NAME_OPTIONS,	"LitDecals",							0);
cRegistryInt cUserOptions::MaxFps(									APPLICATION_SUB_KEY_NAME_OPTIONS,	"MaxFps",								0);
cRegistryInt cUserOptions::Hdr(										APPLICATION_SUB_KEY_NAME_OPTIONS,	"HDR",									0);
cRegistryInt cUserOptions::HDTexturesOption(						APPLICATION_SUB_KEY_NAME_OPTIONS,	"HDTextures",						1);
cRegistryInt cUserOptions::RenderScalePercent(					APPLICATION_SUB_KEY_NAME_OPTIONS,	"RenderScalePercent",				100);
cRegistryInt cUserOptions::NetUpdateRate(							APPLICATION_SUB_KEY_NAME_NETOPTIONS, "NetUpdateRate",						10);
cRegistryFloat cUserOptions::ClientHintFactor(					APPLICATION_SUB_KEY_NAME_NETOPTIONS, "ClientHintFactor",					10.0f);
cRegistryFloat cUserOptions::MaxFacingPenalty(					APPLICATION_SUB_KEY_NAME_NETOPTIONS, "MaxFacingPenalty",					0.3f);
cRegistryFloat cUserOptions::IrrelevancePenalty(				APPLICATION_SUB_KEY_NAME_NETOPTIONS, "IrrelevancePenalty",				0.2f);

cRegistryInt cUserOptions::ResultsLogNumber(						APPLICATION_SUB_KEY_NAME_NETOPTIONS, "ResultsLogNumber",					1);

//-----------------------------------------------------------------------------
cUserOptions::ParseResult cUserOptions::Parse_Command_Line(int argc, char *argv[])
{
	ParseResult retcode = ParseResult::SUCCESS;

	if (!OpenW3D::Set_Config_File_Path_From_Command_Line(argc, argv)) {
		return ParseResult::FAILURE;
	}

	// Resolve the config file path before later arguments can change the working directory.
	OpenW3D::Get_Config_File_Path();

	// Upscaler settings from the video options; --upscaler / --render-scale below override them.
	{
		const int upscaler = Upscaler.Get();
		if (upscaler >= int(RhiUpscaler::NONE) && upscaler <= int(RhiUpscaler::FSR)) {
			Rhi_Set_Upscaler(RhiUpscaler(upscaler));
		} else if (upscaler == UPSCALER_OPTION_DLAA) {
			Rhi_Set_Upscaler(RhiUpscaler::DLSS);
			Rhi_Set_Dlaa(true);
		}
		Rhi_Set_Render_Scale(float(RenderScalePercent.Get()) / 100.0f);
		Rhi_Set_Ray_Traced_Shadows(RayTracedShadows.Get() != 0);
		Rhi_Set_Ray_Traced_AO(RayTracedAO.Get() != 0);
		Rhi_Set_Ray_Traced_Reflections(RayTracedReflections.Get() != 0);
		Rhi_Set_Ray_Traced_GI(RayTracedGI.Get() != 0);
		Rhi_Set_Ray_Traced_Relight(RayTracedRelight.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::BUMP_MAPS, BumpMaps.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::SMOOTH_SILHOUETTES, SmoothSilhouettes.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::SOFT_PARTICLES, SoftParticles.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::VOLUMETRIC_FOG, VolumetricFog.Get() != 0);
		Rhi_Set_Volumetric_Fog_Quality(VolumetricFogQuality.Get());
		Rhi_Set_Enhancement(RhiEnhancement::VOLUMETRIC_SMOKE, VolumetricSmoke.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::DYNAMIC_LIGHTS, DynamicLights.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::HDR, Hdr.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::EMISSIVE_LIGHTS, EmissiveLights.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::WATER, Water.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::GRASS, Grass.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::MOTION_BLUR, MotionBlur.Get() != 0);
		Rhi_Set_Enhancement(RhiEnhancement::DEPTH_OF_FIELD, DepthOfField.Get() != 0);
		CCameraClass::Set_Field_Of_View(float(FieldOfView.Get()));
		Render2DClass::Set_UI_Scale(float(HudScale.Get()) / 100.0f);
		TimeManager::Set_Max_Fps(float(MaxFps.Get()));
		Rhi_Set_Reflex_Mode(Reflex.Get());
		// Only applied when set, so the audio and input defaults stay exactly as before.
		if (RawMouse.Get() != 0) DirectInput::Set_Raw_Mouse(true);
		if (LockMouse.Get() == 0) DirectInput::Set_Mouse_Lock(false);	// OpenW3D: lock mouse to window
		if (HeadphoneAudio.Get() != 0) WWAudioClass::Set_Headphone_Mode(true);
		if (Reverb.Get() != 0) WWAudioClass::Set_Reverb_Enabled(true);
		DebrisManager::Set_Enabled(Debris.Get() != 0);
		PhysicsSceneClass::Set_Draw_Distance_Scale(float(DrawDistance.Get()) / 100.0f);
		PhysicsSceneClass::Set_Max_LOD_Detail(MaxLodDetail.Get() != 0);
		DecalMeshClass::Set_Lit_Decals(LitDecals.Get() != 0);
		HDTextures::Set_Default_Enabled(HDTexturesOption.Get() != 0);	// --hd-textures / OPENW3D_HD_TEXTURES win
	}

	//
	// Loop through all the command line arguments.
	//

	for (int i=1 ; i<argc ; i++) {
		const char *cmd = argv[i];

		const int capture_args = RenderCaptureClass::Parse_Argument(argc, argv, i);
		if (capture_args < 0) {
			retcode = FAILURE;
			break;
		}
		if (capture_args > 0) {
			i += capture_args - 1;
			continue;
		}

		if (strcmp(cmd, "--rhi") == 0) {
			// Vulkan is the only renderer; "--rhi vulkan" in older shortcuts still works.
			if (i + 1 >= argc || _stricmp(argv[i + 1], "vulkan") != 0) {
				fprintf(stderr, "--rhi: Vulkan is the only renderer; Direct3D 9 was removed.\n");
				retcode = FAILURE;
				break;
			}
			i++;
			continue;
		}

		if (strcmp(cmd, "--render-scale") == 0) {
			// World render resolution relative to the window (0.25..1), used by the upscalers.
			if (i + 1 >= argc) {
				retcode = FAILURE;
				break;
			}
			Rhi_Set_Render_Scale(float(atof(argv[i + 1])));
			i++;
			continue;
		}

		if (strcmp(cmd, "--rt-shadows") == 0 || strcmp(cmd, "--rt-ao") == 0 || strcmp(cmd, "--rt-reflections") == 0 ||
			strcmp(cmd, "--rt-gi") == 0 || strcmp(cmd, "--rt-relight") == 0) {
			// Ray traced sun shadows / ambient occlusion / reflections / indirect light (Vulkan): on or off.
			if (i + 1 >= argc || (_stricmp(argv[i + 1], "on") != 0 && _stricmp(argv[i + 1], "off") != 0)) {
				retcode = FAILURE;
				break;
			}
			const bool on = _stricmp(argv[i + 1], "on") == 0;
			if (strcmp(cmd, "--rt-shadows") == 0) {
				Rhi_Set_Ray_Traced_Shadows(on);
			} else if (strcmp(cmd, "--rt-ao") == 0) {
				Rhi_Set_Ray_Traced_AO(on);
			} else if (strcmp(cmd, "--rt-reflections") == 0) {
				Rhi_Set_Ray_Traced_Reflections(on);
			} else if (strcmp(cmd, "--rt-relight") == 0) {
				Rhi_Set_Ray_Traced_Relight(on);
			} else {
				Rhi_Set_Ray_Traced_GI(on);
			}
			i++;
			continue;
		}

		if (strcmp(cmd, "--bump-maps") == 0 || strcmp(cmd, "--smooth-silhouettes") == 0 || strcmp(cmd, "--soft-particles") == 0 ||
			strcmp(cmd, "--volumetric-fog") == 0 || strcmp(cmd, "--dynamic-lights") == 0 || strcmp(cmd, "--hdr") == 0 || strcmp(cmd, "--emissive-lights") == 0 || strcmp(cmd, "--water") == 0 ||
			strcmp(cmd, "--motion-blur") == 0 || strcmp(cmd, "--depth-of-field") == 0 || strcmp(cmd, "--volumetric-smoke") == 0 || strcmp(cmd, "--grass") == 0) {
			// Vulkan enhancements: generated normal maps, PN-triangle silhouettes, soft lit particles, volumetric fog.
			if (i + 1 >= argc || (_stricmp(argv[i + 1], "on") != 0 && _stricmp(argv[i + 1], "off") != 0)) {
				retcode = FAILURE;
				break;
			}
			const bool on = _stricmp(argv[i + 1], "on") == 0;
			const RhiEnhancement which = strcmp(cmd, "--bump-maps") == 0 ? RhiEnhancement::BUMP_MAPS :
				strcmp(cmd, "--smooth-silhouettes") == 0 ? RhiEnhancement::SMOOTH_SILHOUETTES :
				strcmp(cmd, "--soft-particles") == 0 ? RhiEnhancement::SOFT_PARTICLES :
				strcmp(cmd, "--dynamic-lights") == 0 ? RhiEnhancement::DYNAMIC_LIGHTS :
				strcmp(cmd, "--hdr") == 0 ? RhiEnhancement::HDR :
				strcmp(cmd, "--emissive-lights") == 0 ? RhiEnhancement::EMISSIVE_LIGHTS :
				strcmp(cmd, "--water") == 0 ? RhiEnhancement::WATER :
				strcmp(cmd, "--motion-blur") == 0 ? RhiEnhancement::MOTION_BLUR :
				strcmp(cmd, "--depth-of-field") == 0 ? RhiEnhancement::DEPTH_OF_FIELD :
				strcmp(cmd, "--grass") == 0 ? RhiEnhancement::GRASS :
				strcmp(cmd, "--volumetric-smoke") == 0 ? RhiEnhancement::VOLUMETRIC_SMOKE : RhiEnhancement::VOLUMETRIC_FOG;
			Rhi_Set_Enhancement(which, on);
			i++;
			continue;
		}

		if (strcmp(cmd, "--lit-decals") == 0) {
			if (i + 1 >= argc) {
				retcode = FAILURE;
				break;
			}
			DecalMeshClass::Set_Lit_Decals(strcmp(argv[i + 1], "off") != 0 && strcmp(argv[i + 1], "0") != 0);
			i++;
			continue;
		}

		if (strcmp(cmd, "--draw-distance") == 0) {
			// Draw distance: --draw-distance <percent, 100 = original, up to 300>
			if (i + 1 >= argc) {
				retcode = FAILURE;
				break;
			}
			PhysicsSceneClass::Set_Draw_Distance_Scale(float(atof(argv[i + 1])) / 100.0f);
			i++;
			continue;
		}

		if (strcmp(cmd, "--raw-mouse") == 0 || strcmp(cmd, "--headphone-audio") == 0 || strcmp(cmd, "--reverb") == 0 ||
			strcmp(cmd, "--debris") == 0 || strcmp(cmd, "--lock-mouse") == 0) {
			// Raw mouse input, headphone 3D audio (OpenAL HRTF), room reverb, lock mouse to window in menus: on|off
			if (i + 1 >= argc || (_stricmp(argv[i + 1], "on") != 0 && _stricmp(argv[i + 1], "off") != 0)) {
				retcode = FAILURE;
				break;
			}
			const bool on = _stricmp(argv[i + 1], "on") == 0;
			if (strcmp(cmd, "--raw-mouse") == 0) {
				DirectInput::Set_Raw_Mouse(on);
			} else if (strcmp(cmd, "--lock-mouse") == 0) {
				DirectInput::Set_Mouse_Lock(on);	// OpenW3D
			} else if (strcmp(cmd, "--debris") == 0) {
				DebrisManager::Set_Enabled(on);
			} else if (strcmp(cmd, "--headphone-audio") == 0) {
				WWAudioClass::Set_Headphone_Mode(on);
			} else {
				WWAudioClass::Set_Reverb_Enabled(on);
			}
			i++;
			continue;
		}

		if (strcmp(cmd, "--reflex") == 0) {
			// NVIDIA Reflex low latency: --reflex off|on|boost
			if (i + 1 >= argc) {
				retcode = FAILURE;
				break;
			}
			const char *mode = argv[i + 1];
			if (_stricmp(mode, "off") != 0 && _stricmp(mode, "on") != 0 && _stricmp(mode, "boost") != 0) {
				retcode = FAILURE;
				break;
			}
			Rhi_Set_Reflex_Mode(_stricmp(mode, "boost") == 0 ? 2 : _stricmp(mode, "on") == 0 ? 1 : 0);
			i++;
			continue;
		}

		if (strcmp(cmd, "--max-lod") == 0) {
			// Every object draws its most detailed LOD: --max-lod on|off
			if (i + 1 >= argc || (_stricmp(argv[i + 1], "on") != 0 && _stricmp(argv[i + 1], "off") != 0)) {
				retcode = FAILURE;
				break;
			}
			PhysicsSceneClass::Set_Max_LOD_Detail(_stricmp(argv[i + 1], "on") == 0);
			i++;
			continue;
		}

		if (strcmp(cmd, "--language") == 0) {
			// Language of the texts for this run: --language en|de|fr
			if (i + 1 >= argc) {
				retcode = FAILURE;
				break;
			}
			GameLanguage::Set_Override(argv[i + 1]);
			i++;
			continue;
		}

		if (strcmp(cmd, "--max-fps") == 0) {
			// Frame limiter: --max-fps <frames per second, 0 = off>
			if (i + 1 >= argc) {
				retcode = FAILURE;
				break;
			}
			TimeManager::Set_Max_Fps(float(atof(argv[i + 1])));
			i++;
			continue;
		}

		if (strcmp(cmd, "--fov") == 0 || strcmp(cmd, "--hud-scale") == 0) {
			// --fov <degrees, 0 = automatic, 1 = original stretched>; --hud-scale <percent, 100 = original> | auto
			if (i + 1 >= argc) {
				retcode = FAILURE;
				break;
			}
			if (strcmp(cmd, "--fov") == 0) {
				CCameraClass::Set_Field_Of_View(float(atof(argv[i + 1])));
			} else {
				Render2DClass::Set_UI_Scale(_stricmp(argv[i + 1], "auto") == 0 ? 0.0f : float(atof(argv[i + 1])) / 100.0f);
			}
			i++;
			continue;
		}

		if (strcmp(cmd, "--upscaler") == 0) {
			// World pass upscaler: none (bilinear), taau (built-in temporal), dlss, dlaa (DLSS at full
			// resolution) or fsr.
			RhiUpscaler upscaler;
			if (i + 1 >= argc || !Rhi_Parse_Upscaler(argv[i + 1], upscaler)) {
				retcode = FAILURE;
				break;
			}
			Rhi_Set_Upscaler(upscaler);
			Rhi_Set_Dlaa(Rhi_Is_Dlaa_Name(argv[i + 1]));
			i++;
			continue;
		}

		if (strcmp(cmd, "--gamedir") == 0) {
			const char *argval = argv[i + 1];
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}
			Set_GameDir(argval);
			continue;
		}

		if (strcmp(cmd, "--ini") == 0) {
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}
			continue;
		}

		// Look for ip override.
		if (strcmp(cmd, "--ip") == 0) {
			const char *argval = argv[i + 1];
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}
			extern unsigned int g_ip_override;
			g_ip_override = ::inet_addr(argval);
			continue;
		}

		// See if multiple progrram instances are allowed.
		if (strcmp(cmd, "--multi") == 0) {
			SingletonInstanceKeeperClass::Allow_Multiple_Instances(true);
			continue;
		}

		if (strcmp(cmd, "--regmod") == 0) {
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}
			fprintf(stderr, "%s", "Registry modifiers (--regmod) have been deprecated, use --ini instead. \n");
			retcode = FAILURE;
			continue;
		}

		if (strcmp(cmd, "--slave") == 0) {
			SlaveMaster.Set_Slave_Mode(true);
			DebugManager::Set_Is_Slave(true);

			// Save out process ID so our master server can find us.
			RegistryClass reg(APPLICATION_SUB_KEY_NAME);
			if (reg.Is_Valid()) {
				reg.Set_Int("ProcessId", GetCurrentProcessId());
			}

			RegistryClass::Set_Read_Only(true);
			continue;
		}

		if (strcmp(cmd, "--startserver") == 0) {
            const char *argval = argv[i + 1];
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}
			Set_Server_INI_File(argval);
			continue;
		}

		if (strcmp(cmd, "--gamespyserver") == 0) {
            const char *argval = argv[i + 1];
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}
			char server_config_file[MAX_PATH];
			strcpy(server_config_file, argval);
			WWDEBUG_SAY(("Set to load gamespy server settings from config file %s\n", server_config_file));
			RawFileClass file(server_config_file);
			if (file.Is_Available()) {
				ServerSettingsClass::Set_Settings_File_Name(server_config_file);

				RegistryClass registry (APPLICATION_SUB_KEY_NAME_WOLSETTINGS);
				if (registry.Is_Valid ()) {
					registry.Set_Int(AutoRestartClass::REG_VALUE_AUTO_RESTART_FLAG, 1);
					registry.Set_Int(AutoRestartClass::REG_VALUE_AUTO_RESTART_TYPE, 0);
				}
				cGameSpyAdmin::Set_Is_Server_Gamespy_Listed(true);
				GameSpyQnR.Enable_Reporting(true);
			}
			continue;
		}

		if (strcmp(cmd, "--nodx") == 0) {
			ConsoleBox.Set_Exclusive(true);
			continue;
		}

#ifndef BETACLIENT
		if (strcmp(cmd, "--gamespy-connect") == 0) {
			const char *argval = argv[i + 1];
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}
			uint16_t port = 4848;
			uint32_t addr = 0;

            char *saddr_mem = nullptr;
            const char *saddr = argval;
            const char *tport = strchr(argval, ':');
			if (tport) {
                char *end_port = nullptr;
                int arg_port = strtol(tport + 1, &end_port, 10);
                if (end_port != nullptr && *end_port != '\0') {
                    return FAILURE;
                }
                if (arg_port != 0 || arg_port > 0) {
                    port = uint16_t(arg_port);
                }
                saddr = saddr_mem = new char[tport - argval + 1];
                memcpy(saddr_mem, argval, tport - argval);
                saddr_mem[tport - argval] = '\0';
			}

			addr = ::inet_addr(argval);

            delete[] saddr_mem;

			cGameSpyAdmin::Set_Game_Host_Ip(addr);
			cGameSpyAdmin::Set_Game_Host_Port(port);
			cGameSpyAdmin::Set_Is_Launch_From_Gamespy_Requested(true);
			continue;
		}

		if (strcmp(cmd, "--gamespy-netplayername") == 0) {
			const char *argval = argv[i + 1];
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}

			cUserOptions::GameSpyNickname.Set(argval);
			cGameSpyAdmin::Set_Is_Launch_From_Gamespy_Requested(true);
			continue;
		}

		if (strcmp(cmd, "--gamespy-password") == 0) {
			const char *argval = argv[i + 1];
			i++;
			if (i >= argc) {
				retcode = FAILURE;
				break;
			}

			WideStringClass wide_password;
			wide_password.Convert_From(argval);
			cGameSpyAdmin::Set_Password_Attempt(wide_password);
		}
#endif // !BETACLIENT

		if (strcmp(cmd, "--help") == 0) {
			retcode = ParseResult::PRINT_HELP;
			break;
		}

		retcode = ParseResult::FAILURE;
		break;
	}

	// Return true if command line options scanned OK.
	return retcode;
}

void cUserOptions::Print_Command_Line_Help(bool error)
{
	FILE *file = error ? stderr : stdout;

	auto exe_file = cPathUtil::GetExecutableFile().filename();
	
	fprintf(file, "usage: %s [--ip IP] [--multi] [--regmod MOD] [--slave] [--startserver INI]\n", exe_file.string().c_str());
	fprintf(file, "    [--gamedir PATH]\n");
	fprintf(file, "    [--ini PATH]\n");
	fprintf(file, "    [--gamespyserver ADDRESS] [--nodx]\n");
#ifndef BETACLIENT
	fprintf(file, "    [--gamespy-connect IP[:PORT]]\n");
	fprintf(file, "    [--gamespy-netplayername NAME]\n");
	fprintf(file, "    [--gamespy-password PASSWORD]\n");
#endif
	fprintf(file, "    [--help]\n");
	fprintf(file, "renderer (OpenW3D):\n");
	fprintf(file, "    [--upscaler none|taau|dlss|fsr] [--render-scale 0.25..1]\n");
	fprintf(file, "    [--rt-shadows|--rt-ao|--rt-reflections|--rt-gi|--rt-relight on|off]\n");
	fprintf(file, "    [--bump-maps|--smooth-silhouettes|--soft-particles|--volumetric-fog on|off]\n");
	fprintf(file, "    [--dynamic-lights|--emissive-lights|--water|--hdr|--lit-decals on|off]\n");
	fprintf(file, "    [--motion-blur|--depth-of-field on|off]\n");
	fprintf(file, "    [--draw-distance PERCENT (100..300)] [--max-lod on|off] [--reflex off|on|boost]\n");
	fprintf(file, "    [--raw-mouse|--headphone-audio|--reverb|--debris|--lock-mouse on|off]\n");
	fprintf(file, "    [--fov DEGREES (0 = automatic, 1 = original stretched)] [--hud-scale PERCENT|auto] [--max-fps FPS (0 = off)] [--language en|de|fr]\n");
}



//-----------------------------------------------------------------------------
void cUserOptions::Set_GameDir(const char *gamedir)
{
	GameDir.Set(gamedir);
}

//-----------------------------------------------------------------------------
void cUserOptions::Set_Server_INI_File(const char *ini_file)
{
	char server_config_file[MAX_PATH];
	strcpy(server_config_file, ini_file);
	WWDEBUG_SAY(("Set to load server settings from config file %s\n", server_config_file));
	RawFileClass file(server_config_file);
	if (file.Is_Available()) {
		ServerSettingsClass::Set_Settings_File_Name(server_config_file);

		RegistryClass registry (APPLICATION_SUB_KEY_NAME_WOLSETTINGS);
		if (registry.Is_Valid ()) {
			registry.Set_Int(AutoRestartClass::REG_VALUE_AUTO_RESTART_FLAG, 1);
			registry.Set_Int(AutoRestartClass::REG_VALUE_AUTO_RESTART_TYPE, 1);
		}
	}
}

//-----------------------------------------------------------------------------
void cUserOptions::Set_Bandwidth_Type(BANDWIDTH_TYPE_ENUM bandwidth_type)
{
	if (cGameSpyAdmin::Is_Gamespy_Game()) {
		GameSpyBandwidthType.Set(bandwidth_type);
	} else {
		BandwidthType.Set(bandwidth_type);
	}

	if (bandwidth_type != BANDWIDTH_CUSTOM) {
		if (bandwidth_type == BANDWIDTH_AUTO && BandwidthCheckerClass::Got_Bandwidth()) {
			unsigned int bps = BandwidthCheckerClass::Get_Upstream_Bandwidth();
			WWASSERT(bps > 0);
			BandwidthBps.Set(bps);
		} else {
			unsigned int bps = cBandwidth::Get_Bandwidth_Bps_From_Type(bandwidth_type);
			WWASSERT(bps > 0);
			BandwidthBps.Set(bps);
		}
	}
}

//-----------------------------------------------------------------------------
BANDWIDTH_TYPE_ENUM cUserOptions::Get_Bandwidth_Type(void)
{
	if (cGameSpyAdmin::Is_Gamespy_Game()) {
		return (BANDWIDTH_TYPE_ENUM) GameSpyBandwidthType.Get();
	} else {
		return (BANDWIDTH_TYPE_ENUM) BandwidthType.Get();
	}
}

//-----------------------------------------------------------------------------
void cUserOptions::Set_Bandwidth_Bps(int bandwidth_bps)
{
	WWASSERT(bandwidth_bps > 0);

	if (cGameSpyAdmin::Is_Gamespy_Game()) {
		GameSpyBandwidthType.Set(BANDWIDTH_CUSTOM);
	} else {
		BandwidthType.Set(BANDWIDTH_CUSTOM);
	}

	BandwidthBps.Set(bandwidth_bps);
}

/*
cRegistryInt cUserOptions::GameListFilterMaxPing(				APPLICATION_SUB_KEY_NAME_NETOPTIONS, "GameListFilterMaxPing",								9999);
cRegistryInt cUserOptions::GameListFilterMinPlayersPresent(	APPLICATION_SUB_KEY_NAME_NETOPTIONS, "GameListFilterMinPlayersPresent",					0);
cRegistryInt cUserOptions::GameListFilterMaxPlayersPresent(	APPLICATION_SUB_KEY_NAME_NETOPTIONS, "GameListFilterMaxPlayersPresent",					99);
cRegistryInt cUserOptions::GameListFilterMaxPlayersPermitted( APPLICATION_SUB_KEY_NAME_NETOPTIONS, "GameListFilterMaxPlayersPermitted",			99);
cRegistryBool cUserOptions::GameListFilterShowPrivateGames(	APPLICATION_SUB_KEY_NAME_NETOPTIONS, "GameListFilterShowPrivateGames",					true);
cRegistryBool cUserOptions::GameListFilterShowOnlyDedicatedGames(	APPLICATION_SUB_KEY_NAME_NETOPTIONS, "GameListFilterShowOnlyDedicatedGames",	false);
cRegistryBool cUserOptions::GameListFilterShowOnlyGamesIRankFor(	APPLICATION_SUB_KEY_NAME_NETOPTIONS, "GameListFilterShowOnlyGamesIRankFor",	false);
*/

		/*
		//
		// Gamespy client launch params.
		// All 3 must be specified.
		// Example: Renegade.exe GAMESPY_IPADDR=192.168.10.100 GAMESPY_PORT=3333 GAMESPY_NICKNAME="Bob 1234"
		//
		const char * param = nullptr;
		char * value = nullptr;

		param = "GAMESPY_IPADDR=";
		value = ::strstr(cmd, param);
		if (value != nullptr) {
			value += ::strlen(param);
			uint32_t ip = ::inet_addr(value);
			cGameSpyAdmin::Set_Game_Host_Ip(ip);
			cGameSpyAdmin::Set_Is_Launch_From_Gamespy_Requested(true);
			continue;
		}

		param = "GAMESPY_PORT=";
		value = ::strstr(cmd, param);
		if (value != nullptr) {
			value += ::strlen(param);
			uint16_t port = (uint16_t)::atol(value);
			cGameSpyAdmin::Set_Game_Host_Port(port);
			cGameSpyAdmin::Set_Is_Launch_From_Gamespy_Requested(true);
			continue;
		}

		param = "GAMESPY_NICKNAME=";
		value = ::strstr(cmd, param);
		if (value != nullptr) {
			value += ::strlen(param);
			WideStringClass nickname;
			char temp[200] = "";
			char seps[]   = "\"";
			char * start_token = ::strtok(value, seps);
			if (start_token != nullptr) {
				start_token++;
			}
			char * end_token = ::strtok(nullptr, seps);
			if (end_token != nullptr && end_token > start_token) {
				::strncpy(temp, start_token, end_token - start_token);
				temp[end_token - start_token] = 0;
			}

			nickname.Convert_From(temp);
			cGameSpyAdmin::Set_Player_Nickname(nickname);
			cGameSpyAdmin::Set_Is_Launch_From_Gamespy_Requested(true);
			continue;
		}
		*/

		/*
		char nickname[300] = "";
		::sscanf(nickname_param, "%s", nickname);
		nickname[::strlen(nickname) - 1] = ' ';
		nickname[0] = ' ';

		char nickname2[300] = "";
		::sscanf(nickname, "%s", nickname2);
		*/

		/*
		char seps[]   = "\"";
		char * start_token = ::strtok(nickname_param, seps);
		if (start_token != nullptr) {
			start_token++;
		}
		char * end_token = ::strtok(nullptr, seps);
		char nickname2[300] = "";
		if (end_token != nullptr && end_token > start_token) {
			char nickname2[300] = "";
			::strncpy(nickname2, start_token, end_token - start_token);
			nickname2[end_token - start_token] = 0;
		}
		*/

		/*
		WideStringClass wide_nickname;
		wide_nickname.Convert_From(nickname2);
		cGameSpyAdmin::Set_Player_Nickname(wide_nickname);
		*/
