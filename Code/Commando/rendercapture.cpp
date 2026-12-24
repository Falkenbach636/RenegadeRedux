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

#include <algorithm>
#include "dlgconfigvideotab.h"
#include "rendercapture.h"
#include "nettest.h"

#include "ccamera.h"
#include "combat.h"
#include "dlgmainmenu.h"
#include "dlgtechoptions.h"
#include "dx8wrapper.h"
#include "gameinitmgr.h"
#include "campaign.h"
#include "savegame.h"
#include "gamedata.h"
#include "god.h"
#include "WWAudio.h"
#include "renegadedialogmgr.h"
#include "dialogmgr.h"
#include "movie.h"
#include "gamemode.h"
#include "hud.h"
#include "directinput.h"
#include "input.h"
#include "mainloop.h"
#include "pscene.h"
#include "physcoltest.h"
#include "soldier.h"
#include "gameobjmanager.h"
#include "vehicle.h"
#include "explosion.h"
#include "assetmgr.h"
#include "objlibrary.h"
#include "physicalgameobj.h"
#include "part_emt.h"
#include "mesh.h"
#include "matinfo.h"
#include "movephys.h"
#include "encyclopediamgr.h"
#include "dlgevaencyclopedia.h"
#include "menutour.h"
#include "mapper.h"
#include "hanim.h"
#include "bullet.h"
#include "staticanimphys.h"
#include "weaponmanager.h"
#include "transientlights.h"
#include "traces.h"
#include "definitionmgr.h"
#include "combatchunkid.h"
#include <cctype>
#include "timemgr.h"
#include "ww3d.h"
#include "wwdebug.h"
#include "win.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{

struct CaptureView
{
	std::string Name;
	Vector3 Eye;
	Vector3 Target;
};

enum class CaptureState
{
	DISABLED,
	WAIT_MENU,
	WAIT_LEVEL,
	SETTLE,
	SETUP_VIEW,
	PLAY,
	PREROLL,
	CAPTURING,
	LEAVING,
	DONE,
};

// Settings
bool			Enabled = false;
std::string	MapName;
std::string	OutDir;
std::string	ViewsFile;
int			SettleFrames = 150;					// game frames at a fixed 1/30 s before freezing time

// Timing constants
const int	STEP_TICKS = TICKS_PER_SECOND / 30;
const int	MENU_WAIT_FRAMES = 30;				// frames to let the menu finish appearing
int			PrerollFrames = 3;					// frames rendered at a view before capturing (--capture-preroll)
bool		MenuShot = false;					// --capture-menu-shot: also save the main menu as menu.tga
int			PlaySeconds = 0;					// --capture-play N: after settling, run N s in real time with real focus, logging frame times
FILE			*PlayLog = nullptr;
std::chrono::steady_clock::time_point PlayStart;
double		PlayGameSeconds = 0.0;
const float	TIMEOUT_SECONDS = 300.0f;			// give up after 5 minutes of real time
const int	LEAVE_MAX_FRAMES = 600;			// frames to wait for the level to unload before exiting anyway

// Runtime state
CaptureState					State = CaptureState::DISABLED;
int								StateFrames = 0;
float							StartSeconds = 0.0f;
std::vector<CaptureView>	Views;
size_t							CurrentView = 0;
std::vector<std::string>	Manifest;
bool								AnyFailure = false;

const char *State_Name(CaptureState state)
{
	switch (state) {
		case CaptureState::DISABLED:		return "DISABLED";
		case CaptureState::WAIT_MENU:		return "WAIT_MENU";
		case CaptureState::WAIT_LEVEL:	return "WAIT_LEVEL";
		case CaptureState::SETTLE:			return "SETTLE";
		case CaptureState::SETUP_VIEW:	return "SETUP_VIEW";
		case CaptureState::PLAY:			return "PLAY";
		case CaptureState::PREROLL:		return "PREROLL";
		case CaptureState::CAPTURING:		return "CAPTURING";
		case CaptureState::LEAVING:		return "LEAVING";
		case CaptureState::DONE:			return "DONE";
	}
	return "?";
}

void Set_State(CaptureState state)
{
	State = state;
	StateFrames = 0;
}

std::string View_Path(const CaptureView &view)
{
	return (std::filesystem::path(OutDir) / (view.Name + ".tga")).string();
}

void Add_View(const char *name, const Vector3 &eye, const Vector3 &target)
{
	Views.push_back({name, eye, target});
}

bool Load_Views_File(void)
{
	std::ifstream in(ViewsFile);
	if (!in) {
		return false;
	}
	std::string line;
	while (std::getline(in, line)) {
		if (line.empty() || line[0] == '#') {
			continue;
		}
		char name[128] = {};
		float ex, ey, ez, tx, ty, tz;
		if (sscanf(line.c_str(), "%127s %f %f %f %f %f %f", name, &ex, &ey, &ez, &tx, &ty, &tz) == 7) {
			Add_View(name, Vector3(ex, ey, ez), Vector3(tx, ty, tz));
		}
	}
	return !Views.empty();
}

// OPENW3D_CAPTURE_FIND (with generated views or a views file).
static void Find_Objects(void)
{
	// OPENW3D_CAPTURE_FIND=<part of a preset name>: logs those objects (e.g. mission characters) with their
	// positions, and close-ups of the first four from two sides.
	if (const char *find = getenv("OPENW3D_CAPTURE_FIND")) {
		std::string want(find);
		std::transform(want.begin(), want.end(), want.begin(), [](unsigned char c) { return char(tolower(c)); });
		int found = 0;
		for (SLNode<BaseGameObj> *node = GameObjManager::Get_Game_Obj_List()->Head(); node != nullptr; node = node->Next()) {
			PhysicalGameObj *obj = node->Data()->As_PhysicalGameObj();
			if (obj == nullptr) {
				continue;
			}
			std::string name(obj->Get_Definition().Get_Name());
			std::string lower(name);
			std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(tolower(c)); });
			if (lower.find(want) == std::string::npos) {
				continue;
			}
			Vector3 pos;
			obj->Get_Position(&pos);
			// OPENW3D_CAPTURE_FIND_MOVE="x y z": the first one found is moved there first (e.g. into a building).
			float mx = 0.0f, my = 0.0f, mz = 0.0f;
			const char *move = getenv("OPENW3D_CAPTURE_FIND_MOVE");
			if (found == 0 && move != nullptr && sscanf(move, "%f %f %f", &mx, &my, &mz) == 3) {
				pos.Set(mx, my, mz);
				obj->Set_Position(pos);
			}
			char text[256];
			snprintf(text, sizeof(text), "found %s at %.2f %.2f %.2f", name.c_str(), pos.X, pos.Y, pos.Z);
			Manifest.push_back(text);
			if (found < 4) {
				const Vector3 target = pos + Vector3(0.0f, 0.0f, 1.0f);
				const std::string base = "find" + std::to_string(found);
				Add_View((base + "_a").c_str(), target + Vector3(2.2f, 1.3f, 0.5f), target);
				Add_View((base + "_b").c_str(), target + Vector3(-1.5f, -2.2f, 0.3f), target);
			}
			++found;
		}
		// Building parts too (by model name, e.g. "mct": the Master Control Terminals).
		RefPhysListIterator parts = PhysicsSceneClass::Get_Instance()->Get_Static_Anim_Object_Iterator();
		for (parts.First(); !parts.Is_Done(); parts.Next()) {
			RenderObjClass *model = parts.Peek_Obj()->Peek_Model();
			std::string name(model != nullptr && model->Get_Name() != nullptr ? model->Get_Name() : "");
			std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(tolower(c)); });
			if (name.find(want) == std::string::npos) {
				continue;
			}
			const Matrix3D &tm = model->Get_Transform();
			const Vector3 pos = tm.Get_Translation();
			const float frame = parts.Peek_Obj()->As_StaticAnimPhysClass() != nullptr ?
				parts.Peek_Obj()->As_StaticAnimPhysClass()->Get_Animation_Manager().Get_Current_Frame() : -1.0f;
			char text[256];
			snprintf(text, sizeof(text), "found %s at %.2f %.2f %.2f frame %.1f x %.2f %.2f y %.2f %.2f", name.c_str(), pos.X, pos.Y, pos.Z, frame,
				tm.Get_X_Vector().X, tm.Get_X_Vector().Y, tm.Get_Y_Vector().X, tm.Get_Y_Vector().Y);
			Manifest.push_back(text);
		}
	}
}

