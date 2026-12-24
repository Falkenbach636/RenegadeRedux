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

#pragma once

class Matrix3D;
class PhysClass;
class SoldierGameObj;
class VehicleGameObj;

/*
** Marks in the world: tyre and tank tracks, footprints, scorch marks, bullet holes (drawn by the renderer,
** RhiDevice::AddTrace). Only for the eye: nothing here is saved, sent or used by the game. Without a renderer that
** has them (or with the option off) everything returns false and the old decals are made instead.
*/
namespace Traces
{
	bool	Active( void );

	// tm: the mark's centre, z axis = out of the surface. decal: the texture the old system would use.
	bool	Bullet_Hole( const Matrix3D & tm, const char * decal, float radius, PhysClass * hit_obj, int surface_type );
	bool	Scorch( const Matrix3D & tm, const char * decal, float radius );

	void	Footstep( SoldierGameObj * soldier, bool second_half );
	void	Vehicle_Moved( VehicleGameObj * vehicle );

	// OPENW3D_TRACE_TEST (called once per frame by the capture harness; see traces.cpp).
	void	Test_Step( void );
}
