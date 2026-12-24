/*
**	Translations of the texts OpenW3D added to the game (options, notes). They are not in the
**	game's strings.tdb, so they live in a small table here, looked up by the English text.
*/
#pragma once

#include "unichar.h"

//	The text in the current language (TranslateDBClass), or the English text itself if there is no translation.
const unichar_t *	Local_Text (const unichar_t *english);

//	For narrow columns: the game's own text if it has at most max_length characters, else Local_Text (english).
const unichar_t *	Short_Text (const unichar_t *text, const unichar_t *english, size_t max_length);