void Generate_Views(void)
{
	// Overview shots from above each corner of the level, looking at the middle.
	Vector3 wmin, wmax;
	PhysicsSceneClass::Get_Instance()->Get_Level_Extents(wmin, wmax);
	const Vector3 center = (wmin + wmax) * 0.5f;
	const Vector3 size = wmax - wmin;
	const float ground = wmin.Z + size.Z * 0.25f;
	const float height = wmin.Z + size.Z * 0.75f;
	const Vector3 target(center.X, center.Y, ground);
	const float inset = 0.2f;

	Add_View("overview_sw", Vector3(wmin.X + size.X * inset, wmin.Y + size.Y * inset, height), target);
	Add_View("overview_se", Vector3(wmax.X - size.X * inset, wmin.Y + size.Y * inset, height), target);
	Add_View("overview_ne", Vector3(wmax.X - size.X * inset, wmax.Y - size.Y * inset, height), target);
	Add_View("overview_nw", Vector3(wmin.X + size.X * inset, wmax.Y - size.Y * inset, height), target);

	// Eye-level shots from the player's spawn point in four directions.
	if (SoldierGameObj *star = COMBAT_STAR) {
		Vector3 pos;
		star->Get_Position(&pos);
		const Vector3 eye = pos + Vector3(0.0f, 0.0f, 1.6f);
		Add_View("spawn_n", eye, eye + Vector3(0.0f, 10.0f, -0.5f));
		Add_View("spawn_e", eye, eye + Vector3(10.0f, 0.0f, -0.5f));
		Add_View("spawn_s", eye, eye + Vector3(0.0f, -10.0f, -0.5f));
		Add_View("spawn_w", eye, eye + Vector3(-10.0f, 0.0f, -0.5f));
	}

	// OPENW3D_CAPTURE_OBJECTS=1: close-ups of the player's soldier (seen from outside) and up to four
	// vehicles, from two sides each (tests of character / vehicle rendering).
	if (getenv("OPENW3D_CAPTURE_OBJECTS") != nullptr) {
		CombatManager::Set_First_Person(false);	// the player's soldier is drawn (third person)
		int vehicles = 0;
		for (SLNode<SmartGameObj> *node = GameObjManager::Get_Smart_Game_Obj_List()->Head(); node != nullptr; node = node->Next()) {
			SmartGameObj *obj = node->Data();
			const bool soldier = obj == COMBAT_STAR;
			const bool vehicle = obj->As_VehicleGameObj() != nullptr;
			if (!soldier && (!vehicle || vehicles >= 4)) {
				continue;
			}
			Vector3 pos;
			obj->Get_Position(&pos);
			const float d = soldier ? 2.2f : 6.0f;
			const Vector3 target = pos + Vector3(0.0f, 0.0f, soldier ? 1.0f : 1.2f);
			const std::string base = soldier ? std::string("soldier") : "vehicle" + std::to_string(vehicles++);
			Add_View((base + "_a").c_str(), target + Vector3(d, d * 0.6f, d * 0.25f), target);
			Add_View((base + "_b").c_str(), target + Vector3(-d * 0.7f, -d, d * 0.15f), target);
		}
	}

	Find_Objects();

	char line[256];
	snprintf(line, sizeof(line), "daylight %.2f", TransientLights::Get_Daylight());
	Manifest.push_back(line);
	snprintf(line, sizeof(line), "level_extents %.2f %.2f %.2f  %.2f %.2f %.2f",
		wmin.X, wmin.Y, wmin.Z, wmax.X, wmax.Y, wmax.Z);
	Manifest.push_back(line);
}

/*
** OPENW3D_CAPTURE_EMITTER=<emitter name>: a lasting emitter at 'where' too (e.g. e_dsp_smokebig, the
** smoke of burning wrecks): smoke rendering tests.
*/
static void Spawn_Test_Emitter(const Vector3 &where)
{
	const char *emitter_name = getenv("OPENW3D_CAPTURE_EMITTER");
	if (emitter_name == nullptr) {
		return;
	}
	RenderObjClass *emitter = WW3DAssetManager::Get_Instance()->Create_Render_Obj(emitter_name);
	if (emitter == nullptr) {
		Manifest.push_back(std::string("emitter ") + emitter_name + " not found");
		return;
	}
	emitter->Set_Position(where);
	// OPENW3D_CAPTURE_EMITTER_ANIM=<animation>@<frame>: a model (e.g. XG_AG_IonC_P1, the ion cannon strike)
	// held at that frame of its animation.
	if (const char *anim_spec = getenv("OPENW3D_CAPTURE_EMITTER_ANIM")) {
		std::string anim_name(anim_spec);
		float frame = 0.0f;
		const size_t at = anim_name.find('@');
		if (at != std::string::npos) {
			frame = float(atof(anim_name.c_str() + at + 1));
			anim_name.resize(at);
		}
		HAnimClass *anim = WW3DAssetManager::Get_Instance()->Get_HAnim(anim_name.c_str());
		if (anim != nullptr) {
			emitter->Set_Animation(anim, frame, RenderObjClass::ANIM_MODE_MANUAL);
			anim->Release_Ref();
			Manifest.push_back(std::string("emitter_anim ") + anim_spec);
		} else {
			Manifest.push_back(std::string("emitter_anim ") + anim_spec + " not found");
		}
	}
	COMBAT_SCENE->Add_Render_Object(emitter);
	TransientLights::Set_Test_Strike(emitter);
	if (emitter->Class_ID() == RenderObjClass::CLASSID_PARTICLEEMITTER) {
		static_cast<ParticleEmitterClass *>(emitter)->Start();
	}
	emitter->Release_Ref();
	Manifest.push_back(std::string("emitter ") + emitter_name);
}

