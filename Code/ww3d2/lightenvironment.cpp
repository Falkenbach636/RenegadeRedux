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

/***********************************************************************************************
 ***              C O N F I D E N T I A L  ---  W E S T W O O D  S T U D I O S               ***
 ***********************************************************************************************
 *                                                                                             *
 *                 Project Name : WWPhys                                                       *
 *                                                                                             *
 *                     $Archive:: /Commando/Code/ww3d2/lightenvironment.cpp                   $*
 *                                                                                             *
 *              Original Author:: Greg Hjelstrom                                               *
 *                                                                                             *
 *                      $Author:: Greg_h                                                      $*
 *                                                                                             *
 *                     $Modtime:: 3/01/02 3:43p                                               $*
 *                                                                                             *
 *                    $Revision:: 4                                                           $*
 *                                                                                             *
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */


#include "lightenvironment.h"
#include "matrix3d.h"
#include "camera.h"
#include "light.h"
#include "rhi/rhi.h"


/*
** Constants
*/
const float DIFFUSE_TO_AMBIENT_FRACTION = 1.0f;


/*
** Static variables
*/
// TODO These should be float and have initial value, but didn't have types assigned leading to them being int 0 in original game.
// static int _LightingLODCutoff;
// static int _LightingLODCutoff2;
static float _LightingLODCutoff			= 0.5f;
static float _LightingLODCutoff2			= 0.5f * 0.5f;


/************************************************************************************************
**
** LightEnvironmentClass::InputLightStruct Implementation
**
************************************************************************************************/

void LightEnvironmentClass::InputLightStruct::Init
(
	const LightClass & light,
	const Vector3 & object_center
)
{
	switch(light.Get_Type())
	{
	case LightClass::POINT:
	case LightClass::SPOT:
		Init_From_Point_Or_Spot_Light(light,object_center);
		break;
	case LightClass::DIRECTIONAL:
		Init_From_Directional_Light(light,object_center);
		break;
	};
}

void LightEnvironmentClass::InputLightStruct::Init_From_Point_Or_Spot_Light
(
	const LightClass & light,
	const Vector3 & object_center
)
{
	/*
	** Compute the direction vector and the distance to the light
	*/
	Direction = light.Get_Position() - object_center;
	float dist = Direction.Length();
	if (dist > 0.0f) {
		Direction /= dist;
	}

	/*
	** Compute the attenuation factor
	*/
	float atten_start,atten_end;
	light.Get_Far_Attenuation_Range(atten_start,atten_end);

	float atten = 1.0f - (dist - atten_start) / (atten_end - atten_start);
	atten = WWMath::Clamp(atten,0.0f,1.0f);

	SourceType = RhiLightSource::POINT;
	SourcePosition = light.Get_Position();
	light.Get_Diffuse(&SourceDiffuse);
	SourceAttenStart = atten_start;
	SourceAttenEnd = atten_end;
	SourceSpotDirection.Set(0,0,0);
	SourceSpotCos = -1.0f;

	if (light.Get_Type() == LightClass::SPOT) {

		Vector3 spot_dir;
		light.Get_Spot_Direction(spot_dir);
		Matrix3D::Rotate_Vector(light.Get_Transform(),spot_dir,&spot_dir);
		SourceType = RhiLightSource::SPOT;
		SourceSpotDirection = spot_dir;
		SourceSpotCos = light.Get_Spot_Angle_Cos();

		float spot_angle_cos = light.Get_Spot_Angle_Cos();
		atten *= (Vector3::Dot_Product(-spot_dir,Direction) - spot_angle_cos) / (1.0f - spot_angle_cos);
		atten = WWMath::Clamp(atten,0.0f,1.0f);
	}

	/*
	** Compute the ambient and diffuse values.  Rejecting the diffuse
	** component and folding it into the ambient component if it is below
	** the LOD cutoff
	*/
	light.Get_Ambient(&Ambient);
	light.Get_Diffuse(&Diffuse);

	if (Diffuse.Length2() > _LightingLODCutoff2) {

		DiffuseRejected = false;
		Ambient *= atten;
		Diffuse *= atten;

	} else {

		DiffuseRejected = true;
		Ambient *= atten;
		Ambient += atten * DIFFUSE_TO_AMBIENT_FRACTION * Diffuse;
		Diffuse.Set(0,0,0);

	}
}


void LightEnvironmentClass::InputLightStruct::Init_From_Directional_Light
(
	const LightClass & light,
	const Vector3 & /*object_center*/
)
{
	Direction = -light.Get_Transform().Get_Z_Vector();
	SourceType = RhiLightSource::NONE;

	DiffuseRejected = false;
	light.Get_Ambient(&Ambient);
	light.Get_Diffuse(&Diffuse);
}


