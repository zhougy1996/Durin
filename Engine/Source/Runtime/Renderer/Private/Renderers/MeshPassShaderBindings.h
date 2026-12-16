#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RendererAPI.h"
#include "Shader/MaterialShader.h"

namespace Durin::RendererPrivate
{
	using FGraphicsMinimalPipelineStateId = std::shared_ptr<const FGraphicsMinimalPipelineStateInitializer>;

	// A single setup writer interns immutable state for its own pass.
	using FGraphicsMinimalPipelineStateSet = std::unordered_multimap<size_t, FGraphicsMinimalPipelineStateId>;
	auto GetMinimalPipelineStateHash(const FGraphicsMinimalPipelineStateInitializer& State) -> size_t;
	auto MatchesPipelineState(const FGraphicsMinimalPipelineStateId& A, const FGraphicsMinimalPipelineStateId& B) -> bool;

	// Binding data belongs to the selected material, even when the PSO is shared.
	struct FMeshPassShaders
	{
		FMaterialShaders MaterialShaders;
		uint32 VertexFactoryPass = 0;
		FXxHash64 FactoryKey;
		FXxHash64 LayoutKey;
	};
	// Retained material selection is independent of the native draw state.
	struct FMeshDrawSelection
	{
		FXxHash64 FactoryKey, LayoutKey;
		uint32 VertexFactoryPass = 0;
		FStaticMeshCommandVariant Variant;
		auto operator==(const FMeshDrawSelection&) const -> bool = default;
	};
	struct FMeshDrawPipelineKey
	{
		FGraphicsMinimalPipelineStateId PipelineId;
		FMeshDrawSelection Selection;
		auto operator==(const FMeshDrawPipelineKey&) const -> bool = default;
	};
	auto GetPersistentPipelineStateId(FGraphicsMinimalPipelineStateInitializer State) -> FGraphicsMinimalPipelineStateId;

	// Preparation data for material binding and retained static mesh selection.
	struct FMeshPassShaderBindings final
	{
		FMaterialShaders MaterialShaders;
		FMeshPassShaderBindings() = default;
		FMeshPassShaderBindings(const FMeshPassShaders& Shaders, FMeshDrawPipelineKey InKey)
			: MaterialShaders(Shaders.MaterialShaders), Key(std::move(InKey)) {}
		RENDERER_API explicit FMeshPassShaderBindings(FStaticMeshCommandVariant Variant,
			FGraphicsMinimalPipelineStateInitializer State = {}, const FMeshPassShaders& InShaders = {});
		auto GetState() const -> const FGraphicsMinimalPipelineStateInitializer& { return *Key.PipelineId; }
		explicit operator bool() const { return bool(Key.PipelineId); }
		auto GetPass() const -> EMeshPipelinePass { return Key.Selection.Variant.Pass; }

		auto GetPipelineId() const -> const FGraphicsMinimalPipelineStateId& { return Key.PipelineId; }
		auto GetDrawKey() const -> const FMeshDrawPipelineKey& { return Key; }
	private:
		FMeshDrawPipelineKey Key;
	};
}
