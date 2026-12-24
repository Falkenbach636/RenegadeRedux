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

#include "traces.h"
#include "dx8wrapper.h"
#include "rhi/rhi.h"
#include "w3d_file.h"
#include "combat.h"
#include "ccamera.h"
#include "pscene.h"
#include "phys.h"
#include "physcoltest.h"
#include "colmathaabox.h"
#include "vehicle.h"
#include "vehiclephys.h"
#include "trackedvehicle.h"
#include "wheel.h"
#include "soldier.h"
#include "surfaceeffects.h"
#include "crandom.h"
#include "timemgr.h"
#include "rendobj.h"
#include "objlibrary.h"
#include "action.h"
#include "actionparams.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace
{

const float TRACK_LIFE = 120.0f, FOOT_LIFE = 60.0f, SCORCH_LIFE = 240.0f, HOLE_LIFE = 300.0f, SOIL_LIFE = 28.0f;
const float TRACK_DISTANCE = 140.0f, FOOT_DISTANCE = 45.0f;
const float WHEEL_STEP = 0.12f;			// shortest piece of a track (m)
const float WHEEL_PIECE = 4.0f;			// longest
const float WHEEL_BEND = 0.02f;			// how far a piece may cut a corner

RhiTraceGround Ground_Of( int surface )
{
	switch ( surface ) {
		case SURFACE_TYPE_SAND: return RhiTraceGround::SAND;
		case SURFACE_TYPE_DIRT:
		case SURFACE_TYPE_TIBERIUM_FIELD: return RhiTraceGround::DIRT;
		case SURFACE_TYPE_MUD: return RhiTraceGround::MUD;
		case SURFACE_TYPE_GRASS: return RhiTraceGround::GRASS;
		case SURFACE_TYPE_SNOW: return RhiTraceGround::SNOW;
		default: return RhiTraceGround::NEUTRAL;		// hard
	}
}

void Put( float * to, const Vector3 & v )
{
	to[0] = v.X;
	to[1] = v.Y;
	to[2] = v.Z;
}

float Distance_To_Camera( const Vector3 & p )
{
	return COMBAT_CAMERA != nullptr ? ( COMBAT_CAMERA->Get_Position() - p ).Length() : 0.0f;
}

bool Cast( const Vector3 & from, const Vector3 & to, CastResultStruct & result, Vector3 & point, PhysClass ** hit = nullptr )
{
	LineSegClass ray( from, to );
	PhysRayCollisionTestClass test( ray, &result, TERRAIN_ONLY_COLLISION_GROUP, COLLISION_TYPE_PROJECTILE );
	COMBAT_SCENE->Cast_Ray( test );
	if ( result.StartBad || result.Fraction >= 1.0f || test.CollidedPhysObj == nullptr ) {
		return false;
	}
	ray.Compute_Point( result.Fraction, &point );
	if ( hit != nullptr ) {
		*hit = test.CollidedPhysObj;
	}
	return true;
}

// The level designers' "rock" is also the gravel of roads and yards, their "ice" also packed snow: where those are
// flat, wheels leave faint tracks.
bool Is_Gravel( int surface, const Vector3 & normal )
{
	return ( surface == SURFACE_TYPE_ROCK || surface == SURFACE_TYPE_ICE ) && normal.Z > 0.93f;
}

// Doors, lifts: a mark in the world would stay behind (the old decals stick to the mesh).
bool May_Move( PhysClass * obj )
{
	return obj != nullptr && ( obj->As_StaticAnimPhysClass() != nullptr || obj->As_DoorPhysClass() != nullptr || obj->As_ElevatorPhysClass() != nullptr || obj->As_DynamicPhysClass() != nullptr );
}

// A square mark. up: the way the top of its picture points.
void Add_Square( RhiTraceKind kind, RhiTraceGround ground, const Vector3 & centre, const Vector3 & normal, const Vector3 & up, float half, float thickness,
	float strength, float life, bool mirror = false, float stretch = 1.0f )
{
	Vector3 n = normal, along = up - normal * Vector3::Dot_Product( up, normal ), side;
	n.Normalize();
	if ( along.Length2() < 1e-6f ) {
		along = fabsf( n.Z ) < 0.9f ? Vector3( 0, 0, 1 ) : Vector3( 1, 0, 0 );
		along -= n * Vector3::Dot_Product( along, n );
	}
	along.Normalize();
	Vector3::Cross_Product( along, n, &side );
	RhiTrace t = {};
	Put( t.Start, centre - along * ( half * stretch ) );
	Put( t.End, centre + along * ( half * stretch ) );
	Put( t.StartSide, side );
	Put( t.EndSide, side );
	Put( t.StartNormal, n );
	Put( t.EndNormal, n );
	t.HalfWidth = half;
	t.HalfThickness = thickness;
	t.EndV = 1.0f;
	t.StartStrength = t.EndStrength = strength;
	t.Kind = float( int( kind ) );
	t.Ground = float( int( ground ) );
	t.Life = life;
	t.Mirror = mirror ? 1.0f : 0.0f;
	DX8Wrapper::_Get_D3D_Device8()->AddTrace( t );
}

/*
** The track of one wheel: pieces that follow the path. The last one grows with the wheel until the path bends.
*/
struct Strip
{
	bool		Laying = false, First = false;
	int		Id = -1;
	RhiTrace	Live = {};
	Vector3	Start, StartNormal, StartSide, Last, LastNormal, LastSide;
	bool		HaveSide = false;
	float		V = 0.0f;
	RhiTraceKind Kind = RhiTraceKind::TYRE;
	RhiTraceGround Ground = RhiTraceGround::NEUTRAL;
	std::vector<Vector3> Between;

	void	Stop( void )
	{
		if ( Laying && Id >= 0 ) {		// fades out instead of ending in a straight line
			Live.EndStrength = 0.0f;
			DX8Wrapper::_Get_D3D_Device8()->AddTrace( Live, Id );
		}
		Laying = false;
		Id = -1;
	}

	void	Begin( const Vector3 & p, const Vector3 & n )
	{
		Start = Last = p;
		StartNormal = LastNormal = n;
		Between.clear();
		Id = -1;
	}

	void	Move_To( const Vector3 & p, const Vector3 & n, float half_width, float repeat, RhiTraceKind kind, RhiTraceGround ground, float strength )
	{
		if ( Laying && ( kind != Kind || ground != Ground || ( p - Last ).Length2() > 4.0f ) ) {
			Stop();
		}
		if ( !Laying ) {
			Laying = First = true;
			HaveSide = false;
			Kind = kind;
			Ground = ground;
			V = 0.0f;
			Begin( p, n );
			return;
		}
		if ( ( p - Last ).Length2() < 0.0004f ) {
			return;
		}
		bool bends = false;
		{
			Vector3 d = p - Start;
			const float length = d.Length();
			if ( length > 1e-4f ) {
				d /= length;
				for ( const Vector3 & q : Between ) {
					const Vector3 e = q - Start;
					const float along = Vector3::Dot_Product( e, d );
					bends = bends || along > length || ( e - d * along ).Length2() > WHEEL_BEND * WHEEL_BEND;
				}
			}
			bends = bends || Vector3::Dot_Product( n, StartNormal ) < 0.985f;
			bends = bends || length > ( First ? 0.5f : WHEEL_PIECE );
		}
		if ( bends && Id >= 0 ) {		// the piece so far stays; the next begins where it ended
			V = Live.EndV;
			StartSide = LastSide;
			HaveSide = true;
			First = false;
			Begin( Last, LastNormal );
		}
		Vector3 d = p - Start;
		const float length = d.Length();
		if ( length < WHEEL_STEP ) {
			if ( Id < 0 ) {
				return;
			}
		}
		d /= length;
		Vector3 side;
		Vector3::Cross_Product( d, n, &side );
		if ( side.Length2() < 1e-4f ) {
			return;
		}
		side.Normalize();
		if ( HaveSide && Vector3::Dot_Product( side, StartSide ) < 0.5f ) {		// turned on the spot
			Stop();
			return;
		}
		Between.push_back( p );
		if ( Between.size() > 24 ) {
			Between.erase( Between.begin() + 1 );
		}
		Last = p;
		LastNormal = n;
		LastSide = side;
		Put( Live.Start, Start );
		Put( Live.End, p );
		Put( Live.StartSide, HaveSide ? StartSide : side );
		Put( Live.EndSide, side );
		Put( Live.StartNormal, StartNormal );
		Put( Live.EndNormal, n );
		Live.HalfWidth = half_width;
		Live.HalfThickness = 0.14f;
		Live.StartV = V;
		Live.EndV = V + length / repeat;
		Live.StartStrength = First ? 0.0f : strength;
		Live.EndStrength = strength;
		Live.Kind = float( int( kind ) );
		Live.Ground = float( int( ground ) );
		Live.Life = TRACK_LIFE;
		Id = DX8Wrapper::_Get_D3D_Device8()->AddTrace( Live, Id );
	}
};

struct VehicleTracks
{
	Strip		Strips[4];			// left trailing, left leading, right trailing, right leading wheel
	Vector3	Position;
	float		Forward = 1.0f;
	float		Width = 0.0f;		// half, 0: not measured yet
	unsigned	Seen = 0;
};

std::unordered_map<const VehicleGameObj *, VehicleTracks> Vehicles;
std::unordered_map<const SoldierGameObj *, int> LastFoot;
bool TestSlide = false;		// OPENW3D_TRACE_TEST: wheels count as sliding

// Half the width of the wheels or tracks, from the model's own meshes.
float Measure_Width( RenderObjClass * model, bool tracked )
{
	float width = 0.0f;
	for ( int i = 0; model != nullptr && i < model->Get_Num_Sub_Objects(); ++i ) {
		RenderObjClass * sub = model->Get_Sub_Object( i );
		if ( sub == nullptr ) {
			continue;
		}
		std::string name = sub->Get_Name();
		for ( char & c : name ) {
			c = char( toupper( (unsigned char)c ) );
		}
		const size_t dot = name.find( '.' );
		name = dot == std::string::npos ? name : name.substr( dot + 1 );
		const bool match = tracked ? name.find( "TREAD" ) != std::string::npos || name.find( "TRACK" ) != std::string::npos :
			name.find( "WHEEL" ) != std::string::npos || name.find( "TIRE" ) != std::string::npos || name.find( "TYRE" ) != std::string::npos;
		if ( match && sub->Class_ID() == RenderObjClass::CLASSID_MESH ) {
			AABoxClass box;
			sub->Get_Obj_Space_Bounding_Box( box );
			float half = tracked ? box.Extent.Y : std::min( box.Extent.X, std::min( box.Extent.Y, box.Extent.Z ) );
			if ( half > 0.08f && half < 0.6f ) {
				width = std::max( width, half );
			}
		}
		sub->Release_Ref();
	}
	return width > 0.0f ? std::min( width, tracked ? 0.5f : 0.32f ) : tracked ? 0.28f : 0.17f;
}

// The test's own log (_traces.log).
void Say( const char * format, ... )
{
	static FILE * file = fopen( "_traces.log", "w" );
	if ( file != nullptr ) {
		va_list args;
		va_start( args, format );
		vfprintf( file, format, args );
		va_end( args );
		fflush( file );
	}
}

} // namespace


