#pragma once

#include "CoreMinimal.h"

#include "Console/ConsoleCommand.h"
#include "RendererAPI.h"

namespace Durin
{
	enum class ERendererResourceInvalidationCause : uint8
	{
#if DURIN_WITH_EDITOR
		ShaderChanged,
		ShaderAll,
#endif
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
#if DURIN_WITH_EDITOR
		RENDERER_API auto Apply_RenderThread(ERendererResourceInvalidationCause Cause) -> void;
#endif
		auto ReleaseResources_RenderThread() -> void;

	private:
		struct FSharedState;
		static auto QueueRequest(
			const std::shared_ptr<FSharedState>& State,
			ERendererResourceInvalidationCause Cause,
			std::string Message) -> FConsoleCommandResult;

		std::shared_ptr<FSharedState> SharedState;
		FConsoleCommandRegistry* Registry = nullptr;
#if DURIN_WITH_EDITOR
		FConsoleCommandHandle ReloadShadersHandle = 0;
#endif
		FConsoleCommandHandle RetryResourcesHandle = 0;
	};

} // namespace Durin
