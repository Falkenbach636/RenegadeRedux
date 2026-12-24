/*
**	Menu tour for the render capture (OpenW3D).
**
**	OPENW3D_CAPTURE_TOUR="[@level;]step;step;...". Steps:
**	  <menu>[=name][*frames]	opens a menu over the ones already open, waits (default 40 frames), saves <name>.tga
**	                        	(the names are in Open_Menu below; "id:N" shows the bare layout of dialog N)
**	  shot=name[*frames]    	saves a picture of what is there
**	  move:X:Y[=name]       	puts the injected mouse there (pixels of the screen) and saves a picture
**	  click:X:Y[=name]      	moves, presses and releases the left button, waits and saves a picture
**	  close                 	ends the topmost dialog; "leavemenu" goes back to the game
**	  res:W:H               	changes the resolution as the Video tab does
**	  cmd:<console command> 	such as "cmd:give_weapons"
**	  scope, chart, pickup, hurt	sniper scope, weapon chart, pick-up messages, damage from every side
**	OPENW3D_CAPTURE_TOUR_LOG=1 writes the rectangle and text of every control to tour.txt.
**	The real mouse and keyboard are never touched or read.
*/
#include "menutour.h"

#include "always.h"
#include "win.h"
#include "dialogmgr.h"
#include "dialogcontrol.h"
#include "childdialog.h"
#include "tabctrl.h"
#include "dialogtests.h"
#include "dlgmainmenu.h"
#include "dlgtechoptions.h"
#include "dlgconfigvideotab.h"
#include "dlgcontrols.h"
#include "dlgcharacteroptions.h"
#include "dlgmultiplayoptions.h"
#include "dlgcheatoptions.h"
#include "dlgmovieoptions.h"
#include "dlgpreviewoptions.h"
#include "dlgcredits.h"
#include "dlgloadspgame.h"
#include "dlgsavegame.h"
#include "dlgcontrolsaveload.h"
#include "dlgmplangamelist.h"
#include "dlgmplanhostoptions.h"
#include "language.h"
#include "multihud.h"
#include "resolutionchange.h"
#include "render2d.h"
#include "dlgcncreference.h"
#include "dlgevaencyclopedia.h"
#include "dlghelpscreen.h"
#include "dlgcncserverinfo.h"
#include "dlgcncteaminfo.h"
#include "dlgcncbattleinfo.h"
#include "dlgcncwinscreen.h"
#include "dlgsidebarhelp.h"
#include "dlgmpingamechat.h"
#include "dlgcncpurchasemainmenu.h"
#include "DlgMessageBox.h"
#include "scorescreen.h"
#include "renegadedialog.h"
#include "encyclopediamgr.h"
#include "gamemode.h"
#include "gamedata.h"
#include "gameinitmgr.h"
#include "dx8wrapper.h"
#include "consolefunction.h"
#include "combat.h"
#include "ccamera.h"
#include "hud.h"
#include "weaponview.h"
#include "render2d.h"
#include "resource.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <vector>

