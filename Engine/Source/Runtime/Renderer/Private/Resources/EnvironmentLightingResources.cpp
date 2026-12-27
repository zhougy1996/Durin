#include "Resources/EnvironmentLightingResources.h"
#include "Resources/RendererResources.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Renderers/ComputePass.h"
#include "Renderers/SceneEnvironment.h"
#include "Resources/DefaultTextureResources.h"

#include "Resources/RendererResourceRetirement.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "RDG/RDGParameterStruct.h"
#include "Resources/TextureSubresourceRange.h"
#include "SceneInfo.h"
#include "Misc/Time.h"
#include "Renderers/SceneViewPreparation.h"
#include "CoreGlobals.h"
#include "SceneViewProjection.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"
#include "Scene.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

namespace Durin
{
	auto ResolveSpecifiedEnvironmentCube_RenderThread(const FRHITextureReferenceRef& Reference) -> FRHITexture*
	{
		auto* Texture = Reference ? Reference->GetReferencedTexture_RenderThread() : nullptr;
		return Texture && Texture->GetDimension() == ETextureDimension::TextureCube
			&& Texture->GetFormat() == EPixelFormat::RGBA32_FLOAT && Texture->GetSizeX() <= 512 ? Texture : nullptr;
	}

	auto ImportSceneEnvironment(FRDGBuilder& Graph, const FSkyLightingGeneration* Environment,
		FRendererResources& Resources, FRHITexture* BrdfLut) -> FSceneEnvironmentInputs
	{
		const auto& Defaults = Resources.DefaultTextures;
		const auto Import = [&](std::string_view Name, FRHITexture* Texture) -> FRDGTextureParameter {
			const auto Handle = Graph.RegisterExternalTexture(FTextureRHIRef(Texture), Name,
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			if (!Texture) return {};
			return FRDGTextureParameter{Handle, GetFullTextureSubresourceRange(*Texture)};
		};
		const auto& SH = Environment ? Environment->IrradianceSH : Resources.BlackSkyIrradianceSH;
		return {
			.IrradianceSH = Graph.CreateSRV(Graph.RegisterExternalBuffer(SH, "Scene.Environment.SkyIrradianceSH",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead)),
			.Prefiltered = Import("Scene.Environment.Prefiltered", Environment ? Environment->Prefiltered.GetReference() : Defaults.GetCube_RenderThread()),
			.BrdfLut = Import("Scene.Environment.BrdfLut", BrdfLut ? BrdfLut : Defaults.Get_RenderThread(EDefaultTexture::Black)),
			.Sampler = Resources.EnvironmentLighting.GetSampler_RenderThread()
		};
	}

    namespace
    {
        class FSkyLightingShader final : public FGlobalShader
        {
        public:
            BEGIN_RDG_SHADER_PARAMETER_STRUCT(FSkyLightingShader, "SkyLightingPass", ERDGPassType::Compute)
                RDG_SHADER_TEXTURE_SRV(Source, "TextureCube")
                RDG_SHADER_SAMPLER(SourceSampler)
                RDG_SHADER_UNIFORM_BUFFER(Params)
                RDG_SHADER_TEXTURE_UAV(Output, "RWTexture2D", ERDGUse::Write, true)
            END_RDG_SHADER_PARAMETER_STRUCT()
            DURIN_DECLARE_GLOBAL_SHADER(FSkyLightingShader, FGlobalShader, "/Engine/SkyLighting", EShaderFrequency::Compute, "ComputeMain");
        };
        DURIN_IMPLEMENT_GLOBAL_SHADER(FSkyLightingShader);
        class FIntegrateEnvironmentBrdf final : public FGlobalShader
        {
        public:
            BEGIN_RDG_SHADER_PARAMETER_STRUCT(FIntegrateEnvironmentBrdf, "Environment.IntegrateBrdf", ERDGPassType::Compute)
                RDG_SHADER_TEXTURE_UAV(Output, "RWTexture2D", ERDGUse::Write, true)
            END_RDG_SHADER_PARAMETER_STRUCT()
            DURIN_DECLARE_GLOBAL_SHADER(FIntegrateEnvironmentBrdf, FGlobalShader, "/Engine/SkyLighting", EShaderFrequency::Compute, "IntegrateBrdf");
        };
        DURIN_IMPLEMENT_GLOBAL_SHADER(FIntegrateEnvironmentBrdf);

        class FProjectSkySH final : public FGlobalShader
        {
        public:
            BEGIN_RDG_SHADER_PARAMETER_STRUCT(FProjectSkySH, "Sky.ProjectSH", ERDGPassType::Compute)
                RDG_SHADER_TEXTURE_SRV(Source, "TextureCube")
                RDG_SHADER_SAMPLER(SourceSampler)
                RDG_SHADER_STORAGE_BUFFER(OutSkySH, ERDGUse::Write)
            END_RDG_SHADER_PARAMETER_STRUCT()
            DURIN_DECLARE_GLOBAL_SHADER(FProjectSkySH, FGlobalShader, "/Engine/SkyIrradianceSH", EShaderFrequency::Compute, "ProjectSkySH");
        };
        DURIN_IMPLEMENT_GLOBAL_SHADER(FProjectSkySH);

        auto GetEnvironmentShaderIdentity(const auto& Shader) -> FXxHash128
        {
            if (!Shader) return {};
            return Shader.GetShaderMap()->GetResource()->GetStage(Shader.GetShader()->GetResourceIndex()).GetShaderIdentity();
        }

        auto GetSkyLightingShaderIdentities()
        {
            const auto& Map = GetGlobalShaderMap();
            return std::array{GetEnvironmentShaderIdentity(Map.GetShader<FSkyLightingShader>()),
                GetEnvironmentShaderIdentity(Map.GetShader<FProjectSkySH>())};
        }

        const FGlobalShaderSetRegistration GSkyLightingShaderSet("Renderer", "SkyLighting.Compute",
            EShaderRequestEligibility::GameAndEditor, {&FSkyLightingShader::StaticType(), &FIntegrateEnvironmentBrdf::StaticType()});
        const FGlobalShaderSetRegistration GSkySHShaderSet("Renderer", "SkyLighting.ProjectSH",
            EShaderRequestEligibility::GameAndEditor, {&FProjectSkySH::StaticType()});

        struct FSkyLightingUniform
        {

            std::array<uint32,4> Dispatch{};
            FVector4f Filter{0};
        };
        BEGIN_RDG_PARAMETERS(FSkyCaptureTimingParameters)
        END_RDG_PARAMETERS();
        DEFINE_RDG_PARAMETERS(FSkyCaptureTimingParameters)

        BEGIN_RDG_PARAMETERS(FSkyMeshCaptureParameters)
            RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
            RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
            RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
        END_RDG_PARAMETERS();
        DEFINE_RDG_PARAMETERS(FSkyMeshCaptureParameters)

        enum class ECubeFilter : uint32 { Radiance, Specular };

        void AddCubeFilterPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
            const TShaderMapRef<FSkyLightingShader>& Shader, FRHISampler* Sampler,
            FRDGTextureSRVRef Source, FRDGTextureRef Output, ECubeFilter Filter, uint32 FirstFace = 0)
        {
            const bool bSpecular = Filter == ECubeFilter::Specular;
            const uint32 Levels = Output->Desc.NumMips;
            for (uint32 Mip = 0; Mip < Levels; ++Mip)
            {
                // Radiance integrates the previous level. GGX always samples the full source chain.
                const auto SourceView = !bSpecular && Mip > 0
                    ? Graph.CreateSRV(Output, {ERHITextureAspect::Color, Mip - 1, 1, 0, 6}) : Source;
                const uint32 Dimension = Output->Desc.Extent.x >> Mip;
                const uint32 Samples = bSpecular ? 128u : (Mip == 0 ? 1u : 2u);
                const float Roughness = bSpecular ? float(Mip) / (Levels - 1) : 0.f;
                const uint32 Groups = (Dimension + 7) / 8;
                for (uint32 Face = 0; Face < 6; ++Face)
                {
                    const FSkyLightingUniform Uniform{
                        .Dispatch = {uint32(Filter), Face, Dimension, Samples},
                        .Filter = {Roughness, float(SourceView->Texture->Desc.Extent.x), float(SourceView->Range.NumMips), 0}};
                    auto Parameters = Graph.AllocParameters<FSkyLightingShader::FParameters>();
                    Parameters->Source = SourceView;
                    Parameters->SourceSampler = Sampler;
                    Parameters->Params = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
                    Parameters->Output = Graph.CreateUAV(Output, {ERHITextureAspect::Color, Mip, 1, FirstFace + Face, 1});
                    RendererPrivate::AddComputePass(Graph, std::format("Environment.{}.Mip{}.Face{}",
                        bSpecular ? "Specular" : "Radiance", Mip, Face), Parameters, Shader, {Groups, Groups, 1});
                }
            }
        }

        constexpr uint32 SkySize = 128;
        constexpr uint32 SkyMipCount = std::bit_width(SkySize);
        constexpr auto SkyFilterFlags = ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage
            | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback;

        auto DescribeSkyCube(const char* Name) -> FRHITextureCreateDesc
        {
            return FRHITextureCreateDesc::CreateCube(Name).SetExtent(SkySize).SetNumMips(SkyMipCount)
                .SetFormat(EPixelFormat::RGBA16_FLOAT).SetFlags(SkyFilterFlags);
        }

        auto DescribeSkyCapture() -> FRHITextureCreateDesc
        {
            return FRHITextureCreateDesc::CreateCube("Sky.MeshCapture").SetExtent(SkySize)
                .SetFormat(EPixelFormat::RGBA16_FLOAT).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
        }

        auto DescribeSkyDepth() -> FRHITextureCreateDesc
        {
            return FRHITextureCreateDesc::Create2D("Sky.CaptureDepth", SkySize, SkySize, EPixelFormat::D32)
                .SetFlags(ETextureCreateFlags::DepthStencilTargetable);
        }

        auto CaptureSkyMeshes(FRHICommandListImmediate& Commands, FScene& Scene, FRendererResources& Resources, const FVector3& Origin, const FGPUTimingQueryRHIRef& Query) -> FTextureRHIRef
        {
            auto& Meshes = Resources.StaticMeshRenderer;
            auto& Allocator = Resources.RDGAllocator;
            constexpr uint32 Size = SkySize;
            const auto Cube = RHICreateTexture(DescribeSkyCapture());
            const auto Depth = RHICreateTexture(DescribeSkyDepth());
            if (!Cube || !Depth) return {};
            auto Views = std::make_shared<FRHITextureViewCache>();
            FRDGBuilder Graph;
            // A capture may be the first or only view to consume pending static commands.
            const auto Publication = Scene.UpdateAllPrimitiveSceneInfos(Graph, Resources);
            const auto ColorTarget = Graph.RegisterExternalTexture(Cube, "Sky.MeshCapture",
                ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead, Views);
            const auto DepthTarget = Graph.RegisterExternalTexture(Depth, "Sky.CaptureDepth",
                ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite);
            FGPUSceneDynamicContext Dynamic(Scene.GPUScene);
            struct FCaptureFace
            {
                FSceneView View;
                FMeshDrawCommandPassSet Resolved;
                bool bComplete = false;
                FSkyMeshCaptureParameters* Parameters = nullptr;
            };
            std::array<FCaptureFace, 6> Faces;
            const auto WaterData = Resources.GetWaterData(Graph, &Scene);
            const std::array<FVector3, 6> Forward{{{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}}};
            const std::array<FVector3, 6> Right{{{0,0,-1},{0,0,1},{1,0,0},{1,0,0},{1,0,0},{-1,0,0}}};
            const std::array<FVector3, 6> Up{{{0,1,0},{0,1,0},{0,0,-1},{0,0,1},{0,1,0},{0,1,0}}};
            const double MaterialTime = FTime::Seconds() - GStartTime;
            for (uint32 Face = 0; Face < 6; ++Face)
            {
                FMatrix Camera(1.0);
                Camera[0] = FVector4(Forward[Face], 0);
                Camera[1] = FVector4(Right[Face], 0);
                Camera[2] = FVector4(Up[Face], 0);
                Camera[3] = FVector4(Origin, 1);
                FSceneViewInitOptions Options;
                Options.ViewLocation = Origin;
                Options.ViewMatrix = glm::inverse(Camera);
                if (!SceneViewProjection::BuildPerspectiveProjection(90.0, 1.0, Options.NearClipDistance,
                    Options.FarClipDistance, Options.ProjectionMatrix)) return {};
                Options.FeatureLevel = Scene.GetFeatureLevel();
                Options.MaterialTimeSeconds = MaterialTime;
                auto& View = Faces[Face].View;
                auto& Resolved = Faces[Face].Resolved;
                View = FSceneView(Options);
                View.SetViewRectangle({0, 0, Size, Size});
                auto Visible = GatherAuxiliaryView(Scene, View, ERenderPreparationMode::SkyCapture, Publication);
                if (!Meshes.BuildMeshPasses(Scene, View, Visible, Dynamic, Resolved,
                    ERenderPreparationMode::SkyCapture)) return {};
            }

            if (!Dynamic.Upload(Graph)) return {};
            FSceneUniformBuffer SceneUniforms;
            SceneUniforms.Set(*Scene.GPUScene);
            const auto SceneUniformBuffer = SceneUniforms.GetBuffer(Graph);
            for (auto& Face : Faces)
            {
                auto& Resolved = Face.Resolved;
                if (!Resolved.GPUSceneView.MatchesSubmission(Dynamic)) return {};
                const auto& Sky = Resolved.Entries[static_cast<size_t>(RendererPrivate::EMeshPipelinePass::Sky)];
                if (Sky && !Sky->DispatchInstanceSetup(Graph, Dynamic, false, SceneUniformBuffer->GPUSceneNumAllocatedInstances)) return {};
            }
            // Transfer lists must be queued before the timing scope spanning all six faces.
            for (auto& Face : Faces)
            {
                Face.Parameters = Graph.AllocParameters<FSkyMeshCaptureParameters>();
                Face.Parameters->InstanceCulling.Scene = SceneUniformBuffer;
                if (auto* Sky = Face.Resolved.Find(RendererPrivate::EMeshPipelinePass::Sky);
                    Sky && !Sky->BuildRenderingCommands(Graph, Face.Parameters->InstanceCulling)) return {};
            }
            if (Query)
                Graph.AddPass(RDG_EVENT_NAME("Sky.MeshCapture.BeginTiming"), ERDGPassType::Graphics,
                    Graph.AllocParameters<FSkyCaptureTimingParameters>(),
                    [Query](FRHICommandListImmediate& Cmd) { Cmd.BeginGPUTimingQuery(Query); });

            FRDGRasterPassOptions Raster;
            Raster.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 1.f);
            for (uint32 Face = 0; Face < Faces.size(); ++Face)
            {
                auto& View = Faces[Face].View;
                auto& Resolved = Faces[Face].Resolved;
                auto& Parameters = Faces[Face].Parameters;
                Parameters->View = CreateViewUniformBuffer(Graph, View, EMaterialViewMode::Scene, WaterData);
                if (!Parameters->View.operator->()) return {};
                Parameters->RenderTargets[0] = {ColorTarget, {ERHITextureAspect::Color, 0, 1, Face, 1}, ERHIRenderTargetLoadAction::Clear};
                Parameters->RenderTargets.DepthStencil = {DepthTarget, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
                // Keep an unavailable face view recoverable before the capture is recorded.
                auto Desc = MakeDefaultTextureViewDesc(*Cube, ERHITextureViewUsage::ColorAttachment);
                Desc.Range = Parameters->RenderTargets[0].Range;
                if (!IsTextureViewDescValid(Cube, Desc)) return {};
                Graph.AddRasterPass(std::format("Sky.MeshCapture.Face{}", Face), Parameters,
                    [&Meshes, &View, &Resolved, &Complete = Faces[Face].bComplete](FRHICommandListImmediate& Cmd, const FSkyMeshCaptureParameters& Params) {
                        RendererPrivate::SetViewportAndScissor(Cmd, View.ViewRect);
                        Complete = Meshes.ExecutePass_RenderThread(Cmd, Resolved, RendererPrivate::EMeshPipelinePass::Sky,
                            EMeshBasePass::Opaque, View, &Params.InstanceCulling);
                    }, Raster);
            }
            Graph.Execute(Commands, &Allocator);
            if (!Dynamic.RegisterGraphUse(Graph) || !std::ranges::all_of(Faces, &FCaptureFace::bComplete))
            {
                if (Query) Commands.EndGPUTimingQuery(Query);
                return {};
            }
            return Cube;
        }

        auto Now() -> double
        {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    }
    FEnvironmentLightingResources::FEnvironmentLightingResources(FRendererResourceRetirementQueue& InRetirement)
        : Retirement(InRetirement) {}
    FEnvironmentLightingResources::~FEnvironmentLightingResources() = default;

    auto FSkyLightingCaptureSchedule::CanAttempt(const FSkyLightingRequestKey& Request, double Time,
        bool bExplicitCapture, double RefreshInterval) const -> bool
    {
        if (FailedRequest == Request && Time < RetryAfter) return false;
        return bExplicitCapture || Time - LastSubmission >= RefreshInterval;
    }

    auto FSkyLightingCaptureSchedule::Fail(const FSkyLightingRequestKey& Request, double Time, double RetryInterval) -> void
    {
        FailedRequest = Request;
        RetryAfter = Time + RetryInterval;
    }

    auto FSkyLightingCaptureSchedule::Submit(double Time) -> void
    {
        LastSubmission = Time;
        FailedRequest.reset();
    }

    auto FSkyLightingSceneState::PollJob(bool bCurrentAuthority,
        const std::shared_ptr<FSkyLightUpdateStatus>& Status, double Milliseconds)
        -> std::optional<FSkyLightingJob>
    {
        if (!Job) return {};
        const auto Completion = Job->Completion.GetState();
        if (Completion == ERHIGPUSubmissionState::Pending || Completion == ERHIGPUSubmissionState::Submitted)
            return {};
        if (bCurrentAuthority)
        {
            if (Completion == ERHIGPUSubmissionState::Complete)
            {
                Published = Job->Output;
                if (Status)
                {
                    Status->PublishedRevision = Published->Revision;
                    Status->CaptureTime = Published->CaptureTime;
                    Status->UpdateMilliseconds = Milliseconds;
                    Status->CompletedUpdates.fetch_add(1, std::memory_order_release);
                    Status->State = ESkyLightUpdateState::Ready;
                }
            }
            else if (Status) Status->State = ESkyLightUpdateState::Failed;
        }
        return std::exchange(Job, std::nullopt);
    }

    auto FEnvironmentLightingResources::GetSampler_RenderThread() -> FRHISampler*
    {
        CheckRenderingThread();
        if (!Sampler) Sampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());
        return Sampler.GetReference();
    }