bool Traces::Active( void )
{
	return DX8Wrapper::_Get_D3D_Device8() != nullptr && DX8Wrapper::_Get_D3D_Device8()->HasTraces();
}

bool Traces::Bullet_Hole( const Matrix3D & tm, const char * decal, float radius, PhysClass * hit_obj, int surface_type )
{
	if ( !Active() || decal == nullptr ) {
		return false;
	}
	if ( hit_obj != nullptr && hit_obj->As_DynamicPhysClass() != nullptr ) {
		return true;		// nothing on things that move (the old decals only went on what stands still, too)
	}
	if ( May_Move( hit_obj ) ) {
		return false;		// doors and lifts: the old decals, which stick to their mesh
	}
	std::string name = decal;
	for ( char & c : name ) {
		c = char( tolower( (unsigned char)c ) );
	}
	const auto has = [&]( const char * part ) { return name.find( part ) != std::string::npos; };
	const int pick = FreeRandom.Get_Int( 0, 6 );
	RhiTraceKind kind;
	float size = 1.0f, strength = 1.0f;
	if ( has( "brick" ) && !( surface_type == SURFACE_TYPE_ROCK && Is_Gravel( surface_type, tm.Get_Z_Vector() ) ) ) {
		kind = RhiTraceKind( int( RhiTraceKind::STONE ) + pick % 3 );
	} else if ( has( "metal" ) ) {
		kind = RhiTraceKind( int( RhiTraceKind::METAL ) + pick % 2 );
		size = 0.9f;
	} else if ( has( "wood" ) ) {
		kind = RhiTraceKind( int( RhiTraceKind::WOOD ) + pick % 2 );
	} else if ( has( "brick" ) || has( "dirt" ) || has( "mud" ) || has( "sand" ) || has( "snow" ) ) {
		kind = RhiTraceKind( int( RhiTraceKind::SOIL ) + pick % 2 );
		size = FreeRandom.Get_Float( 0.8f, 1.9f );		// shallow pits of about 3 to 10 cm
		strength = FreeRandom.Get_Float( 0.55f, 1.0f );
	} else if ( has( "scortch" ) ) {
		kind = RhiTraceKind::BURN;
		strength = 0.9f;
	} else {
		return false;		// glass, tiberium: the old pictures are right
	}
	const float half = std::min( std::max( radius * size, 0.05f ), 0.45f );
	// Bullets differ in size and turn (tm is turned at random already).
	const bool soil = kind == RhiTraceKind::SOIL || kind == RhiTraceKind::SOIL_2;
	Add_Square( kind, Ground_Of( surface_type ), tm.Get_Translation(), tm.Get_Z_Vector(), tm.Get_Y_Vector(), half * FreeRandom.Get_Float( 0.85f, 1.15f ), 0.06f, strength,
		soil ? SOIL_LIFE : HOLE_LIFE, FreeRandom.Get_Int( 0, 2 ) == 1 );
	return true;
}

