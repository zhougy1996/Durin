#include "Renderers/SceneRenderingService.h"
#include "Renderers/MaterialShaderInputs.h"
#include "Resources/RenderTargetLayouts.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/MeshRendererShared.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/SurfaceMaterial.h"
#include "Renderers/MaterialBindingResolution.h"
#include "Shader/GlobalShader.h"
#include "Logging/Logger.h"
#include "Materials/MaterialRenderProxy.h"
#include "Scene.h"
#include "Renderers/RendererRDGAllocator.h"
#include "CoreGlobals.h"

namespace Durin
{
	using namespace RendererPrivate;
	namespace
	{
		class FHitProxyFragmentShader final : public FCompiledSurfaceMaterialShader
		{
		public:
			static auto GetMaterialCompilationDescription() -> FMaterialShaderEntryDescriptor
			{ return {.Entry = EMaterialShaderEntry::HitProxy,
				.GetRequiredProperties = MaterialShaderInputs::OpacityMask, .GeometryUsage = 255, .PassUsage = 8, .bEditorOnly = true}; }

			BEGIN_SHADER_PARAMETERS(FHitProxyFragmentShader)
				MATERIAL_PARAMETER(Material, Material, ConstantBuffer<MaterialUniform>, UniformBuffer, UniformBufferDynamic, true, Draw);
#include "Material/ViewParameters.inl"
#include "Material/PrimitiveParameters.inl"
#include "Material/GPUSceneParameters.inl"
#include "Material/HitProxyParameters.inl"
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_MATERIAL_SHADER(FHitProxyFragmentShader, FCompiledSurfaceMaterialShader,
				"/Engine/StaticMeshBasePass", EShaderFrequency::Fragment, "HitProxyFragmentMain");
		};
		DURIN_IMPLEMENT_MATERIAL_SHADER(FHitProxyFragmentShader);
		const auto GHitProxyShaderRequest = [] {
			const FShaderType* Type = &FHitProxyFragmentShader::StaticType();
			FShaderRequestRegistration Registration;
			(void)RegisterShaderRuntimeRequest({.Category = EShaderRuntimeRequestCategory::FeatureProgram,
				.Owner = "HitProxy", .Name = "Surface.HitProxy"},
				EShaderRequestEligibility::EditorOnly, Registration, std::span(&Type, 1));
			return Registration;
		}();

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

		auto MakeHitProxyMapKey(FScene* Scene, const FHitProxyRenderRequest& Request, const FRenderResourceGeneration& RendererGeneration,
			bool bFrameDependent, FXxHash128 Materials, const FSceneRenderPreparationConfig& Config) -> FXxHash128
		{
			FXxHash128Builder Hash;
			const auto Add = [&]<typename T>(const T& Value) { Hash.UpdateValue(Value); };
			const auto Matrix = [&](const FMatrix& Value) {
				for (uint32 Column = 0; Column < 4; ++Column)
					for (uint32 Row = 0; Row < 4; ++Row) Add(Value[Column][Row]);
			};
			Add(reinterpret_cast<uintptr_t>(Scene));
			Add(Scene ? Scene->GetHitProxyRevision_RenderThread() : 0);
			Add(Materials);
			Add(Config.Version);
			Add(RendererGeneration.Device);
			if (Request.bSceneGeometry) { Add(RendererGeneration.Shader); Add(RendererGeneration.Manual); }
			Add(bFrameDependent);
			if (bFrameDependent) Add(GRenderFrameCounterRenderThread);
			auto View = Request.View;
			View.FeatureLevel = Config.FeatureLevel;
			Matrix(View.ViewMatrix); Matrix(View.ProjectionMatrix); Matrix(View.ViewProjectionMatrix);
			Add(View.ViewLocation.x); Add(View.ViewLocation.y); Add(View.ViewLocation.z);
			Add(View.ViewRect.X); Add(View.ViewRect.Y); Add(View.ViewRect.Width); Add(View.ViewRect.Height);
			Add(View.MaterialTimeSeconds); Add(View.DepthConvention); Add(View.FeatureLevel);
			Add(View.AspectRatioConstraint); Add(View.bDiscardHistory);
			Add(View.NearClipDistance); Add(View.FarClipDistance); Add(View.ViewFadeStart); Add(View.ViewRenderDistance);
			Add(View.Settings.Mode.VisibilityMode); Add(View.Settings.Mode.LODMode);
			Add(View.Settings.Mode.TranslucentSortPolicy);
			Add(Request.bSceneGeometry); Add(Request.Primitives.size());
			for (const auto& Primitive : Request.Primitives) { Add(Primitive.PrimitiveId); Add(Primitive.Id.Value); }
			Add(Request.Overlays.size());
			if (!Request.Overlays.empty())
			{
				const auto Shader = GetGlobalShaderMap().GetShader<FHitProxyOverlayFragmentShader>();
				if (Shader) Add(Shader.GetShaderMap()->GetCacheKey());
			}
			for (const auto& Overlay : Request.Overlays)
			{
				Add(Overlay.Id.Value); Add(Overlay.Priority); Add(Overlay.bForeground);
				for (const auto& Vertex : Overlay.Vertices)
				{
					for (uint32 Axis = 0; Axis < 4; ++Axis) Add(Vertex.ClipPosition[Axis]);
					Add(Vertex.Distance);
				}
			}
			return Hash.Finalize();
		}

