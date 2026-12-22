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

#include "hdtexture.h"
#include "wwdebug.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace
{
	enum class Setting { DEFAULT, ON, OFF };

	Setting EnabledSetting = Setting::DEFAULT;
	unsigned MaxSize = 2048;
	std::string Directory = "Data\\HD";
	bool LogLoads = false;
	bool ConfigRead = false;
	bool CaptureMode = false;		// --capture-map: regression captures compare against the original textures

	std::once_flag IndexOnce;
	std::unordered_set<std::string> Index;		// lower case stems of the .dds files in Directory
	std::atomic<unsigned> LoggedLoads{0};

	struct Material { float Roughness, Metalness, Ao; };
	std::once_flag MaterialsOnce;
	std::unordered_map<std::string, Material> Materials;	// lower case stem -> materials.txt entry

	std::string Lower(std::string s)
	{
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
		return s;
	}

	bool Parse_Switch(const char* value, bool& on)
	{
		if (!value) return false;
		if (!_stricmp(value, "on") || !_stricmp(value, "1") || !_stricmp(value, "true") || !_stricmp(value, "yes")) { on = true; return true; }
		if (!_stricmp(value, "off") || !_stricmp(value, "0") || !_stricmp(value, "false") || !_stricmp(value, "no")) { on = false; return true; }
		return false;
	}

	unsigned Round_Down_Pow2(unsigned v)
	{
		unsigned p = 1;
		while (p * 2 <= v && p < (1u << 15)) p *= 2;
		return p;
	}

	void Log(const char* text)
	{
		// Find() can run on several texture loader threads at once.
		static std::mutex log_mutex;
		std::lock_guard<std::mutex> lock(log_mutex);
		WWDEBUG_SAY(("%s\n", text));
		if (FILE* f = fopen("_hdtextures.log", "a")) {
			fprintf(f, "%s\n", text);
			fclose(f);
		}
	}

	// Environment defaults; the command line (parsed later in WinMain) overrides them.
	void Read_Environment()
	{
		if (ConfigRead) return;
		ConfigRead = true;
		bool on;
		if (Parse_Switch(getenv("OPENW3D_HD_TEXTURES"), on)) {
			EnabledSetting = on ? Setting::ON : Setting::OFF;
		}
		if (const char* v = getenv("OPENW3D_HD_TEXTURES_MAX")) {
			const int n = atoi(v);
			if (n >= 64) MaxSize = Round_Down_Pow2(unsigned(n));
		}
		if (const char* v = getenv("OPENW3D_HD_TEXTURES_DIR")) {
			if (*v) Directory = v;
		}
		LogLoads = Parse_Switch(getenv("OPENW3D_HD_TEXTURES_LOG"), on) && on;
	}

	void Build_Index()
	{
		Read_Environment();
		std::error_code ec;
		std::filesystem::directory_iterator it(Directory, ec), end;
		for (; !ec && it != end; it.increment(ec)) {
			if (!it->is_regular_file(ec)) continue;
			const std::filesystem::path& p = it->path();
			if (Lower(p.extension().string()) != ".dds") continue;
			Index.insert(Lower(p.stem().string()));
		}
		char line[512];
		const bool enabled = !Index.empty() && EnabledSetting != Setting::OFF && !(EnabledSetting == Setting::DEFAULT && CaptureMode);
		snprintf(line, sizeof(line), "HD textures: %u replacements in %s, %s, max size %u",
			unsigned(Index.size()), Directory.c_str(), enabled ? "enabled" : "disabled", MaxSize);
		Log(line);
	}

	void Ensure_Index()
	{
		std::call_once(IndexOnce, Build_Index);
	}

	// "path\foo.tga" -> "foo"
	std::string Stem_Of(const char* name)
	{
		const char* base = name;
		for (const char* p = name; *p; ++p) {
			if (*p == '\\' || *p == '/') base = p + 1;
		}
		std::string s(base);
		const size_t dot = s.find_last_of('.');
		if (dot != std::string::npos) s.resize(dot);
		return Lower(s);
	}
}

