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

#pragma once

/*
** OpenW3D: live resolution change support.
**
** After the device and the 2D screen size have been changed:
**
**     WW3D::Set_Device_Resolution (w, h, -1, -1, true);
**     Render2DClass::Set_Screen_Resolution (RectClass (0, 0, w, h));
**     Screen_Resolution_Changed ();
**
** Screen_Resolution_Changed refreshes everything in the game that captured the screen size
** (or a value derived from it, such as the UI font sizes) at init or level load: UI fonts
** and scale, HUD, sniper scope, radar, message/objectives/radio text windows, debug text
** display, multiplayer HUD, player/team lists and the bottom game text. Gameplay state
** (HUD messages, powerups, radar blips and markers, objectives) is kept.
**
** Open menu dialogs are laid out in pixels when they are created and cannot be re-laid out
** in place. Screen_Resolution_Reopen_Menus closes and re-creates the options menu chain
** (main menu, in-game EVA encyclopedia or C&C reference, then Options, then Tech options)
** so it is built for the new size. Call it after Screen_Resolution_Changed, from a point
** where no dialog is executing (for example the top of the main loop, where the video tab's
** pending resolution is applied), never from inside a dialog or control callback.
** It returns false and leaves the dialogs untouched if another menu is open.
*/
void	Screen_Resolution_Changed (void);
void	HUD_Scale_Changed (void);		// after Render2DClass::Set_UI_Scale: lays out the HUD again
bool	Screen_Resolution_Reopen_Menus (void);
