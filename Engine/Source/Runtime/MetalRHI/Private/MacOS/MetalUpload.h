#pragma once

#include "CoreMinimal.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	class FMetalSharedBuffers;

	// Each command buffer owns its staging until successful GPU completion.
	class FMetalUploadPool final
	{
	public:
		using FBatch = std::vector<NS::SharedPtr<MTL::Buffer>>;

		explicit FMetalUploadPool(FMetalSharedBuffers& InBuffers) : Buffers(InBuffers) {}
		~FMetalUploadPool();
		auto Reserve(FBatch& Batch, uint64 Bytes) -> MTL::Buffer*;
		void Recycle(FBatch& Batch);

	private:
		static constexpr uint64 BlockBytes = 4096;
		FMetalSharedBuffers& Buffers;
		std::mutex Mutex;
		std::array<NS::SharedPtr<MTL::Buffer>, 16> Idle;
		size_t Count = 0;
	};
}
