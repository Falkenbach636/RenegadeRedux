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
 *                     $Archive:: /Commando/Code/Combat/directinput.cpp                       $*
 *                                                                                             *
 *                      $Author:: Patrick                                                     $*
 *                                                                                             *
 *                     $Modtime:: 1/15/02 5:32p                                               $*
 *                                                                                             *
 *                    $Revision:: 25                                                         $*
 *                                                                                             *
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

#include "directinput.h"
#include "win.h"
#include "debug.h"
#include "timemgr.h"

#include <dinput.h>
#include <stdlib.h>

/*
**
*/
LPDIRECTINPUT			DIObject				= nullptr;
LPDIRECTINPUTDEVICE	DIKeyboardDevice		= nullptr;
LPDIRECTINPUTDEVICE	DIMouseDevice			= nullptr;
LPDIRECTINPUTDEVICE2	DIJoystickDevice		= nullptr;

DIJOYSTATE				DIJoystickState;

// This warning is a result of the old dinput header we use so just disable it.
#pragma warning(disable: 4644)

int PASCAL	InitJoystick(LPCDIDEVICEINSTANCE pdinst, LPVOID pvRef);

char						DirectInput::DIKeyboardButtons[NUM_KEYBOARD_BUTTONS];
char						DirectInput::DIMouseButtons[NUM_MOUSE_BUTTONS];
int						DirectInput::DIMouseAxis[NUM_MOUSE_AXIS];
char						DirectInput::DIJoystickButtons[NUM_MOUSE_BUTTONS];
float						DirectInput::ButtonLastHitTime[NUM_KEYBOARD_BUTTONS];
Vector3					DirectInput::CursorPos (0, 0, 0);
bool						DirectInput::EatMouseHeld = false;
bool						DirectInput::Captured = false;
bool						DirectInput::Passive = false;
bool						DirectInput::RawMouseWanted = false;
bool						DirectInput::RawMouse = false;
bool						DirectInput::MouseLock = true;
bool						DirectInput::MenuMode = false;
void *				DirectInput::DirectInputLibrary = nullptr;
int						DirectInput::LastKeyPressed = 0;

// Temp State Table (only for joystick currently)
char	Button_State_Table[4] = {	0,
								DirectInput::DI_BUTTON_HIT | DirectInput::DI_BUTTON_HELD,
								DirectInput::DI_BUTTON_RELEASED,
								DirectInput::DI_BUTTON_HELD };


// Buffered input
#define					DI_KEYBOARD_BUFFER_SIZE			20
// Every X, Y, wheel and button change is a separate entry, so 20 overflowed (dropping movement)
// with a 1000 Hz+ mouse at ordinary frame rates. Read back in batches of DI_MOUSE_READ_BATCH.
#define					DI_MOUSE_BUFFER_SIZE				1024
#define					DI_MOUSE_READ_BATCH				64

// Raw mouse (WM_INPUT) state: filled by Process_Raw_Input, consumed once per frame by ReadRawMouse.
static int				RawAxis[DirectInput::NUM_MOUSE_AXIS];
static char				RawButtonEvents[DirectInput::NUM_MOUSE_BUTTONS];
static bool				RawButtonHeld[DirectInput::NUM_MOUSE_BUTTONS];
static bool				RawHaveAbsolute = false;
static LONG				RawLastAbsolute[2];
static bool				RawCursorHidden = false;

// OpenW3D: unlocked menu cursor (lock mouse to window off, menu open). The cursor is not confined
// and CursorPos follows the OS cursor. The DirectInput mouse is non-exclusive in this state, so the
// OS cursor is hidden over our window with ShowCursor (FreeCursorHidden balances that count; the
// raw path keeps using RawCursorHidden).
static bool				FreeCursor = false;
static bool				FreeCursorHidden = false;
static bool				FreeCursorFailed = false;

int PASCAL DirectInputInitJoystick(LPCDIDEVICEINSTANCE pdinst, LPVOID pvRef);

#define	MINIMUM_DIRECTINPUT_VERSION		0x300

// Button bits
#define		BUTTON_BIT_DOUBLE				8
#define		BUTTON_DOUBLE_THRESHHOLD	0.25f


typedef HRESULT (WINAPI *DirectInput8CreateType) (HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter);
DirectInput8CreateType DirectInput8CreatePtr = nullptr;