bool Traces::Scorch( const Matrix3D & tm, const char * decal, float radius )
{
	if ( !Active() || decal == nullptr || COMBAT_SCENE == nullptr || strstr( decal, "tib" ) != nullptr || strstr( decal, "TIB" ) != nullptr ) {
		return false;
	}
	radius = std::min( std::max( radius, 0.3f ), 9.0f );
	// The blast went along -z: the surface it hit, and how that lies.
	Vector3 normal = tm.Get_Z_Vector(), point = tm.Get_Translation();
	CastResultStruct result;
	PhysClass * hit = nullptr;
	const float reach = 0.4f + radius * 0.25f;
	if ( !Cast( point + normal * 0.3f, point - normal * reach, result, point, &hit ) ) {
		return true;		// in the air
	}
	if ( May_Move( hit ) ) {
		return false;
	}
	// On uneven ground the middle of a few places around it.
	Vector3 side = tm.Get_X_Vector(), up = tm.Get_Y_Vector(), sum = result.Normal;
	for ( int i = 0; i < 4; ++i ) {
		const Vector3 to = ( i & 1 ? side : up ) * ( i & 2 ? -0.5f : 0.5f ) * radius;
		CastResultStruct around;
		Vector3 at;
		if ( Cast( point + to + normal * 0.5f, point + to - normal * ( 0.5f + radius * 0.3f ), around, at ) && Vector3::Dot_Product( around.Normal, result.Normal ) > 0.6f ) {
			sum += around.Normal;
		}
	}
	sum.Normalize();
	const float thickness = 0.25f + radius * 0.22f;
	if ( fabsf( sum.Z ) < 0.6f ) {
		// A wall: soot rises from the hit, chips of the wall around it.
		Vector3 rise = Vector3( 0, 0, 1 ) - sum * sum.Z;
		rise.Normalize();
		Vector3 across;
		Vector3::Cross_Product( rise, sum, &across );
		const float half = radius * FreeRandom.Get_Float( 0.85f, 1.1f );
		Add_Square( RhiTraceKind::SCORCH_2, RhiTraceGround::NEUTRAL, point + rise * ( half * 0.55f ), sum, rise, half, thickness, 1.0f, SCORCH_LIFE,
			FreeRandom.Get_Int( 0, 2 ) == 1, FreeRandom.Get_Float( 1.35f, 1.7f ) );
		for ( int i = 0; i < 5; ++i ) {
			const float angle = FreeRandom.Get_Float( 0.0f, 6.2831853f ), out = radius * FreeRandom.Get_Float( 0.12f, 0.45f );
			Add_Square( RhiTraceKind( int( RhiTraceKind::STONE ) + i % 3 ), RhiTraceGround::NEUTRAL, point + ( across * cosf( angle ) + rise * sinf( angle ) ) * out, sum,
				across * sinf( angle ) + rise * cosf( angle ), FreeRandom.Get_Float( 0.035f, 0.07f ), 0.08f, 0.85f, HOLE_LIFE );
		}
		return true;
	}
	// The ground: turned, stretched and mirrored at random, with a smaller second pattern and a burn off the middle.
	const float half = radius * 1.35f * FreeRandom.Get_Float( 0.85f, 1.15f );
	Add_Square( RhiTraceKind::SCORCH, RhiTraceGround::NEUTRAL, point, sum, up, half, thickness, 1.0f, SCORCH_LIFE, FreeRandom.Get_Int( 0, 2 ) == 1,
		FreeRandom.Get_Float( 0.8f, 1.3f ) );
	const float angle = FreeRandom.Get_Float( 0.0f, 6.2831853f );
	const Vector3 off = side * cosf( angle ) + up * sinf( angle );
	Add_Square( RhiTraceKind::SCORCH, RhiTraceGround::NEUTRAL, point + off * ( half * FreeRandom.Get_Float( 0.2f, 0.4f ) ), sum, side * cosf( angle * 2.0f ) + up * sinf( angle * 2.0f ),
		half * FreeRandom.Get_Float( 0.45f, 0.7f ), thickness, 0.65f, SCORCH_LIFE, FreeRandom.Get_Int( 0, 2 ) == 1, FreeRandom.Get_Float( 0.7f, 1.4f ) );
	Add_Square( RhiTraceKind::BURN, RhiTraceGround::NEUTRAL, point - off * ( half * FreeRandom.Get_Float( 0.1f, 0.3f ) ), sum, off, half * FreeRandom.Get_Float( 0.3f, 0.45f ),
		thickness, 0.8f, SCORCH_LIFE );
	return true;
}

