#pragma once

#include "CoreMinimal.h"

#include "Backend/RHIPipelineCompilation.h"

namespace Durin
{
	// Device-local executable work. Only the admitting caller starts a new job,
	// after publishing its wrapper and releasing the wrapper cache lock.
	class FPendingPipelineCompilations
	{
	public:
		explicit FPendingPipelineCompilations(FRHIPipelineCompileBackend Backend);
		~FPendingPipelineCompilations();
		auto CloseAdmission() -> void;
		auto Shutdown() -> void;
		auto IsClosed() const -> bool;
		auto GetStatistics() const -> FRHIPipelineCreationStatistics;
	private:
		friend class FPipelineCompilation;
		struct FReadyQueue;
		struct FJob;
		struct FAdmission
		{
			FPipelineCompilation Compilation;
			FJob* NewJob = nullptr;
		};
		auto Admit(const FGraphicsPipelineStateKey& Key, EPSOPrecachePriority Priority) -> FAdmission;
		auto Admit(const FComputePipelineStateKey& Key, EPSOPrecachePriority Priority) -> FAdmission;
		auto Start(FJob& Job, const FGraphicsPipelineStateInitializer& Initializer, std::string_view Name,
			EGraphicsPipelinePurpose Purpose = EGraphicsPipelinePurpose::Runtime) -> void;
		auto Start(FJob& Job, const FComputePipelineStateInitializer& Initializer, std::string_view Name) -> void;
		auto ReserveCacheMetadata(uint64 Bytes) -> std::shared_ptr<void>;
		friend class FRHIPipelineStateCache;
		struct FState;
		std::unique_ptr<FState> State;
	};
}