/*
**
*/
void DirectInput::Init( void )
{
	WWDEBUG_SAY(("DirectInput: Init\n"));

	HRESULT        hr;

	WWASSERT(DirectInputLibrary == nullptr);
	DirectInputLibrary = LoadLibraryA("DINPUT8.DLL");

	if (DirectInputLibrary != nullptr) {
		DirectInput8CreatePtr = (DirectInput8CreateType) GetProcAddress((HINSTANCE)DirectInputLibrary, "DirectInput8Create");

		if (DirectInput8CreatePtr) {

			// Create the DirectInput Object
			hr = DirectInput8CreatePtr( ProgramInstance, DIRECTINPUT_VERSION, IID_IDirectInput8, (void**)&DIObject, nullptr);
			if FAILED(hr)
			{
				Debug_Say(( "DirectInput %x not available, trying version %x\n", DIRECTINPUT_VERSION/0x100, MINIMUM_DIRECTINPUT_VERSION/0x100 ));
				hr = DirectInput8CreatePtr( ProgramInstance, MINIMUM_DIRECTINPUT_VERSION, IID_IDirectInput8, (void**)&DIObject, nullptr);
				if FAILED(hr)
				{
					Debug_Say(( "DirectInput %x not available\n", MINIMUM_DIRECTINPUT_VERSION ));
					FreeLibrary((HINSTANCE)DirectInputLibrary);
					DirectInputLibrary = nullptr;
					return;
				}
			}
		}
	}
//	Debug_Say(( "DirectInput object Created\n" ));

	// Create the Keyboard Object
	hr = DIObject->CreateDevice( GUID_SysKeyboard , &DIKeyboardDevice, nullptr);
	WWASSERT( !FAILED(hr) );

	if ( DIKeyboardDevice != nullptr ) {

		// Set the keyboard's data format
		hr = DIKeyboardDevice->SetDataFormat(&c_dfDIKeyboard);
		WWASSERT( !FAILED(hr) );

		// Set the keyboard's cooperative level
		// First we try for "exclusive" access (mainly so debugging works well) if that fails
		// then we'll take non-exclusive access.
#if 0
		hr = DIKeyboardDevice->SetCooperativeLevel( MainWindow,DISCL_FOREGROUND | DISCL_EXCLUSIVE);
		if (FAILED(hr)) {
			DIKeyboardDevice->SetCooperativeLevel( MainWindow, DISCL_FOREGROUND | DISCL_NONEXCLUSIVE);
		}
#else
			DIKeyboardDevice->SetCooperativeLevel( MainWindow, DISCL_FOREGROUND | DISCL_NONEXCLUSIVE);
#endif

		// Set Keyboard Buffer Size
		DIPROPDWORD dipdw;
		dipdw.diph.dwSize       = sizeof(dipdw);
		dipdw.diph.dwHeaderSize = sizeof(dipdw.diph);
		dipdw.diph.dwObj        = 0;
		dipdw.diph.dwHow        = DIPH_DEVICE;
		dipdw.dwData            = DI_KEYBOARD_BUFFER_SIZE;
		hr = DIKeyboardDevice->SetProperty(DIPROP_BUFFERSIZE, &dipdw.diph);
		WWASSERT( !FAILED(hr) );

		// Aquire the keyboard
		hr = DIKeyboardDevice->Acquire();
		if ( FAILED(hr) ) {
			Debug_Say(( "DirectInput Keyboard Failed to Aquire\n" ));
#ifdef WWDEBUG
			if (hr == DIERR_INVALIDPARAM) WWDEBUG_SAY(("DIERR_INVALIDPARAM\n"));
			if (hr == DIERR_NOTINITIALIZED) WWDEBUG_SAY(("DIERR_NOTINITIALIZED\n"));
			if (hr == DIERR_OTHERAPPHASPRIO) WWDEBUG_SAY(("DIERR_OTHERAPPHASPRIO\n"));
#endif
		}

//		Debug_Say(( "DirectInput Keyboard Ready\n" ));
	}

	// Raw mouse replaces the DirectInput mouse device (DirectInput itself reads WM_INPUT and a
	// process gets only one raw mouse registration, so both cannot be used at once).
	const char *raw_env = getenv("OPENW3D_RAW_MOUSE");
	if ( raw_env != nullptr ) {
		RawMouseWanted = (atoi(raw_env) != 0);
	}
	RawMouse = false;
	if ( RawMouseWanted && !Passive ) {
		RAWINPUTDEVICE rid;
		rid.usUsagePage	= 0x01;		// generic desktop
		rid.usUsage			= 0x02;		// mouse
		rid.dwFlags			= 0;			// foreground only (no RIDEV_INPUTSINK), legacy messages kept
		rid.hwndTarget		= MainWindow;
		RawMouse = RegisterRawInputDevices( &rid, 1, sizeof(rid) ) != FALSE;
		Debug_Say(( "DirectInput: raw mouse %s\n", RawMouse ? "enabled" : "registration FAILED, using DirectInput" ));
	}

	// Create the Mouse Object
	if ( !RawMouse ) {
		hr = DIObject->CreateDevice( GUID_SysMouse, &DIMouseDevice, nullptr );
		WWASSERT( !FAILED(hr) );
	}

	if ( DIMouseDevice != nullptr ) {

		// Set the mouse's data format
		hr = DIMouseDevice->SetDataFormat(&c_dfDIMouse);
		WWASSERT( !FAILED(hr) );

		/**/
		// Set the mouse's cooperative level
		hr = DIMouseDevice->SetCooperativeLevel( MainWindow,
						Passive ? (DISCL_NONEXCLUSIVE | DISCL_BACKGROUND) : (DISCL_EXCLUSIVE | DISCL_FOREGROUND));
		WWASSERT( !FAILED(hr) );
		/**/

		// Set Mouse Buffer Size
		DIPROPDWORD dipdw;
		dipdw.diph.dwSize       = sizeof(dipdw);
		dipdw.diph.dwHeaderSize = sizeof(dipdw.diph);
		dipdw.diph.dwObj        = 0;
		dipdw.diph.dwHow        = DIPH_DEVICE;
		dipdw.dwData            = DI_MOUSE_BUFFER_SIZE;
		hr = DIMouseDevice->SetProperty(DIPROP_BUFFERSIZE, &dipdw.diph);
		WWASSERT( !FAILED(hr) );

		// Aquire the mouse
		hr = DIMouseDevice->Acquire();
		if ( FAILED(hr) ) {
			Debug_Say(( "DirectInput Mouse Failed to Aquire\n" ));
			if (hr == DIERR_INVALIDPARAM) {
				WWDEBUG_SAY(("DIERR_INVALIDPARAM\n"));
			}
			if (hr == DIERR_NOTINITIALIZED) {
				WWDEBUG_SAY(("DIERR_NOTINITIALIZED\n"));
			}
			if (hr == DIERR_OTHERAPPHASPRIO) {
				WWDEBUG_SAY(("DIERR_OTHERAPPHASPRIO\n"));
			}
		}

//		Debug_Say(( "DirectInput Mouse Ready\n" ));
	}

	// Enumerate the Joysticks
	DIObject->EnumDevices(DI8DEVCLASS_GAMECTRL, InitJoystick, DIObject, DIEDFL_ATTACHEDONLY );

	if ( DIJoystickDevice != nullptr ) {

		// Set the joystick's data format
		hr = DIJoystickDevice->SetDataFormat( &c_dfDIJoystick );
		WWASSERT( !FAILED(hr) );

		// Set the joystick's cooperative level
		hr = DIJoystickDevice->SetCooperativeLevel( MainWindow, DISCL_NONEXCLUSIVE | DISCL_FOREGROUND);
		WWASSERT( !FAILED(hr) );

		DIPROPRANGE diprg;
		diprg.diph.dwSize       = sizeof(diprg);
		diprg.diph.dwHeaderSize = sizeof(diprg.diph);

		// Set X Range
		diprg.diph.dwObj        = DIJOFS_X;
		diprg.diph.dwHow        = DIPH_BYOFFSET;
		diprg.lMin              = -1000;
 		diprg.lMax              = +1000;
		hr = DIJoystickDevice->SetProperty(DIPROP_RANGE, &diprg.diph);
		WWASSERT( !FAILED(hr) );

		// Set Y Range
		diprg.diph.dwObj        = DIJOFS_Y;
		hr = DIJoystickDevice->SetProperty(DIPROP_RANGE, &diprg.diph);
		WWASSERT( !FAILED(hr) );

		DIPROPDWORD dipdw;
		dipdw.diph.dwSize       = sizeof(dipdw);
		dipdw.diph.dwHeaderSize = sizeof(dipdw.diph);

	   // set X axis dead zone to 20% (to avoid accidental turning)
		dipdw.diph.dwObj        = DIJOFS_X;
		dipdw.diph.dwHow        = DIPH_BYOFFSET;
		dipdw.dwData            = 200;
		hr = DIJoystickDevice->SetProperty(DIPROP_DEADZONE, &dipdw.diph);
		WWASSERT( !FAILED(hr) );

	   // set Y axis dead zone to 20% (to avoid accidental turning)
		dipdw.diph.dwObj        = DIJOFS_Y;
		hr = DIJoystickDevice->SetProperty(DIPROP_DEADZONE, &dipdw.diph);
		WWASSERT( !FAILED(hr) );

		// Aquire the mouse
		hr = DIJoystickDevice->Acquire();
		if ( FAILED(hr) ) {
			Debug_Say(( "DirectInput Joystick Failed to Aquire\n" ));
		}
	}

	Captured = true;

	Flush();

	//
	//	Reset the double-click array entries
	//
	for ( int index = 0; index < NUM_KEYBOARD_BUTTONS; index++ ) {
		ButtonLastHitTime[index] = 1000;
	}

	return ;
}

