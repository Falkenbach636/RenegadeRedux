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

/***********************************************************************************************
 ***                            Confidential - Westwood Studios                              ***
 ***********************************************************************************************
 *                                                                                             *
 *                 Project Name : Commando                                                     *
 *                                                                                             *
 *                     $Archive:: /Commando/Code/Commando/mainloop.cpp                        $*
 *                                                                                             *
 *                      $Author:: Tom_s                                                        $*
 *                                                                                             *
 *                     $Modtime:: 2/21/02 3:13p                                               $*
 *                                                                                             *
 *                    $Revision:: 77                                                          $*
 *                                                                                             *
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

#include "mainloop.h"
#include "rhi/rhi.h"
#include "rendercapture.h"
#include "language.h"
#include "menutour.h"
#include "optionnotes.h"
#include "init.h"
#include "shutdown.h"
#include "timemgr.h"
#include "input.h"
#include "gamemode.h"
#include "debug.h"
#include "msgloop.h"
#include "wwprofile.h"
#include "cnetwork.h"
#include "miscutil.h"
//#include "gamesettings.h"
#include "WWAudio.h"
#include "devoptions.h"
#include "multihud.h"
#include "gamedata.h"
#include "diagnostics.h"
#include "wwprofile.h"
#include "crandom.h"
#include "dialogmgr.h"
#include "ccamera.h"
#include "pathmgr.h"
#include "networkobjectmgr.h"
#include "WebBrowser.h"
#include "AutoStart.h"
#include "gameinitmgr.h"
#include "servercontrol.h"
#include "ConsoleMode.h"
#include "gamespyadmin.h"
#include "demosupport.h"
#include "GameSpy_QnR.h"
#include "dlgconfigvideotab.h"
#include "dx8wrapper.h"
#include "localtext.h"
#include "widestring.h"
#include "win.h"
#include "wwdialog.h"
#include "directinput.h"


/*
**
*/
bool	RunMainLoop = true;
int		ExitCode = EXIT_SUCCESS;

#ifdef OPENW3D_SDL3
#include <SDL3/SDL.h>
#include "directinput.h"

static void Handle_SDL_Events(){
	SDL_Event event;
    while (SDL_PollEvent(&event)) {
		switch(event.type){
			case SDL_EVENT_KEY_DOWN:
			case SDL_EVENT_KEY_UP:
			DirectInput::SDL3_Key_Pressed(&event.key);
			break;

			case SDL_EVENT_MOUSE_BUTTON_DOWN:
			case SDL_EVENT_MOUSE_BUTTON_UP:
			DirectInput::SDL3_Mouse_Button_Event(&event.button);
			break;

			case SDL_EVENT_MOUSE_MOTION:
			DirectInput::SDL3_Mouse_Motion_Event(&event.motion);
			break;

			case SDL_EVENT_WINDOW_FOCUS_GAINED:
			GameInFocus = true;
			break;
			case SDL_EVENT_WINDOW_FOCUS_LOST:
			GameInFocus = false;
			break;


			default:
			WWDEBUG_SAY(("Unknown SDL event\n"));
		}
	}
}
#endif

void Stop_Main_Loop(int exitCode)
{
	RunMainLoop = false;
	ExitCode = exitCode;
}


/*
** OpenW3D: after a reset of the graphics driver nothing can be drawn any more. Tell the player and quit, instead of
** running on with a frozen picture.
*/
static bool Quit_If_Device_Lost(void)
{
	if (!DX8Wrapper::Is_Device_Lost()) {
		return false;
	}
	if (!RenderCaptureClass::Is_Enabled() || RenderCaptureClass::Is_Playing()) {	// not in unattended runs
		StringClass message;
		WideStringClass text(Local_Text(U_CHAR("The graphics driver was reset. Please start the game again.")));
		text.Convert_To(message);
		::ShowWindow(MainWindow, SW_MINIMIZE);	// the message must not be behind the game
		::Show_Message_Box(MESSAGEBOX_BUTTONS_OK | MESSAGEBOX_SEVERITY_ERROR, message, "Renegade");
	}
	Stop_Main_Loop(EXIT_FAILURE);
	return true;
}

