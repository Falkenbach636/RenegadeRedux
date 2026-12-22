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

#include "skyweather.h"

#include "backgroundmgr.h"
#include "camera.h"
#include "combat.h"
#include "dx8wrapper.h"
#include "phys.h"
#include "physcoltest.h"
#include "pscene.h"
#include "rhi/rhi.h"
#include "WeatherMgr.h"
#include "ww3d.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

namespace
{
	const int CELLS = RhiWeather::SHELTER_SIZE;
	const float UNKNOWN = -1.0e9f;

	RhiWeather Weather;
	Vector2 CloudWind(0.0f, 0.0f);		// what the level's wind adds to the clouds' own drift
	bool Started = false;				// in this level
	int Settling = 0;					// its first frames: rain that starts now has been falling before
	Vector3 LevelMin(0.0f, 0.0f, 0.0f), LevelMax(0.0f, 0.0f, 0.0f);

	// What rain falls on, in cells around the camera.
	struct ShelterCell { int X, Y; };
	std::vector<ShelterCell> Cells;		// which cell each entry holds
	std::vector<float> Heights;
	std::vector<std::pair<int, int>> Order;	// offsets from the camera's cell, near ones first
	size_t Refresh = 0;

	float Approach(float value, float target, float seconds, float time)
	{
		return value + (target - value) * (1.0f - std::exp(-time / seconds));
	}

	void Clear_Shelter()
	{
		Cells.assign(size_t(CELLS) * CELLS, { 0x7FFFFFFF, 0 });
		Heights.assign(size_t(CELLS) * CELLS, UNKNOWN);
	}

	float Cast_Down(PhysicsSceneClass *scene, float x, float y)
	{
		const Vector3 start(x, y, LevelMax.Z + 1.0f), end(x, y, LevelMin.Z - 1.0f);
		LineSegClass line(start, end);
		CastResultStruct result;
		PhysRayCollisionTestClass test(line, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE);	// as the rain drops do
		scene->Cast_Ray(test);
		return result.Fraction < 1.0f ? start.Z + (end.Z - start.Z) * result.Fraction : 1.0e6f;		// nothing there: outside the level
	}

	// A few of the game's collision rays per frame, until the surroundings are known.
	void Update_Shelter(PhysicsSceneClass *scene, const Vector3 &eye)
	{
		if (Cells.empty()) {
			Clear_Shelter();
			for (int y = -CELLS / 2; y < CELLS / 2; ++y) {
				for (int x = -CELLS / 2; x < CELLS / 2; ++x) {
					Order.push_back({ x, y });
				}
			}
			std::sort(Order.begin(), Order.end(), [](const std::pair<int, int> &a, const std::pair<int, int> &b) {
				return a.first * a.first + a.second * a.second < b.first * b.first + b.second * b.second;
			});
		}
		const float cell = RhiWeather::SHELTER_CELL;
		const int cx = int(std::floor(eye.X / cell)), cy = int(std::floor(eye.Y / cell));
		auto entry = [](int x, int y) { return size_t(y & (CELLS - 1)) * CELLS + size_t(x & (CELLS - 1)); };
		int rays = 220;
		for (const std::pair<int, int> &offset : Order) {
			const int x = cx + offset.first, y = cy + offset.second;
			const size_t i = entry(x, y);
			if (Cells[i].X == x && Cells[i].Y == y) {
				continue;
			}
			if (rays > 0) {
				--rays;
				Heights[i] = Cast_Down(scene, (float(x) + 0.5f) * cell, (float(y) + 0.5f) * cell);
				Cells[i] = { x, y };
			} else {
				Heights[i] = UNKNOWN;		// another place's: not any more
			}
		}
		// Things change (a bridge, a building): look again, a few at a time.
		for (int k = 0; k < 12; ++k) {
			Refresh = (Refresh + 1) % Heights.size();
			if (Cells[Refresh].X != 0x7FFFFFFF) {
				Heights[Refresh] = Cast_Down(scene, (float(Cells[Refresh].X) + 0.5f) * cell, (float(Cells[Refresh].Y) + 0.5f) * cell);
			}
		}
		Weather.shelter = Heights.data();
		Weather.shelter_first[0] = cx - CELLS / 2;
		Weather.shelter_first[1] = cy - CELLS / 2;
	}
}