/*
**
*/
void DirectInput::Shutdown( void )
{
	WWDEBUG_SAY(("DirectInput: Shutdown\n"));

	Leave_Free_Cursor( false );	// OpenW3D: restore the cursor show count

	if ( DIKeyboardDevice ) {
		DIKeyboardDevice->Unacquire();
		DIKeyboardDevice->Release();
		DIKeyboardDevice = nullptr;
	}

	if ( DIMouseDevice ) {
		DIMouseDevice->Unacquire();
		DIMouseDevice->Release();
		DIMouseDevice = nullptr;
	}

	if ( RawMouse ) {
		Clip_Raw_Cursor( false );
		RAWINPUTDEVICE rid;
		rid.usUsagePage	= 0x01;
		rid.usUsage			= 0x02;
		rid.dwFlags			= RIDEV_REMOVE;
		rid.hwndTarget		= nullptr;
		RegisterRawInputDevices( &rid, 1, sizeof(rid) );
		RawMouse = false;
	}

	if ( DIJoystickDevice ) {
		DIJoystickDevice->Unacquire();
		DIJoystickDevice->Release();
		DIJoystickDevice = nullptr;
	}

	if ( DIObject ) {
		DIObject->Release();
		DIObject = nullptr;
		if (DirectInputLibrary) {
			FreeLibrary((HINSTANCE)DirectInputLibrary);
		}
	}
}

/*
**
*/
void DirectInput::Flush( void )
{
	memset( DIKeyboardButtons, 0, sizeof(DIKeyboardButtons) );
	memset( DIMouseButtons, 0, sizeof(DIMouseButtons) );
	memset( DIMouseAxis, 0, sizeof(DIMouseAxis) );
	memset( DIJoystickButtons, 0, sizeof(DIJoystickButtons) );

	memset( RawAxis, 0, sizeof(RawAxis) );
	memset( RawButtonEvents, 0, sizeof(RawButtonEvents) );
	memset( RawButtonHeld, 0, sizeof(RawButtonHeld) );
	RawHaveAbsolute = false;
}


/*
** Acquire access to input devices
*/
void DirectInput::Acquire(void)
{
//	WWDEBUG_SAY(("DirectInput: Acquire\n"));

	if (Captured == false) {
		Flush();

		if (DIKeyboardDevice) {
			DIKeyboardDevice->Acquire();
		}

		POINT cursorPos;
		GetCursorPos(&cursorPos);
		ScreenToClient(MainWindow, &cursorPos);

		CursorPos.X = (float)cursorPos.x;
		CursorPos.Y = (float)cursorPos.y;

		if (DIMouseDevice) {
			DIMouseDevice->Acquire();
		}

		Captured = true;
	}
}


