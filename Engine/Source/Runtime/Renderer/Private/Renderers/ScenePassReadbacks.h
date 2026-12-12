#pragma once

#include "RDG/RDGDefinitions.h"

namespace Durin
{
	class FRDGBuilder;
	struct FGBufferGraphOutput;
	struct FRDGTextureParameter;
	struct FSceneView;

	struct FPreDisplayInputs final
	{
		const FSceneView& View;
		FRDGTextureRef Depth;
		// Scene-linear color, or the base-pass visualization when selected.
		FRDGTextureRef SceneColor;
		// The actual input sampled by the final display pass.
		FRDGTextureRef DisplayInput;
		// Available only when this view produced the isolated lighting diagnostic.
		FRDGTextureRef IsolatedLighting;
	};

	// Owned by the qualification caller for the duration of synchronous graph authoring.
	struct FScenePassReadbacks final
	{
		std::function<void(FRDGBuilder&, const FGBufferGraphOutput&)> PostRenderBasePass;
		std::function<void(FRDGBuilder&, const FRDGTextureParameter&)> PostRenderDirectionalShadow;
		// Return the readback pass when it must precede display.
		std::function<FRDGPassHandle(FRDGBuilder&, const FPreDisplayInputs&)> PreDisplay;
	};
}
