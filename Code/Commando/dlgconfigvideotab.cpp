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
 ***              C O N F I D E N T I A L  ---  W E S T W O O D  S T U D I O S               ***
 ***********************************************************************************************
 *                                                                                             *
 *                 Project Name : commando                                                     *
 *                                                                                             *
 *                     $Archive:: /Commando/Code/Commando/dlgconfigvideotab.cpp               $*
 *                                                                                             *
 *                       Author:: Patrick Smith                                                *
 *                                                                                             *
 *                     $Modtime:: 1/07/02 6:29p                                               $*
 *                                                                                             *
 *                    $Revision:: 10                                                          $*
 *                                                                                             *
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

#include "renegadedialog.h"
#include "dlgconfigvideotab.h"
#include "ww3d.h"
#include "sliderctrl.h"
#include "dx8wrapper.h"
#include "cardinalspline.h"
#include "string_ids.h"
#include "comboboxctrl.h"
#include "useroptions.h"
#include "ccamera.h"
#include "phys.h"
#include "pscene.h"
#include "WWAudio.h"
#include "debrismgr.h"
#include "render2d.h"
#include "timemgr.h"
#include "_globals.h"
#include "resolutionchange.h"
#include "language.h"
#include "localtext.h"
#include "optionnotes.h"
#include "translatedb.h"
#include "rddesc.h"
#include "win.h"
#include "rhi/rhi.h"
#include "directinput.h"
#include <algorithm>
#include <cmath>
#include <vector>
#include <cstdlib>


////////////////////////////////////////////////////////////////
//	Static member initialization
////////////////////////////////////////////////////////////////
// Render scale choices; the DLSS/FSR quality mode follows from the scale, and the names follow the
// upscaler: DLSS at 100% is DLAA, FSR at 100% is its native anti-aliasing.
static const struct { int Percent; const unichar_t *Name; const unichar_t *DlssName; const unichar_t *FsrName; } RenderScales[] = {
	{ 100, U_CHAR("100% (native)"), U_CHAR("100% (DLAA)"),         U_CHAR("100% (Native AA)") },
	{ 67,  U_CHAR("67%"),           U_CHAR("67% (Quality)"),       U_CHAR("67% (Quality)") },
	{ 58,  U_CHAR("58%"),           U_CHAR("58% (Balanced)"),      U_CHAR("58% (Balanced)") },
	{ 50,  U_CHAR("50%"),           U_CHAR("50% (Performance)"),   U_CHAR("50% (Performance)") },
	{ 33,  U_CHAR("33%"),           U_CHAR("33% (Ultra perf.)"),   U_CHAR("33% (Ultra perf.)") },
};

// A value set by hand in openw3d.ini that the list doesn't offer gets an entry of its own: without it, opening
// and closing the menu would change the setting.
static int Add_Own_Choice (ComboBoxCtrlClass *combo, const unichar_t *format, int value)
{
	WideStringClass name;
	name.Format (format, value);
	const int index = combo->Add_String (name);
	combo->Set_Item_Data (index, uintptr_t(value));
	return index;
}

// Fills the render scale list with the names for this upscaler (RhiUpscaler value), selecting 'percent'.
static void Fill_Render_Scale_Combo (ComboBoxCtrlClass *combo, int upscaler, int percent)
{
	if (combo == nullptr) {
		return;
	}
	combo->Reset_Content ();
	int selected = -1;
	for (int i = 0; i < int(ARRAYSIZE(RenderScales)); ++i) {
		const unichar_t *name = RenderScales[i].Name;
		if (upscaler == int(RhiUpscaler::DLSS)) {
			name = RenderScales[i].DlssName;
		} else if (upscaler == int(RhiUpscaler::FSR)) {
			name = RenderScales[i].FsrName;
		}
		combo->Add_String (Local_Text (name));
		combo->Set_Item_Data (i, uintptr_t(RenderScales[i].Percent));
		if (RenderScales[i].Percent == percent) {
			selected = i;
		}
	}
	combo->Set_Curr_Sel (selected >= 0 ? selected : Add_Own_Choice (combo, U_CHAR("%d%%"), percent));
}

// FOV (0 = original in its right proportions, 1 = original stretched from 4:3), HUD scale (percent, 0 = automatic) and frame limit (0 = off) choices.
static const struct { int Value; const unichar_t *Name; } FovChoices[] = {
	{ 0, U_CHAR("Auto") }, { 1, U_CHAR("Original") }, { 75, U_CHAR("75") }, { 80, U_CHAR("80") }, { 85, U_CHAR("85") }, { 90, U_CHAR("90") },
	{ 95, U_CHAR("95") }, { 100, U_CHAR("100") }, { 110, U_CHAR("110") },
};
static const struct { int Value; const unichar_t *Name; } HudChoices[] = {
	{ 100, U_CHAR("100%") }, { 0, U_CHAR("Auto") }, { 125, U_CHAR("125%") }, { 150, U_CHAR("150%") }, { 175, U_CHAR("175%") }, { 200, U_CHAR("200%") },
};
static const struct { int Value; const unichar_t *Name; } DrawDistanceChoices[] = {
	{ 100, U_CHAR("Original") }, { 150, U_CHAR("150%") }, { 200, U_CHAR("200%") }, { 300, U_CHAR("300%") },
};

