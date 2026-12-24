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
 *                 Project Name : Combat																		  *
 *                                                                                             *
 *                     $Archive:: /Commando/Code/wwui/menubackdrop.cpp         $*
 *                                                                                             *
 *                       Author:: Patrick Smith                                                *
 *                                                                                             *
 *                     $Modtime:: 11/21/01 11:30a                                             $*
 *                                                                                             *
 *                    $Revision:: 8                                                           $*
 *                                                                                             *
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

#include "menubackdrop.h"
#include "stylemgr.h"
#include "render2d.h"
#include "dx8wrapper.h"
#include <algorithm>
#include "scene.h"
#include "camera.h"
#include "ww3d.h"
#include "assetmgr.h"
#include "render2d.h"
#include "dx8wrapper.h"
#include <algorithm>
#include "light.h"
#include "hanim.h"


////////////////////////////////////////////////////////////////
//
//	MenuBackDropClass
//
////////////////////////////////////////////////////////////////
MenuBackDropClass::MenuBackDropClass (void)	:
	Scene (nullptr),
	Camera (nullptr),
	Model (nullptr),
	Anim (nullptr),
	ClearScreen (true)
{
	//
	//	Create a scene to use for the background
	//
	Scene = new SimpleSceneClass;
	Scene->Set_Ambient_Light (Vector3(1, 1, 1));

	//
	// Create a single scene light
	//
	LightClass *light = new LightClass;
	if (light != nullptr) {

		//
		// Configure the light
		//
		light->Set_Position (Vector3 (0, 0, 15000.0F));
		light->Set_Intensity (1.0F);
		light->Set_Force_Visible(true);
		light->Set_Flag (LightClass::NEAR_ATTENUATION, false);
		light->Set_Far_Attenuation_Range (1000000, 1000000);
		light->Set_Ambient(Vector3 (0,0,0));
		light->Set_Diffuse (Vector3 (1.0F, 1.0F, 1.0F));
		light->Set_Specular (Vector3 (1.0F, 1.0F, 1.0F));

		//
		// Add this light to the scene
		//
		Scene->Add_Render_Object (light);
		REF_PTR_RELEASE(light);
	}

	//
	//	Create a camera to use in background-scene
	//
	Camera = new CameraClass();
	Camera->Set_Position (Vector3 (0, 0, 800));

	//
	//	Configure the view plane
	//
	Update_View_Plane ();

	//
	//	Set the clip planes
	//
	Camera->Set_Clip_Planes (5.0F, 12000.0F);
	return ;
}


