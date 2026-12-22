#include "RendererModule.h"
#include "BufferVisualizationCapture.h"
#include "EditorSupportDelegates.h"
#include "PSOPrecache.h"

#include "Console/ConsoleCommand.h"
#include "CoreGlobals.h"
#include "Resources/RendererResources.h"
#include "Renderers/MaterialPSOPrecacheCollector.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/SceneViewPreparation.h"
#include "RHICapabilities.h"
#include "GBufferContract.h"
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
		auto GetSupportedSettings(FRendererPreparationSettings Settings) -> FRendererPreparationSettings
		{
			const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
			if (Caps && !GBufferContract::IsSupported(Caps->MaxColorAttachments)) Settings.bHybrid = false;
			return Settings;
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
		const auto Supported = GetSupportedSettings(Settings);
		if (Config.Settings == Supported) return true;
		require(Config.Version != UINT64_MAX);
		Config.Settings = Supported;
		++Config.Version;
		State->MaterialPSORequests.SetPreparationConfigVersion(Config.Version);
		EnqueueRenderCommand("UpdateRendererPreparationConfig", [this, Config](FRHICommandListImmediate&) {
			auto& Resources = State->Resources;
			const auto& Previous = Resources.PreparationConfigRenderThread.Settings;
			if (Previous.bForward != Config.Settings.bForward || Previous.bHybrid != Config.Settings.bHybrid)
				RendererPrivate::FCachedMeshDrawCommandStorage::InvalidateMeshPreparationForAllResources(true);
			Resources.PreparationConfigRenderThread = Config;
			State->MaterialPSORequests.InvalidateOutdatedPreparationConfigs();
			Resources.InvalidateViewStates_RenderThread(ESceneViewDiscontinuity::ManualInvalidation);
		});
#if DURIN_WITH_EDITOR
		FEditorSupportDelegates::RedrawAllViewports.Broadcast();
#endif
		return true;
	}

	auto FRendererModule::PrecacheMaterialPSOs(FMaterialPSOPrecacheParams Params) -> FMaterialPSOPrecacheRequestID
	{
		CheckGameThread();
		Params.PreparationConfig = GetSceneRenderPreparationConfig(Params.FeatureLevel);
		if (!Params.PreparationConfig.Version) return FMaterialPSOPrecacheRequestID::Rejected("Renderer has no preparation configuration for this feature level.");
		return State->MaterialPSORequests.PrecachePSOs(std::move(Params), RendererPrivate::CollectPSOPrecacheData);
	}

	auto FRendererModule::BeginFrame_RenderThread(FRHICommandListImmediate& Commands) -> void
	{
		CheckRenderingThread();
		if (!State) return;
		auto& Resources = State->Resources;
		(void)GetGlobalShaderMap().ProcessCompilationResults_RenderThread();
		Resources.Retirement.Collect();
		State->MaterialPSORequests.Pump();
		// A sky update may requeue itself while dependencies are pending.
		for (auto* Scene : std::exchange(Resources.PendingSkyScenes, {}))
		{
			Scene->UpdateAllPrimitiveSceneInfos();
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
		Config.Settings = GetSupportedSettings(Config.Settings);
		Config.Version = 1;
		Resources.PreparationConfigRenderThread = Config;
		State->MaterialPSORequests.SetPreparationConfigVersion(Config.Version);
		const bool bCommandsRegistered = Resources.Coordinator.Start(FConsoleCommandRegistry::Get(),
			[this](ERendererResourceInvalidationCause Cause) {
				ENQUEUE_RENDER_COMMAND(InvalidateRendererResources)(
					[this, Cause](FRHICommandListImmediate& Commands) {
						ApplyResourceInvalidation_RenderThread(Commands, Cause);
					});
#if DURIN_WITH_EDITOR
				FEditorSupportDelegates::RedrawAllViewports.Broadcast();
#endif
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
		const size_t Outstanding = State->LiveViewStates.size();
		while (!State->LiveViewStates.empty()) (*State->LiveViewStates.begin())->Destroy();
		ENQUEUE_RENDER_COMMAND(ReleaseRendererResources)(
			[this](FRHICommandListImmediate& Commands) {
				auto& Resources = State->Resources;
				require(Resources.ViewStates.empty());
				State->MaterialPSORequests.Close();
#if PSO_PRECACHING_VALIDATE
				PSOPrecacheValidation::Clear();
#endif
				Resources.ReleaseDeviceResources_RenderThread();
				Resources.Retirement.Shutdown(Commands);
				Resources.Coordinator.ReleaseResources_RenderThread();
			}
		);
		FlushRenderingCommands();
		requiref(FScene::GetAllocatedSceneCount() == 0, "Renderer shutdown found scenes that were not deleted after Release.");
		if (Outstanding != 0)
			DURIN_WARN(
				"Renderer shutdown released {} leaked persistent view state(s).",
				Outstanding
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
		if (Cause == ERendererResourceInvalidationCause::Device)
			Resources.InvalidateViewStates_RenderThread(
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

	auto FRendererModule::AllocateViewState() -> FSceneViewStateReference
	{
		check(IsInGameThread());
		if (!State) return {};
		auto* View = new FSceneViewState;
		View->OwnerModule = State.get();
		FSceneViewStateReference Reference(*View);
		State->LiveViewStates.insert(View);
		ENQUEUE_RENDER_COMMAND(PublishViewState)([View](FRHICommandListImmediate&) {
			const bool Added = View->OwnerModule->Resources.ViewStates.insert(View).second;
			check(Added);
		});
		return Reference;
	}

	auto FSceneViewState::Resolve_RenderThread(FSceneViewStateInterface* Borrow,
		const FRendererResources& Resources) -> FSceneViewState*
	{
		CheckRenderingThread();
		auto* View = Borrow ? Borrow->GetConcreteViewState() : nullptr;
		return View && View->OwnerModule && &View->OwnerModule->Resources == &Resources ? View : nullptr;
	}

	void FSceneViewState::Destroy()
	{
		check(IsInGameThread());
		DetachOwner();
		ClearMIDPool();
		const auto Detached = OwnerModule->LiveViewStates.erase(this);
		check(Detached == 1);
		ENQUEUE_RENDER_COMMAND(RetireViewState)([this](FRHICommandListImmediate&) {
			check(!IsSubmissionActive());
			const auto Removed = OwnerModule->Resources.ViewStates.erase(this);
			check(Removed == 1);
			delete this;
		});
	}

	auto FRendererModule::InvalidateViewState(FSceneViewStateInterface* Borrow) -> void
	{
		check(IsInGameThread());
		if (!State || !Borrow) return;
		auto* View = Borrow->GetConcreteViewState();
		if (!View || View->OwnerModule != State.get()) return;
		ENQUEUE_RENDER_COMMAND(InvalidateSceneViewState)([View](FRHICommandListImmediate&) {
			View->Invalidate(ESceneViewDiscontinuity::ManualInvalidation);
		});
	}

	auto FRendererModule::InvalidateAllViewStates() -> void
	{
		if (!State)
			return;
		auto* Renderer = &State->Resources;
		ENQUEUE_RENDER_COMMAND(InvalidateAllSceneViewStates)(
			[Renderer](FRHICommandListImmediate&) {
				Renderer->InvalidateViewStates_RenderThread(ESceneViewDiscontinuity::ManualInvalidation);
			}
		);
	}

	auto FRendererModule::RenderViewFamily_RenderThread(FRHICommandListImmediate& Commands,
		const FSceneViewFamily& Family, FRHITexture* Output) -> FSceneViewFamilyResult
	{
		CheckRenderingThread();
		// A cut ends the previous camera stream even if this output is rejected or resources are pending.
		for (const auto& View : Family.GetViews())
			if (View.bDiscardHistory && State)
			{
				auto* History = FSceneViewState::Resolve_RenderThread(View.State, State->Resources);
				if (History && !History->IsSubmissionActive())
					History->Invalidate(ESceneViewDiscontinuity::ExplicitCameraCut);
			}
		FSceneViewFamilyResult Result{};
		if (State && Output && !Family.GetViews().empty() && Output->GetNumSamples() == 1)
			Result = FSceneRenderer(State->Resources, Family, *Output).ExecuteFamily(Commands);
		for (const auto& View : Family.GetViews())
			if (const auto& Capture = View.Settings.BufferCapture; Capture &&
				(Result.Result != ERenderViewResult::Success || Capture->GetState() == EBufferCaptureState::Requested))
				Capture->Fail("View did not submit its buffer capture.");
		return Result;
	}

	IMPLEMENT_MODULE(FRendererModule, Renderer)
} // namespace Durin
