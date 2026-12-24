#include "optionnotes.h"

#include "always.h"
#include "win.h"
#include "popupdialog.h"
#include "dialogmgr.h"
#include "dialogcontrol.h"
#include "renegadedialog.h"
#include "DlgMessageBox.h"
#include "dlgconfigvideotab.h"
#include "localtext.h"
#include "widestring.h"

#include <map>
#include <string>

namespace
{

std::map<std::string, int>	Running;		// what the game was started with
bool		RestartNote = false;
bool		ConfirmWanted = false;
int		OldMode = 0;
int		OldWidth = 0;
int		OldHeight = 0;

const DWORD	CONFIRM_TIME = 15000;

////////////////////////////////////////////////////////////////
//
//	ResolutionConfirmClass
//
////////////////////////////////////////////////////////////////
class ResolutionConfirmClass : public PopupDialogClass
{
public:
	ResolutionConfirmClass (void) :
		PopupDialogClass (GetRenegadeDialog (RenegadeDialogID::IDD_MESSAGEBOX_YESNO)),
		StartTime (::GetTickCount ()),
		ShownSeconds (-1),
		IsDone (false)
	{
		Is_Open = true;
	}

	~ResolutionConfirmClass (void) override
	{
		Is_Open = false;
	}

	void On_Init_Dialog (void) override
	{
		Set_Title (Local_Text (U_CHAR("Keep this resolution?")));
		PopupDialogClass::On_Init_Dialog ();
		Get_Dlg_Item (IDYES)->Show (true);
		Get_Dlg_Item (IDNO)->Show (true);
		On_Periodic ();
	}

	void On_Command (int ctrl_id, int message_id, unsigned int param) override
	{
		if (ctrl_id == IDYES || ctrl_id == IDNO || ctrl_id == IDCANCEL) {
			Finish (ctrl_id == IDYES);
		} else {
			PopupDialogClass::On_Command (ctrl_id, message_id, param);
		}
	}

	void On_Periodic (void) override
	{
		if (IsDone) {
			return;
		}
		const DWORD elapsed = ::GetTickCount () - StartTime;
		if (elapsed >= CONFIRM_TIME) {
			Finish (false);
			return;
		}
		const int seconds = int((CONFIRM_TIME - elapsed + 999) / 1000);
		if (seconds != ShownSeconds) {
			ShownSeconds = seconds;
			WideStringClass text;
			text.Format (Local_Text (U_CHAR("If you don't answer, the previous one returns in %d seconds.")), seconds);
			Set_Dlg_Item_Text (IDC_MESSAGE, text);
		}
	}

	static bool	Is_Open;

private:
	void Finish (bool keep)
	{
		if (IsDone) {
			return;
		}
		IsDone = true;
		if (!keep) {
			DlgConfigVideoTabClass::Request_Display_Mode (OldMode, OldWidth, OldHeight);
		}
		End_Dialog ();
	}

	DWORD		StartTime;
	int		ShownSeconds;
	bool		IsDone;
};

bool ResolutionConfirmClass::Is_Open = false;

}	// namespace


void
OptionNotes::Restart_Option_Changed (const char *name, int old_value, int new_value)
{
	const int running = Running.emplace (name, old_value).first->second;		// the first change sees the value the game started with
	if (new_value != old_value && new_value != running) {
		RestartNote = true;
	}
}


void
OptionNotes::Set_Restart_Option (cRegistryInt &option, const char *name, int new_value)
{
	Restart_Option_Changed (name, option.Get (), new_value);
	option.Set (new_value);
}


void
OptionNotes::Confirm_Resolution (int old_mode, int old_width, int old_height)
{
	OldMode = old_mode;
	OldWidth = old_width;
	OldHeight = old_height;
	ConfirmWanted = true;
}


void
OptionNotes::Think (void)
{
	if (DialogMgrClass::Get_Dialog_Count () == 0 || ResolutionConfirmClass::Is_Open) {
		return;
	}
	if (ConfirmWanted) {
		ConfirmWanted = false;
		START_DIALOG (ResolutionConfirmClass);
	} else if (RestartNote) {
		RestartNote = false;
		DlgMsgBox::DoDialog (Local_Text (U_CHAR("Restart needed")), Local_Text (U_CHAR("Some changes take effect after restarting the game.")));
	}
}
