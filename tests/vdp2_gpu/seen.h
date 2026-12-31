/**
 *    Name:         seen.h
 *    Description:  Put in front of a vdp2_* test built again for the GPU (#383): tells seen.cpp which VDP1 the scene's sprites
 *                  come from. The test itself doesn't change.
 *    Version:      0.1.0
 *    Created:      31-12-2026
 *    Modified:     31-12-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include "vdp1/vdp1.h"

#include <memory>

namespace seen
{
	// The VDP1 whose bank the next renders show; null, none.
	void sprites(saturn::Vdp1* vdp1);
}

// The scenes call it on their `vdp1`, a unique_ptr empty in a scene with no sprite: `if(vdp1) vdp1->publish...();`
// becomes that and a statement of its own, which says "none" too.
#define publishSpriteWindow() publishSpriteWindow(); ::seen::sprites(vdp1.get())