/*
** Release accesss to input devices.
*/
void DirectInput::Unacquire(void)
{
//	WWDEBUG_SAY(("DirectInput: Unacquire\n"));

	if (Captured) {
		if (DIMouseDevice) {
			DIMouseDevice->Unacquire();
		}

		if (RawMouse) {
			Clip_Raw_Cursor(false);
		}

		// OpenW3D: an unlocked menu cursor already is the OS cursor; don't warp it back.
		const bool was_free = FreeCursor;
		Leave_Free_Cursor(false);

		if (DIKeyboardDevice) {
			DIKeyboardDevice->Unacquire();
		}

		POINT cursorPos;
		cursorPos.x = (LONG)CursorPos.X;
		cursorPos.y = (LONG)CursorPos.Y;
		ClientToScreen(MainWindow, &cursorPos);
		if (!Passive && !was_free) {
			SetCursorPos(cursorPos.x, cursorPos.y);
		}

		Captured = false;
	}
}


/*
**
*/
int PASCAL InitJoystick(LPCDIDEVICEINSTANCE pdinst, LPVOID pvRef)
{
   LPDIRECTINPUT pdi = (LPDIRECTINPUT)pvRef;

	if ( DIJoystickDevice == nullptr ) {

		LPDIRECTINPUTDEVICE temp;
		HRESULT hr;
		hr = pdi->CreateDevice(pdinst->guidInstance, &temp, nullptr);

		if ( !FAILED(hr)) {
			hr = temp->QueryInterface(IID_IDirectInputDevice2,
                                    (LPVOID *)&DIJoystickDevice);
			IDirectInputDevice_Release(temp);
		}
		if ( FAILED(hr) ) {
			Debug_Say(( "Failed to Create Joystick\n" ));
		} else {
			return DIENUM_STOP;		// we got one
		}
	}

	return DIENUM_CONTINUE;
}


/*
**
*/
void DirectInput::ReadKeyboard( void )
{
	if ( DIKeyboardDevice == nullptr ) return;

	for (int i = 0; i < sizeof( DIKeyboardButtons ); i++ ) {
		DIKeyboardButtons[i] &= DI_BUTTON_HELD;	// make off all but the STATE
	}

	DWORD buffer_size = 1;
	DIDEVICEOBJECTDATA	input_buffer;

	bool done = false;
	while( !done ) {
		// Jani: Try to acquire first (Acquire doesn't increase ref count).
		HRESULT hr = DIKeyboardDevice->Acquire();
		if ( FAILED( hr) ) {
			return;
		}

		hr = DIKeyboardDevice->GetDeviceData(
			sizeof(DIDEVICEOBJECTDATA), &input_buffer, &buffer_size, 0 );

		if FAILED(hr) {

			if ( (hr == DIERR_INPUTLOST) || (hr == DIERR_NOTACQUIRED) ) {

				if (hr == DIERR_INPUTLOST) {
					Debug_Say(( "DirectInput keyboard lost\n" ));
				}

				// Try to re-aquire
				hr = DIKeyboardDevice->Acquire();
				if ( FAILED( hr) ) {
	//				Debug_Say(( "DirectInput keyboard not re-aquired\n" ));
					return;
				}
				Debug_Say(( "DirectInput keyboard re-aquired\n" ));
				continue;

			} else {
				Debug_Say(( "DirectInput GetDeviceState FAILED 0x%lx\n", hr ));
				return;
			}
		}

		if ( buffer_size == 0 ) {
			done = true;
		} else {
			WWASSERT( !(input_buffer.dwOfs & 0x0FF00) );

			if ( input_buffer.dwData & 0x80 ) {
				DIKeyboardButtons[ input_buffer.dwOfs ] |= DI_BUTTON_HIT;
				DIKeyboardButtons[ input_buffer.dwOfs ] |= DI_BUTTON_HELD;
				LastKeyPressed = input_buffer.dwOfs;
			} else {
				DIKeyboardButtons[ input_buffer.dwOfs ] |= DI_BUTTON_RELEASED;
				DIKeyboardButtons[ input_buffer.dwOfs ] &= ~DI_BUTTON_HELD;
			}
		}
	}

	// Set Dupe Keys
	DIKeyboardButtons[ DIK_CONTROL ]	= DIKeyboardButtons[ DIK_LCONTROL ]	| DIKeyboardButtons[ DIK_RCONTROL ] ;
	DIKeyboardButtons[ DIK_SHIFT ]	= DIKeyboardButtons[ DIK_LSHIFT ]	| DIKeyboardButtons[ DIK_RSHIFT ] ;
	DIKeyboardButtons[ DIK_ALT ]		= DIKeyboardButtons[ DIK_LALT ]		| DIKeyboardButtons[ DIK_RALT ];
	DIKeyboardButtons[ DIK_WIN ]		= DIKeyboardButtons[ DIK_LWIN ]		| DIKeyboardButtons[ DIK_RWIN ];

#if 0
retry_keyboard:
	HRESULT  hr = DIKeyboardDevice->GetDeviceState(sizeof(DIKeyboardState),(LPVOID)&DIKeyboardState);
	if FAILED(hr) {

		if ( (hr == DIERR_INPUTLOST) || (hr == DIERR_NOTACQUIRED) ) {

			if (hr == DIERR_INPUTLOST) {
				Debug_Say(( "DirectInput keyboard lost\n" ));
			}

			// Try to re-aquire
			hr = DIKeyboardDevice->Acquire();
			if ( FAILED( hr) ) {
//				Debug_Say(( "DirectInput keyboard not re-aquired\n" ));
				return;
			}
			Debug_Say(( "DirectInput keyboard re-aquired\n" ));
			goto	retry_keyboard;
		} else {
			Debug_Say(( "DirectInput GetDeviceState FAILED %x\n", hr ));
			return;
		}
	}

	// Set Dupe Keys
	DIKeyboardState[ DIK_CONTROL ]	= DIKeyboardState[ DIK_LCONTROL ]	| DIKeyboardState[ DIK_RCONTROL ] ;
	DIKeyboardState[ DIK_SHIFT ]		= DIKeyboardState[ DIK_LSHIFT ]		| DIKeyboardState[ DIK_RSHIFT ] ;
	DIKeyboardState[ DIK_ALT ]			= DIKeyboardState[ DIK_LALT ]			| DIKeyboardState[ DIK_RALT ];
	DIKeyboardState[ DIK_WIN ]			= DIKeyboardState[ DIK_LWIN ]			| DIKeyboardState[ DIK_RWIN ];
#endif
}

