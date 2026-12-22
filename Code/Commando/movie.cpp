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
 *                     $Archive:: /Commando/Code/Commando/movie.cpp                           $*
 *                                                                                             *
 *                      $Author:: Tom_s                                                       $*
 *                                                                                             *
 *                     $Modtime:: 2/25/02 11:46a                                              $*
 *                                                                                             *
 *                    $Revision:: 31                                                          $*
 *                                                                                             *
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

#include "movie.h"
#include "BINKMovie.h"
#include "campaign.h"
#include "input.h"
#include "_globals.h"
#include "registry.h"
#include "renegadedialogmgr.h"
#include "wwmemlog.h"
#include "gameinitmgr.h"
#include "WWAudio.h"
#include "specialbuilds.h"
#include "stylemgr.h"
#include "render2dsentence.h"
#include "ffactory.h"
#include "wwfile.h"

enum {
	STARTUP_MOVIE_OFF,
	STARTUP_MOVIE_EA,
	STARTUP_MOVIE_INTRO,
};

int MovieStartupMode = STARTUP_MOVIE_OFF;
bool	IntroMovieSkipAllowed = false;
bool	SkipAllIntroMovies = false;

void	MovieGameModeClass::Init()
{
	WWMEMLOG(MEM_BINK);
	BINKMovie::Init();
	IsPending = false;
	IsPlaying = false;

	RegistryClass registry( APPLICATION_SUB_KEY_NAME_OPTIONS );
	if ( registry.Is_Valid() ) {
		IntroMovieSkipAllowed = registry.Get_Bool( "IntroMovieSkipAllowed", false );
		SkipAllIntroMovies = registry.Get_Bool( "SkipAllIntroMovies", false );
		registry.Set_Bool( "SkipAllIntroMovies", SkipAllIntroMovies );
	}

}

void 	MovieGameModeClass::Shutdown()
{
	BINKMovie::Shutdown();
	IsPending = false;
	IsPlaying = false;
}

/*
** called each time through the main loop
*/
void 	MovieGameModeClass::Think()
{
	WWMEMLOG(MEM_BINK);
	if ( Is_Active() ) {
		BINKMovie::Update();

		if ( IsPending == false && BINKMovie::Is_Complete() ) {
			Movie_Done();
			return;
		}

		if (( MovieStartupMode == STARTUP_MOVIE_INTRO ) &&
			( IntroMovieSkipAllowed == false )) {
			return;
		}

		bool	leave = Input::Get_State(INPUT_FUNCTION_MENU_TOGGLE);
		static bool was_leave = true;
		if ( leave && !was_leave ) {
			was_leave = leave;		// Weird.  Double looping calls
			Movie_Done();
		}
		was_leave = leave;
	}
}

void 	MovieGameModeClass::Render()
{
	WWMEMLOG(MEM_BINK);
	if ( Is_Active() ) {

		if (IsPlaying) {
			if (BINKMovie::Is_Complete () == false) {
				BINKMovie::Render ();
			} else {
				WWAudioClass::Get_Instance ()->Temp_Disable_Audio (false);
				BINKMovie::Stop ();
				IsPlaying = false;
			}
		}
	}
}

bool	MovieGameModeClass::Find_Movie_File( const char * filename, StringClass &found )
{
	if ( filename == nullptr || filename[0] == 0 ) {
		return false;
	}

	//
	//	The file factory already searches the data folder, so a leading "Data\" (as the campaign
	// writes it) would make it look in Data\Data. Try the name as given, without "Data\", and in
	// the Movies folder.
	//
	const char *name_only = filename;
	for ( const char *c = filename; *c != 0; ++c ) {
		if ( *c == '\\' || *c == '/' ) {
			name_only = c + 1;
		}
	}
	const char *no_data = filename;
	if ( ::strnicmp( filename, "data", 4 ) == 0 && ( filename[4] == '\\' || filename[4] == '/' ) ) {
		no_data = filename + 5;
	}

	StringClass candidates[3];
	candidates[0] = filename;
	candidates[1] = no_data;
	candidates[2] = "MOVIES\\";
	candidates[2] += name_only;

	for ( const StringClass &candidate : candidates ) {
		FileClass *file = _TheFileFactory->Get_File( candidate );
		const bool available = ( file != nullptr ) && file->Is_Available();
		if ( file != nullptr ) {
			_TheFileFactory->Return_File( file );
		}
		if ( available ) {
			found = candidate;
			return true;
		}
	}
	return false;
}

