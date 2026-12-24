#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RendererAPI.h"
#include "Shader/MaterialShader.h"

namespace Durin::RendererPrivate
{
	// A command or recording cache borrows from its pass or a scene-owned draw.
	// Never retain this ID past recording or use the address as a persistent key.
	using FGraphicsMinimalPipelineStateId = const FGraphicsMinimalPipelineState*;
	static_assert(sizeof(FGraphicsMinimalPipelineStateId) == sizeof(void*) && std::is_trivially_copyable_v<FGraphicsMinimalPipelineStateId>);

	// One setup writer. Node addresses survive rehash. No erasure before pass destruction.
	using FGraphicsMinimalPipelineStateSet = std::unordered_multimap<size_t, const FGraphicsMinimalPipelineState>;
	auto GetMinimalPipelineStateHash(const FMinimalPipelineResources& State) -> size_t;
	auto MatchesPipelineState(FGraphicsMinimalPipelineStateId A, FGraphicsMinimalPipelineStateId B) -> bool;

	// Retained material selection is independent of the native draw state.
	struct FMeshDrawSelection
	{
		FXxHash64 FactoryKey, LayoutKey;
		uint32 VertexFactoryPass = 0;
		EMeshPipelinePass Pass = EMeshPipelinePass::Forward;
		auto operator==(const FMeshDrawSelection&) const -> bool = default;
	};
	// Persistent publication and detached owners keep a strong reference. The index is weak.
	using FGraphicsMinimalPipelineStateRef = std::shared_ptr<const FGraphicsMinimalPipelineState>;
	struct FMeshDrawPipelineKey
	{
		FGraphicsMinimalPipelineStateRef State;
		FMeshDrawSelection Selection;
		auto operator==(const FMeshDrawPipelineKey&) const -> bool = default;
	};
	[[nodiscard]] RENDERER_API auto AcquirePersistentPipelineState(const FGraphicsMinimalPipelineStateInitializer& State)
		-> FGraphicsMinimalPipelineStateRef;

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
