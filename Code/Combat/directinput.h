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
 *                     $Archive:: /Commando/Code/Combat/directinput.h                         $*
 *                                                                                             *
 *                      $Author:: Patrick                                                     $*
 *                                                                                             *
 *                     $Modtime:: 1/15/02 5:31p                                               $*
 *                                                                                             *
 *                    $Revision:: 11                                                         $*
 *                                                                                             *
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

#ifndef	DIRECTINPUT_H
#define	DIRECTINPUT_H

#ifndef	ALWAYS_H
	#include "always.h"
#endif

#include "vector3.h"
#include "vector2.h"

#include "openw3d_input.h"

typedef enum {
	DIK_SHIFT = 0xF0,
	DIK_CONTROL,
	DIK_ALT,
	DIK_WIN,
} DupeKeys;

/*
**
*/
class	DirectInput {

public:
	typedef enum {
		NUM_KEYBOARD_BUTTONS	= 256,
		NUM_MOUSE_BUTTONS		= 3,
		NUM_JOYSTICK_BUTTONS	= 2
	} ButtonCounts;

	typedef enum {
		MOUSE_X_AXIS,
		MOUSE_Y_AXIS,
		MOUSE_Z_AXIS,
		NUM_MOUSE_AXIS,
	} MouseAxis;

	typedef enum {
		JOYSTICK_X_AXIS,
		JOYSTICK_Y_AXIS,
	} JoystickAxis;

	typedef enum {
		DI_BUTTON_HELD = 1,
		DI_BUTTON_HIT = 2,
		DI_BUTTON_RELEASED = 4
	} ButtonStateBitMask;

	/*
	** Buttons include all keyboard keys, plus the buttons
	** on the mouse and joysticks
	*/
	enum {
		BUTTON_KEYBOARD_FIRST	= 0,
		BUTTON_MOUSE_FIRST		= 256,
		BUTTON_MOUSE_LEFT			= BUTTON_MOUSE_FIRST,
		BUTTON_MOUSE_RIGHT,
		BUTTON_MOUSE_CENTER,
		BUTTON_JOYSTICK_FIRST,
		BUTTON_JOYSTICK_A			= BUTTON_JOYSTICK_FIRST,
		BUTTON_JOYSTICK_B,
		BUTTON_MAX
		//NUM_BUTTONS,
	};

	/*
	**
	*/
	static void Init( void );
	static void Shutdown( void );
	static void Read( void );
	static void Flush( void );

	static void Acquire(void);
	// Passive: automated test runs; never grab the mouse or move the cursor (the user keeps using the desktop).
	static void Set_Passive(bool onoff)	{ Passive = onoff; }
	static bool Is_Passive(void)			{ return Passive; }
	static void Unacquire(void);

	// Raw mouse: read the mouse from WM_INPUT (foreground only, no RIDEV_INPUTSINK) instead of the
	// DirectInput mouse device. Default off; env OPENW3D_RAW_MOUSE=0/1 overrides. Takes effect at
	// Init. Never used in passive mode. The main window procedure must forward WM_INPUT to
	// Process_Raw_Input (lparam is the HRAWINPUT).
	static void Set_Raw_Mouse(bool onoff)	{ RawMouseWanted = onoff; }
	static bool Is_Raw_Mouse(void)			{ return RawMouse; }
	static void Process_Raw_Input(void *hrawinput);

	// OpenW3D: lock mouse to window (user option, default on = original behaviour). When off, the
	// cursor is not captured while a menu is open (Set_Menu_Mode, called once per frame by the main
	// loop): it can leave the window and the menu cursor follows the OS cursor. Gameplay (no menu)
	// always captures the mouse. Both take effect at the next Read. Never used in passive mode.
	static void Set_Mouse_Lock(bool onoff);
	static bool Is_Mouse_Lock(void)			{ return MouseLock; }
	static void Set_Menu_Mode(bool onoff);
	static bool Is_Menu_Mode(void)			{ return MenuMode; }

	/*
	**
	*/
	static	int	Get_Keyboard_Button(	int button )	{	return DIKeyboardButtons[ button & 0xFF ]; }
	static	int	Get_Mouse_Button(	int button )		{	return DIMouseButtons[ button & 0xFF ]; }
	static	int	Get_Joystick_Button(	int button )	{	return DIJoystickButtons[ button & 0xFF ]; }
	static	int	Get_Mouse_Axis( MouseAxis axis )		{	return DIMouseAxis[axis]; }

	/*
	**
	*/
	static	void	Eat_Mouse_Held_States (void);

	// Still non-buffered
	static	int	Get_Joystick_Axis_State( JoystickAxis axis );

	//
	//	Cursor support
	//
	static void		Reset_Cursor_Pos (const Vector2 &pos)	{ CursorPos.X = pos.X; CursorPos.Y = pos.Y; }
	static void		Get_Cursor_Pos (Vector3 *pos)				{ *pos = CursorPos; }

	//
	//	Button support
	//
	static char		Get_Button_Value (int button_id);

	//
	//	Return the DIK ID of the last keyboard key pressed
	//
	static int		Get_Last_Key_Pressed (void)	{ return LastKeyPressed; }

#if defined(OPENW3D_SDL3)
	static void SDL3_Key_Pressed(SDL_KeyboardEvent* evt);
	static void SDL3_Mouse_Motion_Event(SDL_MouseMotionEvent* evt);
	static void SDL3_Mouse_Button_Event(SDL_MouseButtonEvent* evt);
#endif

private:

	//
	//	Internal methods
	//
	static void		Update_Double_Clicks (void);

	//
	//	Private member data
	//
	static	char						DIKeyboardButtons[NUM_KEYBOARD_BUTTONS];
	static	char						DIMouseButtons[NUM_MOUSE_BUTTONS];
	static	int						DIMouseAxis[NUM_MOUSE_AXIS];
	static	char						DIJoystickButtons[NUM_MOUSE_BUTTONS];
	static	float						ButtonLastHitTime[NUM_KEYBOARD_BUTTONS];

	static	Vector3					CursorPos;
	static	bool						EatMouseHeld;

	static	void *					DirectInputLibrary;

	static	int						LastKeyPressed;

	static bool Captured;
	static bool Passive;
	static bool RawMouseWanted;
	static bool RawMouse;
	static bool MouseLock;		// OpenW3D: lock mouse to window option
	static bool MenuMode;		// OpenW3D: at least one menu dialog is open

	static	void ReadKeyboard( void );
	static	void ReadMouse( void );
	static	void ReadRawMouse( void );
	static	void Clip_Raw_Cursor( bool clip );
	static	void Update_Free_Cursor( void );		// OpenW3D: enter/leave the unlocked menu cursor
	static	void Leave_Free_Cursor( bool keep_continuous );
	static	void Read_Free_Cursor( void );
	static	void ReadJoystick( void );

};

///////////////////////////////////////////////////////////
//	Get_Button_Value
///////////////////////////////////////////////////////////
inline char
DirectInput::Get_Button_Value (int button_id)
{
	char retval = 0;

	if (button_id < BUTTON_MOUSE_FIRST) {
		retval = DIKeyboardButtons[button_id];
	} else if (button_id < BUTTON_JOYSTICK_FIRST) {
		retval = DIMouseButtons[button_id - BUTTON_MOUSE_FIRST];
	} else if (button_id < BUTTON_MAX) {
		retval = DIJoystickButtons[button_id - BUTTON_JOYSTICK_FIRST];
	}

	return retval;
}

#endif