static const struct { int Value; const unichar_t *Name; } FogChoices[] = {
	{ 0, U_CHAR("Off") }, { 1, U_CHAR("Low") }, { 2, U_CHAR("Medium") }, { 3, U_CHAR("High") },
};

static const struct { int Value; const unichar_t *Name; } FpsChoices[] = {
	{ 0, U_CHAR("Off") }, { 30, U_CHAR("30") }, { 60, U_CHAR("60") }, { 120, U_CHAR("120") }, { 144, U_CHAR("144") },
	{ 165, U_CHAR("165") }, { 240, U_CHAR("240") },
};

template <typename T, int N>
static void Fill_Choice_Combo (ComboBoxCtrlClass *combo, const T (&choices)[N], int current, const unichar_t *format = U_CHAR("%d"))
{
	if (combo == nullptr) {
		return;
	}
	int selected = -1;
	for (int i = 0; i < N; ++i) {
		combo->Add_String (Local_Text (choices[i].Name));
		combo->Set_Item_Data (i, uintptr_t(choices[i].Value));
		if (choices[i].Value == current) {
			selected = i;
		}
	}
	combo->Set_Curr_Sel (selected >= 0 ? selected : Add_Own_Choice (combo, format, current));
}

static bool Get_Choice (ComboBoxCtrlClass *combo, int &value)
{
	if (combo == nullptr || combo->Get_Curr_Sel () < 0) {
		return false;
	}
	value = int(combo->Get_Item_Data (combo->Get_Curr_Sel ()));
	return true;
}

//
// OpenW3D: resolutions offered on the Video tab: the display's reported modes plus common modern
// sizes (16:9, 16:10, 21:9, 32:9), and the current one. Which ones fit depends on the display mode:
//  - windowed: no larger than the monitor the game is on (a window can't be bigger);
//  - borderless (scaled to the monitor): with Vulkan any size, also above the monitor (renders more
//    pixels and scales down, i.e. supersampling) and other shapes (letterboxed); D3D9 stretches, so
//    only sizes of the monitor's shape up to its size;
//  - fullscreen switches the monitor to the resolution, so only the modes the display reports.
// Reported modes of odd shapes (TV modes, 1176x664, ...) and below 1280x720 are left out. Largest first. Item data is (width << 16) | height.
//
static const int ModernResolutions[][2] = {
	{ 1280, 720 }, { 1600, 900 }, { 1920, 1080 }, { 2560, 1440 }, { 3200, 1800 }, { 3840, 2160 },	// 16:9
	{ 1280, 800 }, { 1440, 900 }, { 1680, 1050 }, { 1920, 1200 }, { 2560, 1600 }, { 3840, 2400 },	// 16:10
	{ 2560, 1080 }, { 3440, 1440 }, { 3840, 1600 }, { 5120, 2160 },										// 21:9
	{ 3840, 1080 }, { 5120, 1440 },																				// 32:9
};

static const unichar_t *Aspect_Name (int width, int height)
{
	const float aspect = float(width) / float(height);
	struct { float Value; const unichar_t *Name; } names[] = {
		{ 4.0f / 3.0f, U_CHAR("4:3") }, { 5.0f / 4.0f, U_CHAR("5:4") }, { 16.0f / 10.0f, U_CHAR("16:10") },
		{ 16.0f / 9.0f, U_CHAR("16:9") }, { 64.0f / 27.0f, U_CHAR("21:9") }, { 43.0f / 18.0f, U_CHAR("21:9") },
		{ 12.0f / 5.0f, U_CHAR("21:9") }, { 32.0f / 9.0f, U_CHAR("32:9") },
	};
	for (const auto &entry : names) {
		if (fabsf (aspect - entry.Value) < 0.02f) {
			return entry.Name;
		}
	}
	return nullptr;
}

