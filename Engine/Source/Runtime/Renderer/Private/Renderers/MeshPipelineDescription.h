#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialTypes.h"
#include "RendererAPI.h"
#include "RHIResources.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin::RendererPrivate
{
	// Shared draw inputs. Attachments and sample count come from the consuming pass.
	struct FMinimalPipelineResources
	{
		FShaderRHIRef VertexShader, FragmentShader;
		FVertexDeclarationRHIRef VertexDeclaration;
		std::shared_ptr<const FPipelineLayoutDesc> PipelineLayout;
		FGraphicsPipelineStateInitializer::EPrimitiveTopology PrimitiveTopology{};
		bool bEnableAlphaToCoverage = false;

		auto IsBound() const -> bool { return VertexShader && FragmentShader && VertexDeclaration && PipelineLayout; }
		auto MatchesResources(const FMinimalPipelineResources& Other) const -> bool;
	};

	// A lookup or deferred publication owns its inputs without acquiring RHI fixed states.
	struct FGraphicsMinimalPipelineStateInitializer : FMinimalPipelineResources
	{
		FRasterizerStateInitializerRHI Rasterizer;
		FDepthStencilStateInitializerRHI Depth;
		FBlendStateInitializerRHI ColorBlends{};
		auto FixedState() const { return std::tie(Rasterizer, Depth, ColorBlends); }
	};

	struct FGraphicsMinimalPipelineState : FMinimalPipelineResources
	{
		FRasterizerStateRHIRef RasterizerState;
		FDepthStencilStateRHIRef DepthStencilState;
		FBlendStateRHIRef BlendState;

		explicit FGraphicsMinimalPipelineState(const FGraphicsMinimalPipelineStateInitializer& Value);
		auto FixedState() const
		{
			return std::tie(RasterizerState->GetInitializer(), DepthStencilState->GetInitializer(), BlendState->GetInitializer());
		}
		auto Matches(const auto& Other) const -> bool
		{
			return MatchesResources(Other) && FixedState() == Other.FixedState();
		}
		RENDERER_API auto AsGraphicsPipelineStateInitializer() const -> FGraphicsPipelineStateInitializer;
	};

	struct FMeshPipelineState
	{
		FRasterizerStateInitializerRHI Rasterizer;
		FDepthStencilStateInitializerRHI Depth;
		FRHIColorBlendState ColorBlend;
	};

	struct FMeshPipelineRasterOptions
	{
		bool bWireframe = false;
		bool bReverseCulling = false;
		bool bOrientationChanging = false;

	};

	struct FMeshPSOPrecacheVariant
	{
		FMeshPipelineRasterOptions Raster;
		bool bRequired = false;
	};

	enum class EMeshPipelinePass : uint8
	{
		Forward,
		SortedTranslucency,
		ShadowDepth,
		GBuffer,
		HitProxy,
		SingleLayerWater,
		SingleLayerWaterDepth,
		Sky,
		HybridSky,
		Num,
	};
	inline constexpr size_t MeshPassSlotCount = static_cast<size_t>(EMeshPipelinePass::Num);

	inline constexpr auto MeshPassMask(EMeshPipelinePass Pass) -> uint64
	{
		static_assert(MeshPassSlotCount <= 64);
		return uint64{1} << static_cast<uint32>(Pass);
	}

	// Value-only pass description: no scene, visibility, shader map, native shader,
	// vertex buffers or command list is needed to collect it. Shader selection and
	// vertex declaration preparation remain with their respective owners.
	struct FMeshPipelineDescription
	{
		FRHIRenderTargetLayout RenderTargets;
		FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology = FGraphicsPipelineStateInitializer::EPrimitiveTopology::TriangleList;
		FRasterizerStateInitializerRHI Rasterizer;
		FDepthStencilStateInitializerRHI Depth;
		std::array<FRHIColorBlendState, MaxSimultaneousRenderTargets> ColorBlends{};
		auto FixedState() const { return std::tie(Rasterizer, Depth, ColorBlends); }
		auto operator==(const FMeshPipelineDescription&) const -> bool = default;

		RENDERER_API auto MakeMinimalInitializer(FRHIShader* Vertex, FRHIShader* Fragment,
			FRHIVertexDeclaration* Declaration, std::shared_ptr<const FPipelineLayoutDesc> Layout) const
			-> FGraphicsMinimalPipelineStateInitializer;

		// The returned initializer borrows shaders/declaration. The caller retains
		// those resources until the pipeline service has captured the request.
		RENDERER_API auto MakeInitializer(FRHIShader* Vertex, FRHIShader* Fragment,
			FRHIVertexDeclaration* Declaration, const FPipelineLayoutDesc& Layout) const
			-> FGraphicsPipelineStateInitializer;
	};

	RENDERER_API auto MakeMeshPipelineState(const FMaterialStaticProperties& Material,
		const FMeshPipelineRasterOptions& Options) -> FMeshPipelineState;
	// Normalizes dynamic shadow-bias magnitudes out of pipeline identity.
	RENDERER_API auto MakeShadowMeshPipelineState(const FMeshPipelineState& Source) -> FMeshPipelineState;
	RENDERER_API auto DescribeMeshPipeline(EMeshPipelinePass Pass, const FMeshPipelineState& State,
		FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
		EMaterialBlendMode BlendMode = EMaterialBlendMode::Opaque)
		-> FMeshPipelineDescription;
}