namespace
{

std::vector<std::string>	Steps;
size_t	Current = 0;
int		Frame = 0;
bool		Loaded = false;
bool		MouseOn = false;
bool		MouseLeft = false;
bool		NextLeft = false;		// takes effect when the next frame starts, like a real button
float		MouseX = 0.0f;
float		MouseY = 0.0f;
int		ScopeZoom = -1;

void Load (void)
{
	if (Loaded) {
		return;
	}
	Loaded = true;
	const char *env = getenv ("OPENW3D_CAPTURE_TOUR");
	const std::string text (env != nullptr ? env : "");
	for (size_t at = 0; at < text.size (); ) {
		const size_t end = std::min (text.find (';', at), text.size ());
		if (end > at) {
			Steps.push_back (text.substr (at, end - at));
		}
		at = end + 1;
	}
}

template <class T> void Start (void)
{
	START_DIALOG (T);
}

template <class T> void Start_On_Tab (int control, int tab)
{
	T *dialog = new T;
	dialog->Start_Dialog ();
	if (DialogControlClass *tabs = dialog->Get_Dlg_Item (control)) {
		static_cast<TabCtrlClass *>(tabs)->Set_Curr_Tab (tab);
	}
	REF_PTR_RELEASE (dialog);
}

bool Open_Menu (const std::string &name)
{
	const size_t colon = name.find (':');
	const std::string base = name.substr (0, colon);
	const int arg = colon == std::string::npos ? 0 : atoi (name.c_str () + colon + 1);

	struct Entry { const char *Name; void (*Open) (void); };
	static const Entry entries[] = {
		{ "main",			[] { if (MainMenuDialogClass::Get_Current () == nullptr) MainMenuDialogClass::Display (); } },
		{ "sp",				Start<StartSPGameDialogClass> },
		{ "difficulty",	Start<DifficultyMenuClass> },
		{ "options",		Start<OptionsMenuClass> },
		{ "character",		Start<CharacterOptionsMenuClass> },
		{ "multiplay",		Start<MultiplayOptionsMenuClass> },
		{ "cheat",			Start<CheatOptionsMenuClass> },
		{ "movies",			Start<MovieOptionsMenuClass> },
		{ "preview",		Start<PreviewOptionsMenuClass> },
		{ "credits",		Start<CreditsMenuClass> },
		{ "load",			LoadSPGameMenuClass::Display },
		{ "save",			Start<SaveGameMenuClass> },
		{ "keysets",		Start<ControlSaveLoadMenuClass> },
		{ "quit",			Start<QuitVerificationDialogClass> },
		{ "lan",				Start<MPLanGameListMenuClass> },
		{ "internet",		Start<InternetMainDialogClass> },
		{ "gamespy",		Start<GameSpyMainDialogClass> },
		{ "gsoptions",		Start<GameSpyOptionsDialogClass> },
		{ "splashin",		Start<SplashIntroMenuDialogClass> },
		{ "splashout",		Start<SplashOutroMenuDialogClass> },
		{ "reference",		CnCReferenceMenuClass::Display },
		{ "help",			Start<HelpScreenDialogClass> },
		{ "serverinfo",	Start<CNCServerInfoDialogClass> },
		{ "teaminfo",		Start<CNCTeamInfoDialogClass> },
		{ "battleinfo",	Start<CNCBattleInfoDialogClass> },
		{ "win",				Start<CNCWinScreenMenuClass> },
		{ "sidebar",		Start<SidebarHelpDialogClass> },
		{ "chat",			Start<MPIngameChatPopupClass> },
		{ "death",			Start<DeathOptionsPopupClass> },
		{ "failed",			Start<FailedOptionsPopupClass> },
		{ "score",			Start<ScoreScreenDialogClass> },
	};
	for (const Entry &entry : entries) {
		if (base == entry.Name) {
			entry.Open ();
			return true;
		}
	}

	if (base == "config") {
		Start_On_Tab<TechOptionsMenuClass> (IDC_TABCTRL, arg);
	} else if (base == "controls") {
		Start_On_Tab<ControlsMenuClass> (IDC_CONTROL_TABCTRL, arg);
	} else if (base == "host") {
		GameInitMgrClass::Initialize_LAN ();
		delete PTheGameData;
		PTheGameData = cGameData::Create_Game_Of_Type (cGameData::GAME_TYPE_CNC);
		The_Game ()->Set_QuickMatch_Server (false);
		The_Game ()->Load_From_Server_Config ();
		Start_On_Tab<MPLanHostOptionsMenuClass> (IDC_TABCTRL, arg);
	} else if (base == "eva") {
		EncyclopediaMgrClass::Reveal_All_Objects ();
		EVAEncyclopediaMenuClass::Display (EVAEncyclopediaMenuClass::TAB_ID (arg));
	} else if (base == "message") {
		DlgMsgBox::DoDialog (L"Title of the message box",
			L"This is a message with a fairly long text, such as the ones about a lost connection or a file that could not be read, over several lines.", DlgMsgBox::YesNo);
	} else if (base == "terminal") {
		CNCPurchaseMainMenuClass *dialog = new CNCPurchaseMainMenuClass;
		dialog->Set_Team (PurchaseSettingsDefClass::TEAM (arg));
		dialog->Start_Dialog ();
		REF_PTR_RELEASE (dialog);
	} else if (base == "id") {
		const DialogResource *resource = GetRenegadeDialog (RenegadeDialogID (arg));
		if (resource == nullptr) {
			return false;
		}
		MenuDialogClass *dialog = new MenuDialogClass (resource);
		dialog->Start_Dialog ();
		REF_PTR_RELEASE (dialog);
	} else {
		return false;
	}
	return true;
}

std::string Narrow (const unichar_t *text)
{
	std::string result;
	for (; text != nullptr && *text != 0; ++text) {
		result += (*text >= 32 && *text < 127) ? char (*text) : '?';
	}
	return result;
}

void Log_Controls (FILE *file, DialogBaseClass *dialog, int depth)
{
	const RectClass &frame = dialog->Get_Rect ();
	fprintf (file, "%*sdialog %d %.0f %.0f %.0f %.0f\n", depth * 2, "", int(dialog->Get_Dlg_Resource ()->id),
		frame.Left, frame.Top, frame.Right, frame.Bottom);
	for (int i = 0; i < dialog->Get_Control_Count (); ++i) {
		DialogControlClass *control = dialog->Get_Control (i);
		const RectClass &rect = control->Get_Window_Rect ();
		fprintf (file, "%*s  control %d%s %.0f %.0f %.0f %.0f '%s'\n", depth * 2, "", control->Get_ID (), control->Is_Visible () ? "" : " hidden",
			rect.Left, rect.Top, rect.Right, rect.Bottom, Narrow (control->Get_Text ()).c_str ());
		if (TabCtrlClass *tabs = dynamic_cast<TabCtrlClass *>(control)) {
			if (tabs->Get_Curr_Tab () >= 0 && tabs->Get_Curr_Tab () < tabs->Get_Tab_Count ()) {
				Log_Controls (file, tabs->Get_Tab (tabs->Get_Curr_Tab ()), depth + 2);
			}
		}
	}
}

FILE *Open_Log (const std::string &out_dir)
{
	return fopen ((std::filesystem::path (out_dir) / "tour.txt").string ().c_str (), "a");
}

}	// namespace