static void Fill_Resolution_Combo (ComboBoxCtrlClass *combo, int cur_width, int cur_height, int mode)
{
	if (combo == nullptr) {
		return;
	}
	combo->Reset_Content ();
	const bool windowed = (mode == DX8Wrapper::DISPLAY_MODE_WINDOWED);
	const bool borderless = (mode == DX8Wrapper::DISPLAY_MODE_BORDERLESS);

	// The monitor the game window is on.
	int monitor_w = ::GetSystemMetrics (SM_CXSCREEN);
	int monitor_h = ::GetSystemMetrics (SM_CYSCREEN);
	MONITORINFO info = { sizeof (MONITORINFO) };
	if (MainWindow != nullptr && ::GetMonitorInfo (::MonitorFromWindow (MainWindow, MONITOR_DEFAULTTOPRIMARY), &info)) {
		monitor_w = info.rcMonitor.right - info.rcMonitor.left;
		monitor_h = info.rcMonitor.bottom - info.rcMonitor.top;
	}
	const bool any_size = borderless;	// borderless scales whatever it renders (letterboxed)
	auto fits = [&] (int w, int h) {
		if (any_size) {
			return true;
		}
		return w <= monitor_w && h <= monitor_h;
	};

	std::vector<std::pair<int, int>> sizes;
	const DynamicVectorClass<ResolutionDescClass> &resos = WW3D::Get_Render_Device_Desc ().Enumerate_Resolutions ();
	for (int i = 0; i < resos.Count (); ++i) {
		if (resos[i].Width >= 1280 && resos[i].Height >= 720 && resos[i].Width <= monitor_w && resos[i].Height <= monitor_h &&
			Aspect_Name (resos[i].Width, resos[i].Height) != nullptr && fits (resos[i].Width, resos[i].Height)) {	// standard shapes only (no TV / odd modes)
			sizes.emplace_back (resos[i].Width, resos[i].Height);
		}
	}
	if (windowed || borderless) {
		for (const auto &size : ModernResolutions) {
			if (fits (size[0], size[1])) {
				sizes.emplace_back (size[0], size[1]);
			}
		}
	}
	if (sizes.empty ()) {
		sizes.emplace_back (monitor_w, monitor_h);
	}
	if (mode == DX8Wrapper::Get_Display_Mode ()) {
		sizes.emplace_back (cur_width, cur_height);	// the one in use, even if it isn't listed otherwise
	}
	std::sort (sizes.begin (), sizes.end (), [] (const std::pair<int, int> &a, const std::pair<int, int> &b) {
		return a.first != b.first ? a.first > b.first : a.second > b.second;	// largest (modern, native) first
	});
	sizes.erase (std::unique (sizes.begin (), sizes.end ()), sizes.end ());

	// Keep the size if this mode offers it, else the monitor's own size.
	int selected = -1, native = 0;
	for (size_t i = 0; i < sizes.size (); ++i) {
		WideStringClass text;
		const unichar_t *aspect = Aspect_Name (sizes[i].first, sizes[i].second);
		if (aspect != nullptr) {
			text.Format (U_CHAR("%d x %d  (%s)"), sizes[i].first, sizes[i].second, aspect);
		} else {
			text.Format (U_CHAR("%d x %d"), sizes[i].first, sizes[i].second);
		}
		if (sizes[i].first == monitor_w && sizes[i].second == monitor_h) {
			text += Local_Text (U_CHAR("  - native"));
			native = int(i);
		}
		combo->Add_String (text);
		combo->Set_Item_Data (int(i), (uintptr_t(sizes[i].first) << 16) | uintptr_t(sizes[i].second));
		if (sizes[i].first == cur_width && sizes[i].second == cur_height) {
			selected = int(i);
		}
	}
	combo->Set_Curr_Sel (selected >= 0 ? selected : native);
}

static void Fill_Display_Mode_Combo (ComboBoxCtrlClass *combo, int mode)
{
	if (combo == nullptr) {
		return;
	}
	const struct { const unichar_t *Name; int Mode; } modes[] = {
		{ U_CHAR("Fullscreen"), DX8Wrapper::DISPLAY_MODE_FULLSCREEN },
		{ U_CHAR("Borderless window"), DX8Wrapper::DISPLAY_MODE_BORDERLESS },
		{ U_CHAR("Windowed"), DX8Wrapper::DISPLAY_MODE_WINDOWED },
	};
	for (int i = 0; i < 3; ++i) {
		combo->Add_String (Local_Text (modes[i].Name));
		combo->Set_Item_Data (i, uintptr_t(modes[i].Mode));
		if (modes[i].Mode == mode) {
			combo->Set_Curr_Sel (i);
		}
	}
}

static int Selected_Display_Mode (ComboBoxCtrlClass *combo)
{
	if (combo == nullptr || combo->Get_Curr_Sel () < 0) {
		return DX8Wrapper::Get_Display_Mode ();
	}
	return int(combo->Get_Item_Data (combo->Get_Curr_Sel ()));
}

int DlgConfigVideoTabClass::GammaLevel		  = GAMMA_SLIDER_DEFAULT;
int DlgConfigVideoTabClass::BrightnessLevel = BRIGHTNESS_SLIDER_DEFAULT;
int DlgConfigVideoTabClass::ContrastLevel	  = CONTRAST_SLIDER_DEFAULT;
int DlgConfigVideoTabClass::PendingWidth	  = 0;
int DlgConfigVideoTabClass::PendingHeight  = 0;
int DlgConfigVideoTabClass::PendingMode	  = -1;
bool DlgConfigVideoTabClass::PendingConfirm = false;


////////////////////////////////////////////////////////////////
//
//	DlgConfigVideoTabClass
//
////////////////////////////////////////////////////////////////
DlgConfigVideoTabClass::DlgConfigVideoTabClass (void)	:
	ChildDialogClass (GetRenegadeDialog(RenegadeDialogID::IDD_CONFIG_VIDEO)),
	UpdateGamma (true)
{
	return ;
}


////////////////////////////////////////////////////////////////
//
//	~DlgConfigVideoTabClass
//
////////////////////////////////////////////////////////////////
DlgConfigVideoTabClass::~DlgConfigVideoTabClass (void)
{
	return ;
}


