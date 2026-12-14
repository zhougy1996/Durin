#pragma once

#include "CoreMinimal.h"

#include "RenderCoreAPI.h"
#include "RHIResources.h"
#include "PipelineStateCache.h"

namespace Durin
{
	struct FRenderResourceGeneration;
	// A retained CPU preparation reports completion (including failure/cancel) or
	// invalidation by leaving Pending. Polling never submits or joins work.
	class FRenderPreparationDependency
	{
	public:
		virtual ~FRenderPreparationDependency() = default;
		virtual auto IsPending() const -> bool = 0;
	};
	class FRenderResourceAttemptState;

	// Nested resource slots each capture their own requests. A Pending candidate
	// exposes no payload and does not consume a failure retry.
	class RENDERCORE_API FRenderPipelinePreparationScope
	{
	public:
		FRenderPipelinePreparationScope(FRenderResourceAttemptState& Attempt, const FRenderResourceGeneration& Generation);
		~FRenderPipelinePreparationScope();
		FRenderPipelinePreparationScope(const FRenderPipelinePreparationScope&) = delete;
		auto HasPending() const -> bool { return bPending; }
		auto MarkPending() -> void { bPending = true; }
		auto PropagatePending() -> void;
		// CPU preparation is owned only until this resource attempt publishes or resets.
		static auto RetainPreparation(std::shared_ptr<const FRenderPreparationDependency> Preparation) -> void;
		static auto MarkResourcePending() -> void;
		auto ReleasePreparations() -> void;
	private:
		FRenderResourceAttemptState& Attempt;
		FRenderPipelinePreparationScope* Previous;
		bool bPending = false;

	};
}