enum {
    eDIMOFS_Z = DIMOFS_Z,
    eDIMOFS_Y = DIMOFS_Y,
    eDIMOFS_X = DIMOFS_X,
    eDIMOFS_BUTTON2 = DIMOFS_BUTTON2,
    eDIMOFS_BUTTON1 = DIMOFS_BUTTON1,
    eDIMOFS_BUTTON0 = DIMOFS_BUTTON0,
};

/*
**
*/
void DirectInput::ReadMouse( void )
{
	// OpenW3D: lock mouse to window off + menu open: free cursor (enter/leave as needed).
	Update_Free_Cursor();

	if ( RawMouse ) {
		ReadRawMouse();
		Read_Free_Cursor();	// OpenW3D
		return;
	}

	if ( DIMouseDevice == nullptr ) return;

	int i;
	for (i = 0; i < sizeof( DIMouseButtons ); i++ ) {
		DIMouseButtons[i] &= DI_BUTTON_HELD;	// make off all but the STATE
	}

	for (i = 0; i < (sizeof( DIMouseAxis )/sizeof( DIMouseAxis[0] ) ); i++ ) {
		DIMouseAxis[i] = 0;
	}

	DWORD						buffer_size;
	DIDEVICEOBJECTDATA	input_data[DI_MOUSE_READ_BATCH];

	bool done = false;
	while( !done ) {
		// Try to aquire first
		HRESULT hr = DIMouseDevice->Acquire();
		if ( FAILED( hr) ) {
			return;
		}
		buffer_size = DI_MOUSE_READ_BATCH;
		hr = DIMouseDevice->GetDeviceData(
			sizeof(DIDEVICEOBJECTDATA), input_data, &buffer_size, 0 );

		if FAILED(hr) {

			if ( (hr == DIERR_INPUTLOST) || (hr == DIERR_NOTACQUIRED) ) {

				if (hr == DIERR_INPUTLOST) {
					Debug_Say(( "DirectInput mouse lost\n" ));
				}

				// Try to re-aquire
				hr = DIMouseDevice->Acquire();
				if ( FAILED( hr) ) {
	//				Debug_Say(( "DirectInput mouse not re-aquired\n" ));
					return;
				}
				Debug_Say(( "DirectInput mouse re-aquired\n" ));
				continue;

			} else {
				Debug_Say(( "DirectInput mouse GetDeviceState FAILED 0x%lx\n", hr ));
				return;
			}
		}

		if ( hr == DI_BUFFEROVERFLOW ) {
			Debug_Say(( "DirectInput mouse buffer overflow\n" ));
		}

		if ( buffer_size == 0 ) {
			done = true;
		}

		for ( DWORD entry = 0; entry < buffer_size; entry++ ) {
			const DIDEVICEOBJECTDATA & input_buffer = input_data[entry];
			int	index = 0;

			switch( input_buffer.dwOfs ) {

				case	eDIMOFS_Z:	index++;
				case	eDIMOFS_Y:	index++;
				case	eDIMOFS_X:
							DIMouseAxis[index]	+= input_buffer.dwData;
							CursorPos[index]		+= ((int)input_buffer.dwData) * 2;
			   			break;

				case	eDIMOFS_BUTTON2:	index++;
				case	eDIMOFS_BUTTON1:	index++;
				case	eDIMOFS_BUTTON0:
							if ( input_buffer.dwData & 0x80 ) {
								DIMouseButtons[ index ] |= DI_BUTTON_HIT;
								DIMouseButtons[ index ] |= DI_BUTTON_HELD;
							} else {
								DIMouseButtons[ index ] |= DI_BUTTON_RELEASED;
								DIMouseButtons[ index ] &= ~DI_BUTTON_HELD;
								EatMouseHeld = false;
							}
							break;
			}
		}
	}

	//
	//	"Eat" the left mouse button as necessary
	//
	if ( EatMouseHeld ) {
		DIMouseButtons[ BUTTON_MOUSE_LEFT & 0xFF ] &= ~DI_BUTTON_HELD;
		DIMouseButtons[ BUTTON_MOUSE_LEFT & 0xFF ] &= ~DI_BUTTON_HIT;
		DIMouseButtons[ BUTTON_MOUSE_LEFT & 0xFF ] |= DI_BUTTON_RELEASED;
	}

	Read_Free_Cursor();	// OpenW3D: unlocked menu cursor follows the OS cursor


#if 0
retry_mouse:
	HRESULT  hr = DIMouseDevice->GetDeviceState( sizeof(DIMouseState), (LPVOID)&DIMouseState );
	if FAILED(hr) {

		if ( (hr == DIERR_INPUTLOST) || (hr == DIERR_NOTACQUIRED) ) {

			if (hr == DIERR_INPUTLOST) {
				Debug_Say(( "DirectInput mouse lost\n" ));
			}

			// Try to re-aquire
			hr = DIMouseDevice->Acquire();
			if ( FAILED( hr) ) {
//				Debug_Say(( "DirectInput mouse not re-aquired\n" ));
				return;
			}
			Debug_Say(( "DirectInput mouse re-aquired\n" ));
			goto	retry_mouse;
		} else {
			Debug_Say(( "DirectInput GetDeviceState FAILED %x\n", hr ));
			return;
		}
	}

	DIMouseButtons[ 0 ]	= Button_State_Table[ ((DIMouseButtons[ 0 ]&1) << 1) + ((DIMouseState.rgbButtons[ 0 ] & 0x80 )?1:0) ];
	DIMouseButtons[ 1 ]	= Button_State_Table[ ((DIMouseButtons[ 1 ]&1) << 1) + ((DIMouseState.rgbButtons[ 1 ] & 0x80 )?1:0) ];
	DIMouseButtons[ 2 ]	= Button_State_Table[ ((DIMouseButtons[ 2 ]&1) << 1) + ((DIMouseState.rgbButtons[ 2 ] & 0x80 )?1:0) ];
#endif
}


