/*
**	Messages of the options screen (OpenW3D): "some changes need a restart" and "keep this resolution?".
**	Both open at the top of the main loop (Think), once the options screen has closed.
*/
#pragma once

#include "cnetwork.h"
#include "regint.h"

namespace OptionNotes
{
	//	An option the game only reads at start: tell the player when leaving the options, if this change makes it
	//	differ from what the game is running with.
	void	Restart_Option_Changed (const char *name, int old_value, int new_value);
	void	Set_Restart_Option (cRegistryInt &option, const char *name, int new_value);

	//	Ask whether to keep a new resolution or display mode; without an answer the old one returns after 15 s.
	void	Confirm_Resolution (int old_mode, int old_width, int old_height);

	void	Think (void);
}
