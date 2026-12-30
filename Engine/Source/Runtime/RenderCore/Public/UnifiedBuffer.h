#pragma once

#include "CoreMinimal.h"
#include "Containers/ContainersFwd.h"
#include "RenderCoreAPI.h"
#include "RDG/RDGDefinitions.h"
#include "RHIResources.h"

namespace Durin
{
	// Persistent uint4 storage. Keep the old contents on growth, with no CPU shadow copy.
	RENDERCORE_API auto ResizeStructuredBufferIfNeeded(FRDGBuilder& Graph, FBufferRHIRef& Storage,
		uint32 NumBytes, const char* Name) -> FRDGBufferRef;

	// One writer per destination record. Consecutive destinations use a direct transfer.
	class FScatterUploadBuffer
	{
	public:
		explicit FScatterUploadBuffer(uint32 InStride) : Stride(InStride) { require(Stride && Stride % 16 == 0); }

		template<class T>
		void Add(uint32 Index, const T& Value)
		{
			static_assert(std::is_trivially_copyable_v<T> && sizeof(T) % 16 == 0);
			require(sizeof(T) == Stride);
			if (Indices.empty()) Indices.resize(2); // Dispatch word count and record stride.
			else if (Index != Indices.back() + 1) bContiguous = false;
			Indices.push_back(Index);
			MaxIndex = std::max(MaxIndex, Index);
			Data.append_range(std::as_bytes(std::span(&Value, 1)));
		}

		RENDERCORE_API void Upload(FRDGBuilder& Graph, FRDGBufferRef Destination, const char* Name) &&;

	private:
		std::vector<uint32> Indices;
		FByteBuffer Data;
		uint32 Stride;
		uint32 MaxIndex = 0;
		bool bContiguous = true;
	};
}