// OPENW3D_CAPTURE_DOLLY="dx dy dz": the camera keeps moving by that many metres per frame through the
// preroll and the captured frame, arriving at the view's position as the capture is requested, so the
// renderer sees a moving camera (motion vectors, history, per-frame selections) as when walking.
static void Apply_Dolly(const CaptureView &view, int frame)
{
	static const char *dolly = getenv("OPENW3D_CAPTURE_DOLLY");
	if (dolly == nullptr || *dolly == 0 || COMBAT_CAMERA == nullptr) {
		return;
	}
	Vector3 step(0.0f, 0.0f, 0.0f);
	if (sscanf(dolly, "%f %f %f", &step.X, &step.Y, &step.Z) != 3) {
		return;
	}
	const Vector3 offset = step * float(frame);
	Matrix3D tm(true);
	tm.Look_At(view.Eye + offset, view.Target + offset, 0.0f);
	COMBAT_CAMERA->Set_Capture_Override(tm);
}

// OPENW3D_CAPTURE_OBJECT=<preset>[,<preset>...]: game objects (vehicles, with their own lighting, unlike
// OPENW3D_CAPTURE_EMITTER's bare models) placed 9 m apart along x from the effects spot.
static void Spawn_Test_Objects(const Vector3 &where)
{
	const char *list = getenv("OPENW3D_CAPTURE_OBJECT");
	if (list == nullptr) {
		return;
	}
	std::string names(list);
	size_t start = 0;
	int index = 0;
	while (start <= names.size()) {
		size_t end = names.find(',', start);
		if (end == std::string::npos) {
			end = names.size();
		}
		const std::string name = names.substr(start, end - start);
		start = end + 1;
		if (name.empty()) {
			continue;
		}
		PhysicalGameObj *obj = ObjectLibraryManager::Create_Object(name.c_str());
		if (obj == nullptr) {
			Manifest.push_back("object " + name + " not found");
			continue;
		}
		obj->Start_Observers();
		obj->Set_Position(where + Vector3(9.0f * float(index++), 0.0f, 0.5f));
		Manifest.push_back("object " + name);
	}
}

// OPENW3D_CAPTURE_BEAM=<ammo definition name>: that ammo's beam (Ammo_Obelisk: the Obelisk of Light),
// from 20 m to the west and 15 m up down to the effects spot.
static void Spawn_Test_Beam(const Vector3 &where)
{
	const char *ammo_name = getenv("OPENW3D_CAPTURE_BEAM");
	if (ammo_name == nullptr) {
		return;
	}
	DefinitionClass *def = DefinitionMgrClass::Find_Named_Definition(ammo_name, false);
	if (def == nullptr || def->Get_Class_ID() != CLASSID_DEF_AMMO) {
		Manifest.push_back(std::string("beam ") + ammo_name + " not found");
		return;
	}
	BulletManager::Create_Beam_Effect(static_cast<AmmoDefinitionClass *>(def), where + Vector3(-20.0f, 0.0f, 15.0f), where);
	const AmmoDefinitionClass *ammo = static_cast<AmmoDefinitionClass *>(def);
	char line[256];
	snprintf(line, sizeof(line), "beam %s enabled %d width %.2f time %.2f color %.2f %.2f %.2f", ammo_name, int(ammo->BeamEnabled),
		float(ammo->BeamWidth), float(ammo->BeamTime), ammo->BeamColor.X, ammo->BeamColor.Y, ammo->BeamColor.Z);
	Manifest.push_back(line);
}

/*
** OPENW3D_CAPTURE_EFFECTS=<explosion definition name, or 1 for the first one with "smoke" in its
** name>: explosions 5 m in front of the spawn point to the north and east, OPENW3D_CAPTURE_EFFECTS_FRAMES (45) frames before time
** freezes (smoke, fire and sparks in the spawn views: particle rendering tests). All explosion
** definition names go to the manifest.
*/
/*
** OPENW3D_CAPTURE_MODELS=<model>[,<model>...]: bare models (e.g. vdx_gdi_humvee, a wreck) in a row
** OPENW3D_CAPTURE_MODELS_DIST (12) m in front of the player, OPENW3D_CAPTURE_MODELS_SPACING (10) m
** apart, on the ground, turned by OPENW3D_CAPTURE_MODELS_YAW (90) degrees from the player's facing.
*/
static VehicleGameObj *TestVehicle = nullptr;
GameObjReference TestVehicleRef;	// cleared by the game when the vehicle is destroyed
static float TestVehicleSpeed = 0.0f;
static float TestVehicleTurn = 0.0f;
static int TestVehicleFrames = 0;

