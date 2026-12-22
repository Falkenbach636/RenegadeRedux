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

#pragma once

#include "vector3.h"

#include <vector>

class PhysicsSceneClass;
class CameraClass;

// Hands the state of the sky and the weather to the renderer (RhiDevice::SetWeather): clouds that move with the wind, how
// wet the ground is, and where rain gets. Only looks: nothing here is saved, sent or used by the game.
namespace SkyWeather
{
	// After BackgroundMgrClass and WeatherMgrClass, once per frame.
	void Update(PhysicsSceneClass *scene, CameraClass *camera);
	// Where drops of the falling rain hit the ground near 'eye' just now (empty unless wet ground is drawn), and how long
	// ago, 0..1. Closer together than the engine's few rain particles.
	struct Splash { Vector3 Position; float Age; };
	void Get_Splashes(const Vector3 &eye, float distance, std::vector<Splash> &splashes);
}
