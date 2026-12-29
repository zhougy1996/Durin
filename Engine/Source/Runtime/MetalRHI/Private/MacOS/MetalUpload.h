#pragma once

#include "CoreMinimal.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	// Each command buffer owns its staging until successful GPU completion.
	class FMetalUploadPool final
	{
	public:
		using FBatch = std::vector<NS::SharedPtr<MTL::Buffer>>;

		explicit FMetalUploadPool(MTL::Device* InDevice) : Device(NS::RetainPtr(InDevice)) {}
		~FMetalUploadPool();
		auto Reserve(FBatch& Batch, uint64 Bytes) -> MTL::Buffer*;
		void Recycle(FBatch& Batch);

	private:
		static constexpr uint64 BlockBytes = 4096;
		NS::SharedPtr<MTL::Device> Device;
		std::mutex Mutex;
		std::array<NS::SharedPtr<MTL::Buffer>, 16> Idle;
		size_t Count = 0;
	};
}
