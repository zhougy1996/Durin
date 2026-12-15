#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialTypes.h"
#include "RendererAPI.h"
#include "RHIResources.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin { struct FMaterialPlanningPassIdentity; }

namespace Durin::RendererPrivate
{
	struct FMeshPipelineDescription;
	// Shared draw state. Attachments and sample count come from the consuming pass.
	struct FGraphicsMinimalPipelineStateInitializer
	{
		FShaderRHIRef VertexShader, FragmentShader;
		FVertexDeclarationRHIRef VertexDeclaration;
		FRasterizerStateRHIRef RasterizerState = RHICreateRasterizerState();
		FDepthStencilStateRHIRef DepthStencilState = RHICreateDepthStencilState();
		FBlendStateRHIRef BlendState = RHICreateBlendState();
		std::shared_ptr<const FPipelineLayoutDesc> PipelineLayout;
		FGraphicsPipelineStateInitializer::EPrimitiveTopology PrimitiveTopology{};
		bool bEnableAlphaToCoverage = false;

		auto IsBound() const -> bool { return VertexShader && FragmentShader && VertexDeclaration && RasterizerState && DepthStencilState && BlendState && PipelineLayout; }
		RENDERER_API auto AsGraphicsPipelineStateInitializer() const -> FGraphicsPipelineStateInitializer;
		auto Matches(const FMeshPipelineDescription& Description) const -> bool;
		auto operator==(const FGraphicsMinimalPipelineStateInitializer& Other) const -> bool;
	};

	struct FMeshPipelineState
	{
		FRasterizerStateInitializerRHI Rasterizer;
		FDepthStencilStateInitializerRHI Depth;
		FRHIColorBlendState ColorBlend;
		bool bGBufferModelData = false;
	};

	struct FMeshPipelineRasterOptions
	{
		bool bWireframe = false;
		bool bReverseCulling = false;
		bool bOrientationChanging = false;
		bool bReversedZ = false;
	};

	struct FMeshPSOPrecacheVariant
	{
		FMeshPipelineRasterOptions Raster;
		bool bRequired = false;
		bool bGBufferModelData = false;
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

	// Only view choices that can coexist on the same published mesh need distinct slots.
	struct FStaticMeshCommandVariant
	{
		constexpr FStaticMeshCommandVariant(EMeshPipelinePass InPass = EMeshPipelinePass::Forward,
			bool bInReversedZ = false, bool bInModelData = false)
			: Pass(InPass)
			, bReversedZ(bInReversedZ && UsesViewDepth(InPass))
			, bGBufferModelData(bInModelData && InPass == EMeshPipelinePass::GBuffer) {}

		static constexpr auto UsesViewDepth(EMeshPipelinePass Pass) -> bool
		{
			return Pass != EMeshPipelinePass::ShadowDepth && Pass != EMeshPipelinePass::Sky
				&& Pass != EMeshPipelinePass::HybridSky && Pass != EMeshPipelinePass::SingleLayerWater;
		}
		constexpr auto Mask() const -> uint64
		{
			static_assert(MeshPassSlotCount * 4 <= 64);
			return uint64{1} << (static_cast<uint32>(Pass) * 4 + bReversedZ + 2 * bGBufferModelData);
		}
		auto operator==(const FStaticMeshCommandVariant&) const -> bool = default;

		EMeshPipelinePass Pass;
		bool bReversedZ;
		bool bGBufferModelData;
	};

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

	RENDERER_API auto MakeMeshPipelineState(const FMaterialPlanningPassIdentity& Material,
		const FMeshPipelineRasterOptions& Options) -> FMeshPipelineState;
	// Normalizes dynamic shadow-bias magnitudes out of pipeline identity.
	RENDERER_API auto MakeShadowMeshPipelineState(const FMeshPipelineState& Source) -> FMeshPipelineState;
	RENDERER_API auto DescribeMeshPipeline(EMeshPipelinePass Pass, const FMeshPipelineState& State,
		FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
		FMaterialShaderBlendModeKey BlendMode = EMaterialBlendMode::Opaque, bool bReversedZ = false)
		-> FMeshPipelineDescription;
}
