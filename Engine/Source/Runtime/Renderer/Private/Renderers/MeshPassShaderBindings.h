#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RendererAPI.h"
#include "Shader/MaterialShader.h"

namespace Durin::RendererPrivate
{
	class FMeshVertexShaderBinding;
	class FCompiledSurfaceBindingLayout;
	using FGraphicsMinimalPipelineStateId = std::shared_ptr<const FGraphicsMinimalPipelineStateInitializer>;

	// Binding data belongs to the selected material, even when the PSO is shared.
	struct FMeshMaterialShaderBindings
	{
		FMaterialShaders MaterialShaders;
		std::shared_ptr<const FMeshVertexShaderBinding> VertexShader;
		const FCompiledSurfaceBindingLayout* FragmentLayout = nullptr;
	};
	struct FMeshPassShaders : FMeshMaterialShaderBindings
	{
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
	auto GetPipelineStateId(FGraphicsMinimalPipelineStateInitializer State) -> FGraphicsMinimalPipelineStateId;

	// Preparation data for material binding and retained static mesh selection.
	struct FMeshPassShaderBindings final : FMeshMaterialShaderBindings
	{
		FMeshPassShaderBindings() = default;
		FMeshPassShaderBindings(const FMeshMaterialShaderBindings& Material, FMeshDrawPipelineKey InKey)
			: FMeshMaterialShaderBindings(Material), Key(std::move(InKey)) {}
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
