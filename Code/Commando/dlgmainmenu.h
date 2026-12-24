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
 ***              C O N F I D E N T I A L  ---  W E S T W O O D  S T U D I O S               ***
 ***********************************************************************************************
 *                                                                                             *
 *                 Project Name : Combat																		  *
 *                                                                                             *
 *                     $Archive:: /Commando/Code/Commando/dlgmainmenu.h         $*
 *                                                                                             *
 *                       Author:: Patrick Smith                                                *
 *                                                                                             *
 *                     $Modtime:: 12/06/01 4:20p                                              $*
 *                                                                                             *
 *                    $Revision:: 6                                                           $*
 *                                                                                             *
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

#if defined(_MSC_VER)
#pragma once
#endif

#ifndef __DLG_MAIN_MENU_H
#define __DLG_MAIN_MENU_H


#include "menudialog.h"


////////////////////////////////////////////////////////////////
//	Forward declarations
////////////////////////////////////////////////////////////////
class RenderObjClass;


////////////////////////////////////////////////////////////////
//
//	MainMenuDialogClass
//
////////////////////////////////////////////////////////////////
class MainMenuDialogClass : public MenuDialogClass
{
public:

	////////////////////////////////////////////////////////////////
	//	Public constructors/destructors
	////////////////////////////////////////////////////////////////
	MainMenuDialogClass (void);
	~MainMenuDialogClass (void);

	////////////////////////////////////////////////////////////////
	//	Public methods
	////////////////////////////////////////////////////////////////

	//
	//	Notifications
	//
	void			On_Command (int ctrl_id, int mesage_id, unsigned int param) override;

	//
	//	Transition support
	//
	DialogTransitionClass *	Get_Transition_In (DialogBaseClass *prev_dlg) override;
	DialogTransitionClass *	Get_Transition_Out (DialogBaseClass *next_dlg) override;

	//
	//	Singleton access
	//
	static void							Display (void);
	static MainMenuDialogClass *	Get_Instance (void)	{ return _TheInstance; }

	//	Most recently constructed main menu that still exists (nullptr if none).
	//	Note: _TheInstance above is never assigned (as in the original code), so Display()
	//	always creates a new menu; this pointer is tracked separately to keep that behavior.
	static MainMenuDialogClass *	Get_Current (void)	{ return _CurrentInstance; }

	//
	//	OpenW3D: true while the main menu is re-created below other menus: no transition then. It would never
	// come to the front to finish, and its logo and text bars would stay in the picture behind them.
	//
	static void							Set_Underneath (bool onoff)	{ Underneath = onoff; }

	//
	//	Starts a Multiplayer Practice (skirmish) game on the given map (e.g. "C&C_Field.mix").
	//	Used by the menu button and by the render capture harness.
	//
	void			Start_Practice_Map (const StringClass &mapname);

protected:

	////////////////////////////////////////////////////////////////
	//	Protected methods
	////////////////////////////////////////////////////////////////
	void			On_Init_Dialog (void) override;
	void			On_Menu_Activate (bool onoff) override;
	void			Update_Version_Number (void);
	StringClass	Choose_Skirmish_Map (void);

private:

	////////////////////////////////////////////////////////////////
	//	Private member data
	////////////////////////////////////////////////////////////////
	RenderObjClass *	LogoModel;
	RenderObjClass *	TitleTransModel;
	RenderObjClass *	GizmoModel;
	bool					IsStartingPractice;

	static bool			Animated;
	static bool			Underneath;

	static MainMenuDialogClass *	_TheInstance;
	static MainMenuDialogClass *	_CurrentInstance;
};


#endif //__DLG_MAIN_MENU_H