bool MenuTour::Is_Wanted (bool in_level)
{
	Load ();
	return !Steps.empty () && (Steps[0] == "@level") == in_level;
}


void MenuTour::Begin_Frame (void)
{
	MouseLeft = NextLeft;
}

bool MenuTour::Get_Mouse (float &x, float &y, bool &left)
{
	x = MouseX;
	y = MouseY;
	left = MouseLeft;
	return MouseOn;
}


bool MenuTour::Think (const std::string &out_dir)
{
	if (Current >= Steps.size ()) {
		return true;
	}

	std::string step = Steps[Current];
	if (step == "@play") {			// on to the level; steps for it follow after "@level"
		Steps.erase (Steps.begin (), Steps.begin () + Current + 1);
		Current = Frame = 0;
		return false;
	}
	int wait = 40;
	if (const size_t star = step.find ('*'); star != std::string::npos) {
		wait = atoi (step.c_str () + star + 1);
		step.resize (star);
	}
	std::string name = step;
	if (const size_t equals = step.find ('='); equals != std::string::npos) {
		name = step.substr (equals + 1);
		step.resize (equals);
	}
	for (char &c : name) {
		if (c == ':') {
			c = '_';
		}
	}

	const bool click = step.compare (0, 6, "click:") == 0;
	const bool picture = step != "@level" && step != "close";
	if (Frame == 0) {
		if (step == "close") {
			if (DialogBaseClass *dialog = DialogMgrClass::Get_Active_Dialog ()) {
				dialog->End_Dialog ();
			}
		} else if (click || step.compare (0, 5, "move:") == 0) {
			sscanf (step.c_str () + step.find (':') + 1, "%f:%f", &MouseX, &MouseY);
			MouseOn = true;
		} else if (step.compare (0, 4, "res:") == 0) {		// as the Video tab applies it
			int width = 0, height = 0;
			if (sscanf (step.c_str () + 4, "%d:%d", &width, &height) == 2) {
				DlgConfigVideoTabClass::Request_Resolution (width, height);
			}
		} else if (step.compare (0, 5, "lang:") == 0) {		// a LANGID, as the Video tab applies it
			GameLanguage::Request (atoi (step.c_str () + 5));
		} else if (step.compare (0, 4, "hud:") == 0) {		// percent, as the Enhancements tab applies it
			Render2DClass::Set_UI_Scale (float(atoi (step.c_str () + 4)) / 100.0F);
			HUD_Scale_Changed ();
		} else if (step.compare (0, 4, "cmd:") == 0) {		// console command
			ConsoleFunctionManager::Parse_Input (step.c_str () + 4);
		} else if (step.compare (0, 5, "scope") == 0) {		// scope:0..100 (zoom), scope:-1 ends it
			ScopeZoom = step.size () > 6 ? atoi (step.c_str () + 6) : 0;
			COMBAT_CAMERA->Set_Is_Star_Sniping (ScopeZoom >= 0);
			COMBAT_CAMERA->Use_Profile (ScopeZoom >= 0 ? "Sniper" : "First_Person");
			COMBAT_CAMERA->Set_Profile_Distance (0);
			WeaponViewClass::Enable (ScopeZoom < 0);
		} else if (step == "players") {		// small, medium, full, small... player and team list
			MultiHUDClass::Next_Playerlist_Format ();
		} else if (step == "chart") {
			HUDClass::Force_Weapon_Chart_Display ();
		} else if (step == "pickup") {
			HUDClass::Add_Shield_Grant (100.0f);
			HUDClass::Add_Health_Grant (50.0f);
			HUDClass::Add_Key_Grant (1);
			HUDClass::Add_Objective (0);
		} else if (step == "leavemenu") {
			if (GameModeManager::Find ("Menu")->Is_Active ()) {
				DialogMgrClass::Flush_Dialogs ();
				GameModeManager::Find ("Menu")->Deactivate ();
			}
			GameModeManager::Find ("Combat")->Resume ();
		} else if (picture && step != "shot" && step != "players" && step != "hurt") {
			if (!Open_Menu (step)) {
				if (FILE *file = Open_Log (out_dir)) {
					fprintf (file, "unknown step %s\n", step.c_str ());
					fclose (file);
				}
			}
			GameModeClass *menu = GameModeManager::Find ("Menu");
			if (menu != nullptr && !menu->Is_Active ()) {
				menu->Activate ();
			}
		}
	}
	if (step == "hurt" && Frame >= wait - 12) {			// damage from every side
		CombatManager::Show_Star_Damage_Direction (Frame & 7);
	}
	NextLeft = click && Frame >= 4 && Frame < 8;

	if (++Frame <= wait && picture) {
		return false;
	}
	if (picture && Frame == wait + 1) {
		DX8Wrapper::Request_Frame_Capture ((std::filesystem::path (out_dir) / (name + ".tga")).string ().c_str ());
		if (getenv ("OPENW3D_CAPTURE_TOUR_LOG") != nullptr) {
			if (FILE *file = Open_Log (out_dir)) {
				const Vector3 mouse = DialogMgrClass::Get_Mouse_Pos ();
				DialogControlClass *under = DialogMgrClass::Find_Control (Vector2 (mouse.X, mouse.Y));
				fprintf (file, "== %s, mouse %.0f %.0f over control %d\n", name.c_str (), mouse.X, mouse.Y, under != nullptr ? under->Get_ID () : -1);
				if (DialogMgrClass::Get_Active_Dialog () != nullptr) {
					Log_Controls (file, DialogMgrClass::Get_Active_Dialog (), 0);
				}
				fclose (file);
			}
		}
		return false;
	}
	if (picture && DX8Wrapper::Is_Frame_Capture_Pending ()) {
		return false;
	}
	Frame = 0;
	++Current;
	return false;
}