void	MovieGameModeClass::Start_Movie( const char * filename )
{
	WWMEMLOG(MEM_BINK);

	//
	//	OpenW3D: play the movie from the game's data. The original asked for the movies CD when it
	// could not find a movie (and, because of the "Data\" prefix above, it never found the mission
	// movies). A movie that is not installed is skipped: nothing plays, so Think() finishes it on
	// the next frame and the campaign or menu continues.
	//
	StringClass path;
	if ( Find_Movie_File( filename, path ) ) {
		Play_Movie( path );
		WWRELEASE_SAY(( "Movie %s: playing %s (%s)\n", filename, path.Peek_Buffer(),
			BINKMovie::Is_Complete() ? "failed to open" : "opened" ));
	} else {
		WWRELEASE_SAY(( "Movie %s not found, skipped\n", filename ));
	}
}

void	MovieGameModeClass::Play_Movie( const char * filename )
{
	WWAudioClass::Get_Instance ()->Temp_Disable_Audio (true);

	FontCharsClass* font = StyleMgrClass::Get_Font(StyleMgrClass::FONT_INGAME_SUBTITLE_TXT);

	BINKMovie::Play( filename, "data/subtitle.ini", font );

	if (font) {
		font->Release_Ref();
	}

	IsPlaying = true;
	return ;
}

void	MovieGameModeClass::Startup_Movies( void )
{
	// Test hook: OPENW3D_PLAY_MOVIE=<name as the campaign writes it> plays that movie at startup, then
	// goes on to the main menu.
	if ( const char *test_movie = ::getenv( "OPENW3D_PLAY_MOVIE" ) ) {
		MovieStartupMode = STARTUP_MOVIE_INTRO;
		Start_Movie( test_movie );
		return;
	}

	if ( SkipAllIntroMovies ) {
		MovieStartupMode = STARTUP_MOVIE_INTRO;
		MovieGameModeClass::Movie_Done();
	} else {
		MovieStartupMode = STARTUP_MOVIE_EA;
		Start_Movie( "MOVIES/EA_WW.BIK" );		// Play WW/EA movie
	}
}

void	MovieGameModeClass::Movie_Done( void )
{
	if (IsPlaying) {
		WWAudioClass::Get_Instance ()->Temp_Disable_Audio (false);
		BINKMovie::Stop ();
		IsPlaying = false;
	}

	if ( MovieStartupMode == STARTUP_MOVIE_EA ) {
		MovieStartupMode = STARTUP_MOVIE_INTRO;
		Start_Movie( "MOVIES/R_INTRO.BIK" );		// Play Renegade intro movie
	} else if ( MovieStartupMode == STARTUP_MOVIE_INTRO ) {
		MovieStartupMode = STARTUP_MOVIE_OFF;
		// Goto main menu

#ifdef MULTIPLAYERDEMO
		RenegadeDialogMgrClass::Goto_Location (RenegadeDialogMgrClass::LOC_SPLASH_IN);
#else
		RenegadeDialogMgrClass::Goto_Location (RenegadeDialogMgrClass::LOC_MAIN_MENU);
#endif //MULTIPLAYERDEMO

		IntroMovieSkipAllowed = true;

		RegistryClass registry( APPLICATION_SUB_KEY_NAME_OPTIONS );
		if ( registry.Is_Valid() ) {
			registry.Set_Bool( "IntroMovieSkipAllowed", true );
		}

		Deactivate();
	} else {
		CampaignManager::Continue();
	}
}
