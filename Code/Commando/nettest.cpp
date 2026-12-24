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

#include "nettest.h"

#include "gamedata.h"
#include "gameinitmgr.h"
#include "gamemode.h"
#include "cnetwork.h"
#include "netinterface.h"
#include "DlgMPConnect.h"
#include "consolefunction.h"
#include "packetmgr.h"
#include "combat.h"
#include "input.h"
#include "gameobjmanager.h"
#include "smartgameobj.h"
#include "soldier.h"
#include "vehicle.h"
#include "objlibrary.h"
#include "explosion.h"
#include "definitionmgr.h"
#include "combatchunkid.h"
#include "dx8wrapper.h"
#include "widestring.h"
#include "savegame.h"
#include "commandosaveload.h"
#include "win.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace
{

struct Step
{
	double Second;
	std::string Text;
	bool Done;
};

// "<second> <text>; <second> <text> ..."
std::vector<Step> Read_Steps(const char *text)
{
	std::vector<Step> steps;
	std::string all = text != nullptr ? text : "";
	for (size_t start = 0; start < all.size(); ) {
		const size_t end = std::min(all.find(';', start), all.size());
		const std::string item = all.substr(start, end - start);
		start = end + 1;
		double second = 0.0;
		int used = 0;
		if (sscanf(item.c_str(), "%lf %n", &second, &used) == 1 && used > 0) {
			steps.push_back({ second, item.substr(used), false });
		}
	}
	return steps;
}

void Server_Step(const std::string &text)
{
	if (text.rfind("console ", 0) == 0) {
		ConsoleFunctionManager::Parse_Input(text.c_str() + 8);
		return;
	}
	const bool vehicle = text.rfind("vehicle ", 0) == 0;
	const std::string name = text.substr(std::min(text.find(' ') + 1, text.size()));
	for (SLNode<SoldierGameObj> *node = GameObjManager::Get_Star_Game_Obj_List()->Head(); node != nullptr; node = node->Next()) {
		SoldierGameObj *soldier = node->Data();
		if (vehicle && soldier->Get_Vehicle() != nullptr) {
			continue;
		}
		Vector3 at;
		soldier->Get_Position(&at);
		const Matrix3D &facing = soldier->Get_Transform();
		if (vehicle) {
			PhysicalGameObj *obj = ObjectLibraryManager::Create_Object(name.c_str());
			if (obj == nullptr || obj->As_VehicleGameObj() == nullptr) {
				continue;
			}
			Matrix3D tm = facing;
			tm.Set_Translation(at + facing.Get_X_Vector() * 6.0f + Vector3(0.0f, 0.0f, 1.5f));
			obj->Set_Transform(tm);
			obj->Set_Player_Type(soldier->Get_Player_Type());
			obj->Start_Observers();
			obj->As_VehicleGameObj()->Add_Occupant(soldier);
		} else if (DefinitionClass *def = DefinitionMgrClass::Find_Named_Definition(name.c_str(), false)) {
			if (def->Get_Class_ID() == CLASSID_DEF_EXPLOSION) {
				ExplosionManager::Create_Explosion_At(def->Get_ID(), at + facing.Get_X_Vector() * 12.0f + Vector3(0.0f, 0.0f, 0.2f), nullptr);
			}
		}
	}
}

// Once a second: what this program sends, and where the soldiers and vehicles are (to compare server and clients).
void Log_State(void)
{
	static const char *const name = getenv("OPENW3D_NET_TEST_LOG");
	static FILE *file = name != nullptr ? fopen(name, "w") : nullptr;
	static long long last = 0;
	const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	if (file == nullptr || now / 1000 == last) {
		return;
	}
	last = now / 1000;
	fprintf(file, "T %lld map %s out %u in %u\n", now, PTheGameData != nullptr ? The_Game()->Get_Map_Name().Peek_Buffer() : "-",
		PacketManager.Get_Total_Compressed_Bandwidth_Out(), PacketManager.Get_Total_Compressed_Bandwidth_In());
	for (SLNode<SmartGameObj> *node = GameObjManager::Get_Smart_Game_Obj_List()->Head(); node != nullptr; node = node->Next()) {
		SmartGameObj *obj = node->Data();
		if (obj->As_SoldierGameObj() == nullptr && obj->As_VehicleGameObj() == nullptr) {
			continue;
		}
		Vector3 at;
		obj->Get_Position(&at);
		fprintf(file, "O %d %s %.2f %.2f %.2f %.0f\n", obj->Get_Network_ID(), obj->As_SoldierGameObj() ? "S" : "V", at.X, at.Y, at.Z,
			obj->Get_Defense_Object()->Get_Health());
	}
	fflush(file);
}

} // namespace


bool NetTest::Wanted(void)
{
	return getenv("OPENW3D_NET_TEST") != nullptr;
}