void Traces::Footstep( SoldierGameObj * soldier, bool second_half )
{
	if ( !Active() || soldier == nullptr || COMBAT_SCENE == nullptr ) {
		return;
	}
	const Matrix3D & tm = soldier->Get_Transform();
	if ( Distance_To_Camera( tm.Get_Translation() ) > FOOT_DISTANCE ) {
		return;
	}
	// The foot that is down: from the skeleton, unless that gives the same one twice.
	if ( LastFoot.size() > 256 ) {
		LastFoot.clear();
	}
	const auto last = LastFoot.find( soldier );
	int foot = last != LastFoot.end() ? 1 - last->second : second_half ? 1 : 0;
	LastFoot[soldier] = foot;
	const float sideways = foot == 0 ? 0.11f : -0.11f;
	Vector3 forward = tm.Get_X_Vector();
	const Vector3 left = tm.Get_Y_Vector();
	Vector3 at = tm.Get_Translation() + left * sideways + forward * 0.1f;
	RenderObjClass * model = soldier->Peek_Model();
	const int bone = model != nullptr ? model->Get_Bone_Index( foot == 0 ? "C L FOOT" : "C R FOOT" ) : 0;
	if ( bone > 0 ) {
		const Vector3 b = model->Get_Bone_Transform( bone ).Get_Translation();
		const Vector3 d = b - tm.Get_Translation();
		if ( d.X * d.X + d.Y * d.Y < 0.7f * 0.7f && fabsf( d.Z ) < 1.0f ) {
			const float along = Vector3::Dot_Product( d, forward );
			at = tm.Get_Translation() + left * sideways + forward * ( along + 0.08f );
		}
	}
	CastResultStruct result;
	Vector3 ground;
	PhysClass * hit = nullptr;
	if ( !Cast( at + Vector3( 0, 0, 0.5f ), at - Vector3( 0, 0, 0.4f ), result, ground, &hit ) || May_Move( hit ) || result.Normal.Z < 0.6f ) {
		return;
	}
	const RhiTraceGround soft = Ground_Of( int( result.SurfaceType ) );
	if ( soft == RhiTraceGround::NEUTRAL ) {
		return;
	}
	// Toes a little out.
	forward += left * ( foot == 0 ? 0.12f : -0.12f );
	const float strength = soft == RhiTraceGround::MUD || soft == RhiTraceGround::SNOW ? 1.0f : soft == RhiTraceGround::GRASS ? 0.6f : 0.95f;
	Add_Square( RhiTraceKind::BOOT, soft, ground, result.Normal, forward, 0.18f, 0.07f, strength, FOOT_LIFE, foot == 1 );
	static const bool log = getenv( "OPENW3D_TRACE_TEST" ) != nullptr;
	if ( log ) {
		Say( "footprint %d at %.2f %.2f %.2f\n", foot, ground.X, ground.Y, ground.Z );
	}
}

