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

/*
** Short-lived point lights from weapon fire and explosions (no lights in the original game). They live
** for a fraction of a second in game time and fade out; each frame the live ones go to the renderer
** (DX8Wrapper::Set_Dynamic_Lights), which lights the view with them when it ray traces.
*/

#ifndef TRANSIENTLIGHTS_H
#define TRANSIENTLIGHTS_H

#include "vector3.h"

struct RhiLightSource;
class RenderObjClass;

namespace TransientLights
{
	// A light at 'pos': 'color' at full strength (may exceed 1), linear fall-off to zero at 'radius'
	// metres, fading out over 'seconds' of game time.
	void Add(const Vector3 &pos, const Vector3 &color, float radius, float seconds);

	// Muzzle flash of a weapon with this definition name (the colour follows the weapon type).
	void Add_Muzzle_Flash(const Vector3 &pos, const char *weapon_name);

	// Flash of an explosion with this definition name and damage radius. With its model, the colour is
	// the one its glowing particle emitters show (else it follows the name).
	void Add_Explosion(const Vector3 &pos, const char *explosion_name, float damage_radius, RenderObjClass *model = nullptr);

	// A weapon beam (Obelisk of Light, lasers, railguns): lights along it in the beam colour and a brighter
	// one where it hits, fading out over 'seconds'.
	void Add_Beam(const Vector3 &p0, const Vector3 &p1, const Vector3 &beam_color, float seconds);

	// Test runs: a model to light up as the ion cannon strike (normally found among the game objects).
	void Set_Test_Strike(RenderObjClass *model);

	// A light for the next submitted frame only (storm lightning, whose flash the sky animates itself).
	void Add_Frame(const Vector3 &pos, const Vector3 &color, float radius);

	// A vehicle's headlights: one beam, kept until the owner reports again or stops doing so.
	// Average brightness of sun and sky; and from that how much headlights show: 1 at night, 0 by day.
	float Get_Daylight( void );
	float Get_Headlight_Need( void );
	void Add_Headlight(const void *owner, const Vector3 &pos, const Vector3 &direction, const Vector3 &color, float range);

	// Ages the lights to the current game time and reports the live ones to the renderer.
	void Submit(void);

	void Reset(void);
}

#endif