static void Spawn_Test_Models(void)
{
	static int calls = 0;
	const char *list = getenv("OPENW3D_CAPTURE_MODELS") ? getenv("OPENW3D_CAPTURE_MODELS") : (getenv("OPENW3D_CAPTURE_VEHICLE") ? "" : nullptr);
	if (list == nullptr || COMBAT_STAR == nullptr || COMBAT_CAMERA == nullptr || calls >= 2) {
		return;
	}
	++calls;
	const float dist = getenv("OPENW3D_CAPTURE_MODELS_DIST") ? float(atof(getenv("OPENW3D_CAPTURE_MODELS_DIST"))) : 12.0f;
	const float spacing = getenv("OPENW3D_CAPTURE_MODELS_SPACING") ? float(atof(getenv("OPENW3D_CAPTURE_MODELS_SPACING"))) : 10.0f;
	const char *yaw_text = getenv("OPENW3D_CAPTURE_MODELS_YAW");
	const float yaw = (yaw_text ? float(atof(yaw_text)) : 90.0f) * 3.14159265f / 180.0f;
	std::vector<std::string> names;
	std::string all(list);
	for (size_t start = 0; start <= all.size();) {
		size_t end = all.find(',', start);
		if (end == std::string::npos) {
			end = all.size();
		}
		if (end > start) {
			names.push_back(all.substr(start, end - start));
		}
		start = end + 1;
	}
	// OPENW3D_CAPTURE_MODELS_AT="x y facing_degrees": the player is moved there first (outdoors).
	if (const char *at_text = getenv("OPENW3D_CAPTURE_MODELS_AT")) {
		float x = 0.0f, y = 0.0f, deg = 0.0f;
		if (sscanf(at_text, "%f %f %f", &x, &y, &deg) == 3) {
			CastResultStruct result;
			LineSegClass ray(Vector3(x, y, 500.0f), Vector3(x, y, -500.0f));
			PhysRayCollisionTestClass test(ray, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE);
			COMBAT_SCENE->Cast_Ray(test);
			Vector3 ground;
			ray.Compute_Point(result.Fraction, &ground);
			float z = 0.0f;
			if (sscanf(at_text, "%*f %*f %*f %f", &z) == 1) {
				ground.Z = z;		// a fourth number: this height (inside a building)
			}
			Matrix3D tm(true);
			tm.Translate(ground + Vector3(0.0f, 0.0f, 0.2f));
			tm.Rotate_Z(deg * 3.14159265f / 180.0f);
			if (calls == 1) {
				COMBAT_STAR->Set_Transform(tm);
				return;	// the models come on the next call, once the camera has followed
			}
		}
	}
	if (calls == 1 && getenv("OPENW3D_CAPTURE_MODELS_AT") != nullptr) {
		return;
	}
	calls = 2;
	const Matrix3D &cam = COMBAT_CAMERA->Get_Transform();
	Vector3 pos = cam.Get_Translation();
	const Vector3 look = -cam.Get_Z_Vector();
	const float facing = atan2f(look.Y, look.X);
	const Vector3 fwd(cosf(facing), sinf(facing), 0.0f), right(sinf(facing), -cosf(facing), 0.0f);
	for (size_t i = 0; i < names.size(); ++i) {
		RenderObjClass *model = WW3DAssetManager::Get_Instance()->Create_Render_Obj(names[i].c_str());
		if (model == nullptr) {
			Manifest.push_back("model " + names[i] + " not found");
			continue;
		}
		Vector3 at = pos + fwd * dist + right * ((float(i) - 0.5f * float(names.size() - 1)) * spacing);
		CastResultStruct result;
		LineSegClass ray(at + Vector3(0.0f, 0.0f, 30.0f), at - Vector3(0.0f, 0.0f, 30.0f));
		PhysRayCollisionTestClass test(ray, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE);
		COMBAT_SCENE->Cast_Ray(test);
		ray.Compute_Point(result.Fraction, &at);
		Matrix3D tm(true);
		tm.Rotate_Z(facing + yaw);
		tm.Set_Translation(at);
		model->Set_Transform(tm);
		COMBAT_SCENE->Add_Render_Object(model);
		model->Release_Ref();
		Manifest.push_back("model " + names[i]);
	}
	// OPENW3D_CAPTURE_VEHICLE="<preset> [metres per frame] [turret degrees per frame]": a real vehicle game object in
	// front of the camera, side on. In sequence mode it slides forward and aims its turret round (Update_Test_Vehicle),
	// so tread scrolling, suspension and turret/barrel bones can be checked.
	if (const char *vehicle_text = getenv("OPENW3D_CAPTURE_VEHICLE")) {
		char preset[96] = {};
		sscanf(vehicle_text, "%95s %f %f", preset, &TestVehicleSpeed, &TestVehicleTurn);
		PhysicalGameObj *obj = ObjectLibraryManager::Create_Object(preset);
		if (obj == nullptr || obj->As_VehicleGameObj() == nullptr) {
			Manifest.push_back(std::string("vehicle ") + preset + " not found");
			return;
		}
		obj->Start_Observers();
		Vector3 at = pos + fwd * dist;
		CastResultStruct result;
		LineSegClass ray(at + Vector3(0.0f, 0.0f, 30.0f), at - Vector3(0.0f, 0.0f, 30.0f));
		PhysRayCollisionTestClass test(ray, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE);
		COMBAT_SCENE->Cast_Ray(test);
		ray.Compute_Point(result.Fraction, &at);
		Matrix3D tm(true);
		tm.Rotate_Z(facing + yaw);
		tm.Set_Translation(at + Vector3(0.0f, 0.0f, 2.0f));	// above its collision box, so it drops and settles
		obj->Set_Transform(tm);
		TestVehicle = obj->As_VehicleGameObj();
		TestVehicleRef = obj;
		TestVehicle->Enable_Engine(TestVehicleSpeed != 0.0f);	// driven vehicles get their stand-in driver
		Manifest.push_back(std::string("vehicle ") + preset);
		// Tread meshes (V_TREAD_* / V_TRACK_*) and whether their material scrolls (linear offset mapper).
		RenderObjClass *model = obj->Peek_Model();
		for (int i = 0; model != nullptr && i < model->Get_Num_Sub_Objects(); ++i) {
			RenderObjClass *sub = model->Get_Sub_Object(i);
			const char *dot = sub ? strchr(sub->Get_Name(), '.') : nullptr;
			if (dot != nullptr && (strnicmp(dot + 1, "V_TREAD", 7) == 0 || strnicmp(dot + 1, "V_TRACK", 7) == 0) && sub->Class_ID() == RenderObjClass::CLASSID_MESH) {
				MaterialInfoClass *info = static_cast<MeshClass *>(sub)->Get_Material_Info();
				int scrolling = 0;
				for (int m = 0; info != nullptr && m < info->Vertex_Material_Count(); ++m) {
					TextureMapperClass *mapper = info->Peek_Vertex_Material(m)->Get_Mapper(0);
					scrolling += mapper != nullptr && mapper->Mapper_ID() == TextureMapperClass::MAPPER_ID_LINEAR_OFFSET;
					REF_PTR_RELEASE(mapper);
				}
				REF_PTR_RELEASE(info);
				Manifest.push_back(std::string("  tread ") + sub->Get_Name() + (scrolling ? " scrolls" : " static"));
			}
			REF_PTR_RELEASE(sub);
		}
	}
}

// Moves the test vehicle and turns its turret through the game's own targeting.
static void Update_Test_Vehicle(void)
{
	if (TestVehicleRef.Get_Ptr() == nullptr) {	// none, or destroyed (an empty helicopter that crashed)
		TestVehicle = nullptr;
	}
	if (TestVehicle == nullptr) {
		return;
	}
	++TestVehicleFrames;
	// Keep it simulated while it settles: a vehicle nobody drives can fall asleep in mid-air at its spawn height.
	if (TestVehicleFrames < 90 && TestVehicle->Peek_Physical_Object() != nullptr) {
		TestVehicle->Peek_Physical_Object()->Force_Awake();
		if (TestVehicleFrames == 1 && TestVehicle->Peek_Physical_Object()->As_MoveablePhysClass() != nullptr) {
			TestVehicle->Peek_Physical_Object()->As_MoveablePhysClass()->Set_Velocity(Vector3(0.0f, 0.0f, -1.0f));
		}
	}
	// OPENW3D_CAPTURE_VEHICLE_ENTER=1: the player gets in once it has settled.
	if (TestVehicleFrames == 60 && getenv("OPENW3D_CAPTURE_VEHICLE_ENTER") != nullptr) {
		TestVehicle->Add_Occupant(COMBAT_STAR);
	}
	// After it has settled: each wheel's hub (WHEELC*) height in the vehicle's own space, to compare with the
	// model's rest pose (how far the suspension holds the wheels below where they were modelled).
	if (TestVehicleFrames == 90 || TestVehicleFrames == 400) {
		RenderObjClass *model = TestVehicle->Peek_Model();
		Matrix3D inv;
		model->Get_Transform().Get_Orthogonal_Inverse(inv);
		{	// the ground under the vehicle's origin, in the vehicle's own space
			const Vector3 at = model->Get_Transform().Get_Translation();
			CastResultStruct result;
			LineSegClass ray(at + Vector3(0.0f, 0.0f, 5.0f), at - Vector3(0.0f, 0.0f, 10.0f));
			PhysRayCollisionTestClass test(ray, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE);
			COMBAT_SCENE->Cast_Ray(test);
			Vector3 hit;
			ray.Compute_Point(result.Fraction, &hit);
			char line[160];
			snprintf(line, sizeof(line), "  ground %.3f below origin frame %d", at.Z - hit.Z, TestVehicleFrames);
			Manifest.push_back(line);
		}
		for (int b = 0; b < model->Get_Num_Bones(); ++b) {
			const char *name = model->Get_Bone_Name(b);
			if (name != nullptr && strnicmp(name, "WHEELC", 6) == 0) {
				const Vector3 p = inv * model->Get_Bone_Transform(b).Get_Translation();
				char line[160];
				snprintf(line, sizeof(line), "  wheel %s settled at %.3f %.3f %.3f frame %d", name, p.X, p.Y, p.Z, TestVehicleFrames);
				Manifest.push_back(line);
			}
		}
	}
	Matrix3D tm = TestVehicle->Get_Transform();
	Vector3 forward;
	tm.Get_X_Vector(&forward);
	forward.Z = 0.0f;
	tm.Set_Translation(tm.Get_Translation() + forward * TestVehicleSpeed);
	if (TestVehicleSpeed != 0.0f) {
		TestVehicle->Set_Transform(tm);
	}
	const float angle = DEG_TO_RADF(TestVehicleTurn * float(TestVehicleFrames));
	Vector3 dir = tm.Rotate_Vector(Vector3(cosf(angle), sinf(angle), 0.0f));
	TestVehicle->Set_Targeting(tm.Get_Translation() + dir * 30.0f + Vector3(0.0f, 0.0f, 1.5f));
}