void Traces::Vehicle_Moved( VehicleGameObj * vehicle )
{
	if ( !Active() || vehicle == nullptr || vehicle->Peek_Vehicle_Phys() == nullptr ) {
		return;
	}
	VehiclePhysClass * phys = vehicle->Peek_Vehicle_Phys();
	const bool tracked = phys->As_TrackedVehicleClass() != nullptr;
	if ( !tracked && phys->As_WheeledVehicleClass() == nullptr ) {
		return;
	}
	static unsigned calls = 0;
	if ( ++calls % 4096 == 0 ) {		// forget those that are gone
		for ( auto it = Vehicles.begin(); it != Vehicles.end(); ) {
			it = calls - it->second.Seen > 4096 ? Vehicles.erase( it ) : std::next( it );
		}
	}
	const Matrix3D & tm = vehicle->Get_Transform();
	const Vector3 position = tm.Get_Translation();
	VehicleTracks & tracks = Vehicles[vehicle];
	if ( ( position - tracks.Position ).Length2() > 100.0f ) {		// another vehicle at the same address (new level, bought again), or a teleport
		tracks = VehicleTracks();
	}
	if ( tracks.Seen == 0 ) {
		tracks.Position = position;
	}
	tracks.Seen = calls;
	if ( vehicle->Is_Stealthed() || Distance_To_Camera( position ) > TRACK_DISTANCE ) {
		for ( Strip & strip : tracks.Strips ) {
			strip.Stop();
		}
		tracks.Position = position;
		return;
	}
	if ( tracks.Width <= 0.0f ) {
		tracks.Width = Measure_Width( vehicle->Peek_Model(), tracked );
	}
	const Vector3 moved = position - tracks.Position;
	const float ahead = Vector3::Dot_Product( moved, tm.Get_X_Vector() );
	if ( moved.Length2() > 0.0025f ) {
		if ( fabsf( ahead ) > 0.02f ) {
			tracks.Forward = ahead < 0.0f ? -1.0f : 1.0f;
		}
		tracks.Position = position;
	}

	// On each side the wheel that rolls last, and the first one where it goes another way (in curves).
	SuspensionElementClass * chosen[4] = {};
	float place[4] = { 1e9f, -1e9f, 1e9f, -1e9f }, across[4] = {};
	for ( int i = 0; i < phys->Get_Wheel_Count(); ++i ) {
		SuspensionElementClass * wheel = phys->Peek_Wheel( i );
		if ( wheel == nullptr || wheel->Get_Flag( SuspensionElementClass::FAKE ) || !wheel->Get_Flag( SuspensionElementClass::INCONTACT ) ) {
			continue;
		}
		Vector3 local;
		Matrix3D::Inverse_Transform_Vector( tm, wheel->Get_Contact_Point(), &local );
		const float x = local.X * tracks.Forward;
		const int side = local.Y > 0.0f ? 0 : 2;
		if ( x < place[side] ) {
			place[side] = x;
			chosen[side] = wheel;
			across[side] = local.Y;
		}
		if ( x > place[side + 1] ) {
			place[side + 1] = x;
			chosen[side + 1] = wheel;
			across[side + 1] = local.Y;
		}
	}
	for ( int i = 0; i < 4; ++i ) {
		Strip & strip = tracks.Strips[i];
		SuspensionElementClass * wheel = chosen[i];
		if ( wheel == nullptr || ( ( i & 1 ) && wheel == chosen[i - 1] ) ) {
			strip.Stop();
			continue;
		}
		if ( i & 1 ) {
			const bool apart = fabsf( across[i] - across[i - 1] ) > tracks.Width * 1.5f;
			const bool steers = !tracked && fabsf( wheel->Get_Steering_Angle() ) > DEG_TO_RADF( 6.0f );
			if ( !apart && !steers ) {
				strip.Stop();
				continue;
			}
		}
		Vector3 normal = wheel->Get_Contact_Normal();
		const bool gravel = Is_Gravel( wheel->Get_Contact_Surface(), normal );
		const RhiTraceGround ground = gravel ? ( wheel->Get_Contact_Surface() == SURFACE_TYPE_ICE ? RhiTraceGround::SNOW : RhiTraceGround::DIRT ) : Ground_Of( wheel->Get_Contact_Surface() );
		const bool slides = wheel->Get_Slip_Factor() > 1.0f || TestSlide;
		if ( normal.Length2() < 0.5f || normal.Z < 0.4f ) {
			strip.Stop();
			continue;
		}
		normal.Normalize();
		if ( ground != RhiTraceGround::NEUTRAL ) {
			const float strength = ground == RhiTraceGround::MUD || ground == RhiTraceGround::SNOW ? 1.0f : gravel ? 0.6f : ground == RhiTraceGround::GRASS ? 0.8f : 0.9f;
			// One repeat of the pattern: 5 lugs, or 6 plates.
			strip.Move_To( wheel->Get_Contact_Point(), normal, tracks.Width * 1.15f, tracked ? 0.90f : 0.55f, tracked ? RhiTraceKind::TRACK : RhiTraceKind::TYRE, ground,
				( i & 1 ) ? strength * 0.75f : strength );
		} else if ( slides && wheel->Get_Contact_Surface() != SURFACE_TYPE_WATER ) {
			strip.Move_To( wheel->Get_Contact_Point(), normal, tracks.Width, 1.0f, RhiTraceKind::RUBBER, ground, tracked ? 0.4f : 0.7f );
		} else {
			strip.Stop();
		}
	}
}