/*
** Raw mouse: hand this frame's accumulated WM_INPUT data over exactly as ReadMouse does with
** the DirectInput buffer (same units: mickeys, wheel in WHEEL_DELTA steps, same button bits).
*/
void DirectInput::ReadRawMouse( void )
{
	int i;
	for (i = 0; i < NUM_MOUSE_AXIS; i++ ) {
		DIMouseAxis[i] = RawAxis[i];
		CursorPos[i]	+= RawAxis[i] * 2;
		RawAxis[i]		= 0;
	}

	for (i = 0; i < NUM_MOUSE_BUTTONS; i++ ) {
		char state = DIMouseButtons[i] & DI_BUTTON_HELD;	// make off all but the STATE
		if ( RawButtonEvents[i] & DI_BUTTON_HIT ) {
			state |= DI_BUTTON_HIT;
		}
		if ( RawButtonEvents[i] & DI_BUTTON_RELEASED ) {
			state |= DI_BUTTON_RELEASED;
			EatMouseHeld = false;
		}
		if ( RawButtonHeld[i] ) {
			state |= DI_BUTTON_HELD;
		} else {
			state &= ~DI_BUTTON_HELD;
		}
		DIMouseButtons[i]		= state;
		RawButtonEvents[i]	= 0;
	}

	//
	//	"Eat" the left mouse button as necessary
	//
	if ( EatMouseHeld ) {
		DIMouseButtons[ BUTTON_MOUSE_LEFT & 0xFF ] &= ~DI_BUTTON_HELD;
		DIMouseButtons[ BUTTON_MOUSE_LEFT & 0xFF ] &= ~DI_BUTTON_HIT;
		DIMouseButtons[ BUTTON_MOUSE_LEFT & 0xFF ] |= DI_BUTTON_RELEASED;
	}

	// Stand in for DirectInput's exclusive mode: hide the cursor and keep it in the window.
	Clip_Raw_Cursor( true );
}


/*
** Called from the main window procedure for WM_INPUT.
*/
void DirectInput::Process_Raw_Input( void *hrawinput )
{
	if ( !RawMouse || !Captured ) return;

	RAWINPUT	raw;
	UINT		size = sizeof(raw);
	if ( GetRawInputData( (HRAWINPUT)hrawinput, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER) ) == (UINT)-1 ) {
		return;
	}
	if ( raw.header.dwType != RIM_TYPEMOUSE ) {
		return;
	}

	const RAWMOUSE & mouse = raw.data.mouse;
	if ( mouse.usFlags & MOUSE_MOVE_ABSOLUTE ) {
		// Remote desktop, VMs and tablets report absolute positions: turn them into pixel deltas.
		const bool virtual_desktop = (mouse.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
		const int width	= GetSystemMetrics( virtual_desktop ? SM_CXVIRTUALSCREEN : SM_CXSCREEN );
		const int height	= GetSystemMetrics( virtual_desktop ? SM_CYVIRTUALSCREEN : SM_CYSCREEN );
		const LONG x = MulDiv( mouse.lLastX, width, 65535 );
		const LONG y = MulDiv( mouse.lLastY, height, 65535 );
		if ( RawHaveAbsolute ) {
			RawAxis[MOUSE_X_AXIS] += x - RawLastAbsolute[0];
			RawAxis[MOUSE_Y_AXIS] += y - RawLastAbsolute[1];
		}
		RawLastAbsolute[0]	= x;
		RawLastAbsolute[1]	= y;
		RawHaveAbsolute		= true;
	} else {
		RawAxis[MOUSE_X_AXIS] += mouse.lLastX;
		RawAxis[MOUSE_Y_AXIS] += mouse.lLastY;
	}

	const USHORT flags = mouse.usButtonFlags;
	if ( flags & RI_MOUSE_WHEEL ) {
		RawAxis[MOUSE_Z_AXIS] += (SHORT)mouse.usButtonData;
	}

	static const USHORT down_flags[NUM_MOUSE_BUTTONS] = { RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_DOWN };
	static const USHORT up_flags[NUM_MOUSE_BUTTONS] = { RI_MOUSE_LEFT_BUTTON_UP, RI_MOUSE_RIGHT_BUTTON_UP, RI_MOUSE_MIDDLE_BUTTON_UP };
	for ( int i = 0; i < NUM_MOUSE_BUTTONS; i++ ) {
		if ( flags & down_flags[i] ) {
			RawButtonEvents[i] |= DI_BUTTON_HIT;
			RawButtonHeld[i] = true;
		}
		if ( flags & up_flags[i] ) {
			RawButtonEvents[i] |= DI_BUTTON_RELEASED;
			RawButtonHeld[i] = false;
		}
	}
}


