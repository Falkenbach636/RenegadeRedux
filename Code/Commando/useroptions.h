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
// Filename:     useroptions.h
// Author:       Tom Spencer-Smith
// Date:         Dec 1999
// Description:
//
//-----------------------------------------------------------------------------
#if defined(_MSV_VER)
#pragma once
#endif

#ifndef USEROPTIONS_H
#define USEROPTIONS_H

#include "regbool.h"
#include "regint.h"
#include "regfloat.h"
#include "boolean.h"
#include "regstring.h"
#include "bandwidth.h"


//-----------------------------------------------------------------------------
//
// Various options that the player chooses
//
// Upscaler value an older config may hold for DLAA (now DLSS at a 100% render scale); 0-3 are the
// RhiUpscaler values.
const int UPSCALER_OPTION_DLAA = 4;

class cUserOptions
{
	public:
		enum ParseResult {
			SUCCESS,
			FAILURE,
			PRINT_HELP,
		};

		static ParseResult Parse_Command_Line(int argc, char *argv[]);
		static void Print_Command_Line_Help(bool error);

		static void Set_GameDir(const char *gamedir);

		static void Set_Server_INI_File(const char *ini_file);

		static void Set_Bandwidth_Type(BANDWIDTH_TYPE_ENUM bandwidth_type);
		static BANDWIDTH_TYPE_ENUM Get_Bandwidth_Type(void);
		static void Set_Bandwidth_Bps(int bandwidth_bbs);;

		static cRegistryString GameDir;

		static cRegistryBool ShowNamesOnSoldier;
		static cRegistryBool SkipQuitConfirmDialog;
		static cRegistryBool SkipIngameQuitConfirmDialog;
		static cRegistryBool CameraLockedToTurret;
		static cRegistryBool PermitDiagLogging;

		static cRegistryInt Sku;

		static cRegistryInt BandwidthBps;
		static cRegistryInt BandwidthType;

		static cRegistryInt		GameSpyBandwidthType;
		static cRegistryInt		PreferredGameSpyNic;
		static cRegistryString	GameSpyNickname;
		static cRegistryInt		GameSpyGamePort;
		static cRegistryInt		GameSpyQueryPort;
		static cRegistryInt		SplashCount;
		static cRegistryBool	DoneClientBandwidthTest;

		static cRegistryInt PreferredLanNic;

		static cRegistryInt NetUpdateRate;
		// Video options tab: world upscaler (RhiUpscaler, or UPSCALER_OPTION_DLAA) and render scale in
		// percent; applied at start-up.
		static cRegistryInt Upscaler;
		static cRegistryInt RenderScalePercent;
		// Video options tab: ray traced sun shadows and ambient occlusion (Vulkan); applied at start-up.
		static cRegistryInt RayTracedShadows;
		static cRegistryInt RayTracedAO;
		static cRegistryInt RayTracedReflections;
		static cRegistryInt RayTracedGI;
		static cRegistryInt RayTracedRelight;
		static cRegistryInt BumpMaps;
		static cRegistryInt SmoothSilhouettes;
		static cRegistryInt SoftParticles;
		static cRegistryInt VolumetricFog;
		static cRegistryInt VolumetricFogQuality;	// 1 low, 2 medium, 3 high
		static cRegistryInt VolumetricSmoke;
		static cRegistryInt DynamicLights;
		static cRegistryInt Hdr;
		static cRegistryInt EmissiveLights;
		static cRegistryInt Water;
		static cRegistryInt Grass;
		static cRegistryInt FieldOfView;
		static cRegistryInt HudScale;
		static cRegistryInt MaxFps;
		static cRegistryInt LitDecals;
		static cRegistryInt Reflex;
		static cRegistryInt RawMouse;
		static cRegistryInt LockMouse;		// OpenW3D: lock mouse to window in menus (1 = original)
		static cRegistryInt HeadphoneAudio;
		static cRegistryInt Reverb;
		static cRegistryInt Debris;
		static cRegistryInt DrawDistance;
		static cRegistryInt MaxLodDetail;
		static cRegistryInt MotionBlur;
		static cRegistryInt DepthOfField;
		static cRegistryInt HDTexturesOption;
		static cRegistryFloat ClientHintFactor;
		static cRegistryFloat MaxFacingPenalty;
		static cRegistryFloat IrrelevancePenalty;

		static cRegistryInt ResultsLogNumber;

	private:
};

//-----------------------------------------------------------------------------
#endif // USEROPTIONS_H










/*
		static cRegistryInt	GameListFilterMaxPing;
		static cRegistryInt	GameListFilterMinPlayersPresent;
		static cRegistryInt	GameListFilterMaxPlayersPresent;
		static cRegistryInt	GameListFilterMaxPlayersPermitted;
		static cRegistryBool	GameListFilterShowPrivateGames;
		static cRegistryBool	GameListFilterShowOnlyDedicatedGames;
		static cRegistryBool	GameListFilterShowOnlyGamesIRankFor;
*/