void Spawn_Test_Effects(void)
{
	Spawn_Test_Models();
	const char *wanted = getenv("OPENW3D_CAPTURE_EFFECTS");
	if (wanted == nullptr || COMBAT_STAR == nullptr) {
		return;
	}
	DefinitionClass *chosen = nullptr, *first = nullptr;
	std::string names = "explosions";
	for (DefinitionClass *def = DefinitionMgrClass::Get_First(CLASSID_DEF_EXPLOSION); def != nullptr;
		def = DefinitionMgrClass::Get_Next(def, CLASSID_DEF_EXPLOSION)) {
		const std::string name = def->Get_Name();
		names += " " + name;
		std::string lower = name;
		for (char &c : lower) {
			c = char(tolower((unsigned char)c));
		}
		if (first == nullptr) {
			first = def;
		}
		if (chosen == nullptr && (strcmp(wanted, "1") == 0 ? lower.find("smoke") != std::string::npos : _stricmp(wanted, name.c_str()) == 0)) {
			chosen = def;
		}
	}
	Manifest.push_back(names);
	if (chosen == nullptr) {
		chosen = first;
	}
	if (chosen == nullptr) {
		return;
	}
	Manifest.push_back(std::string("effect ") + chosen->Get_Name());
	Vector3 pos;
	COMBAT_STAR->Get_Position(&pos);
	// OPENW3D_CAPTURE_EFFECTS_AT="x y": one explosion on the ground there instead (outdoor tests).
	float at_x = 0.0f, at_y = 0.0f;
	const char *at = getenv("OPENW3D_CAPTURE_EFFECTS_AT");
	if (at != nullptr && sscanf(at, "%f %f", &at_x, &at_y) == 2) {
		CastResultStruct result;
		LineSegClass ray(Vector3(at_x, at_y, 500.0f), Vector3(at_x, at_y, -500.0f));
		PhysRayCollisionTestClass test(ray, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE);
		COMBAT_SCENE->Cast_Ray(test);
		Vector3 ground;
		ray.Compute_Point(result.Fraction, &ground);
		Manifest.push_back("effect_at " + std::to_string(ground.X) + " " + std::to_string(ground.Y) + " " + std::to_string(ground.Z));
		Spawn_Test_Emitter(ground + Vector3(0.0f, 0.0f, 0.5f));
		Spawn_Test_Objects(ground);
		Spawn_Test_Beam(ground + Vector3(0.0f, 0.0f, 0.5f));
		ExplosionManager::Create_Explosion_At(chosen->Get_ID(), ground + Vector3(0.0f, 0.0f, 0.2f), nullptr);
		// Particles are simulated where the camera is: the player (and with it the camera) moves next to it.
		COMBAT_STAR->Set_Position(ground + Vector3(0.0f, -10.0f, 1.0f));
		return;
	}
	Spawn_Test_Emitter(pos + Vector3(0.0f, 5.0f, 0.5f));
	ExplosionManager::Create_Explosion_At(chosen->Get_ID(), pos + Vector3(0.0f, 5.0f, 0.2f), nullptr);
	ExplosionManager::Create_Explosion_At(chosen->Get_ID(), pos + Vector3(5.0f, 0.0f, 0.2f), nullptr);
}

/*
** OPENW3D_CAPTURE_BLASTS="first period name,name,..." (with OPENW3D_CAPTURE_SEQUENCE, OPENW3D_CAPTURE_EFFECTS_AT="x y"
** and --capture-views, whose first view is the camera): from frame 'first' on, every 'period' frames the next
** explosion definition goes off there; "@model" places a model or emitter instead, until the next one.
*/
static void Update_Test_Blasts(int frame)
{
	static const char *spec = getenv("OPENW3D_CAPTURE_BLASTS");
	if (spec == nullptr) {
		return;
	}
	int first = 0, period = 0, used = 0;
	float x = 0.0f, y = 0.0f;
	const char *at = getenv("OPENW3D_CAPTURE_EFFECTS_AT");
	if (sscanf(spec, "%d %d %n", &first, &period, &used) < 2 || period <= 0) {
		return;
	}
	if (frame == first - 25) {
		HUDClass::Enable(false);
		CombatManager::Set_First_Person(false);
		if (!ViewsFile.empty() && Load_Views_File() && !Views.empty()) {
			Matrix3D tm(true);
			tm.Look_At(Views[0].Eye, Views[0].Target, 0.0f);
			COMBAT_CAMERA->Set_Capture_Override(tm);
		}
	}
	if (frame < first || (frame - first) % period != 0 ||
		at == nullptr || sscanf(at, "%f %f", &x, &y) != 2) {
		return;
	}
	std::string names(spec + used), name;
	for (int skip = (frame - first) / period; skip >= 0; --skip) {
		const size_t comma = names.find(',');
		name = names.substr(0, comma);
		if (comma == std::string::npos) {
			if (skip > 0) {
				name.clear();
			}
			break;
		}
		names.erase(0, comma + 1);
	}
	static RenderObjClass *placed = nullptr;
	if (placed != nullptr) {
		placed->Remove();
		REF_PTR_RELEASE(placed);
	}
	if (name.empty()) {
		return;
	}
	CastResultStruct result;
	LineSegClass ray(Vector3(x, y, Views.empty() ? 60.0f : Views[0].Target.Z + 5.0f), Vector3(x, y, -500.0f));
	PhysRayCollisionTestClass test(ray, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE);
	COMBAT_SCENE->Cast_Ray(test);
	Vector3 ground;
	ray.Compute_Point(result.Fraction, &ground);
	Manifest.push_back("blast " + name + " frame " + std::to_string(frame) + " at " + std::to_string(ground.X) + " " + std::to_string(ground.Y) + " " + std::to_string(ground.Z));
	if (name[0] == '@') {
		placed = WW3DAssetManager::Get_Instance()->Create_Render_Obj(name.c_str() + 1);
		if (placed == nullptr) {
			Manifest.push_back("not found");
			return;
		}
		placed->Set_Position(ground + Vector3(0.0f, 0.0f, 0.3f));
		COMBAT_SCENE->Add_Render_Object(placed);
		if (placed->Class_ID() == RenderObjClass::CLASSID_PARTICLEEMITTER) {
			static_cast<ParticleEmitterClass *>(placed)->Start();
		}
		return;
	}
	DefinitionClass *def = DefinitionMgrClass::Find_Named_Definition(name.c_str(), false);
	if (def == nullptr || def->Get_Class_ID() != CLASSID_DEF_EXPLOSION) {
		std::string all = "not found; explosions";
		for (def = DefinitionMgrClass::Get_First(CLASSID_DEF_EXPLOSION); def != nullptr; def = DefinitionMgrClass::Get_Next(def, CLASSID_DEF_EXPLOSION)) {
			all += std::string(" ") + def->Get_Name();
		}
		Manifest.push_back(all);
		return;
	}
	ExplosionManager::Create_Explosion_At(def->Get_ID(), ground + Vector3(0.0f, 0.0f, 0.2f), nullptr);
}