void _Game_Main_Loop_Loop(void)
{
	if (Quit_If_Device_Lost()) {
		return;
	}

	WWPROFILENAMED( "Main Loop", top );

	unsigned int time1 = TIMEGETTIME();

   MenuTour::Begin_Frame();	// tests only
   GameLanguage::Apply_Request();	// OpenW3D: language chosen in the options
   DlgConfigVideoTabClass::Apply_Pending_Resolution();	// OpenW3D: resolution chosen in the options
   OptionNotes::Think();
   Rhi_Reflex_Simulation_Start();	// NVIDIA Reflex: latency sleep before input is read
   TimeManager::Update();

   // OpenW3D: menu mode (any dialog open) for the lock mouse to window option; before input is read.
   DirectInput::Set_Menu_Mode(DialogMgrClass::Get_Dialog_Count() > 0);
   Input::Update();


{	WWPROFILE( "Pathfind Evaluate" );
   if (COMBAT_CAMERA != nullptr) {
		Vector3 camera_pos = COMBAT_CAMERA->Get_Position();
		PathMgrClass::Resolve_Paths( camera_pos );
	}
}

{	WWPROFILE( "Think" );
   GameModeManager::Think();
	GameInitMgrClass::Think();
}

{	WWPROFILE( "Dialog Mgr Update" );
   DialogMgrClass::On_Frame_Update ();
}

{	WWPROFILE( "Network Object Mgr Think" );
   NetworkObjectMgrClass::Think ();
	ServerControl.Service();
}

{	WWPROFILE("GameSpy_QnR");
	GameSpyQnR.Think();
}

	if (cGameSpyAdmin::Is_Gamespy_Game()) {
		WWPROFILE( "cGameSpyAdmin Think" );
		cGameSpyAdmin::Think();
	}

	//
	// If the following assert hits it may indicate that your
	// working directory pathname got cleared in the project settings.
	//
	WWASSERT(GameModeManager::Find("Combat") != nullptr);

	if (!GameModeManager::Find("Combat")->Is_Active()) {
		cNetwork::Update();
	}

	RenderCaptureClass::Think();
	Rhi_Reflex_Simulation_End();

	// Denzil - Embedded browser
#if WEBBROWSER_ENABLED
	if (WebBrowser::IsWebPageDisplayed() == false) {
#else
    {
#endif
		GameModeManager::Render();
	}

	if (AutoRestart.Is_Active()) {
		AutoRestart.Think();
	}

{	WWPROFILE("ConsoleBox");
	ConsoleBox.Think();
}

	DEMO_SECURITY_CHECK;

{	WWPROFILE( "Audio" );
	if (!ConsoleBox.Is_Exclusive()) {
		WWAudioClass::Get_Instance ()->On_Frame_Update (0);
	}
}
	// Give the sound manager a chance to think
  // PROFILE(	"Audio", WWAudioClass::Get_Instance ()->On_Frame_Update (0) );

   Windows_Message_Handler();
#ifdef OPENW3D_SDL3
	Handle_SDL_Events();
#endif

	// Unattended render captures must keep rendering and simulating while in the background.
	if (RenderCaptureClass::Is_Enabled() && !RenderCaptureClass::Is_Playing()) {
		GameInFocus = true;
	}

#ifdef WWDEBUG
   // Sometimes it is useful to be able to artificially lower the frame rate
   Sleep(cDevOptions::DesiredFrameSleepMs.Get());
#endif

#if 0
{	WWPROFILE( "Random" );
	// spin the Random Generator, a little
	int count = FreeRandom.Get_Int( 5 );
	while ( count-- > 0 ) {
		FreeRandom.Get_Int();
	}
}
#endif

   DebugManager::Update();


	/*
	** Sleep for a while if we are hogging the CPU.
	*/
	if (cNetwork::I_Am_Only_Server()) {
		unsigned int time2 = TIMEGETTIME();
		if (time2 >= time1) {

			/*
			** 16 (approx) for 60 fps. (1000/60)
			*/
			unsigned int diff = time2 - time1;
			if (diff < 16) {
				unsigned int sleep_time = 16 - (time2 - time1);
				Sleep(sleep_time);
			}
		}
	}
}

/*
** MAIN GAME LOOP
*/
int Game_Main_Loop(void)
{
	const unsigned int servicetime = 1000; // Time in milliseconds.

	unsigned int time;

	// Only run main loop if the init is succesful!
	if (Game_Init()) {
		while ( RunMainLoop ) {
			_Game_Main_Loop_Loop();
		}

		// IML: Allow a short period to process any outstanding sound effects before shutdown.
		time = TIMEGETTIME();
		while (TIMEGETTIME() - time < servicetime) {
			WWAudioClass::Get_Instance ()->On_Frame_Update (0);
		}

		Game_Shutdown();
	}

	return ExitCode;
}