void NetTest::Start(const char *map_name)
{
	const char *spec = getenv("OPENW3D_NET_TEST");
	GameInitMgrClass::Initialize_LAN();
	if (const char *name = getenv("OPENW3D_NET_TEST_NAME")) {
		WideStringClass wide;
		wide.Convert_From(name);
		cNetInterface::Set_Nickname(wide);
	}
	if (PTheGameData != nullptr) {
		delete PTheGameData;
		PTheGameData = nullptr;
	}
	PTheGameData = cGameData::Create_Game_Of_Type(cGameData::GAME_TYPE_CNC);

	char ip[64] = {};
	int port = 0;
	if (sscanf(spec, "join %63[0-9.]:%d", ip, &port) == 2) {		// as cGameSpyAdmin::Connect_To_Game_Server
		PTheGameData->Set_Ip_Address(::inet_addr(ip));
		PTheGameData->Set_Port(port);
		cNetwork::Init_Client();
		DlgMPConnect::DoDialog(-1, 0);
		return;
	}
	// As MPLanHostOptionsMenuClass::Start_Game.
	The_Game()->Set_QuickMatch_Server(false);
	if (const char *config = getenv("OPENW3D_NET_TEST_CONFIG")) {
		The_Game()->Set_Ini_Filename(config);
	}
	The_Game()->Load_From_Server_Config();
	The_Game()->IsDedicated.Set(false);
	GameInitMgrClass::Set_Is_Client_Required(true);
	GameInitMgrClass::Set_Is_Server_Required(true);
	GameInitMgrClass::Start_Game(map_name, -1, 0);
}


// Once per frame of --capture-play.
void NetTest::Play_Step(double seconds, const char *out_dir)
{
	static const std::vector<Step> keys = Read_Steps(getenv("OPENW3D_PLAY_INPUT"));
	if (!keys.empty()) {
		static const struct { const char *Name; InputFunction Function; } names[] = {
			{ "forward", INPUT_FUNCTION_MOVE_FORWARD }, { "back", INPUT_FUNCTION_MOVE_BACKWARD }, { "left", INPUT_FUNCTION_MOVE_LEFT },
			{ "right", INPUT_FUNCTION_MOVE_RIGHT }, { "turnleft", INPUT_FUNCTION_TURN_LEFT }, { "turnright", INPUT_FUNCTION_TURN_RIGHT },
			{ "vturnleft", INPUT_FUNCTION_VEHICLE_TURN_LEFT }, { "vturnright", INPUT_FUNCTION_VEHICLE_TURN_RIGHT },
			{ "fire", INPUT_FUNCTION_FIRE_WEAPON_PRIMARY }, { "fire2", INPUT_FUNCTION_FIRE_WEAPON_SECONDARY }, { "jump", INPUT_FUNCTION_JUMP },
			{ "action", INPUT_FUNCTION_ACTION }, { "reload", INPUT_FUNCTION_RELOAD_WEAPON }, { "next", INPUT_FUNCTION_NEXT_WEAPON } };
		double at = seconds;
		for (const Step &step : keys) {
			if (step.Text.rfind("loop", 0) == 0 && step.Second > 0.0) {
				at = fmod(seconds, step.Second);
			}
		}
		for (const auto &entry : names) {
			float value = 0.0f;
			for (const Step &step : keys) {
				char key[32] = {};
				float amount = 1.0f;
				if (step.Second <= at && sscanf(step.Text.c_str(), "%31s %f", key, &amount) >= 1 && strcmp(key, entry.Name) == 0) {
					value = amount;
				}
			}
			Input::Set_Test_Value(entry.Function, value);
		}
	}
	static const std::vector<Step> save = Read_Steps(getenv("OPENW3D_PLAY_SAVE"));
	static bool saved = false;
	if (!save.empty() && !saved && seconds >= save[0].Second) {
		saved = true;
		SaveGameManager::Set_Description(U_CHAR("test"));
		SaveGameManager::Save_Game(save[0].Text.c_str(), &_CommandoSaveLoad, nullptr);
	}
	static int taken = 0;
	double first = 0.0, step = 0.0;
	int count = 0;
	const char *shots = getenv("OPENW3D_PLAY_SHOTS");
	if (shots != nullptr && sscanf(shots, "%lf %lf %d", &first, &step, &count) == 3 && taken < count && seconds >= first + step * taken &&
		!DX8Wrapper::Is_Frame_Capture_Pending()) {
		char name[32];
		snprintf(name, sizeof(name), "play_%03d.tga", taken++);
		DX8Wrapper::Request_Frame_Capture((std::filesystem::path(out_dir) / name).string().c_str());
	}
}


bool NetTest::Next_Level(std::string &map_name)
{
	static std::string rest = getenv("OPENW3D_PLAY_LEVELS") != nullptr ? getenv("OPENW3D_PLAY_LEVELS") : "";
	const size_t end = std::min(rest.find(';'), rest.size());
	const std::string next = rest.substr(0, end);
	rest = rest.substr(std::min(end + 1, rest.size()));
	if (next.empty()) {
		return false;
	}
	map_name = next;
	return true;
}


// Every turn of the main loop.
void NetTest::Think(void)
{
	static const bool wanted = getenv("OPENW3D_NET_TEST_SERVER") != nullptr || getenv("OPENW3D_NET_TEST_LOG") != nullptr;
	if (!wanted) {
		return;
	}
	GameModeClass *combat = GameModeManager::Find("Combat");
	if (combat == nullptr || !combat->Is_Active() || CombatManager::Is_Loading_Level()) {
		return;
	}
	Log_State();
	if (!cNetwork::I_Am_Server()) {
		return;
	}
	static std::vector<Step> steps = Read_Steps(getenv("OPENW3D_NET_TEST_SERVER"));
	static const auto start = std::chrono::steady_clock::now();
	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	for (Step &step : steps) {
		if (!step.Done && seconds >= step.Second) {
			step.Done = true;
			Server_Step(step.Text);
			return;
		}
	}
}