int HDTextures::Consume_Arguments(int argc, char* argv[])
{
	Read_Environment();
	int out = 1;
	for (int i = 1; i < argc; ++i) {
		const char* a = argv[i];
		const bool has_value = i + 1 < argc;
		if (!strcmp(a, "--capture-map")) {
			CaptureMode = true;	// kept for the game's own parser
		}
		if (!strcmp(a, "--hd-textures")) {
			bool on;
			if (!has_value || !Parse_Switch(argv[i + 1], on)) return -1;
			EnabledSetting = on ? Setting::ON : Setting::OFF;
			++i;
			continue;
		}
		if (!strcmp(a, "--hd-textures-max")) {
			if (!has_value || atoi(argv[i + 1]) < 64) return -1;
			MaxSize = Round_Down_Pow2(unsigned(atoi(argv[i + 1])));
			++i;
			continue;
		}
		if (!strcmp(a, "--hd-textures-dir")) {
			if (!has_value) return -1;
			Directory = argv[i + 1];
			++i;
			continue;
		}
		argv[out++] = argv[i];
	}
	if (out < argc) argv[out] = nullptr;
	return out;
}

void HDTextures::Set_Default_Enabled(bool enabled)
{
	Read_Environment();
	if (EnabledSetting == Setting::DEFAULT && !enabled) {
		EnabledSetting = Setting::OFF;	// the Video option; an explicit switch (command line, environment) wins
	}
}

void HDTextures::Set_Enabled(bool enabled)
{
	Read_Environment();
	EnabledSetting = enabled ? Setting::ON : Setting::OFF;
}

bool HDTextures::Is_Enabled()
{
	Ensure_Index();
	// On by default when the pack is installed; capture runs (regression baselines of the original
	// textures) only use it when it is switched on explicitly.
	if (EnabledSetting == Setting::OFF || (EnabledSetting == Setting::DEFAULT && CaptureMode)) return false;
	return !Index.empty();
}

unsigned HDTextures::Get_Max_Size()
{
	Read_Environment();
	return MaxSize;
}

unsigned HDTextures::Get_Count()
{
	Ensure_Index();
	return unsigned(Index.size());
}

bool HDTextures::Find(const char* texture_name, std::string* path)
{
	if (!texture_name || !*texture_name || !Is_Enabled()) return false;
	const std::string stem = Stem_Of(texture_name);
	// Lightmaps ("name+\N.tga") and anything else not in the pack keep the original.
	if (Index.find(stem) == Index.end()) return false;
	if (path) {
		*path = Directory + "\\" + stem + ".dds";
		if (LogLoads && LoggedLoads.fetch_add(1) < 4000) {
			Log(("HD texture: " + std::string(texture_name) + " -> " + *path).c_str());
		}
	}
	return true;
}

// materials.txt: "stem<TAB>roughness<TAB>metalness<TAB>ao<TAB>category" (stems may contain spaces).
static void Load_Materials()
{
	Read_Environment();
	const std::string path = Directory + "\\materials\\materials.txt";
	FILE* f = fopen(path.c_str(), "r");
	if (!f) return;
	char line[1024];
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '#') continue;
		char* tab = strchr(line, '\t');
		if (!tab || tab == line) continue;
		*tab = 0;
		float r, m, ao;
		if (sscanf(tab + 1, "%f %f %f", &r, &m, &ao) != 3) continue;
		Materials[Lower(line)] = { std::clamp(r, 0.0f, 1.0f), std::clamp(m, 0.0f, 1.0f), std::clamp(ao, 0.0f, 1.0f) };
	}
	fclose(f);
	char text[512];
	snprintf(text, sizeof(text), "HD textures: %u generated materials in %s", unsigned(Materials.size()), path.c_str());
	Log(text);
}

bool HDTextures::Find_Material(const char* texture_name, float* roughness, float* metalness, float* ao)
{
	if (!texture_name || !*texture_name) return false;
	std::call_once(MaterialsOnce, Load_Materials);
	const auto it = Materials.find(Stem_Of(texture_name));
	if (it == Materials.end()) return false;
	if (roughness) *roughness = it->second.Roughness;
	if (metalness) *metalness = it->second.Metalness;
	if (ao) *ao = it->second.Ao;
	return true;
}
