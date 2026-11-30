#include "Resources/EnvironmentLightingResources.h"
#include "RDG/RDG.h"
#include "Renderers/SceneEnvironment.h"
#include "Resources/DefaultTextureResources.h"
#include "RenderResourceCreation.h"

#include "Resources/RendererResourceRetirement.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/RendererResourceDiagnostics.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/SceneVisibility.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Resources/RenderTargetLayouts.h"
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
	auto ImportSceneEnvironment(FRDGBuilder& Graph, const FSkyLightingGeneration* Environment,
		const FDefaultTextureResources& Defaults) -> FSceneEnvironmentInputs
	{
		const bool bUseSky = Environment && Environment->Irradiance && Environment->Prefiltered
			&& Environment->BrdfLut && Environment->Sampler;
		const auto Import = [&](std::string_view Name, FRHITexture* Texture) -> std::optional<FRDGTextureParameter> {
			const auto Handle = Graph.RegisterExternalTexture(FTextureRHIRef(Texture), Name,
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			if (!Texture) return std::nullopt;
			return FRDGTextureParameter{Handle,
				{GetTextureAspects(Texture->GetFormat()), 0, Texture->GetNumMips(), 0, Texture->GetArraySize()}};
		};
		return {
			.Irradiance = Import("Scene.Environment.Irradiance", bUseSky ? Environment->Irradiance.GetReference() : Defaults.GetCube_RenderThread()),
			.Prefiltered = Import("Scene.Environment.Prefiltered", bUseSky ? Environment->Prefiltered.GetReference() : Defaults.GetCube_RenderThread()),
			.BrdfLut = Import("Scene.Environment.BrdfLut", bUseSky ? Environment->BrdfLut.GetReference() : Defaults.Get_RenderThread(EDefaultTexture::Black)),
			.Sampler = bUseSky ? Environment->Sampler.GetReference() : nullptr
		};
	}

    namespace
    {
        class FSkyLightingShader final : public FGlobalShader
        {
        public:
            DURIN_BEGIN_SHADER_PARAMETERS(FSkyLightingShader)
                DURIN_SHADER_PARAMETER_TEXTURE_VIEW(Source);
                DURIN_SHADER_PARAMETER_SAMPLER(SourceSampler);
                DURIN_SHADER_PARAMETER_UNIFORM_BUFFER(Params);
                DURIN_SHADER_PARAMETER_STORAGE_IMAGE_VIEW(Output);
            DURIN_END_SHADER_PARAMETERS();
            DURIN_DECLARE_GLOBAL_SHADER(FSkyLightingShader, FGlobalShader, "/Engine/SkyLighting", EShaderFrequency::Compute, "ComputeMain");
        };
        DURIN_IMPLEMENT_GLOBAL_SHADER(FSkyLightingShader);
        auto GetSkyLightingShaderKey(const TShaderMapRef<FSkyLightingShader>& Shader) -> FXxHash128
        {
            return Shader ? Shader.GetShaderMap()->GetCacheKey() : FXxHash128{};
        }

        const FGlobalShaderSetRegistration GSkyLightingShaderSet("Renderer", "SkyLighting.Compute",
            EShaderRequestEligibility::GameAndEditor, {&FSkyLightingShader::StaticType()});

        struct FSkyLightingUniform
        {

            std::array<uint32,4> Dispatch{};
            FVector4f Filter{0};
        };
        struct FPassParameters
        {
            FRDGTextureParameter Source, Output;
            static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
            {
                static const std::array Members{
                    MakeRDGTextureReadMetadata<FPassParameters, FRDGTextureParameter, ERDGPassType::Compute>(
                        "Source", offsetof(FPassParameters, Source)),
                    MakeRDGComputeTextureWriteMetadata<FPassParameters, FRDGTextureParameter>(
                        "Output", offsetof(FPassParameters, Output))};
                static const auto Metadata = MakeInlineRDGParametersMetadata<FPassParameters>("SkyLightingPass", Members);
                return &Metadata;
            }
        };
        auto CaptureSkyMeshes(FRHICommandListImmediate& Commands, FScene& Scene, FStaticMeshRenderer& Meshes,
            FRendererRDGAllocator& Allocator, const FVector3& Origin) -> FTextureRHIRef
        {
            constexpr uint32 Size = 128;
            const auto Cube = RHICreateTexture(FRHITextureCreateDesc::CreateCube("Sky.MeshCapture").SetExtent(Size)
                .SetFormat(EPixelFormat::RGBA16_FLOAT).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
            const auto Depth = RHICreateTexture(FRHITextureCreateDesc::Create2D("Sky.CaptureDepth", Size, Size, EPixelFormat::D32)
                .SetFlags(ETextureCreateFlags::DepthStencilTargetable));
            if (!Cube || !Depth) return {};
            const std::array Begin{
                FRHITextureTransition::Whole(Cube, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite),
                FRHITextureTransition::Whole(Depth, ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite)};
            Commands.TransitionTextures(Begin);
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
                    Options.FarClipDistance, Options.DepthConvention, Options.ProjectionMatrix)) return {};
                Options.FeatureLevel = Scene.GetFeatureLevel();
                Options.MaterialTimeSeconds = MaterialTime;
                FSceneView View(Options);
                View.SetViewRectangle({0, 0, Size, Size});
                FViewRenderTelemetry Telemetry;
                const auto Visible = PrepareSceneVisibility(Scene, View, Telemetry);
                const auto Prepared = PrepareStaticMeshView_RenderThread(Commands, Visible.SceneInfos, View,
                    ERasterMode::Solid, ERenderPreparationMode::SkyCapture);
                FResolvedStaticMeshView Resolved;
                auto Dynamic = std::make_shared<FGPUSceneDynamicContext>(Scene.GPUScene);
                Resolved.GPUSceneDynamicContext = Dynamic;
                Resolved.GPUScenePrimitives = CollectGPUScenePrimitives(Prepared, Dynamic);
                if (Resolved.GPUScenePrimitives.size() != Prepared.Primitives.size()
                    || !Dynamic->UploadImmediate(Commands, Allocator)
                    || !Meshes.PrepareResources_RenderThread(Commands, Prepared, Resolved, true)) return {};
                std::vector<RendererPrivate::FStaticMeshCommandBuildRequest> Requests;
                RendererPrivate::FMeshDrawCommandBindingCache Bindings;
                if (!Meshes.PrepareUniforms_RenderThread(Commands, &Scene, View, Prepared, Resolved, Requests, false, false)) return {};
                if (!Requests.empty()) FPrimitiveSceneInfo::BuildCachedMeshDrawCommands(Scene, Requests, Bindings);
                if (!Meshes.BindDrawPasses_RenderThread(Commands, Bindings, Prepared, Resolved, {})
                    || !RendererPrivate::SetupMeshDrawCommands(Commands, Prepared, Resolved, false, nullptr)) return {};
                auto Desc = MakeDefaultTextureViewDesc(*Cube, ERHITextureViewUsage::ColorAttachment);
                Desc.Dimension = ERHITextureViewDimension::Texture2D;
                Desc.Range = {ERHITextureAspect::Color, 0, 1, Face, 1};
                const auto Attachment = GDynamicRHI->RHICreateTextureView(Cube, Desc);
                if (!Attachment) return {};
                FRHIRenderPassInfo Pass;
                Pass.RenderTargetLayout = RenderTargetLayouts::MakeGraphSceneTargets();
                Pass.ColorRenderTargets[0] = Cube;
                Pass.ColorRenderTargetViews[0] = Attachment;
                Pass.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 1.f);
                Pass.DepthStencilRenderTarget = Depth;
                Pass.DepthStencilClearValue = FClearValueBinding(1.f, 0u);
                Commands.BeginRenderPass(Pass, "Sky.MeshCapture");
                RendererPrivate::SetViewportAndScissor(Commands, View.ViewRect);
                Meshes.ExecutePass_RenderThread(Commands, Resolved, {RendererPrivate::EMeshPipelinePass::Sky}, EMeshBasePass::Opaque, View);
                Commands.EndRenderPass();
                if (Resolved.Observations.SuccessfulDraws != Prepared.Opaque.size()) return {};
            }
            const std::array End{FRHITextureTransition::Whole(Cube, ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::GraphicsShaderRead)};
            Commands.TransitionTextures(End);
            return Cube;
        }

        auto Now() -> double
        {
            return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    }
    struct FEnvironmentLightingResources::FState
    {
        TShaderMapRef<FSkyLightingShader> Shader;
        FComputePipelineStateInitializer PipelineInitializer;
        FSamplerRHIRef Sampler;
        FTextureRHIRef Lut;
    };
    FEnvironmentLightingResources::FEnvironmentLightingResources(FRendererResourceRetirementQueue& InRetirement)
        : Retirement(InRetirement), State(std::make_unique<FState>()) {}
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

    auto FEnvironmentLightingResources::PrepareResources_RenderThread() -> ERenderResourceAvailability
    {
        CheckRenderingThread();
        const auto Shader = GetGlobalShaderMap().GetShader<FSkyLightingShader>();
        auto* ComputeShader = Shader.GetRHIShader(false);
        if (!ComputeShader) return ERenderResourceAvailability::Failed;
        if (GetSkyLightingShaderKey(State->Shader) != GetSkyLightingShaderKey(Shader))
            State->Lut = nullptr;
        State->Shader = Shader;
        FComputePipelineStateInitializer Initializer;
        Initializer.ComputeShader = ComputeShader;
        Initializer.PipelineLayout = Shader.GetPipelineLayout();
        State->PipelineInitializer = Initializer;
        if (!State->Sampler) State->Sampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());
        if (!State->Sampler) return ERenderResourceAvailability::Failed;
        if (FRenderPipelinePreparationBatch::ShouldPrecachePipelines())
        {
            auto Request = PipelineStateCache::PrecacheComputePipelineState(State->PipelineInitializer, "SkyLightingCompute");
            if (!Request) return ERenderResourceAvailability::Failed;
            FRenderPipelinePreparationBatch::Add(Request);
            if (Request->GetState() == ERHIPipelineState::Failed || Request->GetState() == ERHIPipelineState::Canceled)
                return ERenderResourceAvailability::Failed;
        }
		return ERenderResourceAvailability::Ready;
	}

	auto FEnvironmentLightingResources::RetirePublished_RenderThread(FRHICommandListImmediate& Commands, std::shared_ptr<const FSkyLightingGeneration> Generation) -> void
	{
        if (!Generation) return;
        // Cover every prior consumer, including views recorded after the filter job.
        auto Completion = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
        Commands.EndGPUSubmission();
        Retirement.Retire(std::move(Generation), std::move(Completion));
        Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::SubmitToGPU);
    }

    auto FEnvironmentLightingResources::UpdateScene_RenderThread(FRHICommandListImmediate& Commands,
        FScene& Scene, FRendererRDGAllocator& Allocator, FStaticMeshRenderer& Meshes) -> void
    {
        CheckRenderingThread();
        const double CPUStart=Now();
        std::erase_if(Scenes, [](const auto& Entry) { return Entry.expired(); });
        if (std::none_of(Scenes.begin(), Scenes.end(), [&](const auto& Entry) { return Entry.lock()==Scene.SkyLighting; }))
            Scenes.emplace_back(Scene.SkyLighting);
        auto& S=*Scene.SkyLighting;
        S.bUpdatePending = false;
        const auto Light=Scene.GetSkyLight_RenderThread();
        const auto PendingLight=Scene.GetSkyLight_RenderThread(false);

        const bool Captured=Light && Light->SourceMode==ESkyLightSourceMode::CapturedSky;
        FRHITexture* Source=Light && Light->Texture ? Light->Texture->GetReferencedTexture_RenderThread() : nullptr;
        const auto ShaderMapKey = GetSkyLightingShaderKey(GetGlobalShaderMap().GetShader<FSkyLightingShader>());
        const auto HasAuthority=[&](const FSkyLightingGeneration& G) {
            return Light && G.Owner==Light->InstanceId && G.SourceEpoch==Light->SourceEpoch
                && (Captured || G.Source.GetReference()==Source) && G.ShaderMapKey==ShaderMapKey;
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
                if (Finished->Completion.IsComplete() && Finished->Output->ShaderMapKey == ShaderMapKey)
                    State->Lut = Finished->Output->BrdfLut;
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
            Add(State->Lut,LightingBytes);
            for (const auto& Entry:S.Generations) if (const auto G=Entry.lock())
            {
                Add(G->Radiance,LightingBytes); Add(G->Irradiance,LightingBytes); Add(G->Prefiltered,LightingBytes); Add(G->BrdfLut,LightingBytes);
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
        if (!Caps || !Caps->bSupportsSkyLighting)
        {
            PreparationLight->UpdateStatus->State = ESkyLightUpdateState::Unsupported;
            S.bUpdatePending = false;
            return;
        }
        const auto Availability = PrepareResources_RenderThread();
        if (Availability != ERenderResourceAvailability::Ready)
        {
            const bool Failed = Availability == ERenderResourceAvailability::Failed;
            PreparationLight->UpdateStatus->State = Failed ? ESkyLightUpdateState::Failed : ESkyLightUpdateState::Pending;
            if (Failed) S.Schedule.Fail(Request, Time, PreparationLight->RefreshInterval);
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
        Candidate->ShaderMapKey=ShaderMapKey; Candidate->Owner=Light->InstanceId;
        Candidate->Sampler=State->Sampler;
        Candidate->SourceEpoch=Light->SourceEpoch;
        Candidate->Revision = Captured ? Light->UpdateStatus->CompletedUpdates.load() + 1 : 0;
        Candidate->Request = Light->RequestSerial;
        Candidate->Source=Captured ? nullptr : Source; Candidate->CaptureTime=Time;
        const bool bTiming = Light->bMeasureGPUTime && ShouldSampleRHIGPUTiming();
        auto Query = bTiming ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
        if (Query) Commands.BeginGPUTimingQuery(Query);
        FRDGBuilder Graph;
        FTextureRHIRef Capture;
        if (Captured)
        {
            Capture = CaptureSkyMeshes(Commands, Scene, Meshes, Allocator, Light->CaptureOrigin);
            if (!Capture)
            {
                if (Query) Commands.EndGPUTimingQuery(Query);
                return;
            }
            Source = Capture;
        }
        auto Input=Graph.RegisterExternalTexture(FTextureRHIRef(Source),"Sky.Source",
            ERHIAccess::GraphicsShaderRead,ERHIAccess::GraphicsShaderRead);
        uint32 SourceDimension = Source->GetSizeX();
        uint32 SourceMips = Source->GetNumMips();
        uint32 SourceFirstMip = 0;
        const auto CreateCube=[&](const char* Name,uint32 Dimension,uint32 Mips) {
            return Graph.CreateTexture({.Texture=FRHITextureCreateDesc::CreateCube(Name).SetExtent(Dimension)
                .SetNumMips(Mips).SetFormat(EPixelFormat::RGBA16_FLOAT)
                .SetFlags(ETextureCreateFlags::ShaderResource|ETextureCreateFlags::Storage|ETextureCreateFlags::SourceCopy|ETextureCreateFlags::CPUReadback)},Name);
        };
        const auto AddPass=[&](FRDGTextureHandle Output,uint32 Op,uint32 Mip,uint32 Dimension,uint32 Samples,float Roughness,uint32 Faces) {
            auto P=Graph.AllocParameters<FPassParameters>();
            P->Source={Input,{ERHITextureAspect::Color,SourceFirstMip,SourceMips,0,6}};
            // Declare the entire mip, then bind one writable 2D face at a time.
            // Batching the faces avoids exhausting Metal's unsubmitted buffers.
            P->Output={Output,{ERHITextureAspect::Color,Mip,1,0,Faces}};
            FSkyLightingUniform Uniform;
            Uniform.Dispatch={Op,0,Dimension,Samples};
            Uniform.Filter={Roughness,float(SourceDimension),float(SourceMips),0};
            Graph.AddPass(std::format("Sky.{}.Mip{}",Op,Mip),ERDGPassType::Compute,std::move(P),
                [this,Uniform,Dimension,Faces,Mip](FRHICommandListImmediate& Cmd,const FPassParameters& P,const FRDGParameterResolver& Resolver) mutable {
                    Cmd.SwitchPipeline(ERHIPipeline::Compute);
                    SetComputePipelineState(Cmd, State->PipelineInitializer);
                    auto* Texture=Resolver.GetTexture(P.Output);
                    auto* SourceTexture=Resolver.GetTexture(P.Source);
                    auto SourceDesc=MakeDefaultTextureViewDesc(*SourceTexture,ERHITextureViewUsage::Sampled);
                    SourceDesc.Range=P.Source.Range;
                    auto SourceView=GDynamicRHI->RHICreateTextureView(SourceTexture,SourceDesc);
                    requiref(SourceView,"Sky lighting source view is unavailable.");
                    for(uint32 Face=0;Face<Faces;++Face)
                    {
                        auto Desc=MakeDefaultTextureViewDesc(*Texture,ERHITextureViewUsage::Storage);
                        Desc.Dimension=ERHITextureViewDimension::Texture2D;
                        Desc.Range={ERHITextureAspect::Color,Mip,1,Face,1};
                        auto View=GDynamicRHI->RHICreateTextureView(Texture,Desc);
                        requiref(View, "Sky lighting could not create a writable face view.");
                        Uniform.Dispatch[1]=Face;
                        const auto Buffer=Cmd.CreateUniformBufferRange(&Uniform,sizeof(Uniform));
                        // A complete update keeps prior bindings alive until replacement,
                        // including Vulkan's pending descriptor resource owners.
                        FSkyLightingShader::FParameters Parameters{};
                        Parameters.Source = SourceView.GetReference();
                        Parameters.SourceSampler = State->Sampler.GetReference();
                        Parameters.Params = Buffer;
                        Parameters.Output = View.GetReference();
                        SetShaderParameters(Cmd, State->Shader, Parameters);
                        Cmd.Dispatch((Dimension+7)/8,(Dimension+7)/8,1);
                    }
                });
        };
        FTextureRHIRef Lut;
        if (!State->Lut)
        {
            const auto Output=Graph.CreateTexture({.Texture=FRHITextureCreateDesc::Create2D("Sky.BrdfLut",128,128,EPixelFormat::RGBA16_FLOAT)
                .SetFlags(ETextureCreateFlags::ShaderResource|ETextureCreateFlags::Storage|ETextureCreateFlags::SourceCopy|ETextureCreateFlags::CPUReadback)},"Sky.BrdfLut");
            AddPass(Output,3,0,128,1024,0,1);
            Graph.QueueTextureExtraction(Output,&Lut,ERHIAccess::GraphicsShaderRead);
        }
        if (Captured)
        {
            const auto Radiance=CreateCube("Sky.Radiance",128,8);
            for (uint32 Mip=0;Mip<8;++Mip)
            {
                // Mip zero copies the capture. Each subsequent pass integrates its
                // four children through a sampled view of the preceding mip.
                AddPass(Radiance,0,Mip,128u >> Mip,Mip == 0 ? 1u : 2u,0,6);
                Input = Radiance;
                SourceFirstMip = Mip;
            }
            Graph.QueueTextureExtraction(Radiance,&Candidate->Radiance,ERHIAccess::GraphicsShaderRead);
            SourceFirstMip=0; SourceDimension=128; SourceMips=8;
        }
        const auto Irradiance=CreateCube("Sky.Irradiance",16,1);
        const auto Prefiltered=CreateCube("Sky.Prefiltered",128,8);
        AddPass(Irradiance,1,0,16,256,0,6);
        for(uint32 Mip=0;Mip<8;++Mip)
            AddPass(Prefiltered,2,Mip,std::max(128u>>Mip,1u),128,float(Mip)/7,6);
        Graph.QueueTextureExtraction(Irradiance,&Candidate->Irradiance,ERHIAccess::GraphicsShaderRead);
        Graph.QueueTextureExtraction(Prefiltered,&Candidate->Prefiltered,ERHIAccess::GraphicsShaderRead);

        const auto Result=Graph.Execute(Commands,&Allocator);
        if (Query) Commands.EndGPUTimingQuery(Query);
        Commands.SwitchPipeline(ERHIPipeline::Graphics);
        if (!Result.has_value())
        {
            Light->UpdateStatus->State.store(ESkyLightUpdateState::Failed);
            S.Schedule.Fail(Request, Time, Light->RefreshInterval);
            return;
        }
        auto Completion = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
        Commands.EndGPUSubmission();
        Candidate->BrdfLut = Lut ? std::move(Lut) : State->Lut;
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
        const auto Result = Scene ? Scene->SkyLighting->Published : nullptr;
        return Result && Result->ShaderMapKey == GetSkyLightingShaderKey(GetGlobalShaderMap().GetShader<FSkyLightingShader>()) ? Result : nullptr;
    }
    auto FEnvironmentLightingResources::ReleaseScene_RenderThread(FRHICommandListImmediate& Commands, FScene& Scene) -> void
    {
        CheckRenderingThread();
        auto& S = *Scene.SkyLighting;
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
            if (auto State = Entry.lock())
            {
                RetirePublished_RenderThread(Commands, std::move(State->Published));
                if (State->Job)
                {
                    Retirement.Retire(State->Job->Output, State->Job->Completion);
                    State->Job.reset();
                }
                State->Schedule = {};
                State->bUpdatePending = false;
            }
        State=std::make_unique<FState>();
    }
}
