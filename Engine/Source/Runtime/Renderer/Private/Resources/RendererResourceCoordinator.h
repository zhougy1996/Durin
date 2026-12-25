#pragma once

#include "CoreMinimal.h"

#include "Console/ConsoleCommand.h"
#include "RendererAPI.h"

namespace Durin
{
	enum class ERendererResourceInvalidationCause : uint8
	{
		ShaderChanged,
		ShaderAll,
		ManualRetry,
	};

	class FRendererResourceCoordinator
	{
	public:
		using FRequestSink =
			std::function<void(ERendererResourceInvalidationCause)>;

		RENDERER_API ~FRendererResourceCoordinator();

		RENDERER_API auto Start(
			FConsoleCommandRegistry& Registry,
			FRequestSink RequestSink) -> bool;

		RENDERER_API auto Stop() -> void;
		RENDERER_API auto Request(
			ERendererResourceInvalidationCause Cause)
			-> FConsoleCommandResult;
		RENDERER_API auto Apply_RenderThread(ERendererResourceInvalidationCause Cause) -> void;
		auto ReleaseResources_RenderThread() -> void;

	private:
		struct FSharedState;
		static auto QueueRequest(
			const std::shared_ptr<FSharedState>& State,
			ERendererResourceInvalidationCause Cause,
			std::string Message) -> FConsoleCommandResult;

		std::shared_ptr<FSharedState> SharedState;
		FConsoleCommandRegistry* Registry = nullptr;
		FConsoleCommandHandle ReloadShadersHandle = 0;
		FConsoleCommandHandle RetryResourcesHandle = 0;
	};

} // namespace Durin
