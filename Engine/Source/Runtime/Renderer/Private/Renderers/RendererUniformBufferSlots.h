#pragma once

#include "Shader/StaticUniformBufferSlots.h"

namespace Durin
{
	inline constexpr FStaticUniformBufferSlotRegistry RendererUniformSlots{
		{"View", 0},
		{"Scene", 1},
		{"BasePass", 2},
		{"SingleLayerWater", 3},
		{"HitProxy", 4},
	};
}