/*
** OPENW3D_TRACE_TEST="<command>; <command> ...", for the capture harness:
**   survey                                        lists where which surfaces lie flat
**   star x y                                      the player stands there
**   hit x y z dx dy dz count spread               bullets, as the surface they hit says
**   hole decal x y z dx dy dz radius              one bullet hole with the given old decal's name
**   boom x y z dx dy dz radius                    a scorch mark
**   drive preset x y yaw metres_per_frame degrees_per_frame [1: wheels slide]
**   walk preset x y yaw metres                    a soldier walks there
*/
void Traces::Test_Step( void )
{
	static const char * const text = getenv( "OPENW3D_TRACE_TEST" );
	static int frame = 0;
	struct Driven { PhysicalGameObj * Object; float Yaw, Speed, Turn, Height; };
	static std::vector<Driven> driven;
	if ( text == nullptr || COMBAT_STAR == nullptr || COMBAT_SCENE == nullptr ) {
		return;
	}
	++frame;
	if ( frame == 10 || frame == 60 ) {
		std::string all( text );
		for ( size_t start = 0; start < all.size(); ) {
			const size_t end = std::min( all.find( ';', start ), all.size() );
			const std::string line = all.substr( start, end - start );
			start = end + 1;
			char word[32] = {}, name[96] = {};
			float v[8] = {};
			sscanf( line.c_str(), "%31s", word );
			const bool named = strcmp( word, "hole" ) == 0 || strcmp( word, "drive" ) == 0 || strcmp( word, "walk" ) == 0;
			if ( named ) {
				sscanf( line.c_str(), "%*s %95s %f %f %f %f %f %f %f %f", name, &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7] );
			} else {
				sscanf( line.c_str(), "%*s %f %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7] );
			}
			CastResultStruct result;
			Vector3 point( 0, 0, 0 );
			if ( strcmp( word, "survey" ) == 0 && frame == 10 ) {
				int found[SURFACE_TYPE_MAX] = {};
				for ( float x = -400.0f; x <= 400.0f; x += 8.0f ) {
					for ( float y = -400.0f; y <= 400.0f; y += 8.0f ) {
						result.Reset();
						if ( Cast( Vector3( x, y, 200.0f ), Vector3( x, y, -200.0f ), result, point ) && result.Normal.Z > 0.97f && ++found[result.SurfaceType] % 12 == 1 && found[result.SurfaceType] < 100 ) {
							Say( "survey %s %.0f %.0f %.1f\n", SURFACE_TYPE_STRINGS[result.SurfaceType], x, y, point.Z );
						}
					}
				}
				continue;
			}
			if ( strcmp( word, "star" ) == 0 || strcmp( word, "drive" ) == 0 || strcmp( word, "walk" ) == 0 ) {
				if ( frame != 10 || !Cast( Vector3( v[0], v[1], 60.0f ), Vector3( v[0], v[1], -100.0f ), result, point ) ) {
					continue;
				}
				Matrix3D tm( true );
				tm.Translate( point + Vector3( 0, 0, word[0] == 'd' ? 1.2f : 0.1f ) );
				tm.Rotate_Z( DEG_TO_RADF( v[2] ) );
				if ( word[0] == 's' ) {
					COMBAT_STAR->Set_Transform( tm );
					continue;
				}
				PhysicalGameObj * obj = ObjectLibraryManager::Create_Object( name );
				Say( "trace test: %s %s\n", name, obj != nullptr ? "made" : "not found" );
				if ( obj == nullptr ) {
					continue;
				}
				obj->Start_Observers();
				obj->Set_Transform( tm );
				if ( word[0] == 'd' ) {
					if ( obj->As_VehicleGameObj() != nullptr ) {
						obj->As_VehicleGameObj()->Enable_Engine( true );
					}
					TestSlide = TestSlide || v[5] > 0.5f;
					driven.push_back( { obj, DEG_TO_RADF( v[2] ), v[3], DEG_TO_RADF( v[4] ), 0.0f } );
				} else if ( obj->As_SoldierGameObj() != nullptr ) {
					obj->As_SoldierGameObj()->Innate_Disable();
					ActionParamsStruct params;
					params.Set_Basic( 0, 99.0f, 1 );
					params.Set_Movement( point + tm.Get_X_Vector() * v[3], 0.6f, 0.5f );
					obj->As_SoldierGameObj()->Get_Action()->Goto( params );
				}
				continue;
			}
			if ( frame != 60 ) {
				continue;
			}
			const Vector3 from( v[0], v[1], v[2] );
			const int count = strcmp( word, "hit" ) == 0 ? int( v[6] ) : 1;
			for ( int i = 0; i < count; ++i ) {
				Vector3 d( v[3], v[4], v[5] );
				d.Normalize();
				if ( strcmp( word, "hit" ) == 0 ) {
					d += Vector3( FreeRandom.Get_Float( -v[7], v[7] ), FreeRandom.Get_Float( -v[7], v[7] ), FreeRandom.Get_Float( -v[7], v[7] ) );
					d.Normalize();
				}
				PhysClass * hit = nullptr;
				result.Reset();
				if ( !Cast( from, from + d * 60.0f, result, point, &hit ) ) {
					Say( "trace test: %s hits nothing\n", word );
					continue;
				}
				Matrix3D tm;
				tm.Look_At( point, point - result.Normal, FreeRandom.Get_Float( 0, DEG_TO_RADF( 360 ) ) );
				if ( i == 0 ) {
					Say( "trace test: %s at %.2f %.2f %.2f normal %.2f %.2f %.2f on %s%s\n", word, point.X, point.Y, point.Z, result.Normal.X, result.Normal.Y, result.Normal.Z,
						SURFACE_TYPE_STRINGS[result.SurfaceType], May_Move( hit ) ? " (animated)" : "" );
				}
				if ( strcmp( word, "hit" ) == 0 ) {
					SurfaceEffectsManager::Apply_Effect( int( result.SurfaceType ), SurfaceEffectsManager::HITTER_TYPE_BULLET, tm, hit, nullptr );
				} else if ( strcmp( word, "hole" ) == 0 ) {
					Bullet_Hole( tm, name, v[6], hit, int( result.SurfaceType ) );
				} else if ( strcmp( word, "boom" ) == 0 ) {
					if ( !Scorch( tm, "scorch", v[6] ) ) {
						COMBAT_SCENE->Create_Decal( tm, "scortch01.tga", v[6] );
					}
				}
			}
		}
	}
	for ( Driven & d : driven ) {
		if ( d.Object->Peek_Physical_Object() != nullptr ) {
			d.Object->Peek_Physical_Object()->Force_Awake();
		}
		if ( frame < 45 ) {
			continue;
		}
		d.Yaw += d.Turn;
		Vector3 at = d.Object->Get_Transform().Get_Translation() + Vector3( cosf( d.Yaw ), sinf( d.Yaw ), 0.0f ) * d.Speed;
		CastResultStruct below;
		Vector3 ground;
		const bool there = Cast( at + Vector3( 0, 0, 2 ), at - Vector3( 0, 0, 3 ), below, ground );
		if ( there && d.Height == 0.0f ) {
			d.Height = std::min( std::max( at.Z - ground.Z, 0.2f ), 1.0f );		// it has settled (or still falls: then keep it near the ground)
		}
		if ( there ) {
			at.Z = ground.Z + d.Height;
		}
		Matrix3D tm( true );
		tm.Translate( at );
		tm.Rotate_Z( d.Yaw );
		d.Object->Set_Transform( tm );
		if ( frame % 30 == 0 ) {
			Say( "trace test: frame %d vehicle at %.2f %.2f %.2f on %s\n", frame, at.X, at.Y, at.Z, there ? SURFACE_TYPE_STRINGS[below.SurfaceType] : "nothing" );
			}
	}
}
