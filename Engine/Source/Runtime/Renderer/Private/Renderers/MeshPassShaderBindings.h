#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RendererAPI.h"
#include "Shader/MaterialShader.h"

namespace Durin::RendererPrivate
{
	using FGraphicsMinimalPipelineStateId = std::shared_ptr<const FGraphicsMinimalPipelineState>;

	// A single setup writer interns immutable state for its own pass.
	using FGraphicsMinimalPipelineStateSet = std::unordered_multimap<size_t, FGraphicsMinimalPipelineStateId>;
	auto GetMinimalPipelineStateHash(const FMinimalPipelineResources& State) -> size_t;
	auto MatchesPipelineState(const FGraphicsMinimalPipelineStateId& A, const FGraphicsMinimalPipelineStateId& B) -> bool;

	// Retained material selection is independent of the native draw state.
	struct FMeshDrawSelection
	{
		FXxHash64 FactoryKey, LayoutKey;
		uint32 VertexFactoryPass = 0;
		EMeshPipelinePass Pass = EMeshPipelinePass::Forward;
		auto operator==(const FMeshDrawSelection&) const -> bool = default;
	};
	struct FMeshDrawPipelineKey
	{
		FGraphicsMinimalPipelineStateId PipelineId;
		FMeshDrawSelection Selection;
		auto operator==(const FMeshDrawPipelineKey&) const -> bool = default;
	};
	RENDERER_API auto GetPersistentPipelineStateId(const FGraphicsMinimalPipelineStateInitializer& State) -> FGraphicsMinimalPipelineStateId;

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

	// Reusable across compatible destinations. Only the destination assigns an ID.
	struct FMeshPassShaderBindings final
	{
		FMeshPassShaderBindings() = default;
		auto GetMaterialShaders() const -> const FMaterialShaders& { return MaterialShaders; }
		auto GetSelection() const -> const FMeshDrawSelection& { return Selection; }
		auto GetInitializer() const -> const FGraphicsMinimalPipelineStateInitializer& { return Initializer; }
		explicit operator bool() const { return Initializer.IsBound(); }
	private:
		friend class FMeshPassProcessor;
		FMeshPassShaderBindings(const FMeshPassShaders& Shaders, FGraphicsMinimalPipelineStateInitializer&& Value)
			: MaterialShaders(Shaders.GetMaterialShaders()), Selection(Shaders.GetSelection()), Initializer(std::move(Value)) {}

		FMaterialShaders MaterialShaders;
		FMeshDrawSelection Selection;
		FGraphicsMinimalPipelineStateInitializer Initializer;
	};
}