void SkyWeather::Get_Splashes(const Vector3 &eye, float distance, std::vector<Splash> &splashes)
{
	if (Weather.shelter == nullptr || Weather.rain < 0.02f) {
		return;
	}
	const float cell = RhiWeather::SHELTER_CELL;
	const int cx = int(std::floor(eye.X / cell)), cy = int(std::floor(eye.Y / cell));
	auto height = [](int x, int y) {
		const size_t i = size_t(y & (CELLS - 1)) * CELLS + size_t(x & (CELLS - 1));
		return Cells[i].X == x && Cells[i].Y == y ? Heights[i] : UNKNOWN;
	};
	auto random = [](unsigned x) {
		x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
		return float(x & 0xFFFFu) / 65536.0f;
	};
	const float time = float(std::fmod(double(Weather.cloud_time), 3600.0));
	for (const std::pair<int, int> &offset : Order) {
		const float away = std::sqrt(float(offset.first * offset.first + offset.second * offset.second)) * cell;
		if (away > distance) {
			break;		// (near ones first)
		}
		const int x = cx + offset.first, y = cy + offset.second;
		const float z = height(x, y);
		if (z <= LevelMin.Z - 0.5f || z > eye.Z + 1.0f) {
			continue;
		}
		for (unsigned k = 0; k < 2; ++k) {
			const unsigned seed = unsigned(x) * 73856093u ^ unsigned(y) * 19349663u ^ k * 83492791u;
			const float turn = time * (0.9f + 0.5f * random(seed)) + random(seed + 1u) * 5.0f;
			const unsigned drop = seed + unsigned(int(turn)) * 2654435u;
			const float age = (turn - std::floor(turn)) * 4.0f;		// a quarter of the time
			if (age >= 1.0f || random(drop + 2u) > Weather.rain) {
				continue;
			}
			const float dx = random(drop + 3u) - 0.5f, dy = random(drop + 4u) - 0.5f;
			const float nx = height(x + (dx > 0.0f ? 1 : -1), y), ny = height(x, y + (dy > 0.0f ? 1 : -1));
			if (std::fabs(nx - z) > 0.35f || std::fabs(ny - z) > 0.35f) {
				continue;		// an edge
			}
			Splash splash;
			splash.Position.Set((float(x) + 0.5f + dx) * cell, (float(y) + 0.5f + dy) * cell, z + (nx - z) * std::fabs(dx) + (ny - z) * std::fabs(dy));
			splash.Age = age;
			splashes.push_back(splash);
		}
	}
}