////////////////////////////////////////////////////////////////
//
//	On_Init_Dialog
//
////////////////////////////////////////////////////////////////
void
DlgConfigVideoTabClass::On_Init_Dialog (void)
{
	//
	//	Get the name of the render device
	//
	int curr_device					= WW3D::Get_Render_Device ();
	StringClass ascii_device_name	= WW3D::Get_Render_Device_Name (curr_device);

	WideStringClass device_name;
	device_name.Convert_From (ascii_device_name);

	//
	//	Get the current resolution
	//
	int width			= 0;
	int height			= 0;
	int bits				= 0;
	bool is_windowed	= false;
	WW3D::Get_Device_Resolution (width, height, bits, is_windowed);


	//
	//	Put the data into the dialog
	//
	Set_Dlg_Item_Text (IDC_DISPLAY_DRIVER, device_name);
	ShownMode = DX8Wrapper::Get_Display_Mode ();
	Fill_Display_Mode_Combo ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_DISPLAY_MODE_COMBO), ShownMode);
	Fill_Resolution_Combo ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_RESOLUTION), width, height, ShownMode);
	ShownWidth = width;
	ShownHeight = height;
	if (ComboBoxCtrlClass *languages = (ComboBoxCtrlClass *)Get_Dlg_Item (IDC_LANGUAGE_COMBO)) {
		for (int i = 0; i < GameLanguage::Get_Count (); ++i) {
			languages->Add_String (GameLanguage::Get_Name (i));
			languages->Set_Item_Data (i, uintptr_t(GameLanguage::Get_ID (i)));
			if (GameLanguage::Get_ID (i) == int(TranslateDBClass::Get_Current_Language ())) {
				languages->Set_Curr_Sel (i);
			}
		}
	}
	ShownLock = (cUserOptions::LockMouse.Get () != 0);
	Check_Dlg_Button (IDC_LOCK_MOUSE_CHECK, ShownLock);
	Enable_Dlg_Item (IDC_DISPLAY_DRIVER,	false);

	SliderCtrlClass *slider;

	// To avoid partial (and incorrect) gamma updates, disable it until all values have been correctly set.
	UpdateGamma = false;

	//
	//	Configure the gamma slider
	//
	slider = (SliderCtrlClass *)Get_Dlg_Item (IDC_GAMMA_SLIDER);
	slider->Set_Range (GAMMA_SLIDER_MIN, GAMMA_SLIDER_MAX);
	slider->Set_Pos (GammaLevel);

	//
	//	Configure the brightness slider
	//
	slider = (SliderCtrlClass *)Get_Dlg_Item (IDC_BRIGHTNESS_SLIDER);
	slider->Set_Range (BRIGHTNESS_SLIDER_MIN, BRIGHTNESS_SLIDER_MAX);
	slider->Set_Pos (BrightnessLevel);

	//
	//	Configure the contrast slider
	//
	slider = (SliderCtrlClass *)Get_Dlg_Item (IDC_CONTRAST_SLIDER);
	slider->Set_Range (CONTRAST_SLIDER_MIN, CONTRAST_SLIDER_MAX);

	// Now the gamma can take effect.
	UpdateGamma = true;
	slider->Set_Pos (ContrastLevel);

	ChildDialogClass::On_Init_Dialog ();
	return ;
}


////////////////////////////////////////////////////////////////
//
//	On_End_Dialog
//
////////////////////////////////////////////////////////////////
void
DlgConfigVideoTabClass::On_Destroy (void)
{
	GammaLevel		 = ((SliderCtrlClass *)Get_Dlg_Item (IDC_GAMMA_SLIDER))->Get_Pos();
	BrightnessLevel = ((SliderCtrlClass *)Get_Dlg_Item (IDC_BRIGHTNESS_SLIDER))->Get_Pos();
	ContrastLevel	 = ((SliderCtrlClass *)Get_Dlg_Item (IDC_CONTRAST_SLIDER))->Get_Pos();

	// OpenW3D: mouse lock applies at once.
	const bool lock = Is_Dlg_Button_Checked (IDC_LOCK_MOUSE_CHECK);
	if (lock != ShownLock) {
		cUserOptions::LockMouse.Set (lock ? 1 : 0);
		DirectInput::Set_Mouse_Lock (lock);
	}

	// OpenW3D: a new language, resolution or display mode applies when the configuration screen closes.
	int language = 0;
	if (Get_Choice ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_LANGUAGE_COMBO), language)) {
		GameLanguage::Request (language);
	}
	const int mode = Selected_Display_Mode ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_DISPLAY_MODE_COMBO));
	ComboBoxCtrlClass *combo = (ComboBoxCtrlClass *)Get_Dlg_Item (IDC_RESOLUTION);
	if (combo != nullptr && combo->Get_Curr_Sel () >= 0) {
		const uintptr_t data = combo->Get_Item_Data (combo->Get_Curr_Sel ());
		// Only a choice made here: if the resolution changed some other way while the tab was open
		// (console, test hook), the stale selection must not switch it back.
		const int w = int(data >> 16);
		const int h = int(data & 0xFFFF);
		if (w != ShownWidth || h != ShownHeight || mode != ShownMode) {
			PendingWidth = w;
			PendingHeight = h;
			PendingMode = (mode != ShownMode) ? mode : -1;
			PendingConfirm = true;
		}
	}
}