////////////////////////////////////////////////////////////////
//
//	~MenuBackDropClass
//
////////////////////////////////////////////////////////////////
MenuBackDropClass::~MenuBackDropClass (void)
{
	Remove_Model();
	REF_PTR_RELEASE (Camera);
	REF_PTR_RELEASE (Scene);
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Update_View_Plane (OpenW3D)
//
//	The backdrop art was made for 4:3. Its original frustum covers the
//	centred 4:3 area the dialogs are laid out in, so art and controls line
//	up; the rest of the screen shows what lies beside it.
//
////////////////////////////////////////////////////////////////
void
MenuBackDropClass::Update_View_Plane (void)
{
	const RectClass &screen	= Render2DClass::Get_Screen_Resolution ();
	const RectClass area		= StyleMgrClass::Get_Menu_Rect ();
	const float hfov = DEG_TO_RAD(45.0F);
	const float vfov = 0.75F * hfov;
	if (area.Width () <= 0.0F || area.Height () <= 0.0F) {
		Camera->Set_View_Plane (hfov, vfov);
		return ;
	}
	const float half_width	= WWMath::Tan (hfov * 0.5F) * (screen.Width () / area.Width ());
	const float half_height	= WWMath::Tan (vfov * 0.5F) * (screen.Height () / area.Height ());
	Camera->Set_View_Plane (Vector2 (-half_width, -half_height), Vector2 (half_width, half_height));
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Render
//
////////////////////////////////////////////////////////////////
void
MenuBackDropClass::Render (void)
{
	const bool sides = Render_Sides ();
	Update_View_Plane ();

	//
	//	Simple render the scene
	//
	WW3D::Render (Scene, Camera, ClearScreen && !sides, ClearScreen && !sides);
	if (sides && Model != nullptr) {
		Model->Set_Hidden (false);
	}
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Render_Sides (OpenW3D)
//
//	The art ends at the edges of the 4:3 area. On a wider (or taller)
//	screen the rest shows the same art mirrored at that edge, getting
//	darker outwards, so it goes on without a seam and nothing is stretched.
//
//	Returns true if it drew the art (the mirrored parts and the middle),
//	which is then hidden for the pass that draws everything else.
//
////////////////////////////////////////////////////////////////
bool
MenuBackDropClass::Render_Sides (void)
{
	const RectClass &screen	= Render2DClass::Get_Screen_Resolution ();
	const RectClass area		= StyleMgrClass::Get_Menu_Rect ();
	if (Model == nullptr || !ClearScreen || Model->Is_Hidden () || area.Width () <= 0.0F || area.Height () <= 0.0F ||
		(screen.Width () - area.Width () < 2.0F && screen.Height () - area.Height () < 2.0F))
	{
		return false;
	}

	const float half_width	= WWMath::Tan (DEG_TO_RAD(45.0F) * 0.5F);
	const float half_height	= WWMath::Tan (DEG_TO_RAD(45.0F) * 0.75F * 0.5F);

	//
	//	Only the art itself; the light of the scene has to stay
	//
	DynamicVectorClass<RenderObjClass *> hidden;
	SceneIterator *it = Scene->Create_Iterator ();
	for (it->First (); !it->Is_Done (); it->Next ()) {
		RenderObjClass *object = it->Current_Item ();
		if (object != Model && object->Class_ID () != RenderObjClass::CLASSID_LIGHT && !object->Is_Hidden ()) {
			object->Set_Hidden (true);
			hidden.Add (object);
		}
	}
	Scene->Destroy_Iterator (it);

	//
	//	The plain menu art goes on; pictures with something on them (help, loading) fade out sooner
	//
	const bool plain = ::strnicmp (Model->Get_Name (), "IF_BACK", 7) == 0;
	const unsigned int near_shade = RGBA_TO_INT32 (0, 0, 0, plain ? 90 : 165);
	const unsigned int far_shade = RGBA_TO_INT32 (0, 0, 0, plain ? 215 : 250);

	Render2DClass shade;
	shade.Set_Coordinate_Range (screen);
	shade.Enable_Texturing (false);
	shade.Get_Shader ()->Set_Depth_Compare (ShaderClass::PASS_ALWAYS);

	ShaderClass::Invert_Backface_Culling (true);
	bool clear = true;
	for (int side = 0; side < 4; side ++) {
		RectClass rect = area;
		Vector2 view_min (-half_width, -half_height);
		Vector2 view_max (half_width, half_height);
		const float wide = std::min ((side == 0 ? area.Left - screen.Left : screen.Right - area.Right) / area.Width (), 1.0F) * 2.0F * half_width;
		const float high = std::min ((side == 2 ? area.Top - screen.Top : screen.Bottom - area.Bottom) / area.Height (), 1.0F) * 2.0F * half_height;
		if (side < 2 ? wide <= 0.0F : high <= 0.0F) {
			continue;
		}
		if (side == 0) {
			rect.Right	= area.Left;
			rect.Left	= area.Left - area.Width () * wide / (2.0F * half_width);
			view_min.X	= -half_width + wide;
			view_max.X	= -half_width;
			shade.Add_Quad_HGradient (rect, far_shade, near_shade);
		} else if (side == 1) {
			rect.Left	= area.Right;
			rect.Right	= area.Right + area.Width () * wide / (2.0F * half_width);
			view_min.X	= half_width;
			view_max.X	= half_width - wide;
			shade.Add_Quad_HGradient (rect, near_shade, far_shade);
		} else if (side == 2) {
			rect.Bottom	= area.Top;
			rect.Top		= area.Top - area.Height () * high / (2.0F * half_height);
			view_max.Y	= half_height - high;
			view_min.Y	= half_height;
			shade.Add_Quad_VGradient (rect, far_shade, near_shade);
		} else {
			rect.Top		= area.Bottom;
			rect.Bottom	= area.Bottom + area.Height () * high / (2.0F * half_height);
			view_max.Y	= -half_height;
			view_min.Y	= -half_height + high;
			shade.Add_Quad_VGradient (rect, near_shade, far_shade);
		}
		Render_Part (rect, view_min, view_max, clear);
		clear = false;
	}
	ShaderClass::Invert_Backface_Culling (false);

	Camera->Set_Viewport (Vector2 (0, 0), Vector2 (1, 1));
	Camera->Apply ();
	shade.Render ();

	Render_Part (area, Vector2 (-half_width, -half_height), Vector2 (half_width, half_height), false);
	Camera->Set_Viewport (Vector2 (0, 0), Vector2 (1, 1));

	for (int index = 0; index < hidden.Count (); index ++) {
		hidden[index]->Set_Hidden (false);
	}
	Model->Set_Hidden (true);
	return true;
}


////////////////////////////////////////////////////////////////
//
//	Render_Part (OpenW3D)
//
////////////////////////////////////////////////////////////////
void
MenuBackDropClass::Render_Part (const RectClass &rect, const Vector2 &view_min, const Vector2 &view_max, bool clear)
{
	const RectClass &screen = Render2DClass::Get_Screen_Resolution ();
	Camera->Set_Viewport (Vector2 (0, 0), Vector2 (1, 1));
	if (clear) {
		Camera->Apply ();
		DX8Wrapper::Clear (true, true, Vector3 (0, 0, 0));
	}
	Camera->Set_View_Plane (view_min, view_max);
	Camera->Set_Viewport (Vector2 ((rect.Left + 0.01F) / screen.Width (), (rect.Top + 0.01F) / screen.Height ()),
		Vector2 ((rect.Right + 0.02F) / screen.Width (), (rect.Bottom + 0.02F) / screen.Height ()));
	WW3D::Render (Scene, Camera, false, false);
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Set_Model
//
////////////////////////////////////////////////////////////////
void
MenuBackDropClass::Set_Model (const char *name)
{
	//	Get rid of the old model.
	Remove_Model();

	//
	//	Load the new model
	//
	Model = WW3DAssetManager::Get_Instance ()->Create_Render_Obj (name);
	if (Model != nullptr) {

		//
		//	Check to see if this model has a camera bone
		//
		int camera_bone_index = Model->Get_Bone_Index ("CAMERA");
		if (camera_bone_index > 0) {

			//
			// Convert the bone's transform into a camera transform
			//
			const Matrix3D &tm = Model->Get_Bone_Transform (camera_bone_index);
			Matrix3D cam_tm (Vector3 (0, -1, 0), Vector3 (0, 0, 1), Vector3 (-1, 0, 0), Vector3 (0, 0, 0));
			Matrix3D new_tm = tm * cam_tm;

			//
			//	Set the camera's new transform
			//
			Camera->Set_Transform (new_tm);
		}

		//
		//	Add the model to the scene
		//
		Scene->Add_Render_Object (Model);
	}

	//
	//	Update the animation
	//
	Play_Animation ();
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Remove_Model
//
////////////////////////////////////////////////////////////////
void
MenuBackDropClass::Remove_Model (void)
{
	if (Model != nullptr) {
		Model->Remove();
	}
	REF_PTR_RELEASE (Model);
	REF_PTR_RELEASE (Anim);
}


////////////////////////////////////////////////////////////////
//
//	Set_Animation
//
////////////////////////////////////////////////////////////////
void
MenuBackDropClass::Set_Animation (const char *anim_name)
{
	REF_PTR_RELEASE (Anim);
	AnimationName = anim_name;
	Play_Animation ();
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Set_Animation_Percentage
//
////////////////////////////////////////////////////////////////
void
MenuBackDropClass::Set_Animation_Percentage (float percent)
{
	if ( Model != nullptr && Anim != nullptr ) {
		float frame = (float)(Anim->Get_Num_Frames()-1) * WWMath::Clamp( percent, 0, 1 );
		Model->Set_Animation (Anim, frame, RenderObjClass::ANIM_MODE_MANUAL);
	}
	return ;
}


////////////////////////////////////////////////////////////////
//
//	Play_Animation
//
////////////////////////////////////////////////////////////////
void
MenuBackDropClass::Play_Animation (void)
{
	if (Model == nullptr) {
		return ;
	}

	if (AnimationName.Get_Length () > 0) {

		//
		//	Play the animation on the background (if necessary)
		//
		REF_PTR_RELEASE (Anim);
		Anim = WW3DAssetManager::Get_Instance ()->Get_HAnim (AnimationName);
		if (Anim != nullptr) {
			Model->Set_Animation (Anim, 0, RenderObjClass::ANIM_MODE_LOOP);
		}

	} else {

		//
		//	Stop the animation
		//
		REF_PTR_RELEASE (Anim);
		Model->Set_Animation (nullptr);
	}

	return ;
}
