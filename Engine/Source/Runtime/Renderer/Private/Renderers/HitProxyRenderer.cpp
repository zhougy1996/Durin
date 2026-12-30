#include "RendererModule.h"
#include "RHIStaticStates.h"
#if DURIN_WITH_EDITOR
#include "RHITextureReference.h"
#include "Shader/MaterialShader.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/MaterialShaderInputs.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Renderers/MeshPassTypes.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/MeshRenderPreparationCommon.h"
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
		struct FHitProxyUniform
		{
			std::array<uint32, 4> Id;
			FVector4f ViewOrigin;
		};

		auto ResolveHitProxyStaticUniform(FShaderParameterField& Entry) -> bool
		{
			if (Entry.OwnerName != "HitProxy") return ResolveSurfaceStaticUniform(Entry);
			Entry.StaticUniform.Slot = ERHIUniformBufferStaticSlot::HitProxy;
			Entry.ConstantBufferSize = sizeof(FHitProxyUniform);
			Entry.ConstantMembers = {{"Id", offsetof(FHitProxyUniform, Id), sizeof(FHitProxyUniform::Id)},
				{"ViewOrigin", offsetof(FHitProxyUniform, ViewOrigin), sizeof(FHitProxyUniform::ViewOrigin)}};
			return GetBindingType(Entry.Type) == ERHIBindingType::UniformBuffer && Entry.ArraySize == 1;
		}

		class FHitProxyFragmentShader final : public FMeshMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::HitProxy,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 8, .bEditorOnly = true}; }

			BEGIN_SHADER_PARAMETERS(FHitProxyFragmentShader)
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
#include "Material/HitProxyParameters.inl"
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_MESH_MATERIAL_SHADER(FHitProxyFragmentShader, ResolveHitProxyStaticUniform,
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
				SHADER_PARAMETER_UNIFORM_BUFFER(Id);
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
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FHitProxyPassParameters)

		BEGIN_RDG_PARAMETERS(FHitProxyOverlayParameters)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(OverlayVertices, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FHitProxyOverlayParameters)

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

		struct FHitProxySceneDraw
		{
			struct FTarget
			{
				uint32 Token = 0;
				TRefCountPtr<FRHIUniformBuffer> Uniform;
			};
			std::unordered_map<uint64, FTarget> Targets;
			bool bRunningClock = false;
			bool bFrameDependent = false;

			std::vector<FRHIUniformBuffer*> Uniforms;
			bool bComplete = false;

			bool Add(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FSceneView& View,
				FGPUSceneDynamicContext& Dynamic, FMeshDrawCommandPassSet& Work, FHitProxyPassParameters* Parameters)
			{
				auto* Pass = Work.Find(EMeshPipelinePass::HitProxy);
				if (Pass && Pass->GetMaxNumDraws())
				{
					if (!Dynamic.Upload(Graph) || !Work.GPUSceneView.MatchesSubmission(Dynamic)) return false;
					FSceneUniformBuffer Scene;
					Scene.Set(Dynamic.GetGPUScene());
					auto& Culling = Parameters->InstanceCulling;
					Culling.Scene = Scene.GetBuffer(Graph);
					// Request IDs are bound per command, so instance merging would lose identity.
					if (!Pass->DispatchInstanceSetup(Graph, Dynamic, false, Culling.Scene->GPUSceneNumAllocatedInstances)
						|| !Pass->BuildRenderingCommands(Graph, Culling) || !Prepare(Commands, *Pass)) return false;
				}
				else Pass = nullptr;
				Graph.AddPass(RDG_EVENT_NAME("HitProxies"), Parameters, ERDGPassFlags::Raster,
					[this, Pass, Rect = View.ViewRect](FRHICommandList& List, const FHitProxyPassParameters& P) {
						if (Pass)
						{
							SetViewportAndScissor(List, Rect);
							const auto Args = GetMeshDrawCommandOverrideArgs(P.InstanceCulling);
							FMeshDrawCommandStateCache Cache;
							for (uint32 Index = 0; Index < Uniforms.size(); ++Index)
							{
								List.SetStaticUniformBuffer(ERHIUniformBufferStaticSlot::HitProxy, Uniforms[Index]);
								if (!Pass->Draw(List, Index, 1, Args, &Cache)) return;
							}
						}
						bComplete = true;
					});
				return true;
			}

			bool Prepare(FRHICommandListImmediate& Commands, const FParallelMeshDrawCommandPass& Pass)
			{
				const auto& Draws = Pass.GetMeshDrawCommands();
				Uniforms.reserve(Draws.size());
				for (const auto& Draw : Draws)
				{
					// Tokens belong to this request. Unmapped primitives still write depth with token zero.
					auto& Target = Targets[Draw.PrimitiveId];
					if (!Target.Uniform)
					{
						const FHitProxyUniform Id{{Target.Token, 0, 0, 0}, FVector4f(0.f)};
						Target.Uniform = Commands.CreateUniformBuffer({.ConstantBufferSize = sizeof(Id),
							.StaticSlot = ERHIUniformBufferStaticSlot::HitProxy}, ERHIBufferLifetimeUsage::SingleFrame,
							std::as_bytes(std::span(&Id, 1)));
						if (!Target.Uniform) return false;
					}
					Uniforms.push_back(Target.Uniform.GetReference());
					const auto& Mesh = *Draw.Command;
					bFrameDependent = bFrameDependent || (bRunningClock && Mesh.bUsesMaterialTime)
						|| UsesChangingTexture(Mesh.VertexBindings) || UsesChangingTexture(Mesh.FragmentBindings);
				}
				return true;
			}

		};

		struct FHitProxyOverlayDraw
		{
			struct FItem
			{
				uint32 First;
				int32 Priority;
				bool Foreground;
				FRHIUniformBufferRange Id;
			};
			TShaderMapRef<FHitProxyOverlayVertexShader> Vertex;
			TShaderMapRef<FHitProxyOverlayFragmentShader> Fragment;
			FVertexDeclarationRHIRef Declaration;
			std::array<FGraphicsPipelineStateInitializer, 2> Pipelines;
			std::vector<FItem> Draws;

			bool Prepare(FRHICommandListImmediate& Commands, const FHitProxyRenderRequest& Request,
				std::vector<FHitProxyOverlayVertex>& Vertices)
			{
				if (Request.Overlays.size() > 65536) return false;
				Vertex = GetGlobalShaderMap().GetShader<FHitProxyOverlayVertexShader>();
				Fragment = GetGlobalShaderMap().GetShader<FHitProxyOverlayFragmentShader>();
				if (!Vertex.GetRHIShader(false) || !Fragment.GetRHIShader(false)) return false;
				FVertexDeclarationElementList Elements{};
				Elements[0] = FVertexElement(0, 0, EVertexElementType::Float4, 0, sizeof(FHitProxyOverlayVertex));
				Elements[1] = FVertexElement(0, 16, EVertexElementType::Float1, 1, sizeof(FHitProxyOverlayVertex));
				Declaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
				if (!Declaration) { return false; }
				for (uint32 Foreground = 0; Foreground < 2; ++Foreground)
				{
					FGraphicsPipelineStateInitializer Pipeline;
					Pipeline.BoundShaders.VertexShader = Vertex.GetRHIShader();
					Pipeline.BoundShaders.FragmentShader = Fragment.GetRHIShader();
					Pipeline.VertexDeclaration = Declaration;
					Pipeline.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
					Pipeline.DepthStencilState = RHICreateDepthStencilState({
						.bEnableTest = !Foreground,
						.bEnableWrite = !Foreground,
						.CompareOp = ERHIDepthCompareOp::DepthNearOrEqual});
					Pipelines[Foreground] = Pipeline;
				}
				Vertices.reserve(Request.Overlays.size() * 6);
				for (const auto& Overlay : Request.Overlays)
				{
					if (!Overlay.Id) { return false; }
					for (const auto& Vertex : Overlay.Vertices)
						if (!Math::IsFinite(Vertex.ClipPosition) || !std::isfinite(Vertex.Distance) || Vertex.Distance < 0.f) { return false; }
					Vertices.insert(Vertices.end(), Overlay.Vertices.begin(), Overlay.Vertices.end());
					const std::array<uint32, 4> Id{Overlay.Id.Value, 0, 0, 0};
					Draws.push_back({static_cast<uint32>(Draws.size()) * 6, Overlay.Priority, Overlay.bForeground,
						Commands.CreateUniformBufferRange(Id.data(), sizeof(Id))});
				}
				std::stable_sort(Draws.begin(), Draws.end(), [](const FItem& A, const FItem& B) {
					return std::tie(A.Foreground, A.Priority) < std::tie(B.Foreground, B.Priority);
				});
				return true;
			}

			static bool Add(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FHitProxyRenderRequest& Request,
				const FRenderTargetBindingSlots& Targets)
			{
				FHitProxyOverlayDraw Overlay;
				std::vector<FHitProxyOverlayVertex> Vertices;
				if (!Overlay.Prepare(Commands, Request, Vertices)) return false;
				auto* P = Graph.AllocParameters<FHitProxyOverlayParameters>();
				P->RenderTargets[0] = {Targets[0].Texture, Targets[0].Range};
				P->RenderTargets.DepthStencil = {Targets.DepthStencil.Texture, Targets.DepthStencil.Range};
				const auto Bytes = static_cast<uint32>(Vertices.size() * sizeof(FHitProxyOverlayVertex));
				const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(Bytes, 0,
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy)}, "HitProxyOverlays");
				Graph.QueueBufferUpload(Buffer, 0, std::as_bytes(std::span(Vertices)));
				P->OverlayVertices = {Buffer, ERDGUse::Read, ERHIAccess::VertexBufferRead};
				Graph.AddPass(RDG_EVENT_NAME("HitProxies.Overlays"), P, ERDGPassFlags::Raster,
					[Overlay = std::move(Overlay), Rect = Request.View.ViewRect](FRHICommandList& List, const FHitProxyOverlayParameters& Params) {
						SetViewportAndScissor(List, Rect);
						List.BindVertexBuffer(0, Params.OverlayVertices.Buffer->GetRHI(), 0);
						std::optional<bool> Active;
						for (const auto& Item : Overlay.Draws)
						{
							if (Active != Item.Foreground)
							{
								auto Pipeline = Overlay.Pipelines[Item.Foreground];
								List.ApplyCachedRenderTargets(Pipeline);
								SetGraphicsPipelineState(List, Pipeline);
								Active = Item.Foreground;
							}
							FHitProxyOverlayFragmentShader::FParameters Parameters;
							Parameters.Id = Item.Id;
							SetShaderParameters(List, Overlay.Fragment, Parameters);
							List.Draw({.VertexCount = 6, .FirstVertex = Item.First});
						}
					});
				return true;
			}
		};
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
		const auto ColorDesc = FRHITextureCreateDesc::Create2D("HitProxyIds", uint32(Width), uint32(Height), FHitProxyPixel::Format)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback);
		const auto DepthDesc = FRHITextureCreateDesc::Create2D("HitProxyDepth", uint32(Width), uint32(Height), EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable);
		if (!GDynamicRHI || !GDynamicRHI->RHIIsTextureSupported(ColorDesc)
			|| !GDynamicRHI->RHIIsTextureSupported(DepthDesc)) return {};
		FHitProxySceneDraw Picking;
		Picking.bRunningClock = ResolveMaterialTime(View);
		for (const auto& Entry : Request.Primitives)
		{
			if (!Entry.Id || !Entry.PrimitiveId || !Picking.Targets.try_emplace(Entry.PrimitiveId, Entry.Id.Value).second) return {};
		}
		FGPUSceneDynamicContext DynamicContext(Scene ? Scene->GPUScene : nullptr);
		FSceneVisibilityResult Visibility;
		FRDGBuilder Graph;
		if (Request.bSceneGeometry)
		{
			auto Publication = Scene->Update(Resources);
			Visibility = GatherAuxiliaryView(*Scene, View, ERenderPreparationMode::HitProxy, std::move(Publication));
		}
		const auto Color = RHICreateTexture(ColorDesc);
		const auto Depth = RHICreateTexture(DepthDesc);
		if (!Color || !Depth) { return {}; }
		auto Pass = Graph.AllocParameters<FHitProxyPassParameters>();
		Pass->View = CreateViewUniformBuffer(Graph, View, EMaterialViewMode::Unlit, Resources.GetWaterData(Graph, Scene));
		if (!Pass->View.operator->()) return {};
		Pass->RenderTargets[0] = {Graph.RegisterExternalTexture(Color, "HitProxyIds", ERHIAccess::Discard, ERHIAccess::TransferRead),
			{ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Pass->RenderTargets.DepthStencil = {Graph.RegisterExternalTexture(Depth, "HitProxyDepth", ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite),
			{ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Pass->RenderTargets[0].ClearValue = FClearValueBinding(0.f, 0.f, 0.f, 0.f);
		Pass->RenderTargets.DepthStencil.ClearValue = FClearValueBinding(SceneDepthFar, 0u);
		FMeshDrawCommandPassSet Work;
		const bool ScenePass = (!Request.bSceneGeometry || Resources.StaticMeshRenderer.BuildMeshPasses(*Scene, View,
			Visibility, DynamicContext, Work, ERenderPreparationMode::HitProxy))
			&& Picking.Add(Graph, Commands, View, DynamicContext, Work, Pass);
		const bool Ready = ScenePass && (Request.Overlays.empty()
			|| FHitProxyOverlayDraw::Add(Graph, Commands, Request, Pass->RenderTargets));
		FRendererRDGAllocator Allocator;
		if (Ready) Graph.Execute(Commands, &Allocator);
		Work.WaitForPendingSetupTasks();
		if (!DynamicContext.RegisterGraphUse(Graph) || !Ready || Graph.GetState() != ERDGBuilderState::Recorded || !Picking.bComplete) return {};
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
			static constexpr EMeshPipelinePass PassType = EMeshPipelinePass::HitProxy;
			auto GetPass() const -> EMeshPipelinePass override { return PassType; }
			auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool override { return Config.Settings.bHitProxy; }
			static auto ShouldDraw(const FMaterial& Material) -> bool
			{
				const auto* Map = Material.GetShaderMapToUse();
				return Map && Map->GetCompilationOutput().bIncludeEditorPasses;
			}
			auto TryAddMeshBatch(const FMeshBatch& Mesh, uint64 Mask, const FPrimitiveSceneInfo* StaticOwner,
				const FMaterialDrawBinding& Draw) const -> bool override
			{
				if (!ShouldDraw(Draw.Material)) return true;
				auto Overrides = ComputeMeshOverrideSettings(Mesh, StaticOwner);
				Overrides.bWireframe = false;
				const FMeshPassProcessorRenderState State{GetMeshRasterizerState(Draw.Properties, Overrides),
					GetStaticDepthStencilState<true, true, ERHIDepthCompareOp::DepthNearOrEqual>()};
				return Process(Mesh, Mask, Draw, FHitProxyFragmentShader::StaticType(), State);
			}
		};
		const FRegisterPassProcessorCreateFunction RegisterHitProxy(
			[](int32 Index) -> std::unique_ptr<FMeshPassProcessor> { return std::make_unique<FHitProxyPassMeshProcessor>(Index); },
			EShadingPath::Deferred, FHitProxyPassMeshProcessor::PassType, EMeshPassFlags::CachedMeshCommands);

	}
}
#endif
