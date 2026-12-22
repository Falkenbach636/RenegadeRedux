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


#include "blasteffects.h"
#include "dx8wrapper.h"
#include "combat.h"
#include "phys.h"
#include "pscene.h"
#include "physcoltest.h"
#include "timemgr.h"
#include "w3d_file.h"
#include "rhi/rhi.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace
{
	// Dust of a ground of this kind; false: none (water, metal, flesh).
	bool Dust_Color(unsigned surface, Vector3 &color)
	{
		switch (surface) {
			case SURFACE_TYPE_LIGHT_METAL:
			case SURFACE_TYPE_HEAVY_METAL:
			case SURFACE_TYPE_CONCRETE:
			case SURFACE_TYPE_ROCK:
			case SURFACE_TYPE_DEFAULT:
				color.Set(0.50f, 0.47f, 0.43f);
				return true;
			case SURFACE_TYPE_SAND:
				color.Set(0.66f, 0.55f, 0.40f);
				return true;
			case SURFACE_TYPE_DIRT:
			case SURFACE_TYPE_MUD:
			case SURFACE_TYPE_TIBERIUM_FIELD:
				color.Set(0.47f, 0.37f, 0.27f);
				return true;
			case SURFACE_TYPE_GRASS:
			case SURFACE_TYPE_FOLIAGE_PERMEABLE:
				color.Set(0.43f, 0.38f, 0.27f);
				return true;
			case SURFACE_TYPE_SNOW:
			case SURFACE_TYPE_ICE:
				color.Set(0.82f, 0.86f, 0.92f);
				return true;
			default:
				return false;
		}
	}
}

void BlastEffects::Add_Explosion(const Vector3 &pos, const char *explosion_name, float damage_radius)
{
	RhiDevice *device = DX8Wrapper::_Get_D3D_Device8();
	if (device == nullptr || COMBAT_SCENE == nullptr) {
		return;		// dedicated server
	}
	std::string name = explosion_name != nullptr ? explosion_name : "";
	for (char &c : name) {
		c = char(tolower((unsigned char)c));
	}
	for (size_t at; (at = name.find("explosion")) != std::string::npos; ) {
		name.erase(at, 9);		// ("ion" below is the cannon)
	}
	auto has = [&name](std::initializer_list<const char *> words) {
		return std::any_of(words.begin(), words.end(), [&name](const char *word) { return name.find(word) != std::string::npos; });
	};
	// Not fire: energy, Tiberium, gas; and the superweapons have their own show.
	if (has({ "ion", "nuke", "obelisk", "tib", "toxic", "bio", "chem", "disarm", "raveshaw", "emitter" })) {
		return;
	}
	const bool vehicle = has({ "vehicle", "tank", "apc", "humm", "buggy", "harvester", "mrls", "artillery", "truck", "helicopter", "gunboat", "hovercraft" }) &&
		!has({ "shell", "rocket" });
	const bool crate = has({ "crate", "wood" });
	const float size = damage_radius > 0.5f ? damage_radius * 0.55f : 4.0f;

	RhiBlast blast = {};
	blast.Radius = std::min(std::max(vehicle ? std::max(size, 5.0f) : size, 1.2f), 8.0f);
	blast.Sparks = crate ? 0.0f : vehicle ? 1.3f : 1.0f;
	blast.Chunks = crate ? 0.5f : vehicle ? 1.4f : 1.0f;
	blast.Position[0] = pos.X;
	blast.Position[1] = pos.Y;
	blast.Position[2] = pos.Z + 0.15f;

	CastResultStruct result;
	const LineSegClass ray(pos + Vector3(0.0f, 0.0f, 0.6f), pos - Vector3(0.0f, 0.0f, 2.5f));
	PhysRayCollisionTestClass test(ray, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE);
	COMBAT_SCENE->Cast_Ray(test);
	Vector3 dust;
	if (result.Fraction < 1.0f && !result.StartBad && result.Normal.Z > 0.6f && Dust_Color(result.SurfaceType, dust)) {
		Vector3 ground;
		ray.Compute_Point(result.Fraction, &ground);
		blast.GroundValid = true;
		for (int i = 0; i < 3; ++i) {
			blast.Ground[i] = ground[i];
			blast.Normal[i] = result.Normal[i];
			blast.Dust[i] = dust[i];
		}
	}
	device->AddBlast(blast);
}

void BlastEffects::Submit(void)
{
	if (RhiDevice *device = DX8Wrapper::_Get_D3D_Device8()) {
		device->SetEffectTime(TimeManager::Get_Total_Seconds());
	}
}
