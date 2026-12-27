#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "MetalAutoreleasePool.h"
#include "MetalGPUTiming.h"
#include "MetalDiagnostics.h"
#include "MetalReadback.h"
#include "MetalUpload.h"
#include "Backend/RHICompletionBackend.h"
#include "RHIResources.h"
#include "RHIContext.h"
#include "RHIGPUReadback.h"
#include <Metal/Metal.hpp>
#include <QuartzCore/QuartzCore.hpp>

namespace Durin
{
	class FDynamicRHI;
	class FMetalSharedBuffers;
	struct FMetalUniformAllocation;
	struct FMetalSubmissionOwners;
	struct FMetalSubmissionState final : IRHICommandSubmission
	{
		explicit FMetalSubmissionState(NS::SharedPtr<MTL::CommandQueue> InQueue);
		auto CreateCommandBuffer(const std::shared_ptr<void>& ReplayOwner = {}) const -> NS::SharedPtr<MTL::CommandBuffer>;
		void Submit(FBatches Batches) override;
		void Complete(const FRHIGPUSyncPointRef& Producer, FMetalSubmissionOwners& Owners,
			MTL::CommandBufferStatus Status, MTL::CommandBuffer* Completed = nullptr);
		std::shared_ptr<FMetalDiagnostics> Diagnostics = std::make_shared<FMetalDiagnostics>();
		std::shared_ptr<FMetalSharedBuffers> SharedBuffers;
		FMetalUploadPool UploadPool;
		FMetalReadbackPool ReadbackPool;
		~FMetalSubmissionState()
		{
			const FMetalAutoreleasePool Pool;
			Queue.reset();
		}
		std::shared_ptr<FMetalGPUTimingPool> TimingPool;
		std::mutex Mutex;
		std::condition_variable Completion;
		std::unique_ptr<FRHIGPUQueueTimeline> Timeline;
		size_t PendingCallbacks = 0;

	private:
		NS::SharedPtr<MTL::CommandQueue> Queue;
	};

	// Completion payload owns GPU dependencies independently of backend/command lifetime.
	// It deliberately contains no command buffer, avoiding a handler ownership cycle.
	struct FMetalSubmissionOwners
	{
		FMetalDiagnostics::FClock::time_point CommitTime;
		struct FTimingSample
		{
			std::shared_ptr<FMetalTimingInterval> Interval;
			bool bWholeBuffer = false;
		};
		struct FReadback
		{
			FMetalReadbackLease Staging;
			std::shared_ptr<RHIPrivate::FReadbackState> Request;
		};
		FMetalSubmissionOwners() = default;
		FMetalSubmissionOwners(FMetalSubmissionOwners&&) = default;
		auto operator=(FMetalSubmissionOwners&&) -> FMetalSubmissionOwners& = default;
		void Abandon();
		void Retire(FMetalUploadPool& UploadPool, MTL::CommandBufferStatus Status, MTL::CommandBuffer* Completed);
		void RetainReplay(const std::shared_ptr<void>& Owner);

	private:
		TInlineArray<std::shared_ptr<void>, 1> ReplayOwners;

	public:
		// Replay owns stable handles. Staging and replaceable uniform versions
		// have no stable owner in the recorded command list.
		FMetalUploadPool::FBatch Uploads;
		std::vector<std::shared_ptr<FMetalUniformAllocation>> Uniforms;
		std::vector<FReadback> Readbacks;
		std::vector<FTimingSample> TimingSamples;
		NS::SharedPtr<CA::MetalDrawable> Drawable;
	};

	struct FMetalPendingSubmission final
	{
		explicit FMetalPendingSubmission(const FMetalSubmissionState& State, const std::shared_ptr<void>& ReplayOwner = {})
			: Command(State.CreateCommandBuffer(ReplayOwner))
		{
			if (ReplayOwner) GetOwners().RetainReplay(ReplayOwner);
		}
		FMetalPendingSubmission(FMetalPendingSubmission&&) = default;
		~FMetalPendingSubmission();
		auto GetOwners() -> FMetalSubmissionOwners&;
		void Abandon();
		void CommitStandalone(const std::shared_ptr<FMetalSubmissionState>& State);
		NS::SharedPtr<MTL::CommandBuffer> Command;
		FRHIGPUSyncPointRef Producer;

	private:
		friend struct FMetalSubmissionState;
		void Track(const std::shared_ptr<FMetalSubmissionState>& State);
		void Commit();
		std::shared_ptr<FMetalSubmissionOwners> Owners;
	};

	class FMetalPlatformCommandBatch final : public IRHIPlatformCommandBatch
	{
	public:
		explicit FMetalPlatformCommandBatch(std::shared_ptr<FMetalSubmissionState> InState)
			: State(std::move(InState)) {}
		~FMetalPlatformCommandBatch() override;
		void Append(FMetalPendingSubmission&& Submission, const FRHIGPUSyncPointRef& Signal);

	private:
		friend struct FMetalSubmissionState;
		std::shared_ptr<FMetalSubmissionState> State;
		std::vector<FMetalPendingSubmission> Submissions;
	};

	// Borrow for backend qualification/diagnostics; valid only while RHI is initialized.
	auto GetMetalSubmissionQueue(FDynamicRHI& RHI) -> MTL::CommandQueue*;
}