////////////////////////////////////////////////////////////////
//
//	On_ComboBoxCtrl_Sel_Change (OpenW3D): the display mode decides which resolutions are offered
//
////////////////////////////////////////////////////////////////
void
DlgConfigVideoTabClass::On_ComboBoxCtrl_Sel_Change (ComboBoxCtrlClass *combo_ctrl, int ctrl_id, int old_sel, int new_sel)
{
	if (ctrl_id == IDC_DISPLAY_MODE_COMBO) {
		ComboBoxCtrlClass *res = (ComboBoxCtrlClass *)Get_Dlg_Item (IDC_RESOLUTION);
		int w = ShownWidth, h = ShownHeight;
		if (res != nullptr && res->Get_Curr_Sel () >= 0) {
			const uintptr_t data = res->Get_Item_Data (res->Get_Curr_Sel ());
			w = int(data >> 16);
			h = int(data & 0xFFFF);
		}
		Fill_Resolution_Combo (res, w, h, Selected_Display_Mode (combo_ctrl));
	}
	Update_Note ();
	ChildDialogClass::On_ComboBoxCtrl_Sel_Change (combo_ctrl, ctrl_id, old_sel, new_sel);
}


////////////////////////////////////////////////////////////////
//
//	Update_Note (OpenW3D): how to apply what was changed; empty until something was
//
////////////////////////////////////////////////////////////////
void
DlgConfigVideoTabClass::Update_Note (void)
{
	ComboBoxCtrlClass *res = (ComboBoxCtrlClass *)Get_Dlg_Item (IDC_RESOLUTION);
	bool display = Selected_Display_Mode ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_DISPLAY_MODE_COMBO)) != ShownMode;
	if (res != nullptr && res->Get_Curr_Sel () >= 0) {
		const uintptr_t data = res->Get_Item_Data (res->Get_Curr_Sel ());
		display = display || int(data >> 16) != ShownWidth || int(data & 0xFFFF) != ShownHeight;
	}
	int id = int(TranslateDBClass::Get_Current_Language ());
	Get_Choice ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_LANGUAGE_COMBO), id);
	const bool language = id != int(TranslateDBClass::Get_Current_Language ());

	DialogControlClass *note = Get_Dlg_Item (IDC_VIDEO_NOTE);
	if (display || language) {
		note->Set_Text (Local_Text (display && language ? U_CHAR("Press Back to apply the changes.") :
			display ? U_CHAR("Press Back to apply the new resolution or display mode.") : U_CHAR("Press Back to change the language.")));
	}
	note->Show (display || language);
}


////////////////////////////////////////////////////////////////
//
//	Apply_Pending_Resolution (OpenW3D)
//
////////////////////////////////////////////////////////////////
void
DlgConfigVideoTabClass::Apply_Pending_Resolution (void)
{
	if (PendingWidth <= 0 || PendingHeight <= 0) {
		return;
	}
	const int width = PendingWidth;
	const int height = PendingHeight;
	const int cur_mode = DX8Wrapper::Get_Display_Mode ();
	const int mode = (PendingMode >= 0) ? PendingMode : cur_mode;
	PendingWidth = PendingHeight = 0;
	PendingMode = -1;
	const bool confirm = PendingConfirm;
	PendingConfirm = false;

	int cur_width = 0, cur_height = 0, bits = 0;
	bool windowed = false;
	WW3D::Get_Device_Resolution (cur_width, cur_height, bits, windowed);
	if (width == cur_width && height == cur_height && mode == cur_mode) {
		return;
	}

	static const char *mode_names[] = { "fullscreen", "windowed", "borderless" };
	if (mode != cur_mode) {
		if (!DX8Wrapper::Set_Display_Mode (mode, width, height)) {
			WWRELEASE_SAY (("Display mode change to %s %d x %d failed, back to %s %d x %d\n", mode_names[mode], width, height,
				mode_names[cur_mode], cur_width, cur_height));
			DX8Wrapper::Set_Display_Mode (cur_mode, cur_width, cur_height);
			return;
		}
	} else if (WW3D::Set_Device_Resolution (width, height, -1, -1, true) != WW3D_ERROR_OK) {
		WWRELEASE_SAY (("Resolution change to %d x %d failed, keeping %d x %d\n", width, height, cur_width, cur_height));
		WW3D::Set_Device_Resolution (cur_width, cur_height, -1, -1, true);
		return;
	}
	Render2DClass::Set_Screen_Resolution (RectClass (0, 0, float(width), float(height)));
	Screen_Resolution_Changed ();		// HUD, fonts, text windows, radar...
	Screen_Resolution_Reopen_Menus ();	// open menus are laid out in pixels: rebuild them
	WW3D::Registry_Save_Render_Device (APPLICATION_SUB_KEY_NAME_RENDER);
	WWRELEASE_SAY (("Resolution changed to %d x %d, %s\n", width, height, mode_names[mode]));
	if (confirm) {
		OptionNotes::Confirm_Resolution (cur_mode, cur_width, cur_height);
	}
}


