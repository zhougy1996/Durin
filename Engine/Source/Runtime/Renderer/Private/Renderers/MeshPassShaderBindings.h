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
		FShaderRHIRef FragmentShader;
		uint32 VertexFactoryPass = 0;
		FXxHash64 FactoryKey;
		FXxHash64 LayoutKey;
	};
	// Retained material selection is independent of the native draw state.
	struct FMeshDrawSelection
	{
		FXxHash64 FactoryKey, LayoutKey;
		uint32 VertexFactoryPass = 0;
		EMeshPipelinePass Pass = EMeshPipelinePass::Forward;
		uint8 NumColorRenderTargets = 0;
		auto GetStaticVariant(const FGraphicsMinimalPipelineStateInitializer& State) const -> FStaticMeshCommandVariant
		{
			return {Pass, State.DepthStencilState->GetInitializer().CompareOp, NumColorRenderTargets};
		}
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
		RENDERER_API explicit FMeshPassShaderBindings(EMeshPipelinePass Pass,
			FGraphicsMinimalPipelineStateInitializer State = {}, const FMeshPassShaders& InShaders = {},
			uint8 NumColorRenderTargets = 0);
		auto GetState() const -> const FGraphicsMinimalPipelineStateInitializer& { return *Key.PipelineId; }
		explicit operator bool() const { return bool(Key.PipelineId); }
		auto GetPassKey() const -> FMeshPassKey { return {Key.Selection.Pass}; }
		auto GetStaticVariant() const -> FStaticMeshCommandVariant
		{
			return Key.Selection.GetStaticVariant(GetState());
		}
		auto GetPipelineId() const -> const FGraphicsMinimalPipelineStateId& { return Key.PipelineId; }
		auto GetDrawKey() const -> const FMeshDrawPipelineKey& { return Key; }
		// Different mesh tiles can publish distinct declarations with the same layout.
		auto MatchesVertexDeclaration(FRHIVertexDeclaration* Declaration) const -> bool
		{
			const auto& Cached = GetState().VertexDeclaration;
			return Declaration && Cached && (Cached == Declaration || Cached->GetElements() == Declaration->GetElements());
		}
	private:
		FMeshDrawPipelineKey Key;
	};
}
