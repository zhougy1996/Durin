#include "RendererModule.h"
#include "PSOPrecache.h"

#include "Console/ConsoleCommand.h"
#include "CoreGlobals.h"
#include "Resources/RendererResources.h"
#include "Renderers/MaterialPSOPrecacheCollector.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/SceneViewPreparation.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"
#include "SceneView.h"
#include "Renderers/SceneRenderer.h"
#include "RDG/RDGDiagnostics.h"
#include "Resources/DefaultTextureResources.h"
#include "Resources/RendererResourceCoordinator.h"
#include "RHI.h"
#include "RenderingThread.h"
#include "Shader/GlobalShader.h"
#include "Scene.h"

namespace Durin
{
	namespace
	{
		std::atomic<uint64> GNextViewStateId = 1;
		std::mutex GViewStateRouteMutex;
		std::map<uint64, FRendererResources*> GViewStateRoutes;

		auto AllocateViewStateId() -> uint64
		{
			uint64 Current = GNextViewStateId.load(std::memory_order_relaxed);
			while (Current != std::numeric_limits<uint64>::max())
			{
				if (GNextViewStateId.compare_exchange_weak(
						Current, Current + 1,
						std::memory_order_relaxed,
						std::memory_order_relaxed
					))
					return Current;
			}
			return 0;
		}

		auto ReportRejectedViewStateOperation(
			std::string_view Operation,
			FSceneViewStateId Id
		) -> void
		{
			static uint32 DiagnosticCount = 0;
			if (DiagnosticCount >= 16)
				return;
			++DiagnosticCount;
			DURIN_WARN(
				"Renderer ignored {} for stale view-state identity {}.",
				Operation, FSceneViewStateIdAccess::GetValue(Id)
			);
		}

	} // namespace

	FRendererModule::FRendererModule() = default;

	FRendererModule::~FRendererModule() = default;
	auto FRendererModule::GetSceneRenderPreparationConfig(ERHIFeatureLevel FeatureLevel) const -> FSceneRenderPreparationConfig
	{
		CheckGameThread();
		if (!State || FeatureLevel > State->PreparationConfigGameThread.FeatureLevel) return {};
		auto Config = State->PreparationConfigGameThread;
		Config.FeatureLevel = FeatureLevel;
		return Config;
	}

	auto FRendererModule::SetPreparationSettings(const FRendererPreparationSettings& Settings) -> bool
	{
		CheckGameThread();
		if (!State) return false;
		auto& Config = State->PreparationConfigGameThread;
		if (Config.Settings == Settings) return true;
		require(Config.Version != UINT64_MAX);
		Config.Settings = Settings;
		++Config.Version;
		State->MaterialPSORequests.SetPreparationConfigVersion(Config.Version);
		EnqueueRenderCommand("UpdateRendererPreparationConfig", [this, Config](FRHICommandListImmediate&) {
			auto& Resources = State->Resources;
			const auto& Previous = Resources.PreparationConfigRenderThread.Settings;
			if (Previous.bForward != Config.Settings.bForward || Previous.bHybrid != Config.Settings.bHybrid)
				RendererPrivate::FCachedMeshDrawCommandStorage::InvalidateMeshPreparationForAllResources(true);
			Resources.PreparationConfigRenderThread = Config;
			State->MaterialPSORequests.InvalidateOutdatedPreparationConfigs();
			Resources.PreparationOwners.clear();
			Resources.ViewStates.InvalidateAll(ESceneViewDiscontinuity::ManualInvalidation);
		});
		return true;
	}

	auto FRendererModule::PrecacheMaterialPSOs(FMaterialPSOPrecacheParams Params) -> FMaterialPSOPrecacheRequestID
	{
		CheckGameThread();
		Params.PreparationConfig = GetSceneRenderPreparationConfig(Params.FeatureLevel);
		if (!Params.PreparationConfig.Version) return FMaterialPSOPrecacheRequestID::Rejected("Renderer has no preparation configuration for this feature level.");
		return State->MaterialPSORequests.PrecachePSOs(std::move(Params));
	}