////////////////////////////////////////////////////////////////
//
//	On_SliderCtrl_Pos_Changed
//
////////////////////////////////////////////////////////////////
void
DlgConfigVideoTabClass::On_SliderCtrl_Pos_Changed
(
	SliderCtrlClass *	slider_ctrl,
	int					ctrl_id,
	int					/* new_pos */
)
{
	const unichar_t *formatstring = U_CHAR("%.2f");

	WideStringClass settingstring;

	if (UpdateGamma) {

		int g, b, c;

	 	g = ((SliderCtrlClass *)Get_Dlg_Item (IDC_GAMMA_SLIDER))->Get_Pos();
		b = ((SliderCtrlClass *)Get_Dlg_Item (IDC_BRIGHTNESS_SLIDER))->Get_Pos();
		c = ((SliderCtrlClass *)Get_Dlg_Item (IDC_CONTRAST_SLIDER))->Get_Pos();
		Update_Gamma (g, b, c);
	}

	switch (ctrl_id) {

		case IDC_GAMMA_SLIDER:
			settingstring.Format (formatstring, Gamma_Scale (slider_ctrl->Get_Pos()));
			Set_Dlg_Item_Text (IDC_GAMMA_SETTING, settingstring);
			break;

		case IDC_BRIGHTNESS_SLIDER:
			settingstring.Format (formatstring, Gamma_Scale (slider_ctrl->Get_Pos()));
			Set_Dlg_Item_Text (IDC_BRIGHTNESS_SETTING, settingstring);
			break;

		case IDC_CONTRAST_SLIDER:
			settingstring.Format (formatstring, Gamma_Scale (slider_ctrl->Get_Pos()));
			Set_Dlg_Item_Text (IDC_CONTRAST_SETTING, settingstring);
			break;

		default:
			// Do nothing.
			break;
	}

	return ;
}




////////////////////////////////////////////////////////////////
//
//	DlgConfigEnhancementsTabClass (OpenW3D): upscaler, view and
// renderer enhancement options.
//
////////////////////////////////////////////////////////////////
DlgConfigEnhancementsTabClass::DlgConfigEnhancementsTabClass (void)	:
	ChildDialogClass (GetRenegadeDialog(RenegadeDialogID::IDD_CONFIG_ENHANCEMENTS))
{
}

void
DlgConfigEnhancementsTabClass::On_Init_Dialog (void)
{
	//
	//	Upscaler options (saved to the config, used at the next start)
	//
	ComboBoxCtrlClass *combo = (ComboBoxCtrlClass *)Get_Dlg_Item (IDC_UPSCALER_COMBO);
	if (combo != nullptr) {
		combo->Add_String (Local_Text (U_CHAR("Off (bilinear)")));
		combo->Add_String (Local_Text (U_CHAR("TAAU (built-in)")));
		combo->Add_String (U_CHAR("NVIDIA DLSS"));
		combo->Add_String (U_CHAR("AMD FSR"));
	}
	{
		// DLAA is DLSS at 100% (an older config may say UPSCALER_OPTION_DLAA).
		int upscaler = cUserOptions::Upscaler.Get ();
		int percent = cUserOptions::RenderScalePercent.Get ();
		if (upscaler == UPSCALER_OPTION_DLAA) {
			upscaler = int(RhiUpscaler::DLSS);
			percent = 100;
		}
		if (upscaler < 0 || upscaler > int(RhiUpscaler::FSR)) {
			upscaler = 0;
		}
		if (combo != nullptr) {
			combo->Set_Curr_Sel (upscaler);
		}
		Fill_Render_Scale_Combo ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_RENDER_SCALE_COMBO), upscaler, percent);
	}
	Check_Dlg_Button (IDC_RT_SHADOWS_CHECK, cUserOptions::RayTracedShadows.Get () != 0);
	Check_Dlg_Button (IDC_RT_AO_CHECK, cUserOptions::RayTracedAO.Get () != 0);
	Check_Dlg_Button (IDC_RT_REFLECTIONS_CHECK, cUserOptions::RayTracedReflections.Get () != 0);
	Check_Dlg_Button (IDC_RT_GI_CHECK, cUserOptions::RayTracedGI.Get () != 0);
	Check_Dlg_Button (IDC_RT_RELIGHT_CHECK, cUserOptions::RayTracedRelight.Get () != 0);
	Check_Dlg_Button (IDC_BUMP_MAPS_CHECK, cUserOptions::BumpMaps.Get () != 0);
	Check_Dlg_Button (IDC_SMOOTH_SILHOUETTES_CHECK, cUserOptions::SmoothSilhouettes.Get () != 0);
	Check_Dlg_Button (IDC_SOFT_PARTICLES_CHECK, cUserOptions::SoftParticles.Get () != 0);
	Fill_Choice_Combo ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_FOG_QUALITY_COMBO), FogChoices,
		cUserOptions::VolumetricFog.Get () != 0 ? std::min (std::max (cUserOptions::VolumetricFogQuality.Get (), 1), 3) : 0);
	Check_Dlg_Button (IDC_VOLUMETRIC_SMOKE_CHECK, cUserOptions::VolumetricSmoke.Get () != 0);
	Check_Dlg_Button (IDC_HD_TEXTURES_CHECK, cUserOptions::HDTexturesOption.Get () != 0);
	Check_Dlg_Button (IDC_DYNAMIC_LIGHTS_CHECK, cUserOptions::DynamicLights.Get () != 0);
	Check_Dlg_Button (IDC_EMISSIVE_LIGHTS_CHECK, cUserOptions::EmissiveLights.Get () != 0);
	Check_Dlg_Button (IDC_WATER_CHECK, cUserOptions::Water.Get () != 0);
	Check_Dlg_Button (IDC_GRASS_CHECK, cUserOptions::Grass.Get () != 0);
	Check_Dlg_Button (IDC_HDR_CHECK, cUserOptions::Hdr.Get () != 0);
	Check_Dlg_Button (IDC_LIT_DECALS_CHECK, cUserOptions::LitDecals.Get () != 0);
	Check_Dlg_Button (IDC_MOTION_BLUR_CHECK, cUserOptions::MotionBlur.Get () != 0);
	Check_Dlg_Button (IDC_DEPTH_OF_FIELD_CHECK, cUserOptions::DepthOfField.Get () != 0);
	Check_Dlg_Button (IDC_MAX_LOD_CHECK, cUserOptions::MaxLodDetail.Get () != 0);
	Check_Dlg_Button (IDC_REFLEX_CHECK, cUserOptions::Reflex.Get () != 0);
	Check_Dlg_Button (IDC_RAW_MOUSE_CHECK, cUserOptions::RawMouse.Get () != 0);
	Check_Dlg_Button (IDC_HEADPHONE_AUDIO_CHECK, cUserOptions::HeadphoneAudio.Get () != 0);
	Check_Dlg_Button (IDC_REVERB_CHECK, cUserOptions::Reverb.Get () != 0);
	Check_Dlg_Button (IDC_DEBRIS_CHECK, cUserOptions::Debris.Get () != 0);
	Get_Dlg_Item (IDC_RESTART_NOTE)->Set_Text_Color (Vector3 (1.0F, 1.0F, 1.0F));
	Fill_Choice_Combo ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_DRAW_DISTANCE_COMBO), DrawDistanceChoices, cUserOptions::DrawDistance.Get (), U_CHAR("%d%%"));
	Fill_Choice_Combo ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_FOV_COMBO), FovChoices, cUserOptions::FieldOfView.Get ());
	Fill_Choice_Combo ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_HUD_SCALE_COMBO), HudChoices, cUserOptions::HudScale.Get (), U_CHAR("%d%%"));
	Fill_Choice_Combo ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_MAX_FPS_COMBO), FpsChoices, cUserOptions::MaxFps.Get ());

	ChildDialogClass::On_Init_Dialog ();
}

