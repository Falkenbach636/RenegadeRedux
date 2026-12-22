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
** Cosmetic physics debris (not in the original game). When a vehicle is destroyed a few small
** metal chunks fly out of its death explosion, tumble, bounce off the terrain and sink away after
** some seconds. The chunks are local rigid bodies only: never network objects, never saved, and
** in a collision group that touches terrain and static geometry only, so they cannot affect
** gameplay or multiplayer sync. Each machine makes its own.
**
** Off by default. OPENW3D_DEBRIS=0/1 overrides Set_Enabled; OPENW3D_DEBRIS=2 also throws debris
** from every explosion (for tests).
*/

#ifndef DEBRISMGR_H
#define DEBRISMGR_H

#include "vector3.h"

namespace DebrisManager
{
	void Set_Enabled(bool onoff);
	bool Is_Enabled(void);

	// Vehicles report the explosion they die with, so a flipped or timed-out vehicle (server event,
	// health still above zero) is recognised as dying when that explosion goes off right at it.
	void Register_Vehicle_Explosion(int explosion_def_id);

	// Called for every explosion on every machine, at the end of ExplosionManager::Create_Explosion_At.
	void On_Explosion(int explosion_def_id, const Vector3 &pos, float damage_radius);

	// Throws 'count' chunks from 'pos'. 'scale' scales the impulses (1 = a typical vehicle).
	void Spawn(const Vector3 &pos, int count, float scale, const Vector3 &base_velocity, const Vector3 &spread);

	int Get_Live_Count(void);

	// Removes every chunk (level unload).
	void Reset(void);
}

#endif
