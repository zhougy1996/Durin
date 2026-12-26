#include "MetalGPUTiming.h"
#include "Backend/RHICreation.h"

namespace Durin
{
	auto FMetalGPUTimingPool::Create(MTL::Device& Device) -> std::shared_ptr<FMetalGPUTimingPool>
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
			return Page;
		}
		return {};
	}
}