    auto FEnvironmentLightingResources::GetBrdfLut_RenderThread(FRHICommandListImmediate& Commands,
        FRendererRDGAllocator& Allocator) -> FRHITexture*
    {
        CheckRenderingThread();
        const auto Shader = GetGlobalShaderMap().GetShader<FIntegrateEnvironmentBrdf>();
        const auto Identity = GetEnvironmentShaderIdentity(Shader);
        if (BrdfLut && BrdfShaderIdentity == Identity) return BrdfLut.GetReference();
        constexpr uint32 Size = 128;
        const auto Desc = FRHITextureCreateDesc::Create2D("Environment.BrdfLut", Size, Size, EPixelFormat::RGBA16_FLOAT)
            .SetFlags(SkyFilterFlags);
        if (!Shader.GetRHIShader(false) || !GDynamicRHI->RHIIsTextureSupported(Desc)) return nullptr;

        if (BrdfLut) RetirePublished_RenderThread(Commands, std::make_shared<FTextureRHIRef>(std::move(BrdfLut)));
        // The graphics queue orders integration before all readers, independently of scene jobs.
        FRDGBuilder Graph;
        auto Output = Graph.CreateTexture({.Texture = Desc}, "Environment.BrdfLut");
        auto Parameters = Graph.AllocParameters<FIntegrateEnvironmentBrdf::FParameters>();
        Parameters->Output = Graph.CreateUAV(Output, {ERHITextureAspect::Color, 0, 1, 0, 1});
        RendererPrivate::AddComputePass(Graph, "Environment.IntegrateBrdf", Parameters, Shader, {Size / 8, Size / 8, 1});
        Graph.QueueTextureExtraction(Output, &BrdfLut, ERHIAccess::GraphicsShaderRead);
        Graph.Execute(Commands, &Allocator);
        BrdfShaderIdentity = Identity;
        return BrdfLut.GetReference();
    }