		BEGIN_RDG_PARAMETERS(FHitProxyPassParameters)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(OverlayVertices, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FHitProxyPassParameters)

		auto MakeHitProxyLayout() -> FRHIRenderTargetLayout
		{
			auto Layout = RenderTargetLayouts::MakeGraphSceneTargets();
			Layout.ColorAttachments[0].RenderTarget.Format = FHitProxyPixel::Format;
			return Layout;
		}

		struct FHitProxyDraw : FMeshPassShaders
		{
			const FPreparedStaticMeshPrimitive* Primitive = nullptr;
			const FPreparedStaticMeshDraw* Draw = nullptr;
			FPreparedSurfaceMaterial Material;
			std::shared_ptr<const FMeshPassPipeline> Pipeline;
			std::vector<FRHIUniformBufferRange> Collections;
			FRHIUniformBufferRange Transform;
			FRHIUniformBufferRange Id;
			const FMeshDrawCommand* Command = nullptr;
		};
	}

	auto FSceneRenderingService::RenderHitProxies_RenderThread(FRHICommandListImmediate& Commands,
		FScene* Scene, const FHitProxyRenderRequest& Request) -> std::shared_ptr<const FHitProxyMap>
	{
		check(IsInRenderingThread());
		auto View = Request.View;
		View.FeatureLevel = Scene ? Scene->GetFeatureLevel() : PreparationConfigRenderThread.FeatureLevel;
		const auto Config = GetPreparationConfig_RenderThread(View.GetFeatureLevel());
		if (!Config.Version || !Config.Settings.bHitProxy) return {};
		const uint64 Width = uint64(View.ViewRect.X) + View.ViewRect.Width;
		const uint64 Height = uint64(View.ViewRect.Y) + View.ViewRect.Height;
		if ((Request.bSceneGeometry && !Scene) || !View.ViewRect.Width || !View.ViewRect.Height || !FHitProxyMap::IsValidExtent(Width, Height) || Commands.IsInsideRenderPass()) { return {}; }
		auto& Preparations = Request.Cache ? Request.Cache->GetPreparations_RenderThread() : *Request.Preparations;
		FRenderPipelinePreparationScope PreparationScope(Preparations, Coordinator.GetGeneration_RenderThread());
		struct FReleasePreparations
		{
			FRenderPipelinePreparationScope& Scope;
			~FReleasePreparations() { if (!Scope.HasPending()) Scope.ReleasePreparations(); }
		} ReleasePreparations{PreparationScope};
		FViewRenderTelemetry Telemetry;
		FSceneVisibilityResult Visibility;
		if (Request.bSceneGeometry) PrepareSceneVisibility(*Scene, View, Telemetry, Visibility);
		const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Visibility.SceneInfos, View, ERasterMode::Solid, ERenderPreparationMode::HitProxy);
		if (Prepared.HasResourceFailure()) return {};
		FXxHash128Builder MaterialHash;
		std::vector<FTextureRHIRef> TextureLeases;
		ForEachBasePassBucket(Prepared, [&](const auto& Bucket, EMeshBasePass) {
			for (const auto& Draw : Bucket)
			{
				const auto& Representation = Draw.Command->Material.Representation;
				MaterialHash.UpdateValue(Representation.GetRecordId());
				for (const auto& Reference : Representation.GetResources())
				{
					FTextureRHIRef Texture = Reference ? Reference->GetReferencedTexture_RenderThread() : nullptr;
					MaterialHash.UpdateValue(reinterpret_cast<uintptr_t>(Texture.GetReference()));
					if (Texture) TextureLeases.push_back(std::move(Texture));
				}
			}
		});
		const auto MaterialKey = MaterialHash.Finalize();
		const auto CacheKey = MakeHitProxyMapKey(Scene, Request, Coordinator.GetGeneration_RenderThread(),
			Request.Cache && Request.Cache->IsFrameDependent_RenderThread(), MaterialKey, Config);
		if (!View.bDiscardHistory && Request.Cache)
			if (auto Map = Request.Cache->Find_RenderThread(CacheKey))
			{
				Request.Cache->GetPreparations_RenderThread().Reset();
				return Map;
			}
		std::unordered_map<uint64, uint32> Ids;
		for (const auto& Entry : Request.Primitives)
		{
			if (!Entry.Id || !Entry.PrimitiveId || !Ids.emplace(Entry.PrimitiveId, Entry.Id.Value).second) { return {}; }
		}
		const auto ViewUniform = PrepareMeshViewUniform(Commands, View, false);
		FResolvedStaticMeshView SceneData;
		FRendererRDGAllocator UploadAllocator(Coordinator);
		auto DynamicContext = std::make_shared<FGPUSceneDynamicContext>();
		SceneData.GPUScenePrimitives = CollectGPUScenePrimitives(Prepared, DynamicContext);
		if (SceneData.GPUScenePrimitives.size() != Prepared.Primitives.size() || !DynamicContext->UploadImmediate(Commands, UploadAllocator)) return {};
		std::vector<FHitProxyDraw> Draws;
		bool bReady = true;
		bool bFrameDependent = false;
		FMeshDrawCommandBindingCache BindingCache;
		FDynamicMeshDrawCommandStorage DrawCommands;
		FParallelMeshDrawCommandPass CommandPass({EMeshPipelinePass::HitProxy});
		FDynamicPassMeshDrawListContext BindingContext(DrawCommands, CommandPass, BindingCache);
		auto LocalProcessor = FPassProcessorManager::CreateMeshPassProcessor(EShadingPath::Deferred, EMeshPipelinePass::HitProxy, &BindingContext);
		ForEachBasePassBucket(Prepared, [&](const auto& Bucket, EMeshBasePass) {
			for (const auto& Draw : Bucket)
			{
				if (!bReady) break;
				FHitProxyDraw Item;
				Item.Primitive = Prepared.GetPrimitive(Draw);
				Item.Draw = &Draw;
				const auto Factory = FindMeshVertexFactory(Draw.Command->PipelineKey.FactoryKey);

				if (!Item.Primitive || !Factory) { bReady = false; break; }
				const auto& Processor = *LocalProcessor;
				const FMeshPassProcessorBatch Batch{Draw.Command->Material.PlanningPassIdentity, *Factory,
					{Draw.Command->PipelineKey.Rasterizer, Draw.Command->PipelineKey.Depth, Draw.Command->PipelineKey.ColorBlend}, Draw.Command->PipelineKey.Topology, {}, Draw.Command->bSupportsGBuffer,
					View.DepthConvention == ESceneDepthConvention::ReversedZ};
				if (!Processor.ShouldDrawBatch(Batch)) continue;
				if (!IsPreparedMaterialReady(Draw.Command->Material, "HitProxyMaterial")) { bReady = false; break; }
				const auto Program = Draw.Command->Material.ShaderMap;
				const auto* VertexType = Factory->UsesGeneratedMaterialVertexStage(Processor.GetVertexFactoryPass())
					? Factory->GetShaderType(Processor.GetVertexFactoryPass()) : nullptr;
				// Only this pass's coverage and selected vertex evaluation can make
				// a live-time hit map frame-dependent; unrelated surface roots cannot.
				bFrameDependent |= View.MaterialTimeSeconds < 0.0 && Program && std::ranges::any_of(Program->GetCompilationOutput().Entries,
					[&](const auto& Entry) { return Entry.Requirements.Context.bMaterialView
						&& (Entry.Shader.ShaderType == "FHitProxyFragmentShader" || (VertexType && Entry.Shader.EntryPoint == VertexType->GetEntryPoint())); });
				for (const auto& Texture : Draw.Command->Material.Representation.GetResources())
					if (Texture && Texture->GetReferencedTexture_RenderThread())
						bFrameDependent |= EnumHasAnyFlags(Texture->GetReferencedTexture_RenderThread()->GetFlags(), ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::Storage);
				const auto ShaderCompletion = Processor.PrepareShaders(Batch, Program, {}, Item);
				if (ShaderCompletion.Status == ERenderResourceAvailability::Pending) { PreparationScope.MarkPending(); FRenderPipelinePreparationBatch::MarkResourcePending(); bReady = false; break; }
				if (ShaderCompletion.Status == ERenderResourceAvailability::Canceled) { bReady = false; break; }
				if (!ShaderCompletion) { DURIN_ERROR("Hit proxy material shader failed: {}", std::string(ShaderCompletion.Error)); bReady = false; break; }
				if (!SurfaceMaterials.Ensure_RenderThread(Draw.Command->Material, ESurfaceMaterialPass::MaskedShadow)
					|| !SurfaceMaterials.Prepare_RenderThread(Commands, Draw.Command->Material, ESurfaceMaterialPass::MaskedShadow, {}, nullptr, nullptr, Item.Material)) { bReady = false; break; }
				if (!Processor.PreparePipeline(Batch, Item, Item.Primitive->CollectedBinding->Declaration, Item.Pipeline)) { bReady = false; break; }
				if (!Factory->SupportsGPUScene()) Item.Transform = PrepareFallbackPrimitiveUniform(Commands, *Item.Primitive);
				const auto It = Ids.find(Item.Primitive->PrimitiveId.Value);
				struct FIdUniform { std::array<uint32, 4> Id; FVector4f ViewOrigin; };
				const FIdUniform Id{{It == Ids.end() ? 0u : It->second, 0, 0, 0}, FVector4f(0.f)};
				Item.Id = Commands.CreateUniformBufferRange(&Id, sizeof(Id));
				auto& Collections = Item.Collections;
				if (const auto Program = Draw.Command->Material.ShaderMap)
					for (const auto& Required : Draw.Command->Material.GetActiveCollections())
					{
						FByteView Payload = Required.DefaultPayload;
						if (Scene)
							if (const auto Snapshot = Scene->GetMaterialParameterCollection_RenderThread(Required.CollectionId))
							{
								if (!Snapshot->Layout.HasCompatibleSchema(Required)) { bReady = false; break; }
								Payload = Snapshot->Payload;
							}
						if (Payload.size() != Required.UniformLayout.UniformPayloadSize) { bReady = false; break; }
						Collections.push_back(Commands.CreateUniformBufferRange(Payload.data(), Payload.size()));
					}
				if (!bReady) break;
				const FResolvedStaticMeshView::FMaterialUniform Material{Item.Material.Surface, Item.Material.Uniform, Collections};
				FMeshDrawCommandBuildInput Input{Commands, *Item.Primitive, Draw, Item.Pipeline, Material,
					Item.Transform, ViewUniform, {}, Item.Id};
                const auto& GPU = SceneData.GPUScenePrimitives[Draw.PrimitiveIndex];
                if (Factory->SupportsGPUScene() && GPU.Buffers)
                { Input.GPUScene = GPU.Buffers->GetShaderParameters(); Input.InstanceIdOffset = GPU.InstanceIdOffset; }
				if (!LocalProcessor->BuildMeshDrawCommands(Batch, Input)) { bReady = false; break; }
				Item.Command = CommandPass.GetMeshDrawCommands().back().Command;
				Draws.push_back(std::move(Item));
			}
		});
		if (!bReady) { return {}; }
		if (Request.Overlays.size() > 65536) { return {}; }
		TShaderMapRef<FHitProxyOverlayFragmentShader> OverlayFragment;
		FBufferRHIRef OverlayBuffer;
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
					.CompareOp = View.DepthConvention == ESceneDepthConvention::ReversedZ ? ERHIDepthCompareOp::GreaterOrEqual : ERHIDepthCompareOp::LessOrEqual});
				Pipeline.PipelineLayout = OverlayFragment.GetPipelineLayout();
				OverlayPipelines[Foreground] = Pipeline;

			}
			std::vector<FHitProxyOverlayVertex> Vertices;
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
			const uint32 Bytes = uint32(Vertices.size() * sizeof(FHitProxyOverlayVertex));
			auto BufferDesc = FRHIBufferCreateDesc::CreateVertex("HitProxyOverlays", Bytes);
			BufferDesc.Usage |= EBufferUsageFlags::DestinationCopy;
			OverlayBuffer = GDynamicRHI->RHICreateBuffer(Commands, BufferDesc);
			if (!OverlayBuffer) { return {}; }
			Commands.WriteBuffer(OverlayBuffer, Vertices.data(), Bytes, 0);
		}
		const auto Color = RHICreateTexture(FRHITextureCreateDesc::Create2D("HitProxyIds", uint32(Width), uint32(Height), FHitProxyPixel::Format)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback));
		const auto Depth = RHICreateTexture(FRHITextureCreateDesc::Create2D("HitProxyDepth", uint32(Width), uint32(Height), EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		if (!Color || !Depth) { return {}; }
		FRDGBuilder Graph;
		auto Pass = Graph.AllocParameters<FHitProxyPassParameters>();
		Pass->RenderTargets[0] = {Graph.RegisterExternalTexture(Color, "HitProxyIds", ERHIAccess::Discard, ERHIAccess::TransferRead),
			{ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Pass->RenderTargets.DepthStencil = {Graph.RegisterExternalTexture(Depth, "HitProxyDepth", ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite),
			{ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		if (OverlayBuffer)
		{
			Pass->OverlayVertices = {Graph.RegisterExternalBuffer(OverlayBuffer, "HitProxyOverlays",
				ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead), 0, OverlayBuffer->GetSize(),
				ERDGUse::Read, ERHIAccess::VertexBufferRead};
		}
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 0.f);
		Raster.DepthStencilClearValue = FClearValueBinding(View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.f : 1.f, 0u);
		Graph.AddRasterPass(RDG_EVENT_NAME("HitProxies"), Pass,
			[Params = &Pass.Get(), &View, &Draws, &bReady, &OverlayPipelines, &OverlayOrder,
			 &Request, &OverlayIds, &OverlayFragment](FRHICommandListImmediate& Cmd) {
				Cmd.SetViewport(float(View.ViewRect.X), float(View.ViewRect.Y), 0.f, float(View.ViewRect.X + View.ViewRect.Width), float(View.ViewRect.Y + View.ViewRect.Height), 1.f);
				for (const auto& Item : Draws)
				{
					const auto* Command = Item.Command;
					if (!Command || !Command->SubmitDraw(Cmd)) { bReady = false; return; }
				}
				if (Params->OverlayVertices.Buffer)
				{
					Cmd.BindVertexBuffer(0, Params->OverlayVertices.Buffer->GetRHI(), 0);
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
		Graph.Execute(Commands);
		if (!bReady) { return {}; }
		FByteBuffer Pixels;
		if (!Commands.ReadTexture2D(Color, 0, 0, Pixels)) return {};
		const auto Map = FHitProxyMap::Create(uint32(Width), uint32(Height), std::move(Pixels));
		if (!Map) return {};
		if (Request.Cache)
			Request.Cache->Publish_RenderThread(MakeHitProxyMapKey(Scene, Request, Coordinator.GetGeneration_RenderThread(), bFrameDependent, MaterialKey, Config), Map, bFrameDependent, std::move(TextureLeases));
		return Map;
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
			auto GetFragmentShader(FMaterialShaderBlendModeKey) const -> FMeshPassFragmentShader override
			{
				FMeshPassFragmentShader Shader{&FHitProxyFragmentShader::StaticType(), +[](const FMeshMaterialShaderMap& Map) { return TMaterialShaderRef<FHitProxyFragmentShader>(Map).GetRHIShader(false); }};
				Shader.FixedModule = "HitProxy"; Shader.FixedRequest = "Surface.HitProxy";
				Shader.ResolveLayout = +[](const FMeshMaterialShaderMap& Map) -> const FCompiledSurfaceBindingLayout* { return &TMaterialShaderRef<FHitProxyFragmentShader>(Map).GetShader()->GetSurfaceLayout(); };
				return Shader;
			}
			auto GetPSOPrecacheVariants(const FSceneRenderPreparationConfig& Config, const FPSOPrecacheParams& Params) const -> std::vector<FMeshPSOPrecacheVariant> override
			{ return RasterVariants(Config, Params, 4, false, true); }
			auto DescribeMeshDraw(const FMeshPipelineState& State, FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
				FMaterialShaderBlendModeKey, bool bReversedZ) const -> FMeshPipelineDescription override
			{
				FMeshPipelineDescription Result{.RenderTargets = MakeHitProxyLayout(), .Topology = Topology, .Rasterizer = State.Rasterizer};
				Result.Rasterizer.PolygonMode = ERHIPolygonMode::Fill;
				Result.Depth.bEnableTest = Result.Depth.bEnableWrite = true;
				Result.Depth.CompareOp = bReversedZ ? ERHIDepthCompareOp::GreaterOrEqual : ERHIDepthCompareOp::LessOrEqual;
				return Result;
			}
		};
		auto CreatePickingMeshPassProcessor(int32 PSOCollectorIndex) -> std::unique_ptr<FMeshPassProcessor>
		{ return std::make_unique<FHitProxyPassMeshProcessor>(PSOCollectorIndex); }
		auto CreateHitProxyPSOCollector(ERHIFeatureLevel) -> std::unique_ptr<IPSOCollector>
		{ return CreatePickingMeshPassProcessor(FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, "HitProxy")); }
		const FRegisterPSOCollectorCreateFunction RegisterHitProxyPSO(&CreateHitProxyPSOCollector, EShadingPath::Deferred, "HitProxy");
		const FRegisterPassProcessorCreateFunction RegisterPickingMeshPass(&CreatePickingMeshPassProcessor, EShadingPath::Deferred, EMeshPipelinePass::HitProxy, EMeshPassFlags::None, RegisterHitProxyPSO.GetIndex());

	}
}
