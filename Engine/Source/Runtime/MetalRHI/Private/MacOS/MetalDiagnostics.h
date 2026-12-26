#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	// One identity for all counter pages of a device. Queries can outlive shutdown.
	// Never hold this lock while acquiring a pool, queue or executor lock.
	struct FMetalDiagnostics
	{
		using FClock = std::chrono::steady_clock;
		const bool bEnabled = IsRHICommandDiagnosticsEnabled();
		std::mutex Mutex;
		FRHIDiagnosticNamingStatistics Naming;
		FRHIGPUTimingStatistics Timing;
		FRHICompletionDiagnosticStatistics Completion;
		FRHIMemoryStatistics Memory;

		static auto Elapsed(FClock::time_point Start) -> uint64
		{
			return std::chrono::duration_cast<std::chrono::nanoseconds>(FClock::now() - Start).count();
		}

		void RecordTransfer(bool bUpload, uint64 Bytes)
		{
			if (!bEnabled) return;
			std::lock_guard Lock(Mutex);
			if (bUpload)
			{
				++Memory.UploadOperationCount;
				Memory.UploadBytes += Bytes;
			}
			else
			{
				++Memory.ReadbackOperationCount;
				Memory.ReadbackBytes += Bytes;
			}
		}

		struct FWait
		{
			explicit FWait(FMetalDiagnostics& InStats) : Stats(InStats)
			{
				if (Stats.bEnabled) Start = FClock::now();
			}
			~FWait()
			{
				if (!Stats.bEnabled) return;
				const auto Duration = Elapsed(Start);
				std::lock_guard Lock(Stats.Mutex);
				++Stats.Memory.GPUWaitCount;
				Stats.Memory.GPUWaitNanoseconds += Duration;
			}
			FMetalDiagnostics& Stats;
			FClock::time_point Start;
		};
	};

	// A logical region may span several short-lived encoders. Only the render
	// encoder can remain open across RHI calls.
	class FMetalEncoderLabels
	{
	public:
		void Configure(FMetalDiagnostics& Stats) { Diagnostics = Stats.bEnabled ? &Stats : nullptr; }
		void Push(std::string_view Name);
		void Pop();
		void Begin(MTL::CommandBuffer& Command, MTL::CommandEncoder& Encoder, const char* Kind, FName Pass = {});
		void End(MTL::CommandEncoder& Encoder);
		void Reset();

	private:
		void PushNative(NS::String* Name);
		void PopNative();
		FMetalDiagnostics* Diagnostics = nullptr;
		MTL::CommandEncoder* Current = nullptr;
		std::vector<NS::SharedPtr<NS::String>> Groups;
	};
}
