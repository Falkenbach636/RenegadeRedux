#include "language.h"

#include "always.h"
#include "win.h"
#include "translatedb.h"
#include "translateobj.h"
#include "registry.h"
#include "_globals.h"
#include "resolutionchange.h"
#include "wwdebug.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace
{

struct LanguageInfo
{
	const char *			Code;
	int						ID;
	int						InstalledValue;	// what the original installer wrote to the registry
	const unichar_t *		Name;
};

//	Chinese (96% complete), Korean (81%) and Japanese (7%) are in the file too, but the score lists and other
//	small texts use a picture font without their characters, so they would show half a translation.
const LanguageInfo Languages[] =
{
	{ "en",	TranslateDBClass::LANGID_ENGLISH,	0,		U_CHAR("English") },
	{ "de",	TranslateDBClass::LANGID_GERMAN,	2,		U_CHAR("Deutsch") },
	{ "fr",	TranslateDBClass::LANGID_FRENCH,	3,		U_CHAR("Fran\u00E7ais") },
	{ "es",	TranslateDBClass::LANGID_SPANISH,	-1,	U_CHAR("Espa\u00F1ol") },
};

const char *		VALUE_NAME_LANGUAGE	= "Language";
const float			COMPLETE					= 0.95F;

std::vector<const LanguageInfo *>	Available;
std::string	Override;
int			Requested = -1;

const LanguageInfo *Find (const char *code)
{
	for (const LanguageInfo &info : Languages) {
		if (_stricmp (info.Code, code) == 0) {
			return &info;
		}
	}
	return nullptr;
}

const LanguageInfo *Find (int id)
{
	for (const LanguageInfo *info : Available) {
		if (info->ID == id) {
			return info;
		}
	}
	return nullptr;
}

const LanguageInfo *Find_Installed (void)
{
	DWORD value = 0, size = sizeof (value), type = 0;
	HKEY key = nullptr;
	if (::RegOpenKeyExA (HKEY_LOCAL_MACHINE, "SOFTWARE\\Westwood\\Renegade", 0, KEY_READ | KEY_WOW64_32KEY, &key) != ERROR_SUCCESS) {
		return nullptr;
	}
	const bool read = ::RegQueryValueExA (key, "Language", nullptr, &type, LPBYTE(&value), &size) == ERROR_SUCCESS && type == REG_DWORD;
	::RegCloseKey (key);
	if (read) {
		for (const LanguageInfo &info : Languages) {
			if (info.InstalledValue == int(value)) {
				return Find (info.ID);
			}
		}
	}
	return nullptr;
}

//	Which languages does this strings.tdb hold (nearly) completely?
void Find_Available (void)
{
	Available.clear ();
	int shown = 0;
	int filled[ARRAYSIZE(Languages)] = { 0 };
	bool several = false;
	for (int index = 0; index < TranslateDBClass::Get_Object_Count (); index ++) {
		TDBObjClass *object = TranslateDBClass::Get_Object (index);
		if (object == nullptr || !object->Is_Displayed ()) {
			continue;
		}
		++shown;
		for (int i = 0; i < int(ARRAYSIZE(Languages)); ++i) {
			filled[i] += object->Has_Usable_Translation (Languages[i].ID) ? 1 : 0;
		}
		several = several || object->Contains_Translation (TranslateDBClass::LANGID_GERMAN) || object->Contains_Translation (TranslateDBClass::LANGID_FRENCH);
	}
	for (int i = 0; i < int(ARRAYSIZE(Languages)); ++i) {
		const bool complete = shown > 0 && float(filled[i]) >= COMPLETE * float(shown);
		WWRELEASE_SAY (("Language %s: %d of %d texts%s\n", Languages[i].Code, filled[i], shown, complete ? "" : ", not offered"));
		//	A strings.tdb made for a single language has only that one, whatever it is.
		if (several ? complete : Languages[i].ID == int(TranslateDBClass::Get_Current_Language ())) {
			Available.push_back (&Languages[i]);
		}
	}
}

}	// namespace


void
GameLanguage::Set_Override (const char *code)
{
	Override = code != nullptr ? code : "";
}


void
GameLanguage::Initialize (void)
{
	Find_Available ();

	std::string wanted = Override;
	if (wanted.empty () && getenv ("OPENW3D_LANGUAGE") != nullptr) {
		wanted = getenv ("OPENW3D_LANGUAGE");
	}
	if (wanted.empty ()) {
		RegistryClass registry (APPLICATION_SUB_KEY_NAME_OPTIONS);
		char value[32] = { 0 };
		if (registry.Is_Valid ()) {
			registry.Get_String (VALUE_NAME_LANGUAGE, value, sizeof (value));
		}
		wanted = value;
	}

	const LanguageInfo *info = Find (wanted.c_str ());
	info = info != nullptr ? Find (info->ID) : nullptr;		// only if this strings.tdb has it
	if (info == nullptr) {
		info = Find (int(TranslateDBClass::Get_Current_Language ()));
		if (info != nullptr && info->ID == TranslateDBClass::LANGID_ENGLISH) {
			const LanguageInfo *installed = Find_Installed ();
			info = installed != nullptr ? installed : info;
		}
	}
	if (info != nullptr) {
		TranslateDBClass::Set_Current_Language (info->ID);
		WWRELEASE_SAY (("Language: %s\n", info->Code));
	}
}


int
GameLanguage::Get_Count (void)
{
	return int(Available.size ());
}


int
GameLanguage::Get_ID (int index)
{
	return Available[index]->ID;
}


const unichar_t *
GameLanguage::Get_Name (int index)
{
	return Available[index]->Name;
}


void
GameLanguage::Request (int id)
{
	const LanguageInfo *info = Find (id);
	if (info != nullptr && id != int(TranslateDBClass::Get_Current_Language ())) {
		Requested = id;
		Override = info->Code;		// from now on this counts, not the command line
		RegistryClass registry (APPLICATION_SUB_KEY_NAME_OPTIONS);		// saved now: the game may be closing
		if (registry.Is_Valid ()) {
			registry.Set_String (VALUE_NAME_LANGUAGE, info->Code);
		}
	}
}


void
GameLanguage::Apply_Request (void)
{
	const LanguageInfo *info = Requested >= 0 ? Find (Requested) : nullptr;
	Requested = -1;
	if (info == nullptr || info->ID == int(TranslateDBClass::Get_Current_Language ())) {
		return;
	}
	TranslateDBClass::Set_Current_Language (info->ID);
	Screen_Resolution_Changed ();			// drops the texts the HUD keeps
	Screen_Resolution_Reopen_Menus ();
	WWRELEASE_SAY (("Language changed to %s\n", info->Code));
}