/*
** Raw mouse only: confine and hide the cursor while the game window is in front, or release it.
*/
void DirectInput::Clip_Raw_Cursor( bool clip )
{
	if ( clip ) {
		if ( GetForegroundWindow() != MainWindow ) return;

		RECT rect;
		GetClientRect( MainWindow, &rect );
		POINT corners[2] = { { rect.left, rect.top }, { rect.right, rect.bottom } };
		ClientToScreen( MainWindow, &corners[0] );
		ClientToScreen( MainWindow, &corners[1] );
		if ( corners[1].x <= corners[0].x || corners[1].y <= corners[0].y ) return;

		rect.left = corners[0].x;	rect.top = corners[0].y;
		rect.right = corners[1].x;	rect.bottom = corners[1].y;
		// OpenW3D: unlocked menu cursor: keep it hidden over the window but don't confine it.
		ClipCursor( FreeCursor ? nullptr : &rect );
		if ( !RawCursorHidden ) {
			ShowCursor( FALSE );
			RawCursorHidden = true;
		}
	} else {
		ClipCursor( nullptr );
		if ( RawCursorHidden ) {
			ShowCursor( TRUE );
			RawCursorHidden = false;
		}
	}
}


/*
** OpenW3D: lock mouse to window option and menu mode. Applied at the next ReadMouse.
*/
void DirectInput::Set_Mouse_Lock( bool onoff )
{
	MouseLock = onoff;
	FreeCursorFailed = false;
}

void DirectInput::Set_Menu_Mode( bool onoff )
{
	MenuMode = onoff;
}


/*
** OpenW3D: enter or leave the unlocked menu cursor (lock mouse off and a menu open). Called at
** the start of every ReadMouse while captured. Gameplay always captures the mouse.
*/
void DirectInput::Update_Free_Cursor( void )
{
	const bool want = !MouseLock && MenuMode && !Passive && Captured && !FreeCursorFailed && (MainWindow != nullptr);
	if ( want == FreeCursor ) return;

	if ( !want ) {
		Leave_Free_Cursor( true );
		return;
	}

	// Release the raw path's clip (Clip_Raw_Cursor keeps it released while FreeCursor is set).
	if ( RawMouse ) {
		ClipCursor( nullptr );
	}

	// Exclusive DirectInput can't free the cursor: switch the mouse to non-exclusive and hide the
	// OS cursor over our window ourselves (ShowCursor only affects this thread's windows).
	if ( DIMouseDevice != nullptr ) {
		DIMouseDevice->Unacquire();
		HRESULT hr = DIMouseDevice->SetCooperativeLevel( MainWindow, DISCL_NONEXCLUSIVE | DISCL_FOREGROUND );
		if ( FAILED( hr ) ) {
			Debug_Say(( "DirectInput: non-exclusive mouse FAILED 0x%lx, mouse stays locked\n", hr ));
			DIMouseDevice->SetCooperativeLevel( MainWindow, DISCL_EXCLUSIVE | DISCL_FOREGROUND );
			DIMouseDevice->Acquire();
			FreeCursorFailed = true;		// don't retry every frame (until the option changes)
			return;
		}
		DIMouseDevice->Acquire();
		if ( !FreeCursorHidden ) {
			ShowCursor( FALSE );
			FreeCursorHidden = true;
		}
	}

	// Put the OS cursor where the menu cursor is, so it doesn't jump.
	POINT pt;
	pt.x = (LONG)CursorPos.X;
	pt.y = (LONG)CursorPos.Y;
	ClientToScreen( MainWindow, &pt );
	SetCursorPos( pt.x, pt.y );

	FreeCursor = true;
}


