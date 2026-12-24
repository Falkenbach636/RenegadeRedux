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
** RenderCaptureClass
**
** Deterministic screenshot harness used to compare renderer backends.
**
**   renegade.exe --capture-map C&C_Field.mix --capture-out <dir>
**                [--capture-views <views.txt>] [--capture-settle <frames>] [--capture-preroll <frames>]
**
** Starts a practice game on the map without user input, advances game time in fixed steps,
** freezes time, then renders a list of fixed camera views and writes one TGA per view plus
** a manifest (capture.txt) to <dir>, and exits. Exit code 0 on success, 2 on failure/timeout.
**
** views.txt (optional; otherwise views are generated from the level extents and the spawn
** point) has one view per line:  name  eye_x eye_y eye_z  target_x target_y target_z
*/
class RenderCaptureClass
{
public:
	// Returns number of argv entries consumed at argv[i] (0 if not a capture option, -1 on error).
	static int	Parse_Argument(int argc, char *argv[], int i);

	static bool	Is_Enabled(void);
	static bool	Is_Playing(void);	// --capture-play: real time and real focus

	// Call once per main-loop frame, after game logic and before rendering.
	static void	Think(void);
	static void	Loading_Frame(void);	// a picture of the loading screen (OPENW3D_CAPTURE_LOADING)
};
