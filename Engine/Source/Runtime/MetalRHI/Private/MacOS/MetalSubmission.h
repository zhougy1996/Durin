#pragma once

#include "CoreMinimal.h"
#include "MetalAutoreleasePool.h"
#include "MetalGPUTiming.h"
#include "MetalDiagnostics.h"
#include "MetalReadback.h"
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
	struct FMetalSubmissionState final : IRHICommandSubmission
	{
		explicit FMetalSubmissionState(NS::SharedPtr<MTL::CommandQueue> InQueue);
		auto CreateCommandBuffer() const -> NS::SharedPtr<MTL::CommandBuffer>;
		void Submit(FBatches Batches) override;
		std::shared_ptr<FMetalDiagnostics> Diagnostics = std::make_shared<FMetalDiagnostics>();
		std::shared_ptr<FMetalSharedBuffers> SharedBuffers;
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
		std::shared_ptr<FMetalReadbackPool> ReadbackPool;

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
		FMetalSubmissionOwners(const FMetalSubmissionOwners&) = delete;
		auto operator=(const FMetalSubmissionOwners&) -> FMetalSubmissionOwners& = delete;
		void Abandon();
		~FMetalSubmissionOwners() { Release(); }
		auto Release() -> void
		{
			const FMetalAutoreleasePool Pool;
			Drawable.reset();
			Readbacks.clear();
			TimingSamples.clear();
			Uniforms.clear();
			StorageOwners.clear();
		}
		std::vector<std::shared_ptr<void>> StorageOwners;
		// The retained command buffer owns encoded handles. Uniform updates can
		// replace the resource table, so capture that version once per binding.
		std::vector<std::shared_ptr<FMetalUniformAllocation>> Uniforms;
		std::vector<FReadback> Readbacks;
		std::vector<FTimingSample> TimingSamples;
		NS::SharedPtr<CA::MetalDrawable> Drawable;
	};

	struct FMetalPendingSubmission final
	{
		explicit FMetalPendingSubmission(const FMetalSubmissionState& State) : Command(State.CreateCommandBuffer()) {}
		FMetalPendingSubmission(FMetalPendingSubmission&&) = default;
		auto operator=(FMetalPendingSubmission&&) -> FMetalPendingSubmission& = default;
		~FMetalPendingSubmission()
		{
			const FMetalAutoreleasePool Pool;
			Command.reset();
		}
		NS::SharedPtr<MTL::CommandBuffer> Command;
		std::shared_ptr<FMetalSubmissionOwners> Owners = std::make_shared<FMetalSubmissionOwners>();
		FRHIGPUSyncPointRef Producer;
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
	void CommitStandaloneMetalCommand(const std::shared_ptr<FMetalSubmissionState>& State, MTL::CommandBuffer& Command,
		const std::shared_ptr<FMetalSubmissionOwners>& Owners);
	// Native completion status is an input so failure handling can be tested safely.
	auto CompleteMetalSubmission(FMetalSubmissionState& State,
		const FRHIGPUSyncPointRef& Producer, FMetalSubmissionOwners& Owners,
		MTL::CommandBufferStatus Status, MTL::CommandBuffer* Completed = nullptr) -> void;
}