/*
** OpenW3D: leave the unlocked menu cursor. return_to_capture: going back to the captured mouse
** (keep CursorPos continuous, re-acquire exclusive); otherwise called from Unacquire/Shutdown.
*/
void DirectInput::Leave_Free_Cursor( bool return_to_capture )
{
	if ( !FreeCursor ) return;
	FreeCursor = false;

	if ( return_to_capture && MainWindow != nullptr ) {
		// Continue from the OS cursor, clamped to the client rect; pull the OS cursor in if it's outside.
		RECT rect;
		GetClientRect( MainWindow, &rect );
		POINT os;
		if ( GetCursorPos( &os ) ) {
			ScreenToClient( MainWindow, &os );
			CursorPos.X = (float)os.x;
			CursorPos.Y = (float)os.y;
		}
		const LONG max_x = (rect.right > 0) ? rect.right - 1 : 0;
		const LONG max_y = (rect.bottom > 0) ? rect.bottom - 1 : 0;
		POINT clamped;
		clamped.x = (LONG)CursorPos.X;
		clamped.y = (LONG)CursorPos.Y;
		bool outside = false;
		if ( clamped.x < 0 )		{ clamped.x = 0;		outside = true; }
		if ( clamped.x > max_x )	{ clamped.x = max_x;	outside = true; }
		if ( clamped.y < 0 )		{ clamped.y = 0;		outside = true; }
		if ( clamped.y > max_y )	{ clamped.y = max_y;	outside = true; }
		CursorPos.X = (float)clamped.x;
		CursorPos.Y = (float)clamped.y;
		if ( outside ) {
			ClientToScreen( MainWindow, &clamped );
			SetCursorPos( clamped.x, clamped.y );
		}
	}

	// Back to the normal cooperative level (as in Init).
	if ( DIMouseDevice != nullptr ) {
		DIMouseDevice->Unacquire();
		DIMouseDevice->SetCooperativeLevel( MainWindow,
						Passive ? (DISCL_NONEXCLUSIVE | DISCL_BACKGROUND) : (DISCL_EXCLUSIVE | DISCL_FOREGROUND));
		if ( return_to_capture ) {
			DIMouseDevice->Acquire();
		}
	}

	if ( FreeCursorHidden ) {
		ShowCursor( TRUE );
		FreeCursorHidden = false;
	}
}


/*
** OpenW3D: unlocked menu cursor: CursorPos follows the OS cursor (absolute, not delta * 2; the
** wheel in Z stays accumulated). Presses made while the cursor is not over our client area are
** dropped (they belong to another window and only activate it).
*/
void DirectInput::Read_Free_Cursor( void )
{
	if ( !FreeCursor || MainWindow == nullptr ) return;

	POINT screen;
	if ( !GetCursorPos( &screen ) ) return;
	POINT pt = screen;
	ScreenToClient( MainWindow, &pt );
	CursorPos.X = (float)pt.x;
	CursorPos.Y = (float)pt.y;

	RECT rect;
	GetClientRect( MainWindow, &rect );
	HWND over = WindowFromPoint( screen );
	const bool inside = PtInRect( &rect, pt ) && (over == MainWindow || IsChild( MainWindow, over ));
	if ( !inside ) {
		for ( int i = 0; i < NUM_MOUSE_BUTTONS; i++ ) {
			if ( DIMouseButtons[i] & DI_BUTTON_HIT ) {
				DIMouseButtons[i] &= ~(DI_BUTTON_HIT | DI_BUTTON_HELD);
				RawButtonHeld[i] = false;
			}
		}
	}
}


/*
**
*/
void DirectInput::ReadJoystick( void )
{
	if ( DIJoystickDevice == nullptr ) return;

    // poll the joystick to read the current state
retry_joystick:

	HRESULT  hr = DIJoystickDevice->Poll();

	if (FAILED(hr)) {

		if ( (hr == DIERR_INPUTLOST) || (hr == DIERR_NOTACQUIRED) ) {

			if (hr == DIERR_INPUTLOST) {
				Debug_Say(( "DirectInput Joystick lost\n" ));
			}

			// Try to re-aquire
			hr = DIJoystickDevice->Acquire();
			if ( FAILED( hr) ) {
//				Debug_Say(( "DirectInput joystick not re-aquired\n" ));
				return;
			}
			Debug_Say(( "DirectInput Joystick re-aquired\n" ));
			goto	retry_joystick;
		}
	}

	hr = DIJoystickDevice->GetDeviceState( sizeof(DIJoystickState), (LPVOID)&DIJoystickState );
	if FAILED(hr) {
		Debug_Say(( "DirectInput GetDeviceState FAILED 0x%lx\n", hr ));
		return;
	}

	DIJoystickButtons[ 0 ]	= Button_State_Table[ ((DIJoystickButtons[ 0 ]&1) << 1) + ((DIJoystickState.rgbButtons[ 0 ] & 0x80 )?1:0) ];
	DIJoystickButtons[ 1 ]	= Button_State_Table[ ((DIJoystickButtons[ 1 ]&1) << 1) + ((DIJoystickState.rgbButtons[ 1 ] & 0x80 )?1:0) ];

}


/*
**
*/
void DirectInput::Read( void )
{
	if (Captured) {
		ReadKeyboard();
		ReadMouse();
		ReadJoystick();

		Update_Double_Clicks();
	}

	return ;
}


/*
**
*/
void DirectInput::Eat_Mouse_Held_States (void)
{
	if (	(DIMouseButtons[BUTTON_MOUSE_LEFT & 0xFF] & DI_BUTTON_HELD) ||
			(DIMouseButtons[BUTTON_MOUSE_LEFT & 0xFF] & DI_BUTTON_HIT))
	{
		EatMouseHeld = true;
	}

	return ;
}


/*
**
*/
int	DirectInput::Get_Joystick_Axis_State( JoystickAxis axis )
{
	return ((int*)&DIJoystickState.lX)[axis];
}


/*
**
*/
void	DirectInput::Update_Double_Clicks (void)
{
	float time_delta = TimeManager::Get_Frame_Real_Seconds();
	for ( int index = 0; index < NUM_KEYBOARD_BUTTONS; index++ ) {

		//
		// Bump time since last
		//
		ButtonLastHitTime[index] += time_delta;

		//
		// If the button is hit, check for double and reset time
		//
		if ( DIKeyboardButtons[index] & DI_BUTTON_HIT ) {
			if ( ButtonLastHitTime[index] <= BUTTON_DOUBLE_THRESHHOLD ) {
				DIKeyboardButtons[index] |= BUTTON_BIT_DOUBLE;
			}
			ButtonLastHitTime[index] = 0;
		}
	}

	return ;
}