void Write_Manifest(void)
{
	std::ofstream out(std::filesystem::path(OutDir) / "capture.txt");
	out << "map " << MapName << '\n';
	int w = 0, h = 0, bits = 0;
	bool windowed = false;
	WW3D::Get_Device_Resolution(w, h, bits, windowed);
	out << "resolution " << w << " " << h << '\n';
	out << "settle_frames " << SettleFrames << '\n';
	out << "preroll_frames " << PrerollFrames << '\n';
	out << "result " << (AnyFailure ? "FAILED" : "OK") << '\n';
	for (const std::string &line : Manifest) {
		out << line << '\n';
	}
}

// Writes the manifest, then leaves the level through the normal end-of-game path so the
// program shuts down in the same order as when a player quits (exiting straight out of a
// running level tears things down in an order the engine doesn't support).
void Finish(void)
{
	Write_Manifest();
	WWDEBUG_SAY(("Render capture finished: %s\n", AnyFailure ? "FAILED" : "OK"));

	if (COMBAT_CAMERA != nullptr) {
		COMBAT_CAMERA->Clear_Capture_Override();
	}
	TimeManager::Set_Fixed_Frame_Ticks(STEP_TICKS);
	GameModeClass *combat = GameModeManager::Find("Combat");
	if (combat != nullptr && combat->Is_Active()) {
		GameInitMgrClass::End_Game();
	}
	Set_State(CaptureState::LEAVING);
}

void Fail(const char *reason)
{
	Manifest.push_back(std::string("error ") + reason);
	AnyFailure = true;
	Finish();
}

} // namespace


int RenderCaptureClass::Parse_Argument(int argc, char *argv[], int i)
{
	const char *cmd = argv[i];
	const bool has_value = (i + 1) < argc;

	if (strcmp(cmd, "--capture-map") == 0) {
		if (!has_value) return -1;
		MapName = argv[i + 1];
		Enabled = true;
		DirectInput::Set_Passive(true);
		return 2;
	}
	if (strcmp(cmd, "--capture-out") == 0) {
		if (!has_value) return -1;
		OutDir = argv[i + 1];
		return 2;
	}
	if (strcmp(cmd, "--capture-views") == 0) {
		if (!has_value) return -1;
		ViewsFile = argv[i + 1];
		return 2;
	}
	if (strcmp(cmd, "--capture-settle") == 0) {
		if (!has_value) return -1;
		SettleFrames = atoi(argv[i + 1]);
		return 2;
	}
	if (strcmp(cmd, "--capture-menu-shot") == 0) {
		MenuShot = true;
		return 1;
	}
	if (strcmp(cmd, "--capture-play") == 0) {
		if (!has_value) return -1;
		PlaySeconds = atoi(argv[i + 1]);
		return 2;
	}
	if (strcmp(cmd, "--capture-preroll") == 0) {
		if (!has_value) return -1;
		PrerollFrames = atoi(argv[i + 1]) > 1 ? atoi(argv[i + 1]) : 1;
		return 2;
	}
	return 0;
}


bool RenderCaptureClass::Is_Enabled(void)
{
	return Enabled;
}


bool RenderCaptureClass::Is_Playing(void)
{
	return Enabled && State == CaptureState::PLAY;
}


// OPENW3D_TEST_RESOLUTION="WxH" changes the resolution in the menu (as the Video tab does);
// "WxH@level" changes it once the level is loaded instead (tests what caches the screen size);
// "WxH@options" while the options screen (OPENW3D_OPTIONS_TAB) is open, so the menus are rebuilt.
static void Test_Resolution_Change(bool in_level)
{
	const char *env = getenv("OPENW3D_TEST_RESOLUTION");
	int w = 0, h = 0;
	if (env == nullptr || sscanf(env, "%dx%d", &w, &h) != 2) {
		return;
	}
	if ((strstr(env, "@level") != nullptr) == in_level) {
		// ":f" / ":w" / ":b" also switches to fullscreen / windowed / borderless.
		const char *mode = strchr(env, ':');
		if (mode != nullptr && (mode[1] == 'f' || mode[1] == 'w' || mode[1] == 'b')) {
			DlgConfigVideoTabClass::Request_Display_Mode(mode[1] == 'f' ? DX8Wrapper::DISPLAY_MODE_FULLSCREEN :
				(mode[1] == 'w' ? DX8Wrapper::DISPLAY_MODE_WINDOWED : DX8Wrapper::DISPLAY_MODE_BORDERLESS), w, h);
		} else {
			DlgConfigVideoTabClass::Request_Resolution(w, h);
		}
	}
}

// OPENW3D_CAPTURE_LOADING=N: a picture of the Nth frame of the loading screen (loading.tga).
void RenderCaptureClass::Loading_Frame(void)
{
	static int frames = 0;
	static const int wanted = getenv("OPENW3D_CAPTURE_LOADING") ? atoi(getenv("OPENW3D_CAPTURE_LOADING")) : 0;
	if (Enabled && wanted > 0 && ++frames == wanted) {
		DX8Wrapper::Request_Frame_Capture((std::filesystem::path(OutDir) / "loading.tga").string().c_str());
	}
}

