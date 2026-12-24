/*
**	Menu tour for the render capture (OpenW3D): OPENW3D_CAPTURE_TOUR="step;step;..." opens the
**	menus one after the other and saves a picture of each. See menutour.cpp for the steps.
*/
#pragma once

#include <string>

namespace MenuTour
{
	//	True if OPENW3D_CAPTURE_TOUR is set and is meant for the menu (in_level false) or the level ("@level;...").
	bool	Is_Wanted (bool in_level);

	//	Call once per frame; true when all steps are done.
	bool	Think (const std::string &out_dir);

	//	The injected mouse, read by the menus instead of the real one.
	void Begin_Frame (void);
	bool	Get_Mouse (float &x, float &y, bool &left);
}
