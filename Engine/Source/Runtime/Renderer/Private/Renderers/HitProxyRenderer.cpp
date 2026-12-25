#include "RendererModule.h"
#if DURIN_WITH_EDITOR
#include "RHITextureReference.h"
#include "Shader/MaterialShader.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Resources/RenderTargetLayouts.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SurfaceMaterial.h"
#include "Shader/GlobalShader.h"
#include "Logging/Logger.h"
#include "Materials/MaterialRenderProxy.h"
#include "Scene.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCullingDrawParams.h"

namespace Durin
{
	using namespace RendererPrivate;
	namespace
	{
		class FHitProxyFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::HitProxy,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 8, .bEditorOnly = true}; }

			BEGIN_SHADER_PARAMETERS(FHitProxyFragmentShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
#include "Material/HitProxyParameters.inl"
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_MESH_MATERIAL_SHADER(FHitProxyFragmentShader, ResolveSurfaceBinding,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "HitProxyFragmentMain");
		};
		DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FHitProxyFragmentShader);

		class FHitProxyOverlayVertexShader final : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(FHitProxyOverlayVertexShader, FGlobalShader,
				"/Engine/HitProxyOverlay", EShaderFrequency::Vertex, "VertexMain");
		};
		class FHitProxyOverlayFragmentShader final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FHitProxyOverlayFragmentShader)
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Id);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FHitProxyOverlayFragmentShader, FGlobalShader,
				"/Engine/HitProxyOverlay", EShaderFrequency::Fragment, "FragmentMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FHitProxyOverlayVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FHitProxyOverlayFragmentShader);
		const FGlobalShaderSetRegistration GHitProxyOverlaySet("Renderer", "HitProxy.Overlay",
			EShaderRequestEligibility::EditorOnly,
			{&FHitProxyOverlayVertexShader::StaticType(), &FHitProxyOverlayFragmentShader::StaticType()});

		BEGIN_RDG_PARAMETERS(FHitProxyPassParameters)
			RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(OverlayVertices, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FHitProxyPassParameters)

		// Inspect live texture references even when selection reused a scene command.
		bool UsesChangingTexture(const FMeshDrawShaderBindings& Bindings)
		{
			for (const auto& Parameter : Bindings.Parameters)
			{
				if (!IsUniformBufferResource(Parameter.Resource)) continue;
				for (const auto& Resource : static_cast<FRHIUniformBuffer*>(Parameter.Resource)->GetResourceTable())
				{
					if (!Resource || Resource->GetResourceType() != ERHIResourceType::TextureReference) continue;
					auto* Texture = static_cast<FRHITextureReference*>(Resource.GetReference())->GetReferencedTexture_RenderThread();
					if (!Texture || EnumHasAnyFlags(Texture->GetFlags(), ETextureCreateFlags::RenderTargetable
						| ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::Storage)) return true;
				}
			}
			return false;
		}

		struct FHitProxyDrawBindings
		{
			struct FTarget
			{
				uint32 Token = 0;
				FRHIUniformBufferRange Uniform;
			};
			std::unordered_map<uint64, FTarget> Targets;
			std::vector<FRHIUniformBufferRange> Ranges;
			bool bFrameDependent = false;

			bool Prepare(FRHICommandListImmediate& Commands, const FParallelMeshDrawCommandPass& Pass, const FSceneView& View)
			{
				const auto Sources = Pass.GetInstances();
				Ranges.resize(Sources.size());
				for (const auto& Draw : Pass.GetMeshDrawCommands())
				{
					if (Draw.NumSourceDraws != 1 || Draw.FirstInstanceInput >= Sources.size()) return false;
					const auto& Source = Sources[Draw.FirstInstanceInput];
					// An unmapped primitive still writes depth with the background token.
					auto& Target = Targets[Source.PrimitiveId];
					if (!Target.Uniform.Buffer)
					{
						// Mesh positions are camera-relative.
						struct FIdUniform { std::array<uint32, 4> Id; FVector4f ViewOrigin; };
						const FIdUniform Id{{Target.Token, 0, 0, 0}, FVector4f(0.f)};
						Target.Uniform = Commands.CreateUniformBufferRange(&Id, sizeof(Id));
						if (!Target.Uniform.Buffer) return false;
					}
					Ranges[Draw.FirstInstanceInput] = Target.Uniform;
					const auto& Mesh = *Draw.Command;
					bFrameDependent = bFrameDependent || (View.MaterialTimeSeconds < 0 && Mesh.bUsesMaterialView)
						|| UsesChangingTexture(Mesh.VertexBindings) || UsesChangingTexture(Mesh.FragmentBindings);
				}
				return true;
			}
		};

		auto MakeHitProxyLayout() -> FRHIRenderTargetLayout
		{
			auto Layout = RenderTargetLayouts::MakeSceneTargets();
			Layout.ColorAttachments[0].RenderTarget.Format = FHitProxyPixel::Format;
			return Layout;
		}

	}

	auto FRendererModule::RenderHitProxies(FRHICommandListImmediate& Commands,
		FSceneInterface* SceneInterface, const FHitProxyRenderRequest& Request) -> std::shared_ptr<const FHitProxyMap>
	{
		if (!State || (Request.bSceneGeometry && !SceneInterface)) return {};
		check(IsInRenderingThread());
		auto* Scene = static_cast<FScene*>(SceneInterface);
		auto& Resources = State->Resources;
		auto View = Request.View;
		View.FeatureLevel = Scene ? Scene->GetFeatureLevel() : Resources.PreparationConfigRenderThread.FeatureLevel;
		const auto Config = Resources.GetPreparationConfig_RenderThread(View.GetFeatureLevel());
		if (!Config.Version || !Config.Settings.bHitProxy) return {};
		const uint64 Width = uint64(View.ViewRect.X) + View.ViewRect.Width;
		const uint64 Height = uint64(View.ViewRect.Y) + View.ViewRect.Height;
		if ((Request.bSceneGeometry && !Scene) || !View.ViewRect.Width || !View.ViewRect.Height || !FHitProxyMap::IsValidExtent(Width, Height) || Commands.IsInsideRenderPass()) { return {}; }
		FHitProxyDrawBindings Picking;
		for (const auto& Entry : Request.Primitives)
		{
			if (!Entry.Id || !Entry.PrimitiveId || !Picking.Targets.try_emplace(Entry.PrimitiveId, Entry.Id.Value).second) return {};
		}
		FRDGBuilder Graph;
		FSceneVisibilityResult Visibility;
		if (Request.bSceneGeometry)
		{
			auto Publication = Scene->UpdateAllPrimitiveSceneInfos(Graph, Resources);
			Visibility = GatherAuxiliaryView(*Scene, View, ERenderPreparationMode::HitProxy, std::move(Publication));
		}
		FGPUSceneDynamicContext DynamicContext(Scene ? Scene->GPUScene : nullptr);
		FMeshDrawCommandPassSet SceneData;
		if (Request.bSceneGeometry && !Resources.StaticMeshRenderer.BuildMeshPasses(Commands, *Scene, View,
			Visibility, DynamicContext, SceneData, ERenderPreparationMode::HitProxy)) return {};
		auto& CommandPass = SceneData.Get(EMeshPipelinePass::HitProxy);
		bool bReady = true;
		if (Request.Overlays.size() > 65536) { return {}; }
		TShaderMapRef<FHitProxyOverlayFragmentShader> OverlayFragment;
		std::vector<FHitProxyOverlayVertex> Vertices;
		FVertexDeclarationRHIRef OverlayDeclaration;
		std::array<std::optional<FGraphicsPipelineStateInitializer>, 2> OverlayPipelines;
		std::vector<FRHIUniformBufferRange> OverlayIds;
		std::vector<uint32> OverlayOrder;
		if (!Request.Overlays.empty())
		{
			TShaderMapRef<FHitProxyOverlayVertexShader> Vertex(GetGlobalShaderMap());
			OverlayFragment = GetGlobalShaderMap().GetShader<FHitProxyOverlayFragmentShader>();
			if (!Vertex.GetRHIShader(false) || !OverlayFragment.GetRHIShader(false)) return {};
			FVertexDeclarationElementList Elements{};
			Elements[0] = FVertexElement(0, 0, EVertexElementType::Float4, 0, sizeof(FHitProxyOverlayVertex));
			Elements[1] = FVertexElement(0, 16, EVertexElementType::Float1, 1, sizeof(FHitProxyOverlayVertex));
			const auto Declaration = OverlayDeclaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
			if (!Declaration) { return {}; }
			for (uint32 Foreground = 0; Foreground < 2; ++Foreground)
			{
				FGraphicsPipelineStateInitializer Pipeline;
				Pipeline.RenderTargetLayout = MakeHitProxyLayout();
				Pipeline.BoundShaders.VertexShader = Vertex.GetRHIShader();
				Pipeline.BoundShaders.FragmentShader = OverlayFragment.GetRHIShader();
				Pipeline.VertexDeclaration = Declaration;
				Pipeline.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
				Pipeline.DepthStencilState = RHICreateDepthStencilState({
					.bEnableTest = !Foreground,
					.bEnableWrite = !Foreground,
					.CompareOp = ERHIDepthCompareOp::DepthNearOrEqual});
				Pipeline.PipelineLayout = OverlayFragment.GetPipelineLayout();
				OverlayPipelines[Foreground] = Pipeline;

			}
			Vertices.reserve(Request.Overlays.size() * 6);
			for (const auto& Overlay : Request.Overlays)
			{
				if (!Overlay.Id) { return {}; }
				for (const auto& Vertex : Overlay.Vertices)
					if (!Math::IsFinite(Vertex.ClipPosition) || !std::isfinite(Vertex.Distance) || Vertex.Distance < 0.f) { return {}; }
				Vertices.insert(Vertices.end(), Overlay.Vertices.begin(), Overlay.Vertices.end());
				const std::array<uint32, 4> Id{Overlay.Id.Value, 0, 0, 0};
				OverlayIds.push_back(Commands.CreateUniformBufferRange(Id.data(), sizeof(Id)));
			}
			for (uint32 Index = 0; Index < Request.Overlays.size(); ++Index) OverlayOrder.push_back(Index);
			std::stable_sort(OverlayOrder.begin(), OverlayOrder.end(), [&](uint32 A, uint32 B) {
				return Request.Overlays[A].Priority < Request.Overlays[B].Priority;
			});
		}
		const auto Color = RHICreateTexture(FRHITextureCreateDesc::Create2D("HitProxyIds", uint32(Width), uint32(Height), FHitProxyPixel::Format)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback));
		const auto Depth = RHICreateTexture(FRHITextureCreateDesc::Create2D("HitProxyDepth", uint32(Width), uint32(Height), EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		if (!Color || !Depth) { return {}; }
		auto Pass = Graph.AllocParameters<FHitProxyPassParameters>();
		Pass->View = CreateViewUniformBuffer(Graph, View, EMaterialViewMode::Unlit, Resources.GetWaterData(Graph, Scene));
		if (!Pass->View.operator->()) return {};
		Pass->RenderTargets[0] = {Graph.RegisterExternalTexture(Color, "HitProxyIds", ERHIAccess::Discard, ERHIAccess::TransferRead),
			{ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Pass->RenderTargets.DepthStencil = {Graph.RegisterExternalTexture(Depth, "HitProxyDepth", ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite),
			{ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		if (!Vertices.empty())
		{
			const auto Bytes = static_cast<uint32>(Vertices.size() * sizeof(FHitProxyOverlayVertex));
			const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(Bytes, 0,
				EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy)}, "HitProxyOverlays");
			Graph.QueueBufferUpload(Buffer, 0, std::as_bytes(std::span(Vertices)));
			Pass->OverlayVertices = {Buffer, 0, Bytes, ERDGUse::Read, ERHIAccess::VertexBufferRead};
		}
		if (CommandPass.GetMaxNumDraws())
		{
			if (!DynamicContext.Upload(Graph)) return {};
			FSceneUniformBuffer SceneUniforms;
			SceneUniforms.Set(DynamicContext.GetGPUScene());
			Pass->InstanceCulling.Scene = SceneUniforms.GetBuffer(Graph);
			// Keep native ranges but never merge sources with independently mapped tokens.
			if (!DispatchInstanceSetup(Graph, SceneData, DynamicContext, false, Pass->InstanceCulling.Scene->GPUSceneNumAllocatedInstances)
				|| !SceneData.UploadInstanceIds(Graph, EMeshPipelinePass::HitProxy, Pass->InstanceCulling)
				|| !Picking.Prepare(Commands, CommandPass, View))
			{
				DynamicContext.RegisterGraphUse(Graph);
				return {};
			}
		}
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 0.f);
		Raster.DepthStencilClearValue = FClearValueBinding(SceneDepthFar, 0u);
		Graph.AddRasterPass(RDG_EVENT_NAME("HitProxies"), Pass,
			[Params = &Pass.Get(), &View, &CommandPass, &Picking, &bReady, &OverlayPipelines, &OverlayOrder,
			 &Request, &OverlayIds, &OverlayFragment](FRHICommandListImmediate& Cmd) {
				Cmd.SetViewport(float(View.ViewRect.X), float(View.ViewRect.Y), 0.f, float(View.ViewRect.X + View.ViewRect.Width), float(View.ViewRect.Y + View.ViewRect.Height), 1.f);
				for (const auto& Visible : CommandPass.GetMeshDrawCommands())
				{
					if (!Visible.SubmitDraw(Cmd, CommandPass.GetPipelineStateSet(), nullptr, {.PassParameters = &Params->InstanceCulling,
						.DrawUniform = &Picking.Ranges[Visible.FirstInstanceInput]})) { bReady = false; return; }
				}
				if (Params->OverlayVertices.Binding.GetBuffer())
				{
					Cmd.BindVertexBuffer(0, Params->OverlayVertices.Binding.GetBuffer()->GetRHI(), 0);
					for (uint32 Foreground = 0; Foreground < 2; ++Foreground)
					{
						SetGraphicsPipelineState(Cmd, *OverlayPipelines[Foreground]);
						for (const uint32 Index : OverlayOrder)
						{
							if (Request.Overlays[Index].bForeground != bool(Foreground)) continue;
							FHitProxyOverlayFragmentShader::FParameters Parameters;
							Parameters.Id = OverlayIds[Index];
							SetShaderParameters(Cmd, OverlayFragment, Parameters);
							Cmd.Draw({.VertexCount = 6, .FirstVertex = Index * 6});
						}
					}
				}
			}, Raster);
		FRendererRDGAllocator Allocator;
		Graph.Execute(Commands, &Allocator);
		if (!DynamicContext.RegisterGraphUse(Graph) || Graph.GetState() != ERDGBuilderState::Recorded || !bReady) return {};
		FByteBuffer Pixels;
		if (!Commands.ReadTexture2D(Color, 0, 0, Pixels)) return {};
		return FHitProxyMap::Create(uint32(Width), uint32(Height), std::move(Pixels), Picking.bFrameDependent);
	}
}

namespace Durin::RendererPrivate
{
	namespace
	{
		class FHitProxyPassMeshProcessor final : public FMeshPassProcessor
		{
		public:
			using FMeshPassProcessor::FMeshPassProcessor;
			auto GetPass() const -> EMeshPipelinePass override { return EMeshPipelinePass::HitProxy; }
			auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool override { return Config.Settings.bHitProxy; }
			auto GetVertexFactoryPass() const -> uint32 override { return MaterialMeshPassForward; }
			auto GetFragmentShader(EMaterialBlendMode) const -> FMeshPassFragmentShader override
			{
				return {&FHitProxyFragmentShader::StaticType()};
			}
			auto GetPSOPrecacheVariants(const FSceneRenderPreparationConfig& Config, const FPSOPrecacheParams& Params) const -> std::vector<FMeshPSOPrecacheVariant> override
			{ return RasterVariants(Config, Params, 2, false, true); }
			auto DescribeMeshDraw(const FMeshPipelineState& State, FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
				EMaterialBlendMode) const -> FMeshPipelineDescription override
			{
				FMeshPipelineDescription Result{.RenderTargets = MakeHitProxyLayout(), .Topology = Topology, .Rasterizer = State.Rasterizer};
				Result.Rasterizer.PolygonMode = ERHIPolygonMode::Fill;
				Result.Depth.bEnableTest = Result.Depth.bEnableWrite = true;
				Result.Depth.CompareOp = ERHIDepthCompareOp::DepthNearOrEqual;
				return Result;
			}
		};
		auto CreatePickingMeshPassProcessor(int32 PSOCollectorIndex) -> std::unique_ptr<FMeshPassProcessor>
		{ return std::make_unique<FHitProxyPassMeshProcessor>(PSOCollectorIndex); }
		auto CreateHitProxyPSOCollector(ERHIFeatureLevel) -> std::unique_ptr<IPSOCollector>
		{ return CreatePickingMeshPassProcessor(FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, "HitProxy")); }
		const FRegisterPSOCollectorCreateFunction RegisterHitProxyPSO(&CreateHitProxyPSOCollector, EShadingPath::Deferred, "HitProxy");
		const FRegisterPassProcessorCreateFunction RegisterPickingMeshPass(&CreatePickingMeshPassProcessor, EShadingPath::Deferred, EMeshPipelinePass::HitProxy, EMeshPassFlags::CachedMeshCommands, RegisterHitProxyPSO.GetIndex());

	}
}
#endif