void RenderCaptureClass::Think(void)
{
	NetTest::Think();
	if (!Enabled || State == CaptureState::DONE) {
		return;
	}

	if (State == CaptureState::DISABLED) {
		if (OutDir.empty()) {
			OutDir = "capture";
		}
		std::error_code ec;
		std::filesystem::create_directories(OutDir, ec);
		srand(12345);
		Input::Set_Ignore_User_Input(true);		// the user's mouse/keyboard must not change the captured scene
		TimeManager::Set_Fixed_Frame_Ticks(STEP_TICKS);
		StartSeconds = TimeManager::Get_Seconds();
		Set_State(CaptureState::WAIT_MENU);
	}

	++StateFrames;
	if (TimeManager::Get_Seconds() - StartSeconds > TIMEOUT_SECONDS) {
		Fail((std::string("timeout in state ") + State_Name(State)).c_str());
		return;
	}

	switch (State) {
		case CaptureState::WAIT_MENU:
		{
			// OPENW3D_CAPTURE_MOVIE=frames: a picture (movie.tga) of the movie OPENW3D_PLAY_MOVIE starts with, then stop it.
			if (const char *movie_at = getenv("OPENW3D_CAPTURE_MOVIE")) {
				static bool taken = false;
				GameModeClass *movie = GameModeManager::Find("Movie");
				if (movie != nullptr && movie->Is_Active() && !DX8Wrapper::Is_Frame_Capture_Pending()) {
					if (taken) {
						static_cast<MovieGameModeClass *>(movie)->Movie_Done();
					} else if (StateFrames > atoi(movie_at)) {
						DX8Wrapper::Request_Frame_Capture((std::filesystem::path(OutDir) / "movie.tga").string().c_str());
						taken = true;
					}
				}
			}
			MainMenuDialogClass *menu = MainMenuDialogClass::Get_Current();
			const int menu_frames = MenuShot ? 200 : MENU_WAIT_FRAMES;
			const int options_at = getenv("OPENW3D_TEST_RESOLUTION") ? 100 : 60;	// after a test resolution change the menus are rebuilt and replay their transition
			if (menu != nullptr && MenuShot && StateFrames == options_at && getenv("OPENW3D_OPTIONS_TAB") != nullptr) {
				START_DIALOG(TechOptionsMenuClass);	// menu shot of the graphics options
			}
			const bool test_at_options = getenv("OPENW3D_TEST_RESOLUTION") && strstr(getenv("OPENW3D_TEST_RESOLUTION"), "@options");
			if (menu != nullptr && StateFrames == (test_at_options ? options_at + 20 : 30)) {
				Test_Resolution_Change(false);
			}
			if (MenuTour::Is_Wanted(false)) {		// OPENW3D_CAPTURE_TOUR: pictures of the menus, then finish
				if (StateFrames > options_at && MenuTour::Think(OutDir)) {
					Finish();
				}
				break;
			}
			if (menu != nullptr && MenuShot && StateFrames == options_at + 60) {
				DX8Wrapper::Request_Frame_Capture((std::filesystem::path(OutDir) / "menu.tga").string().c_str());
			}
			if (menu != nullptr && StateFrames > menu_frames && !DX8Wrapper::Is_Frame_Capture_Pending()) {
				// Freeze game time while the level loads on its worker thread, so the number
				// of loading frames (which varies run to run) doesn't change the captured time.
				TimeManager::Set_Fixed_Frame_Ticks(0);
				if (NetTest::Wanted()) {
					TimeManager::Set_Fixed_Frame_Ticks(-1);		// real time, as the server's
					NetTest::Start(MapName.c_str());
				} else if (const char *save = getenv("OPENW3D_CAPTURE_SAVE")) {
					// A single-player savegame (file name in Data/save), as the Load Game menu loads it.
					StringClass save_name(save, true);
					StringClass map_name(0, true);
					const int mission = SaveGameManager::Peek_Map_Name(save_name, map_name) ?
						cGameData::Get_Mission_Number_From_Map_Name(map_name) : cGameData::Get_Mission_Number_From_Map_Name(save_name);
					CampaignManager::Select_Backdrop_Number(mission);
					GameInitMgrClass::Initialize_SP();
					GameInitMgrClass::Start_Game(save_name, -1, 0);
					cGod::Reset_Inventory();
				} else if (const char *campaign = getenv("OPENW3D_CAPTURE_CAMPAIGN")) {
					// The campaign from its start, as the difficulty menu starts it (value: difficulty 0-3);
					// movies are skipped, the first mission runs with its scripts (intro cutscene).
					GameInitMgrClass::Initialize_SP();
					CampaignManager::Start_Campaign(std::min(std::max(atoi(campaign), 0), 3));
				} else {
					menu->Start_Practice_Map(StringClass(MapName.c_str()));
				}
				Set_State(CaptureState::WAIT_LEVEL);
			}
			break;
		}

		case CaptureState::WAIT_LEVEL:
		{
			if (getenv("OPENW3D_CAPTURE_CAMPAIGN") != nullptr) {
				GameModeClass *movie = GameModeManager::Find("Movie");
				if (movie != nullptr && movie->Is_Active()) {
					static_cast<MovieGameModeClass *>(movie)->Movie_Done();
				}
			}
			GameModeClass *combat = GameModeManager::Find("Combat");
			if (combat != nullptr && combat->Is_Active() &&
				!CombatManager::Is_Loading_Level() &&
				COMBAT_CAMERA != nullptr && COMBAT_STAR != nullptr) {
				TimeManager::Set_Fixed_Frame_Ticks(NetTest::Wanted() ? -1 : STEP_TICKS);
				Set_State(CaptureState::SETTLE);
			}
			break;
		}

		case CaptureState::SETTLE:
			Traces::Test_Step();
			if (StateFrames == 2) {
				Test_Resolution_Change(true);
			}
			// OPENW3D_CAPTURE_SEQUENCE="start count step": frames start, start+step, ... with the game's own
			// camera while game time runs (cutscenes, scripted intros), seq_000.tga ..., then finish.
			if (MenuTour::Is_Wanted(true)) {
				if (StateFrames == 20 || StateFrames == 40) {
					Spawn_Test_Models();
				}
				Update_Test_Vehicle();
				if (StateFrames <= 60) {
					break;
				}
				if (MenuTour::Think(OutDir)) {
					Finish();
				}
				break;
			}
			if (const char *sequence = getenv("OPENW3D_CAPTURE_SEQUENCE")) {
				if (StateFrames == 20 || StateFrames == 40) {
					Spawn_Test_Models();
				}
				Update_Test_Vehicle();
				Update_Test_Blasts(StateFrames);
				int start = 0, count = 0, step = 1;
				if (sscanf(sequence, "%d %d %d", &start, &count, &step) == 3 && count > 0 && step > 0) {
					static int taken = 0;
					if (DX8Wrapper::Is_Frame_Capture_Pending()) {
						break;
					}
					if (taken >= count) {
						Finish();
						return;
					}
					// OPENW3D_CAPTURE_OPEN_MENU="frame enc|obj|map": open that in-game menu as its key would.
					if (const char *open = getenv("OPENW3D_CAPTURE_OPEN_MENU")) {
						int at = 0;
						char which[16] = {};
						if (sscanf(open, "%d %15s", &at, which) == 2 && StateFrames == at && !GameModeManager::Find("Menu")->Is_Active()) {
							GameModeManager::Find("Combat")->Suspend();
							if (strcmp(which, "veh") == 0 || strcmp(which, "bld") == 0 || strcmp(which, "chr") == 0) {	// a Data Link viewer tab
								EncyclopediaMgrClass::Reveal_All_Objects();
								EVAEncyclopediaMenuClass::Display(strcmp(which, "veh") == 0 ? EVAEncyclopediaMenuClass::TAB_VEHICLES :
									strcmp(which, "bld") == 0 ? EVAEncyclopediaMenuClass::TAB_BUILDINGS : EVAEncyclopediaMenuClass::TAB_CHARACTERS);
							} else {
								RenegadeDialogMgrClass::Goto_Location(strcmp(which, "obj") == 0 ? RenegadeDialogMgrClass::LOC_OBJECTIVES :
									strcmp(which, "map") == 0 ? RenegadeDialogMgrClass::LOC_MAP : RenegadeDialogMgrClass::LOC_ENCYCLOPEDIA);
							}
							Manifest.push_back("opened menu " + std::string(which) + " at " + std::to_string(StateFrames));
						}
					}
					// OPENW3D_CAPTURE_MENU_KEY="frame vk": a key press for the menus (27 = Escape), as WM_KEYDOWN delivers it.
					if (const char *key = getenv("OPENW3D_CAPTURE_MENU_KEY")) {
						int at = 0, vk = 0;
						if (sscanf(key, "%d %d", &at, &vk) == 2 && StateFrames == at) {
							PostMessageA(MainWindow, WM_KEYDOWN, WPARAM(vk), 0x00000001);
							PostMessageA(MainWindow, WM_KEYUP, WPARAM(vk), LPARAM(0xC0000001u));
							Manifest.push_back("menu key " + std::to_string(vk) + " at " + std::to_string(StateFrames));
						}
					}
					if (StateFrames >= start + taken * step) {
						char name[32];
						snprintf(name, sizeof(name), "seq_%03d.tga", taken);
						DX8Wrapper::Request_Frame_Capture((std::filesystem::path(OutDir) / name).string().c_str());
						char line[512];
						snprintf(line, sizeof(line), "sequence %s frame %d dialogs %d menu %d combat %d", name, StateFrames,
							DialogMgrClass::Get_Dialog_Count(), int(GameModeManager::Find("Menu")->Is_Active()), int(GameModeManager::Find("Combat")->Is_Active()));
						if (WWAudioClass *audio = WWAudioClass::Get_Instance()) {
							int used2d = 0, used3d = 0;
							for (int i = 0; i < audio->Get_2D_Sample_Count(); ++i) used2d += audio->Peek_2D_Sample(i) != nullptr;
							for (int i = 0; i < audio->Get_3D_Sample_Count(); ++i) used3d += audio->Peek_3D_Sample(i) != nullptr;
							const size_t n = strlen(line);
							snprintf(line + n, sizeof(line) - n, "  audio page %d playlist %d 2d %d/%d 3d %d/%d fx %d", int(audio->Get_Active_Sound_Page()),
								audio->Get_Playlist_Count(), used2d, audio->Get_2D_Sample_Count(), used3d, audio->Get_3D_Sample_Count(),
								int(audio->Are_Sound_Effects_On()));
							char backend[160];
							audio->Debug_Describe(backend, sizeof(backend));
							const size_t m = strlen(line);
							snprintf(line + m, sizeof(line) - m, "  %s", backend);
						}
						Manifest.push_back(line);
						++taken;
					}
					break;
				}
			}
			static const int effect_frames = getenv("OPENW3D_CAPTURE_EFFECTS_FRAMES") ? atoi(getenv("OPENW3D_CAPTURE_EFFECTS_FRAMES")) : 45;
			if (StateFrames == SettleFrames - effect_frames) {
				Spawn_Test_Effects();
			}
			if (StateFrames >= SettleFrames && PlaySeconds > 0) {
				// Play: real time steps and real focus (focus-loss tests); one log line per frame.
				TimeManager::Set_Fixed_Frame_Ticks(-1);
				Input::Set_Ignore_User_Input(true);
				GameInFocus = true;	// the window was shown without activation; the test posts WM_ACTIVATEAPP to change this
				PlayLog = fopen((std::filesystem::path(OutDir) / "play.log").string().c_str(), "w");
				PlayStart = std::chrono::steady_clock::now();
				PlayGameSeconds = 0.0;
				Set_State(CaptureState::PLAY);
				break;
			}
			if (StateFrames >= SettleFrames) {
				TimeManager::Set_Fixed_Frame_Ticks(0);
				HUDClass::Enable(getenv("OPENW3D_CAPTURE_HUD") != nullptr);	// OPENW3D_CAPTURE_HUD=1 keeps it (HUD tests)
				if (!ViewsFile.empty()) {
					if (!Load_Views_File()) {
						Fail("could not read views file");
						return;
					}
					Find_Objects();
				} else {
					Generate_Views();
				}
				CurrentView = 0;
				Set_State(CaptureState::SETUP_VIEW);
			}
			break;

		case CaptureState::SETUP_VIEW:
		{
			if (CurrentView >= Views.size()) {
				Finish();
				return;
			}
			const CaptureView &view = Views[CurrentView];
			Matrix3D tm(true);
			tm.Look_At(view.Eye, view.Target, 0.0f);
			COMBAT_CAMERA->Set_Capture_Override(tm);
			Set_State(CaptureState::PREROLL);
			break;
		}

		case CaptureState::PREROLL:
			Apply_Dolly(Views[CurrentView], StateFrames - PrerollFrames);
			if (StateFrames >= PrerollFrames) {
				DX8Wrapper::Request_Frame_Capture(View_Path(Views[CurrentView]).c_str());
				Set_State(CaptureState::CAPTURING);
			}
			break;

		case CaptureState::CAPTURING:
			if (DX8Wrapper::Is_Frame_Capture_Pending()) {
				Apply_Dolly(Views[CurrentView], StateFrames + 1);
			} else {
				const CaptureView &view = Views[CurrentView];
				const bool ok = DX8Wrapper::Get_Last_Frame_Capture_Succeeded();
				AnyFailure = AnyFailure || !ok;
				char line[256];
				snprintf(line, sizeof(line), "view %s %s  eye %.2f %.2f %.2f  target %.2f %.2f %.2f",
					view.Name.c_str(), ok ? "ok" : "FAILED",
					view.Eye.X, view.Eye.Y, view.Eye.Z, view.Target.X, view.Target.Y, view.Target.Z);
				Manifest.push_back(line);
				++CurrentView;
				Set_State(CaptureState::SETUP_VIEW);
			}
			break;

		case CaptureState::PLAY:
		{
			const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - PlayStart).count();
			NetTest::Play_Step(wall, OutDir.c_str());
			PlayGameSeconds += TimeManager::Get_Frame_Seconds();
			GameModeClass *combat = GameModeManager::Find("Combat");
			if (PlayLog != nullptr) {
				fprintf(PlayLog, "%.4f %.4f %.4f %d %d %u\n", wall, PlayGameSeconds, TimeManager::Get_Frame_Seconds(), GameInFocus ? 1 : 0,
					(combat != nullptr && combat->Is_Active()) ? 1 : 0, WW3D::Get_Sync_Time());
			}
			// Resume a solo game that went to the menu on focus loss 2 s after focus returns (as the Resume button).
			static double focus_back_at = -1.0;
			if (!GameInFocus) {
				focus_back_at = -1.0;
			} else if (focus_back_at < 0.0) {
				focus_back_at = wall;
			}
			if (GameInFocus && combat != nullptr && !combat->Is_Active() && focus_back_at >= 0.0 && wall - focus_back_at > 2.0) {
				GameInitMgrClass::Continue_Game();
				focus_back_at = 1e30;
			}
			if (wall >= PlaySeconds) {
				if (PlayLog != nullptr) {
					fclose(PlayLog);
					PlayLog = nullptr;
				}
				if (NetTest::Next_Level(MapName)) {		// OPENW3D_PLAY_LEVELS: the same again on the next level
					GameInitMgrClass::End_Game();
					GameInitMgrClass::Display_End_Game_Menu();
					TimeManager::Set_Fixed_Frame_Ticks(STEP_TICKS);
					Set_State(CaptureState::WAIT_MENU);
					break;
				}
				Finish();
			}
			break;
		}

		case CaptureState::LEAVING:
		{
			GameModeClass *combat = GameModeManager::Find("Combat");
			const bool left = (combat == nullptr || !combat->Is_Active()) && !CombatManager::Is_Loading_Level();
			if (left || StateFrames >= LEAVE_MAX_FRAMES) {
				Set_State(CaptureState::DONE);
				Stop_Main_Loop(AnyFailure ? 2 : 0);
			}
			break;
		}

		default:
			break;
	}
}