	auto FRendererModule::BeginFrame_RenderThread(FRHICommandListImmediate& Commands) -> void
	{
		CheckRenderingThread();
		if (!State) return;
		auto& Resources = State->Resources;
		if (GetGlobalShaderMap().ProcessCompilationResults_RenderThread())
			Resources.PreparationOwners.clear();
		Resources.Retirement.Collect();
		State->MaterialPSORequests.Pump([&Resources](const auto& Params, auto& Collection, auto& Initializers) {
			// A game-thread request can precede its ordered configuration update.
			if (Params.PreparationConfig.Version != Resources.PreparationConfigRenderThread.Version)
				return FPSOCollectorResult{EPSOCollectorPreparation::Pending};
			return RendererPrivate::CollectPSOPrecacheData(Params, Collection, Resources.Coordinator.GetGeneration_RenderThread(), Initializers);
		});
		// A sky update may requeue itself while dependencies are pending.
		for (auto* Scene : std::exchange(Resources.PendingSkyScenes, {}))
		{
			Resources.UpdateSkyLighting_RenderThread(Commands, *Scene);
			Scene->SkyLighting->WorldUpdateFrame = GRenderFrameCounterRenderThread;
		}
	}

	auto FRendererModule::SetViewGPUTimingSink_RenderThread(std::function<void(FGPUTimingQueryRHIRef)> Sink) -> void
	{
		CheckRenderingThread();
		if (State) State->Resources.ViewGPUTimingSink = std::move(Sink);
	}

	auto FRendererModule::StartupModule() -> void
	{
		CheckGameThread();
		check(!State);
		State = std::make_unique<FRendererModuleState>();
		auto& Resources = State->Resources;
		SetActiveDefaultTextureResources(&Resources.DefaultTextures);
		auto& Config = State->PreparationConfigGameThread;
		Config.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
		const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		Config.bSupportsWireframe = Caps && Caps->bSupportsNonSolidFill;
		Config.Version = 1;
		Resources.PreparationConfigRenderThread = Config;
		State->MaterialPSORequests.SetPreparationConfigVersion(Config.Version);
		const bool bCommandsRegistered = Resources.Coordinator.Start(FConsoleCommandRegistry::Get(),
			[this](ERendererResourceInvalidationCause Cause) {
				ENQUEUE_RENDER_COMMAND(InvalidateRendererResources)(
					[this, Cause](FRHICommandListImmediate& Commands) {
						ApplyResourceInvalidation_RenderThread(Commands, Cause);
					});
			});
		checkf(
			bCommandsRegistered,
			"Failed to register renderer resource invalidation commands"
		);
		if (!bCommandsRegistered)
		{
			DURIN_ERROR(
				"Failed to register renderer resource invalidation commands"
			);
		}
		if (GDynamicRHI != nullptr)
		{
			CompileGlobalShaderMap();
			ENQUEUE_RENDER_COMMAND(InitializeDefaultResources)(
				[this](FRHICommandListImmediate& Commands) {
					State->Resources.InitializeDefaultResources_RenderThread(Commands);
				});
		}
	}

	auto FRendererModule::ShutdownModule() -> void
	{
		requiref(FScene::GetActiveSceneCount() == 0, "Renderer shutdown requires every scene owner to call Release first.");
		if (!State)
		{
			requiref(FScene::GetAllocatedSceneCount() == 0, "Renderer shutdown found scenes that were not deleted after Release.");
			return;
		}
		State->Resources.Coordinator.Stop();
		size_t LeakedViewStateCount = 0;
		ENQUEUE_RENDER_COMMAND(ReleaseRendererResources)(
			[this, &LeakedViewStateCount](FRHICommandListImmediate& Commands) {
				auto& Resources = State->Resources;
				LeakedViewStateCount = Resources.ViewStates.ReleaseAll();
				State->MaterialPSORequests.Close();
#if PSO_PRECACHING_VALIDATE
				PSOPrecacheValidation::Clear();
#endif
				Resources.PreparationOwners.clear();
				Resources.ReleaseDeviceResources_RenderThread();
				Resources.Retirement.Shutdown(Commands);
				Resources.Coordinator.ReleaseResources_RenderThread();
			}
		);
		FlushRenderingCommands();
		requiref(FScene::GetAllocatedSceneCount() == 0, "Renderer shutdown found scenes that were not deleted after Release.");
		{
			std::scoped_lock Lock(GViewStateRouteMutex);
			std::erase_if(GViewStateRoutes, [this](const auto& Entry) {
				return Entry.second == &State->Resources;
			});
		}
		if (LeakedViewStateCount != 0)
			DURIN_WARN(
				"Renderer shutdown released {} leaked persistent view state(s).",
				LeakedViewStateCount
			);
		SetActiveDefaultTextureResources(nullptr);
		State.reset();
	}

