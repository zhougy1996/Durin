#include "MetalUpload.h"
#include "MetalAutoreleasePool.h"
#include "MetalBuffer.h"
#include "Backend/RHICreation.h"

namespace Durin
{
	FMetalUploadPool::~FMetalUploadPool()
	{
		const FMetalAutoreleasePool Pool;
		for (auto& Block : Idle) Block.reset();
	}

	auto FMetalUploadPool::Reserve(FBatch& Batch, uint64 Bytes) -> MTL::Buffer*
	{
		NS::SharedPtr<MTL::Buffer> Buffer;
		if (Bytes <= BlockBytes)
		{
			std::lock_guard Lock(Mutex);
			if (Count) Buffer = std::move(Idle[--Count]);
		}
		if (!Buffer)
		{
			Buffer = Buffers.Allocate(ERHIMemoryAllocationClass::TransferUpload, std::max(Bytes, BlockBytes));
			if (!Buffer) RHITerminateOnFailure("Metal upload", "native staging allocation failed");
		}
		Batch.push_back(std::move(Buffer));
		return Batch.back().get();
	}

	void FMetalUploadPool::Recycle(FBatch& Batch)
	{
		if (Batch.empty()) return;
		// Take the lock once per submission. The payload releases overflow outside the lock.
		std::lock_guard Lock(Mutex);
		for (auto& Buffer : Batch)
		{
			if (Count == Idle.size()) break;
			if (Buffer->length() == BlockBytes) Idle[Count++] = std::move(Buffer);
		}
	}
}