void LightEnvironmentClass::Get_Light_Source(int i, RhiLightSource &source) const
{
	const InputLightStruct &light = InputLights[i];
	source.type = light.SourceType;
	if (light.SourceType == RhiLightSource::NONE) {
		return;
	}
	for (int k = 0; k < 3; ++k) {
		source.position[k] = light.SourcePosition[k];
		source.diffuse[k] = light.SourceDiffuse[k];
		source.spot_direction[k] = light.SourceSpotDirection[k];
	}
	source.atten_start = light.SourceAttenStart;
	source.atten_end = light.SourceAttenEnd;
	source.spot_cos = light.SourceSpotCos;
}


bool LightEnvironmentClass::Describe_Light(const LightClass & light, RhiLightSource &source)
{
	if (light.Get_Type() == LightClass::DIRECTIONAL) {
		return false;
	}
	float atten_start, atten_end;
	light.Get_Far_Attenuation_Range(atten_start, atten_end);
	if (!(atten_end > atten_start) || atten_end > 500.0f) {
		return false;
	}
	Vector3 position = light.Get_Position();
	Vector3 diffuse;
	light.Get_Diffuse(&diffuse);
	source.type = RhiLightSource::POINT;
	for (int k = 0; k < 3; ++k) {
		source.position[k] = position[k];
		source.diffuse[k] = diffuse[k];
		source.spot_direction[k] = 0.0f;
	}
	source.atten_start = atten_start;
	source.atten_end = atten_end;
	source.spot_cos = -1.0f;
	if (light.Get_Type() == LightClass::SPOT) {
		Vector3 spot_dir;
		light.Get_Spot_Direction(spot_dir);
		Matrix3D::Rotate_Vector(light.Get_Transform(), spot_dir, &spot_dir);
		source.type = RhiLightSource::SPOT;
		for (int k = 0; k < 3; ++k) {
			source.spot_direction[k] = spot_dir[k];
		}
		source.spot_cos = light.Get_Spot_Angle_Cos();
	}
	return true;
}


float LightEnvironmentClass::InputLightStruct::Contribution(void)
{
	return Diffuse.Length2();
}


/************************************************************************************************
**
** LightEnvironmentClass::OutputLightStruct Implementation
**
************************************************************************************************/

void LightEnvironmentClass::OutputLightStruct::Init
(
	const InputLightStruct & input,
	const Matrix3D & camera_tm
)
{
	Diffuse = input.Diffuse;
	Matrix3D::Inverse_Rotate_Vector(camera_tm,input.Direction,&Direction);
}



/************************************************************************************************
**
** LightEnvironmentClass Implementation
**
************************************************************************************************/

LightEnvironmentClass::LightEnvironmentClass(void) :
	LightCount(0),
	ObjectCenter(0,0,0),
	OutputAmbient(0,0,0)
{
}


LightEnvironmentClass::~LightEnvironmentClass(void)
{
}


void LightEnvironmentClass::Reset(const Vector3 & object_center,const Vector3 & ambient)
{
	LightCount = 0;
	ObjectCenter = object_center;
	OutputAmbient = ambient;
}


void LightEnvironmentClass::Add_Light(const LightClass & light)
{
	/*
	** Compute the equivalent directional + ambient light
	*/
	InputLightStruct new_light;
	new_light.Init(light,ObjectCenter);

	/*
	** Add in the ambient component
	*/
	OutputAmbient += new_light.Ambient;

	/*
	** If not rejected, add the directional component to the active lights
	*/
	if (new_light.DiffuseRejected == false) {
		if (LightCount < MAX_LIGHTS) {
			InputLights[LightCount] = new_light;
			LightCount++;
		} else {
			for (int light_index=0; light_index<LightCount; light_index++) {
				if (new_light.Contribution() > InputLights[light_index].Contribution()) {
					InputLights[light_index] = new_light;
					light_index = MAX_LIGHTS;
				}
			}
		}
	}
}


void LightEnvironmentClass::Pre_Render_Update(const Matrix3D & camera_tm)
{
	/*
	** Transform each light into camera space
	** and add up the ambient effect of each light
	*/
	for (int light_index=0; light_index<LightCount; light_index++) {
		OutputLights[light_index].Init(InputLights[light_index],camera_tm);
	}

	OutputAmbient.X = WWMath::Clamp(OutputAmbient.X);
	OutputAmbient.Y = WWMath::Clamp(OutputAmbient.Y);
	OutputAmbient.Z = WWMath::Clamp(OutputAmbient.Z);
}

void LightEnvironmentClass::Set_Lighting_LOD_Cutoff(float inten)
{
	_LightingLODCutoff = inten;
	_LightingLODCutoff2 = _LightingLODCutoff * _LightingLODCutoff;
}

float LightEnvironmentClass::Get_Lighting_LOD_Cutoff(void)
{
	return _LightingLODCutoff;
}

