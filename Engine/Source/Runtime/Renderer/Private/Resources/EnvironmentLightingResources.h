#pragma once

#include "CoreMinimal.h"

#include "Hash/XxHash.h"
#include "RendererAPI.h"
#include "RHIResources.h"
#include "RHICompletion.h"
#include "Rendering/SkyLightSceneProxy.h"
#include "Rendering/ReflectionCaptureProxy.h"

namespace Durin
{
    class FRHICommandListImmediate;
    class FRendererRDGAllocator;
    struct FRendererResources;
    class FScene;
    class FRendererResourceRetirementQueue;

    auto ResolveSpecifiedEnvironmentCube_RenderThread(const FRHITextureReferenceRef& Reference) -> FRHITexture*;

    // RGB linear and quadratic rows, then the RGB coefficient of x² - y².
    using FSkyIrradianceSH = std::array<FVector4f, 7>;

    struct FSkyLightingGeneration
    {
        FTextureRHIRef Radiance, Prefiltered;
        FBufferRHIRef IrradianceSH;
        std::array<FXxHash128, 2> ShaderIdentities{};
        uint64 Owner = 0, SourceEpoch = 0, Revision = 0, Request = 0;
        FTextureRHIRef Source;
        double CaptureTime = 0;
    };

    struct FSkyLightingJob
    {
        std::shared_ptr<const FSkyLightingGeneration> Output;
        FRHIGPUSyncPointRef Completion;
        FGPUTimingQueryRHIRef Query;

    };

    struct FSkyLightingRequestKey
    {
        uint64 Owner = 0, SourceEpoch = 0, Request = 0;
        auto operator==(const FSkyLightingRequestKey&) const -> bool = default;
    };

    // Dependency polling never consumes a capture interval. Only submissions
    // throttle automatic updates; actual failures have their own retry deadline.
    struct FSkyLightingCaptureSchedule
    {
        double LastSubmission = -60;
        double RetryAfter = 0;
        std::optional<FSkyLightingRequestKey> FailedRequest;

        RENDERER_API auto CanAttempt(const FSkyLightingRequestKey& Request, double Time,
            bool bExplicitCapture, double RefreshInterval) const -> bool;
        RENDERER_API auto Fail(const FSkyLightingRequestKey& Request, double Time, double RetryInterval) -> void;
        RENDERER_API auto Submit(double Time) -> void;
    };

    // Published is always a completed result. Jobs own unpublished candidates.
    struct FSkyLightingSceneState
    {
        std::shared_ptr<const FSkyLightingGeneration> Published;
        std::optional<FSkyLightingJob> Job;
        FSkyLightingCaptureSchedule Schedule;
        bool bUpdatePending = false;
        std::vector<std::weak_ptr<const FSkyLightingGeneration>> Generations;

        // Removes terminal work from scheduling; the caller retires its resource lease.
        RENDERER_API auto PollJob(bool bCurrentAuthority,
            const std::shared_ptr<FSkyLightUpdateStatus>& Status, double Milliseconds)
            -> std::optional<FSkyLightingJob>;
    };

    // A published view or a retiring submission pins every slot it can sample.
    struct FReflectionSlot
    {
        FTextureRHIRef Array;
        FTextureRHIRef Source;
        FXxHash128 FilterIdentity;
        uint32 Index;
        FRHIGPUSyncPointRef Completion;
    };

    struct FReflectionCaptureBinding
    {
        std::shared_ptr<const FReflectionCaptureProxy> Proxy;
        std::shared_ptr<const FReflectionSlot> Slot;
        bool operator==(const FReflectionCaptureBinding&) const = default;
    };

    using FReflectionCaptureList = std::vector<FReflectionCaptureBinding>;

    struct FReflectionEnvironmentSceneData
    {
        static constexpr uint32 Capacity = 16;
        std::vector<std::shared_ptr<const FReflectionCaptureProxy>> Registered;
        std::shared_ptr<const FReflectionCaptureList> Published;
        FTextureRHIRef Array;
        std::array<std::weak_ptr<const FReflectionSlot>, Capacity> Slots;
        std::shared_ptr<const FReflectionSlot> Pending;
    };

    struct FEnvironmentLightingSceneState
    {
        FSkyLightingSceneState Sky;
        FReflectionEnvironmentSceneData Reflections;
        bool bReflectionsPending = false;
        uint64 WorldUpdateFrame = std::numeric_limits<uint64>::max();
    };

    // Scene generations own only source-dependent results.
    class FEnvironmentLightingResources
    {
    public:
        explicit FEnvironmentLightingResources(FRendererResourceRetirementQueue& InRetirement);
        ~FEnvironmentLightingResources();
        RENDERER_API auto GetBrdfLut_RenderThread(FRHICommandListImmediate& Commands, FRendererRDGAllocator& Allocator) -> FRHITexture*;
        auto GetSampler_RenderThread() -> FRHISampler*;
        auto UpdateScene_RenderThread(FRHICommandListImmediate& Commands, FScene& Scene,
            FRendererResources& Resources) -> void;
        auto GetSceneBinding_RenderThread(const FScene* Scene) const -> std::shared_ptr<const FSkyLightingGeneration>;
        auto ReleaseScene_RenderThread(FRHICommandListImmediate& Commands, FScene& Scene) -> void;
        auto ReleaseResources_RenderThread(FRHICommandListImmediate& Commands) -> void;
    private:
        auto RetirePublished_RenderThread(FRHICommandListImmediate& Commands, std::shared_ptr<const void> Owner) -> void;
        auto UpdateReflections_RenderThread(FRHICommandListImmediate& Commands, FReflectionEnvironmentSceneData& Data,
            FRendererRDGAllocator& Allocator) -> bool;
        auto ReleaseReflections_RenderThread(FRHICommandListImmediate& Commands, FReflectionEnvironmentSceneData& Data) -> void;
        auto ReleaseEnvironment_RenderThread(FRHICommandListImmediate& Commands, FEnvironmentLightingSceneState& State) -> void;
        FRendererResourceRetirementQueue& Retirement;
        FSamplerRHIRef Sampler;
        FTextureRHIRef BrdfLut;
        FXxHash128 BrdfShaderIdentity{};
        std::vector<std::weak_ptr<FEnvironmentLightingSceneState>> Scenes;
    };
}