void SkyWeather::Update(PhysicsSceneClass *scene, CameraClass *camera)
{
	RhiDevice *device = DX8Wrapper::_Get_D3D_Device8();
	const int wanted = device != nullptr ? device->WantsWeather() : 0;
	if (wanted == 0 || scene == nullptr || camera == nullptr || BackgroundMgrClass::Peek_Sky() == nullptr) {
		return;
	}
	Vector3 low, high;
	scene->Get_Level_Extents(low, high);
	if (low != LevelMin || high != LevelMax) {		// another level
		LevelMin = low;
		LevelMax = high;
		Started = false;
		Settling = 5;
		Weather.wetness = Weather.puddles = Weather.rain = 0.0f;
		if (!Cells.empty()) {
			Clear_Shelter();
		}
	}
	const float time = std::min(WW3D::Get_Frame_Time() * 0.001f, 0.25f);

	// Test hooks: OPENW3D_CAPTURE_CLOUDS="cover gloominess", OPENW3D_CAPTURE_RAIN=<density> (0 stops it).
	static const char *test_clouds = getenv("OPENW3D_CAPTURE_CLOUDS");
	static const char *test_rain = getenv("OPENW3D_CAPTURE_RAIN");
	if (test_clouds != nullptr) {
		float cover = 0.0f, gloom = 0.0f;
		if (sscanf(test_clouds, "%f %f", &cover, &gloom) == 2) {
			BackgroundMgrClass::Set_Clouds(cover, gloom, 0.0f);
		}
	}
	float falling = 0.0f;
	WeatherMgrClass::Get_Precipitation(WeatherMgrClass::PRECIPITATION_RAIN, falling);
	if (test_rain != nullptr && std::fabs(falling - float(atof(test_rain))) > 0.001f) {
		WeatherMgrClass::Set_Precipitation(WeatherMgrClass::PRECIPITATION_RAIN, float(atof(test_rain)), 0.0f);
	}

	SkyClass *sky = BackgroundMgrClass::Peek_Sky();
	Vector3 warm, cold;
	sky->Get_Cloud_Colors(warm, cold);
	const Vector3 horizon = sky->Get_Horizon_Color(), color = sky->Get_Color();
	for (int k = 0; k < 3; ++k) {
		Weather.cloud_warm[k] = warm[k];
		Weather.cloud_cold[k] = cold[k];
		Weather.horizon[k] = horizon[k];
		Weather.sky[k] = color[k];
	}
	BackgroundMgrClass::Get_Clouds(Weather.cloud_cover, Weather.cloud_gloom);
	unsigned hours = 12, minutes = 0;
	BackgroundMgrClass::Get_Time_Of_Day(hours, minutes);
	Weather.night = BackgroundMgrClass::Get_Light_Source_Type() == BackgroundMgrClass::LIGHT_SOURCE_TYPE_MOON;

	// The clouds' own slow drift (the way the old pictures went), and the level's wind.
	float heading = 0.0f, speed = 0.0f, variability = 0.0f;
	WeatherMgrClass::Get_Wind(heading, speed, variability);
	const float angle = DEG_TO_RADF(heading) + 0.5f * WWMATH_PI;
	speed = std::min(speed, 12.0f) * (1.0f - 0.5f * std::min(variability, 1.0f));
	const Vector2 wind(std::cos(angle) * speed, std::sin(angle) * speed);
	CloudWind.X = Started ? Approach(CloudWind.X, wind.X, 20.0f, time) : wind.X;
	CloudWind.Y = Started ? Approach(CloudWind.Y, wind.Y, 20.0f, time) : wind.Y;
	Weather.cloud_offset[0] = std::fmod(Weather.cloud_offset[0] + (4.9f + CloudWind.X) * time, 1.0e6f);
	Weather.cloud_offset[1] = std::fmod(Weather.cloud_offset[1] + (1.6f + CloudWind.Y) * time, 1.0e6f);
	Weather.cloud_time += time;

	// Rain soaks the ground within seconds, puddles take longer; both dry slowly.
	float density = 0.0f;
	WeatherMgrClass::Get_Precipitation(WeatherMgrClass::PRECIPITATION_RAIN, density);
	const float rain = 1.0f - std::exp(-1.6f * std::max(density, 0.0f));
	if (Settling > 0) {
		--Settling;
		Weather.rain = Weather.wetness = Weather.puddles = rain;
	} else {
		Weather.rain = Approach(Weather.rain, rain, 2.0f, time);
		Weather.wetness = Approach(Weather.wetness, rain, rain > Weather.wetness ? 12.0f : 70.0f, time);
		Weather.puddles = Approach(Weather.puddles, rain, rain > Weather.puddles ? 35.0f : 110.0f, time);
	}
	if (rain <= 0.0f && Weather.wetness < 0.01f) {
		Weather.wetness = 0.0f;
	}
	if (rain <= 0.0f && Weather.puddles < 0.01f) {
		Weather.puddles = 0.0f;
	}
	Weather.shelter = nullptr;
	if ((wanted & 2) != 0 && Weather.wetness > 0.0f) {
		Update_Shelter(scene, camera->Get_Position());
	}

	static const bool log = getenv("OPENW3D_WEATHER_LOG") != nullptr;
	if (log) {
		static int frames = 0;
		if (!Started || ++frames % 120 == 0) {
			float snow = 0.0f, ash = 0.0f;
			WeatherMgrClass::Get_Precipitation(WeatherMgrClass::PRECIPITATION_SNOW, snow);
			WeatherMgrClass::Get_Precipitation(WeatherMgrClass::PRECIPITATION_ASH, ash);
			if (FILE *file = fopen("_weather.log", Started ? "a" : "w")) {
				fprintf(file, "time %02u:%02u %s cover %.2f gloom %.2f rain %.2f snow %.2f ash %.2f wind %.0f %.1f wet %.2f puddles %.2f horizon %.2f %.2f %.2f sky %.2f %.2f %.2f\n",
					hours, minutes, Weather.night ? "moon" : "sun", Weather.cloud_cover, Weather.cloud_gloom, density, snow, ash, heading, speed,
					Weather.wetness, Weather.puddles, horizon.X, horizon.Y, horizon.Z, color.X, color.Y, color.Z);
				fclose(file);
			}
		}
	}
	Started = true;
	device->SetWeather(Weather);
}