void
DlgConfigEnhancementsTabClass::On_ComboBoxCtrl_Sel_Change (ComboBoxCtrlClass *combo_ctrl, int ctrl_id, int old_sel, int new_sel)
{
	if (ctrl_id == IDC_UPSCALER_COMBO) {
		// The quality names follow the upscaler (100% is DLAA with DLSS); the chosen scale stays.
		ComboBoxCtrlClass *scale = (ComboBoxCtrlClass *)Get_Dlg_Item (IDC_RENDER_SCALE_COMBO);
		int percent = 100;
		if (scale != nullptr && scale->Get_Curr_Sel () >= 0) {
			percent = int(scale->Get_Item_Data (scale->Get_Curr_Sel ()));
		}
		Fill_Render_Scale_Combo (scale, new_sel, percent);
	}
	ChildDialogClass::On_ComboBoxCtrl_Sel_Change (combo_ctrl, ctrl_id, old_sel, new_sel);
}

void
DlgConfigEnhancementsTabClass::On_Destroy (void)
{
	ComboBoxCtrlClass *combo = (ComboBoxCtrlClass *)Get_Dlg_Item (IDC_UPSCALER_COMBO);
	if (combo != nullptr && combo->Get_Curr_Sel () >= 0) {
		OptionNotes::Set_Restart_Option (cUserOptions::Upscaler, "Upscaler", combo->Get_Curr_Sel ());
	}
	combo = (ComboBoxCtrlClass *)Get_Dlg_Item (IDC_RENDER_SCALE_COMBO);
	if (combo != nullptr && combo->Get_Curr_Sel () >= 0) {
		OptionNotes::Set_Restart_Option (cUserOptions::RenderScalePercent, "RenderScalePercent", int(combo->Get_Item_Data (combo->Get_Curr_Sel ())));
	}
	OptionNotes::Set_Restart_Option (cUserOptions::RayTracedShadows, "RayTracedShadows", Is_Dlg_Button_Checked (IDC_RT_SHADOWS_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::RayTracedAO, "RayTracedAO", Is_Dlg_Button_Checked (IDC_RT_AO_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::RayTracedReflections, "RayTracedReflections", Is_Dlg_Button_Checked (IDC_RT_REFLECTIONS_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::RayTracedGI, "RayTracedGI", Is_Dlg_Button_Checked (IDC_RT_GI_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::RayTracedRelight, "RayTracedRelight", Is_Dlg_Button_Checked (IDC_RT_RELIGHT_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::BumpMaps, "BumpMaps", Is_Dlg_Button_Checked (IDC_BUMP_MAPS_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::SmoothSilhouettes, "SmoothSilhouettes", Is_Dlg_Button_Checked (IDC_SMOOTH_SILHOUETTES_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::SoftParticles, "SoftParticles", Is_Dlg_Button_Checked (IDC_SOFT_PARTICLES_CHECK) ? 1 : 0);
	{
		int fog = 0;		// the switch and the quality are separate settings
		if (Get_Choice ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_FOG_QUALITY_COMBO), fog)) {
			OptionNotes::Set_Restart_Option (cUserOptions::VolumetricFog, "VolumetricFog", fog != 0 ? 1 : 0);
			if (fog != 0) {
				OptionNotes::Set_Restart_Option (cUserOptions::VolumetricFogQuality, "VolumetricFogQuality", fog);
			}
		}
	}
	OptionNotes::Set_Restart_Option (cUserOptions::VolumetricSmoke, "VolumetricSmoke", Is_Dlg_Button_Checked (IDC_VOLUMETRIC_SMOKE_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::HDTexturesOption, "HDTexturesOption", Is_Dlg_Button_Checked (IDC_HD_TEXTURES_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::DynamicLights, "DynamicLights", Is_Dlg_Button_Checked (IDC_DYNAMIC_LIGHTS_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::EmissiveLights, "EmissiveLights", Is_Dlg_Button_Checked (IDC_EMISSIVE_LIGHTS_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::Water, "Water", Is_Dlg_Button_Checked (IDC_WATER_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::Grass, "Grass", Is_Dlg_Button_Checked (IDC_GRASS_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::Hdr, "Hdr", Is_Dlg_Button_Checked (IDC_HDR_CHECK) ? 1 : 0);
	OptionNotes::Set_Restart_Option (cUserOptions::LitDecals, "LitDecals", Is_Dlg_Button_Checked (IDC_LIT_DECALS_CHECK) ? 1 : 0);
	// Motion blur and depth of field are read every frame: they apply at once.
	cUserOptions::MotionBlur.Set (Is_Dlg_Button_Checked (IDC_MOTION_BLUR_CHECK) ? 1 : 0);
	cUserOptions::DepthOfField.Set (Is_Dlg_Button_Checked (IDC_DEPTH_OF_FIELD_CHECK) ? 1 : 0);
	Rhi_Set_Enhancement (RhiEnhancement::MOTION_BLUR, cUserOptions::MotionBlur.Get () != 0);
	Rhi_Set_Enhancement (RhiEnhancement::DEPTH_OF_FIELD, cUserOptions::DepthOfField.Get () != 0);
	// Draw distance and LOD detail apply at once too (camera and weather pick them up next frame).
	cUserOptions::MaxLodDetail.Set (Is_Dlg_Button_Checked (IDC_MAX_LOD_CHECK) ? 1 : 0);
	cUserOptions::Debris.Set (Is_Dlg_Button_Checked (IDC_DEBRIS_CHECK) ? 1 : 0);
	DebrisManager::Set_Enabled (cUserOptions::Debris.Get () != 0);
	// Raw mouse applies after a restart; headphone audio and reverb switch live.
	OptionNotes::Set_Restart_Option (cUserOptions::RawMouse, "RawMouse", Is_Dlg_Button_Checked (IDC_RAW_MOUSE_CHECK) ? 1 : 0);
	{
		const bool headphones = Is_Dlg_Button_Checked (IDC_HEADPHONE_AUDIO_CHECK);
		if (headphones != (cUserOptions::HeadphoneAudio.Get () != 0)) {
			cUserOptions::HeadphoneAudio.Set (headphones ? 1 : 0);
			WWAudioClass::Set_Headphone_Mode (headphones);
		}
		const bool reverb = Is_Dlg_Button_Checked (IDC_REVERB_CHECK);
		if (reverb != (cUserOptions::Reverb.Get () != 0)) {
			cUserOptions::Reverb.Set (reverb ? 1 : 0);
			WWAudioClass::Set_Reverb_Enabled (reverb);
		}
	}
	// Reflex: the checkbox is on/off (boost only from the command line); on takes effect after a restart.
	{
		const bool reflex = Is_Dlg_Button_Checked (IDC_REFLEX_CHECK);
		if (reflex != (cUserOptions::Reflex.Get () != 0)) {
			OptionNotes::Set_Restart_Option (cUserOptions::Reflex, "Reflex", reflex ? 1 : 0);
		}
	}
	PhysicsSceneClass::Set_Max_LOD_Detail (cUserOptions::MaxLodDetail.Get () != 0);
	{
		int distance = 0;
		if (Get_Choice ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_DRAW_DISTANCE_COMBO), distance)) {
			cUserOptions::DrawDistance.Set (distance);
			PhysicsSceneClass::Set_Draw_Distance_Scale (float(distance) / 100.0f);
		}
	}
	// These three take effect at once.
	int value = 0;
	if (Get_Choice ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_FOV_COMBO), value)) {
		cUserOptions::FieldOfView.Set (value);
		CCameraClass::Set_Field_Of_View (float(value));
	}
	if (Get_Choice ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_HUD_SCALE_COMBO), value)) {
		cUserOptions::HudScale.Set (value);
		Render2DClass::Set_UI_Scale (float(value) / 100.0f);
		HUD_Scale_Changed ();
	}
	if (Get_Choice ((ComboBoxCtrlClass *)Get_Dlg_Item (IDC_MAX_FPS_COMBO), value)) {
		cUserOptions::MaxFps.Set (value);
		TimeManager::Set_Max_Fps (float(value));
	}
}