	auto FRendererModule::ApplyResourceInvalidation_RenderThread(
		FRHICommandListImmediate& CommandList,
		ERendererResourceInvalidationCause Cause
	) -> void
	{
		check(IsInRenderingThread());
		auto& Resources = State->Resources;
		State->MaterialPSORequests.Invalidate();
#if PSO_PRECACHING_VALIDATE
		PSOPrecacheValidation::Clear();
#endif
		Resources.PreparationOwners.clear();
		if (Cause == ERendererResourceInvalidationCause::Device)
			Resources.ViewStates.InvalidateAll(
				ESceneViewDiscontinuity::DeviceInvalidation
			);
		else RendererPrivate::FCachedMeshDrawCommandStorage::InvalidateMeshPreparationForAllResources();
		Resources.Coordinator.Apply_RenderThread(
			Cause,
			{
				.InvalidateShaderResources =
					CompileGlobalShaderMap,
				.ReleaseDeviceResources =
					[&Resources] {
						Resources.ReleaseDeviceResources_RenderThread();
					},
				.RecreateStartupResources =
					[&Resources, &CommandList] {
						check(GDynamicRHI != nullptr);
						Resources.InitializeDefaultResources_RenderThread(CommandList);
					},
				.RetryFailedResources = CompileGlobalShaderMap,
			}
		);
	}

	auto FRendererModule::RequestResourceInvalidation(
		ERendererResourceInvalidationCause Cause
	) -> FConsoleCommandResult
	{
		if (!State)
			return FConsoleCommandResult::Failure(
				"Renderer resource invalidation is not available."
			);
		return State->Resources.Coordinator.Request(Cause);
	}

	auto FRendererModule::GetResourceInvalidationSnapshot_RenderThread() const
		-> FRendererResourceInvalidationSnapshot
	{
		check(State);
		return State->Resources.Coordinator.GetSnapshot_RenderThread();
	}

	auto FRendererModule::CreateScene() -> FScenePtr
	{
		check(IsInGameThread());
		return FScenePtr(new FScene(State ? this : nullptr), FSceneDeleter(&FScene::DestroyScene));
	}

	auto FRendererModule::CreateScene(ERHIFeatureLevel FeatureLevel) -> FScenePtr
	{
		check(IsInGameThread());
		if (FeatureLevel > FSceneInterface::GetDefaultFeatureLevel()) return {};
		return FScenePtr(new FScene(State ? this : nullptr, FeatureLevel), FSceneDeleter(&FScene::DestroyScene));
	}

	auto FRendererModule::CreateViewState() -> FSceneViewStateOwner
	{
		check(IsInGameThread());
		if (!State)
			return {};
		const uint64 Value = AllocateViewStateId();
		if (Value == 0)
		{
			DURIN_ERROR("Persistent view-state identity space is exhausted.");
			return {};
		}
		const FSceneViewStateId Id(Value);
		auto* Renderer = &State->Resources;
		{
			std::scoped_lock Lock(GViewStateRouteMutex);
			const bool bInserted = GViewStateRoutes.emplace(Value, Renderer).second;
			check(bInserted);
			if (!bInserted)
				return {};
		}
		ENQUEUE_RENDER_COMMAND(CreateSceneViewState)(
			[Renderer, Id](FRHICommandListImmediate&) {
				const bool bAdded = Renderer->ViewStates.Add(Id);
				checkf(bAdded, "Renderer view-state IDs must be unique.");
			}
		);
		return FSceneViewStateOwner(Id, &FRendererModule::ReleaseViewState);
	}

