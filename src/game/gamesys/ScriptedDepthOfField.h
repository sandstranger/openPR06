// Copyright (C) 2026 DarkMatter Productions
//
// Map-scripted depth of field for openPR06.
//
// Map scripts drive the renderer's thin-lens depth of field for cinematics:
//
//   sys.setDepthOfField( float focusDistance, float fStop, float blendTime );
//   sys.setDepthOfFieldFocus( entity focus, float fStop, float blendTime );
//   sys.setDepthOfFieldLens( float focalLength, float focusRange, float maxBlur );
//   sys.clearDepthOfField( float blendTime );
//
// The script compiler declares these events lazily on first call
// (idCompiler::DeclareImplicitEvent), keeping stock Prey script checksums
// and savegames untouched. State lives on worldspawn's spawnArgs so saves
// preserve active DoF shots without altering the save format.

#ifndef __GAME_SCRIPTED_DEPTH_OF_FIELD_H__
#define __GAME_SCRIPTED_DEPTH_OF_FIELD_H__

namespace ScriptedDepthOfField {
	void						Set( float focusDistance, const char *focusEntity, float fStop, float blendSeconds );
	void						SetLens( float focalLength, float focusRange, float maxBlur );
	void						Clear( float blendSeconds );
	renderViewDepthOfField_t	Evaluate( const idVec3 &viewOrigin, const idMat3 &viewAxis );
}

#endif /* !__GAME_SCRIPTED_DEPTH_OF_FIELD_H__ */
