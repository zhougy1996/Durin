#include "Resources/RendererResourceCoordinator.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderMapPreparation.h"
#endif

#include "Materials/MaterialCompileLifecycle.h"

#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	struct FRendererResourceCoordinator::FSharedState
	{
		std::mutex Mutex;
		bool bAcceptingRequests = true;
		FRequestSink RequestSink;
	};

	auto FRendererResourceCoordinator::QueueRequest(
		const std::shared_ptr<FSharedState>& State,
		ERendererResourceInvalidationCause Cause,
		std::string Message) -> FConsoleCommandResult
	{
		std::scoped_lock Lock(State->Mutex);
		if (!State->bAcceptingRequests || !State->RequestSink)
		{
			return FConsoleCommandResult::Failure(
				"Renderer resource invalidation is shutting down.");
		}
		State->RequestSink(Cause);
		return FConsoleCommandResult::Success(std::move(Message));
	}

	FRendererResourceCoordinator::~FRendererResourceCoordinator()
	{
		Stop();
	}

	auto FRendererResourceCoordinator::Start(
		FConsoleCommandRegistry& InRegistry,
		FRequestSink RequestSink) -> bool
	{
		Stop();
		auto State = std::make_shared<FSharedState>();
		State->RequestSink = std::move(RequestSink);
		Registry = &InRegistry;
		SharedState = State;

#if DURIN_WITH_EDITOR
		ReloadShadersHandle = Registry->RegisterCommand({
			.Name = "renderer.reload-shaders",
			.Description =
				"Refreshes the global shader map and invalidates dependent renderer resources.",
			.Usage = "renderer.reload-shaders <changed|all>",
			.Execute = [State](std::span<const std::string> Args) {
				if (Args.size() != 1)
				{
					return FConsoleCommandResult::Failure(
						"Usage: renderer.reload-shaders <changed|all>");
				}
				if (Args[0] == "changed")
				{
					return QueueRequest(
						State,
						ERendererResourceInvalidationCause::ShaderChanged,
						"Queued global shader refresh.");
				}
				if (Args[0] == "all")
				{
					return QueueRequest(
						State,
						ERendererResourceInvalidationCause::ShaderAll,
						"Queued refresh of all shaders.");
				}
				return FConsoleCommandResult::Failure(
					"Usage: renderer.reload-shaders <changed|all>");
			},
		});
#endif
		RetryResourcesHandle = Registry->RegisterCommand({
			.Name = "renderer.retry-resources",
			.Description =
				"Retries failed shader/content preparation; native resource failures terminate.",
			.Usage = "renderer.retry-resources",
			.Execute = [State](std::span<const std::string> Args) {
				if (!Args.empty())
				{
					return FConsoleCommandResult::Failure(
						"Usage: renderer.retry-resources");
				}
				return QueueRequest(
					State,
					ERendererResourceInvalidationCause::ManualRetry,
					"Queued shader/content preparation retry."
				);
			},
		});
#if DURIN_WITH_EDITOR
		if (ReloadShadersHandle == 0)
		{
			Stop();
			return false;
		}
#endif
		if (RetryResourcesHandle != 0)
		{
			return true;
		}

		Stop();
		return false;
	}

	auto FRendererResourceCoordinator::Stop() -> void
	{
		if (SharedState)
		{
			std::scoped_lock Lock(SharedState->Mutex);
			SharedState->bAcceptingRequests = false;
			SharedState->RequestSink = {};
		}
		if (Registry != nullptr)
		{
#if DURIN_WITH_EDITOR
			Registry->UnregisterCommand(ReloadShadersHandle);
#endif
			Registry->UnregisterCommand(RetryResourcesHandle);
		}
#if DURIN_WITH_EDITOR
		ReloadShadersHandle = 0;
#endif
		RetryResourcesHandle = 0;
		Registry = nullptr;
		SharedState.reset();
	}

	auto FRendererResourceCoordinator::Request(
		ERendererResourceInvalidationCause Cause)
		-> FConsoleCommandResult
	{
		if (!SharedState)
		{
			return FConsoleCommandResult::Failure(
				"Renderer resource invalidation is not available.");
		}
		return QueueRequest(
			SharedState,
			Cause,
			"Queued internal renderer resource invalidation.");
	}

#if DURIN_WITH_EDITOR
	auto FRendererResourceCoordinator::Apply_RenderThread(ERendererResourceInvalidationCause Cause) -> void
	{
		check(IsInRenderingThread());
		if (Cause != ERendererResourceInvalidationCause::ManualRetry)
		{
			AdvanceShaderReloadGeneration();
			NotifyMaterialShaderReload(Cause == ERendererResourceInvalidationCause::ShaderAll
				? EMaterialShaderReloadScope::All : EMaterialShaderReloadScope::Changed);
		}
		InvalidateShaderMapPreparations();
	}
#endif

	auto FRendererResourceCoordinator::ReleaseResources_RenderThread() -> void
	{
		check(IsInRenderingThread());
		GetGlobalShaderMap().Shutdown_RenderThread();
	}

} // namespace Durin