	auto FRendererModule::ReleaseViewState(FSceneViewStateId Id) -> void
	{
		FRendererResources* Renderer = nullptr;
		{
			std::scoped_lock Lock(GViewStateRouteMutex);
			const auto Iterator = GViewStateRoutes.find(
				FSceneViewStateIdAccess::GetValue(Id)
			);
			if (Iterator == GViewStateRoutes.end())
				return;
			Renderer = Iterator->second;
			GViewStateRoutes.erase(Iterator);
		}
		ENQUEUE_RENDER_COMMAND(RemoveSceneViewState)(
			[Renderer, Id](FRHICommandListImmediate&) {
				if (!Renderer->ViewStates.Remove(Id))
					ReportRejectedViewStateOperation("removal", Id);
			}
		);
	}

	auto FRendererModule::InvalidateViewState(FSceneViewStateId Id) -> void
	{
		if (!State || !Id.IsValid())
			return;
		auto* Renderer = &State->Resources;
		ENQUEUE_RENDER_COMMAND(InvalidateSceneViewState)(
			[Renderer, Id](FRHICommandListImmediate&) {
				if (!Renderer->ViewStates.Invalidate(Id, ESceneViewDiscontinuity::ManualInvalidation))
					ReportRejectedViewStateOperation("invalidation", Id);
			}
		);
	}

	auto FRendererModule::InvalidateAllViewStates() -> void
	{
		if (!State)
			return;
		auto* Renderer = &State->Resources;
		ENQUEUE_RENDER_COMMAND(InvalidateAllSceneViewStates)(
			[Renderer](FRHICommandListImmediate&) {
				Renderer->ViewStates.InvalidateAll(ESceneViewDiscontinuity::ManualInvalidation);
			}
		);
	}

	auto FRendererModule::PrepareViewFamilyResources(FRHICommandListImmediate& CommandList,
		const FSceneViewFamily& Family, FRHITexture* Output, const FRenderResourcePreparation& Preparation) -> FRenderResourcePreparationProgress
	{
		if (!Preparation.NeedsPreparation()) return Preparation.GetProgress();
		CheckRenderingThread();
		auto* Scene = dynamic_cast<FScene*>(Family.Scene);
		if (!State || !Scene || Family.GetViews().empty() || !Output || !GDynamicRHI)
		{
			Preparation.Retire_RenderThread(ERenderResourcePreparationState::Failed);
			return Preparation.GetProgress();
		}
		std::vector<std::shared_ptr<FPipelineState>> Requests;
		FViewResourcePreparation Demand{&Requests};
		Demand.ObserveDraw(FSceneRenderer(State->Resources, Family, *Output).PrepareFamilyResources(CommandList, Demand));
		State->Resources.CompleteViewPreparation(Scene, Preparation, Demand.Descriptions, std::move(Requests));
		return Preparation.GetProgress();
	}

	auto FRendererModule::RenderViewFamily_RenderThread(FRHICommandListImmediate& Commands,
		const FSceneViewFamily& Family, FRHITexture* Output) -> FSceneViewFamilyResult
	{
		CheckRenderingThread();
		// A cut ends the previous camera stream even if this output is rejected or resources are pending.
		for (const auto& View : Family.GetViews())
			if (View.bDiscardHistory && State)
				State->Resources.ViewStates.Invalidate(View.ViewStateId, ESceneViewDiscontinuity::ExplicitCameraCut);
		if (!State || !Output || Family.GetViews().empty() || Output->GetNumSamples() != 1) return {};
		return FSceneRenderer(State->Resources, Family, *Output).ExecuteFamily(Commands);
	}

	IMPLEMENT_MODULE(FRendererModule, Renderer)
} // namespace Durin