    auto FEnvironmentLightingResources::RetirePublished_RenderThread(FRHICommandListImmediate& Commands,
        std::shared_ptr<const void> Owner) -> void
    {
        if (!Owner) return;
        // Producer completion alone does not cover later view submissions.
        auto Completion = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
        Commands.EndGPUSubmission();
        Retirement.Retire(std::move(Owner), std::move(Completion));
        Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::SubmitToGPU);
    }

    auto FEnvironmentLightingResources::ReleaseReflections_RenderThread(FRHICommandListImmediate& Commands,
        FReflectionEnvironmentSceneData& Data) -> void
    {
        RetirePublished_RenderThread(Commands, std::move(Data.Published));
        if (auto Job = std::move(Data.Pending)) Retirement.Retire(Job, Job->Completion);
        Data.Array = nullptr;
        Data.Slots = {};
    }

    auto FEnvironmentLightingResources::UpdateReflections_RenderThread(FRHICommandListImmediate& Commands,
        FReflectionEnvironmentSceneData& Data, FRendererRDGAllocator& Allocator) -> bool
    {
        if (Data.Registered.empty())
        {
            if (Data.Array) ReleaseReflections_RenderThread(Commands, Data);
            return false;
        }
        const auto* Caps = GDynamicRHI->RHIGetCapabilities();
        if (!Caps->bSupportsSkyLighting || !EnumHasAnyFlags(Caps->SupportedTextureDimensions,
            ERHITextureDimensionFlags::TextureCubeArray)) return false;

        const auto Shader = GetGlobalShaderMap().GetShader<FSkyLightingShader>();
        const auto Identity = GetEnvironmentShaderIdentity(Shader);
        // Hold a completed candidate until the new snapshot has adopted it, if still selected.
        std::shared_ptr<const FReflectionSlot> Finished;
        if (Data.Pending)
        {
            const auto Status = Data.Pending->Completion.GetState();
            if (Status == ERHIGPUSubmissionState::Complete) Finished = std::move(Data.Pending);
            else if (Status != ERHIGPUSubmissionState::Pending && Status != ERHIGPUSubmissionState::Submitted)
            {
                auto Job = std::move(Data.Pending);
                Retirement.Retire(Job, Job->Completion);
            }
        }

        std::array<FReflectionCaptureBinding, FReflectionEnvironmentSceneData::Capacity> Selected;
        size_t Count = 0, Admitted = 0;
        FRHITexture* Missing = nullptr;
        bool Loading = false;
        for (const auto& Proxy : Data.Registered)
        {
            if (Admitted == Selected.size()) break;
            if (!Proxy->Texture || Proxy->Texture->IsDefaultTexture()) { Loading = true; continue; }
            auto* Source = ResolveSpecifiedEnvironmentCube_RenderThread(Proxy->Texture);
            if (!Source) continue;
            ++Admitted;
            std::shared_ptr<const FReflectionSlot> Match;
            for (const auto& Weak : Data.Slots)
            {
                auto Slot = Weak.lock();
                if (Slot && Slot->Source.GetReference() == Source && Slot->FilterIdentity == Identity
                    && Slot != Data.Pending && Slot->Completion.IsComplete())
                {
                    Match = std::move(Slot);
                    break;
                }
            }
            if (Match) Selected[Count++] = {Proxy, std::move(Match)};
            else if (!Missing) Missing = Source;
        }
        const auto Bindings = std::span(Selected).first(Count);
        if (Data.Published ? !std::ranges::equal(*Data.Published, Bindings) : Count != 0)
        {
            RetirePublished_RenderThread(Commands, std::move(Data.Published));
            if (Count) Data.Published = std::make_shared<FReflectionCaptureList>(Bindings.begin(), Bindings.end());
        }
        if (Data.Pending) return true;
        if (!Missing) return Loading;
        const auto Free = std::ranges::find_if(Data.Slots, [](const auto& Slot) { return Slot.expired(); });
        if (Free == Data.Slots.end() || !Shader.GetRHIShader(false) || !GetSampler_RenderThread()) return true;
        if (!Data.Array)
        {
            const auto Desc = FRHITextureCreateDesc::CreateCubeArray("ReflectionEnvironment")
                .SetExtent(SkySize).SetNumMips(SkyMipCount).SetArraySize(Data.Capacity * TextureCubeFaceCount)
                .SetFormat(EPixelFormat::RGBA16_FLOAT)
                .SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage);
            if (!GDynamicRHI->RHIIsTextureSupported(Desc)) return false;
            Data.Array = GDynamicRHI->RHICreateTexture(Commands, Desc);
            Commands.Transition({Data.Array, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead});
        }
        const uint32 Index = static_cast<uint32>(Free - Data.Slots.begin());
        FRDGBuilder Graph;
        const auto Input = Graph.RegisterExternalTexture(FTextureRHIRef(Missing), "Reflection.Source",
            ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
        const auto Output = Graph.RegisterExternalTexture(Data.Array, "Reflection.Cubes",
            ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
        AddCubeFilterPasses(Graph, Commands, Shader, Sampler.GetReference(),
            Graph.CreateSRV(Input, GetFullTextureSubresourceRange(*Missing)), Output, ECubeFilter::Specular,
            Index * TextureCubeFaceCount);
        Graph.Execute(Commands, &Allocator);
        Commands.SwitchPipeline(ERHIPipeline::Graphics);
        Data.Pending = std::make_shared<FReflectionSlot>(Data.Array, FTextureRHIRef(Missing), Identity, Index,
            Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics}));
        *Free = Data.Pending;
        Commands.EndGPUSubmission();
        Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::SubmitToGPU);
        return true;
    }

    auto FEnvironmentLightingResources::UpdateScene_RenderThread(FRHICommandListImmediate& Commands,
        FScene& Scene, FRendererResources& Resources) -> void
    {
        CheckRenderingThread();
        const double CPUStart=Now();
        std::erase_if(Scenes, [](const auto& Entry) { return Entry.expired(); });
        if (std::none_of(Scenes.begin(), Scenes.end(), [&](const auto& Entry) { return Entry.lock()==Scene.EnvironmentLighting; }))
            Scenes.emplace_back(Scene.EnvironmentLighting);
        auto& State = *Scene.EnvironmentLighting;
        auto& S = State.Sky;
        State.bReflectionsPending = UpdateReflections_RenderThread(Commands, State.Reflections, Resources.RDGAllocator);
        S.bUpdatePending = false;
        const auto Light=Scene.GetSkyLight_RenderThread();
        const auto PendingLight=Scene.GetSkyLight_RenderThread(false);

        const bool Captured=Light && Light->SourceMode==ESkyLightSourceMode::CapturedSky;
        FRHITexture* Source=Light && Light->Texture ? Light->Texture->GetReferencedTexture_RenderThread() : nullptr;
        const auto ShaderIdentities = GetSkyLightingShaderIdentities();
        const auto HasAuthority=[&](const FSkyLightingGeneration& G) {
            return Light && G.Owner==Light->InstanceId && G.SourceEpoch==Light->SourceEpoch
                && (Captured || G.Source.GetReference()==Source) && G.ShaderIdentities==ShaderIdentities;
        };
        if (S.Published && !HasAuthority(*S.Published))
        {
            RetirePublished_RenderThread(Commands, std::move(S.Published));
            S.Schedule = {};
        }
        if (S.Job)
        {
            const bool Current = HasAuthority(*S.Job->Output);
            const auto Timing = S.Job->Query && S.Job->Completion.IsComplete()
                ? GDynamicRHI->RHIGetGPUTimingResult(S.Job->Query) : FRHIGPUTimingResult{};
            auto Previous = S.Published;
            if (auto Finished = S.PollJob(Current, Light ? Light->UpdateStatus : nullptr,
                Timing.State == ERHIGPUTimingResultState::Ready ? double(Timing.DurationNanoseconds)/1.e6 : -1.0))
            {
                if (Current && !Finished->Completion.IsComplete() && Light)
                    S.Schedule.Fail({Finished->Output->Owner, Finished->Output->SourceEpoch,
                        Finished->Output->Request},
                        Now(), Light->RefreshInterval);
                if (S.Published != Previous) RetirePublished_RenderThread(Commands, std::move(Previous));
                Retirement.Retire(Finished->Output, Finished->Completion);
            }
            if (S.Job) { S.bUpdatePending = true; return; }
        }
        const auto MeasureImages=[&]() {
            std::erase_if(S.Generations,[](const auto& Entry) { return Entry.expired(); });
            std::unordered_set<FRHITexture*> Images;
            uint64 LightingBytes=0, SourceBytes=0;
            const auto Add=[&](FRHITexture* Texture,uint64& Bytes) {
                if (Texture && Images.insert(Texture).second) Bytes+=Texture->GetBackendAllocationBytes();
            };
            for (const auto& Entry:S.Generations) if (const auto G=Entry.lock())
            {
                Add(G->Radiance,LightingBytes); Add(G->Prefiltered,LightingBytes);
                Add(G->Source,SourceBytes);
            }
            if (Light) Light->UpdateStatus->RetainedImageBytes.store(LightingBytes);
            return std::pair(LightingBytes,SourceBytes);
        };
        // Request shaders/PSOs even while the source texture or sky provider is
        // loading. The ordinary scene selection still requires valid inputs.
        const auto PreparationLight = Light ? Light : PendingLight;
        if (!PreparationLight) return;
        const double Time=Now();
        const bool Manual=!Light || !S.Published || S.Published->Request!=Light->RequestSerial;
        // Material animation and texture updates can change a mesh without a scene edit.
        if (Light && !Manual && !(Light->bAutomaticRefresh && Captured))
        {
            // A lower-priority ready light may be used while the preferred
            // source loads. Keep observing its stable texture reference.
            S.bUpdatePending = PendingLight != Light;
            Light->UpdateStatus->SteadyCPUMilliseconds.store((Now()-CPUStart)*1000);
            return;
        }
        S.bUpdatePending = true;
        const FSkyLightingRequestKey Request{PreparationLight->InstanceId, PreparationLight->SourceEpoch,
            PreparationLight->RequestSerial};
        if (!S.Schedule.CanAttempt(Request, Time, Manual, PreparationLight->RefreshInterval))
        {
            PreparationLight->UpdateStatus->SteadyCPUMilliseconds.store((Now()-CPUStart)*1000);
            return;
        }
        const auto* Caps=GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
        if (!Caps || !Caps->bSupportsSkyLighting
            || !GDynamicRHI->RHIIsTextureSupported(DescribeSkyCube("Sky.Prefiltered"))
            || (Captured && (!GDynamicRHI->RHIIsTextureSupported(DescribeSkyCapture())
                || !GDynamicRHI->RHIIsTextureSupported(DescribeSkyDepth()))))
        {
            PreparationLight->UpdateStatus->State = ESkyLightUpdateState::Unsupported;
            S.bUpdatePending = false;
            return;
        }
        const auto FilterShader = GetGlobalShaderMap().GetShader<FSkyLightingShader>();
        const auto ProjectShader = GetGlobalShaderMap().GetShader<FProjectSkySH>();
        if (!FilterShader.GetRHIShader(false) || !ProjectShader.GetRHIShader(false) || !GetSampler_RenderThread())
        {
            PreparationLight->UpdateStatus->State = ESkyLightUpdateState::Failed;
            S.Schedule.Fail(Request, Time, PreparationLight->RefreshInterval);
            return;
        }
        if (!Light) return;
        // Reserve a conservative 4 MiB including alignment for the fixed output
        // envelope before allocation. Count exports and consumers, not RDG pool entries.
        const auto [LightingBytes,SourceBytes]=MeasureImages();
        const bool SourceRetained=std::any_of(S.Generations.begin(),S.Generations.end(),[&](const auto& Entry) {
            const auto G=Entry.lock(); return G && G->Source.GetReference()==Source;
        });
        const uint64 NewSourceBytes=!Captured && Source && !SourceRetained ? Source->GetBackendAllocationBytes() : 0;
        if (LightingBytes+4ull*1024*1024>16ull*1024*1024
            || LightingBytes+SourceBytes+NewSourceBytes+4ull*1024*1024>64ull*1024*1024)
        {
            Light->UpdateStatus->State.store(ESkyLightUpdateState::Backpressure);
            return;
        }
        Light->UpdateStatus->State.store(ESkyLightUpdateState::Pending);
        auto Candidate=std::make_shared<FSkyLightingGeneration>();
        Candidate->ShaderIdentities=ShaderIdentities; Candidate->Owner=Light->InstanceId;
        Candidate->SourceEpoch=Light->SourceEpoch;
        Candidate->Revision = Captured ? Light->UpdateStatus->CompletedUpdates.load() + 1 : 0;
        Candidate->Request = Light->RequestSerial;
        Candidate->Source=Captured ? nullptr : Source; Candidate->CaptureTime=Time;
        const bool bTiming = Light->bMeasureGPUTime && ShouldSampleRHIGPUTiming();
        auto Query = bTiming ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
        FRDGBuilder Graph;
        FTextureRHIRef Capture;
        if (Captured)
        {
            Capture = CaptureSkyMeshes(Commands, Scene, Resources, Light->CaptureOrigin, Query);
            if (!Capture) return;
            Source = Capture;
        }
        else if (Query) Commands.BeginGPUTimingQuery(Query);
        auto Input=Graph.RegisterExternalTexture(FTextureRHIRef(Source),"Sky.Source",
            ERHIAccess::GraphicsShaderRead,ERHIAccess::GraphicsShaderRead);
        auto LightingSource = Graph.CreateSRV(Input, {ERHITextureAspect::Color, 0, Source->GetNumMips(), 0, 6});
        const auto CreateCube = [&](const char* Name) {
            return Graph.CreateTexture({.Texture = DescribeSkyCube(Name)}, Name);
        };
        if (Captured)
        {
            const auto Radiance=CreateCube("Sky.Radiance");
            AddCubeFilterPasses(Graph, Commands, FilterShader, Sampler.GetReference(), LightingSource, Radiance, ECubeFilter::Radiance);
            Graph.QueueTextureExtraction(Radiance,&Candidate->Radiance,ERHIAccess::GraphicsShaderRead);
            LightingSource = Graph.CreateSRV(Radiance, {ERHITextureAspect::Color, 0, SkyMipCount, 0, 6});
        }
        const auto IrradianceSH = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(sizeof(FSkyIrradianceSH), sizeof(FVector4f),
            EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy)},
            "Sky.IrradianceSH");
        auto Projection = Graph.AllocParameters<FProjectSkySH::FParameters>();
        Projection->Source = LightingSource;
        Projection->SourceSampler = Sampler.GetReference();
        Projection->OutSkySH = Graph.CreateUAV(IrradianceSH);
        RendererPrivate::AddComputePass(Graph, "Sky.ProjectSH", Projection,
            ProjectShader, {1, 1, 1});
        Graph.QueueBufferExtraction(IrradianceSH, &Candidate->IrradianceSH, ERHIAccess::GraphicsShaderRead);

        const auto Prefiltered=CreateCube("Sky.Prefiltered");
        AddCubeFilterPasses(Graph, Commands, FilterShader, Sampler.GetReference(), LightingSource, Prefiltered, ECubeFilter::Specular);
        Graph.QueueTextureExtraction(Prefiltered,&Candidate->Prefiltered,ERHIAccess::GraphicsShaderRead);

        Graph.Execute(Commands, &Resources.RDGAllocator);
        if (Query) Commands.EndGPUTimingQuery(Query);
        Commands.SwitchPipeline(ERHIPipeline::Graphics);
        auto Completion = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
        Commands.EndGPUSubmission();
        S.Job = FSkyLightingJob{Candidate, std::move(Completion), std::move(Query)};
        S.Schedule.Submit(Time);
        S.Generations.push_back(Candidate);
        MeasureImages();
        Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::SubmitToGPU);
    }
    auto FEnvironmentLightingResources::GetSceneBinding_RenderThread(const FScene* Scene) const
        -> std::shared_ptr<const FSkyLightingGeneration>
    {
        CheckRenderingThread();
        const auto Result = Scene ? Scene->EnvironmentLighting->Sky.Published : nullptr;
        return Result && Result->ShaderIdentities == GetSkyLightingShaderIdentities() ? Result : nullptr;
    }
    auto FEnvironmentLightingResources::ReleaseScene_RenderThread(FRHICommandListImmediate& Commands, FScene& Scene) -> void
    {
        CheckRenderingThread();
        ReleaseEnvironment_RenderThread(Commands, *Scene.EnvironmentLighting);
    }

    auto FEnvironmentLightingResources::ReleaseEnvironment_RenderThread(FRHICommandListImmediate& Commands, FEnvironmentLightingSceneState& State) -> void
    {
        auto& Data = State.Reflections;
        ReleaseReflections_RenderThread(Commands, Data);
        State.bReflectionsPending = false;
        auto& S = State.Sky;
        RetirePublished_RenderThread(Commands, std::move(S.Published));
        if (S.Job)
        {
            Retirement.Retire(S.Job->Output, S.Job->Completion);
            S.Job.reset();
        }
        S.Schedule = {};
        S.bUpdatePending = false;
        // Keep the weak inventory across logical invalidation: physical leases still count.
    }
    auto FEnvironmentLightingResources::ReleaseResources_RenderThread(FRHICommandListImmediate& Commands) -> void
    {
        CheckRenderingThread();
        for (auto& Entry : Scenes)
            if (auto Scene = Entry.lock()) ReleaseEnvironment_RenderThread(Commands, *Scene);
        if (Sampler || BrdfLut)
            RetirePublished_RenderThread(Commands,
                std::make_shared<std::pair<FSamplerRHIRef, FTextureRHIRef>>(std::move(Sampler), std::move(BrdfLut)));
    }
}
