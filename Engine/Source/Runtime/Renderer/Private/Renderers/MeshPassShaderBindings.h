#pragma once

#include "CoreMinimal.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Shader/MaterialShader.h"

namespace Durin::RendererPrivate
{
	// Retained material selection is independent of the native draw state.
	struct FMeshDrawSelection
	{
		FXxHash64 FactoryKey, LayoutKey;
		uint32 VertexFactoryPass = 0;
		EMeshPipelinePass Pass = EMeshPipelinePass::Forward;
		auto operator==(const FMeshDrawSelection&) const -> bool = default;
	};

	// Only the processor can pair a shader map's selected stages with a pass.
	// Raster state and attachments are resolved separately for each variant.
	class FMeshPassShaders
	{
	public:
		auto GetMaterialShaders() const -> const FMaterialShaders& { return MaterialShaders; }
		auto GetSelection() const -> const FMeshDrawSelection& { return Selection; }
	private:
		friend class FMeshPassProcessor;
		FMaterialShaders MaterialShaders;
		FMeshDrawSelection Selection;
		EMaterialBlendMode BlendMode{};
		EMaterialShadingModel ShadingModel{};
	};
}
