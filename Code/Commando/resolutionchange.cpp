/*
** Command & Conquer Renegade(tm)
** Copyright 2026 OpenW3D Contributors.
**
** This program is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 3 of the License, or
** (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

// OpenW3D: live resolution change support (see resolutionchange.h).

#include "resolutionchange.h"
#include "stylemgr.h"
#include "hud.h"
#include "radar.h"
#include "combat.h"
#include "messagewindow.h"
#include "objectives.h"
#include "radiocommanddisplay.h"
#include "textdisplay.h"
#include "multihud.h"
#include "gamedata.h"
#include "playermanager.h"
#include "teammanager.h"
#include "dialogmgr.h"
#include "menudialog.h"
#include "renegadedialog.h"
#include "dlgmainmenu.h"
#include "dlgevaencyclopedia.h"
#include "dlgcncreference.h"
#include "dialogtests.h"
#include "dlgtechoptions.h"


////////////////////////////////////////////////////////////////
//
//	HUD_Scale_Changed
//
////////////////////////////////////////////////////////////////
void
HUD_Scale_Changed (void)
{
	HUDClass::Update_Screen_Size ();
	RadarManager::Update_Screen_Size ();
	cPlayerManager::Update_Screen_Size ();
	cTeamManager::Update_Screen_Size ();
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Screen_Resolution_Changed
//
////////////////////////////////////////////////////////////////
void
Screen_Resolution_Changed (void)
{
	//
	//	UI fonts and scale first: everything below re-assigns its fonts from here
	//
	StyleMgrClass::Update_Screen_Size ();

	//
	//	In-game HUD
	//
	HUD_Scale_Changed ();

	//
	//	Text windows
	//
	if (CombatManager::Get_Message_Window () != nullptr) {
		CombatManager::Get_Message_Window ()->Update_Screen_Size ();
	}
	ObjectiveManager::Update_Viewer_Screen_Size ();
	RadioCommandDisplayClass::Update_Screen_Size ();

	if (TextDisplayGameModeClass::Get_Instance () != nullptr) {
		TextDisplayGameModeClass::Get_Instance ()->Update_Screen_Size ();
	}

	//
	//	Multiplayer HUD and lists
	//
	MultiHUDClass::Update_Screen_Size ();
	cGameData::Update_Screen_Size ();
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Screen_Resolution_Reopen_Menus
//
////////////////////////////////////////////////////////////////
bool
Screen_Resolution_Reopen_Menus (void)
{
	if (DialogMgrClass::Get_Dialog_Count () == 0) {
		return false;
	}

	//
	//	Find the menu the options were opened from
	//
	DialogBaseClass *main_menu	= DialogMgrClass::Find_Dialog ((int)RenegadeDialogID::IDD_MENU_MAIN);
	DialogBaseClass *eva_menu	= DialogMgrClass::Find_Dialog ((int)RenegadeDialogID::IDD_MENU_EVA_ENCYCLOPEDIA);
	DialogBaseClass *cnc_menu	= DialogMgrClass::Find_Dialog ((int)RenegadeDialogID::IDD_MENU_CNC_REFERENCE);
	int root_count = (main_menu != nullptr ? 1 : 0) + (eva_menu != nullptr ? 1 : 0) + (cnc_menu != nullptr ? 1 : 0);
	if (root_count != 1) {
		return false;
	}

	bool has_options	= (DialogMgrClass::Find_Dialog ((int)RenegadeDialogID::IDD_MENU_OPTIONS) != nullptr);
	bool has_tech		= (DialogMgrClass::Find_Dialog ((int)RenegadeDialogID::IDD_OPTIONS_TECH) != nullptr);

	//
	//	Only rebuild when the open menus are exactly the ones we know how to re-create
	//
	int known_count = 1 + (has_options ? 1 : 0) + (has_tech ? 1 : 0);
	if (MenuDialogClass::Get_Menu_Count () != known_count) {
		return false;
	}

	//
	//	Close them all. Every open menu is one of ours (checked above), so this only takes
	// popups and tab pages with it; unlike ending them one by one, flushing plays no
	// "back" sounds and also drops any menu transition that refers to them.
	//
	DialogMgrClass::Flush_Dialogs ();

	//
	//	Re-create it, laid out for the new screen size
	//
	if (main_menu != nullptr) {
		MainMenuDialogClass::Set_Underneath (has_options || has_tech);
		MainMenuDialogClass::Display ();
	} else if (eva_menu != nullptr) {
		START_DIALOG (EVAEncyclopediaMenuClass);
	} else {
		START_DIALOG (CnCReferenceMenuClass);
	}

	if (has_options) {
		START_DIALOG (OptionsMenuClass);
	}
	MainMenuDialogClass::Set_Underneath (false);

	if (has_tech) {
		START_DIALOG (TechOptionsMenuClass);
	}

	return true;
}
