/*
**	The language of the game's texts (OpenW3D).
**
**	The game's strings.tdb holds every text in several languages; the original showed the one named in the
**	file. The player can choose any language the file holds (nearly) completely. Order of precedence:
**	--language / OPENW3D_LANGUAGE, the setting "Language" (en, de, fr, es), the language named in strings.tdb,
**	the language the game was installed in (registry), English. Texts a language lacks are shown in English.
**	Only what is displayed changes: string IDs, network traffic, saved games and speech stay as they are.
*/
#pragma once

#include "unichar.h"

namespace GameLanguage
{
	//	Each time strings.tdb has been loaded (at the start and before each level).
	void					Initialize (void);

	//	Command line: a code such as "de"; not saved.
	void					Set_Override (const char *code);

	//	The languages to choose from.
	int					Get_Count (void);
	int					Get_ID (int index);			// TranslateDBClass::LANGID_*
	const unichar_t *	Get_Name (int index);		// in the language itself

	//	Change and save it. Applied at the start of the next frame (not inside a dialog): the open menus and
	//	the HUD are built again.
	void					Request (int id);
	void					Apply_Request (void);
}
