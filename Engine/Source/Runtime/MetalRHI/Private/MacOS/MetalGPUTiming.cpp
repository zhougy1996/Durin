#include "MetalGPUTiming.h"
#include "Backend/RHICreation.h"

namespace Durin
{
	auto FMetalGPUTimingPool::Create(MTL::Device& Device, const std::shared_ptr<FMetalDiagnostics>& Diagnostics) -> std::shared_ptr<FMetalGPUTimingPool>
	{
		const FMetalAutoreleasePool Pool;
		if (!Device.supportsCounterSampling(MTL::CounterSamplingPointAtStageBoundary)) return {};
		auto* Sets = Device.counterSets();
		for (NS::UInteger Index = 0; Sets && Index < Sets->count(); ++Index)
		{
			auto* Set = Sets->object<MTL::CounterSet>(Index);
			if (!Set->name()->isEqualToString(MTL::CommonCounterSetTimestamp)) continue;
			auto Desc = NS::TransferPtr(MTL::CounterSampleBufferDescriptor::alloc()->init());
			Desc->setCounterSet(Set);
			Desc->setSampleCount(Capacity * 2);
			Desc->setStorageMode(MTL::StorageModeShared);
			NS::Error* Error = nullptr;
			auto Page = std::make_shared<FMetalGPUTimingPool>();
			Page->Buffer = NS::TransferPtr(Device.newCounterSampleBuffer(Desc.get(), &Error));
			Page->Marker = NS::TransferPtr(Device.newBuffer(4, MTL::ResourceStorageModeShared));
			if (!Page->Buffer || !Page->Marker)
				RHITerminateOnFailure("Metal timestamp pool", "native allocation failed");
			Page->Diagnostics = Diagnostics;
			if (Diagnostics->bEnabled)
			{
				std::lock_guard Lock(Diagnostics->Mutex);
				++Diagnostics->Timing.AllocatedPages;
				Diagnostics->Timing.IntervalCapacity += Capacity;
			}
			return Page;
		}
		return {};
	}
}
