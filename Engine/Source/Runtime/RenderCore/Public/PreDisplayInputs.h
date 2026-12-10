#pragma once

#include "RDG/RDGDefinitions.h"

namespace Durin
{
	struct FPreDisplayInputs final
	{
		// Scene-linear color, or the base-pass visualization when selected.
		FRDGTextureRef SceneColor;
		// The actual input sampled by the final display pass.
		FRDGTextureRef DisplayInput;
		// Available only when this view produced the isolated lighting diagnostic.
		FRDGTextureRef IsolatedLighting;
	};
}
