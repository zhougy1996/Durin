#pragma once

#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FRHIGPUBufferReadback;

	constexpr auto RDGCopySource(FRDGBufferRef Buffer) -> FRDGBufferAccess
	{
		return {Buffer, ERDGUse::Read, ERHIAccess::TransferRead};
	}

	// Only the destination interval is overwritten. Disjoint copies within one buffer
	// require a graph allocator for temporary storage.
	RENDERCORE_API auto AddCopyBufferPass(FRDGBuilder& Graph, FRHIEventNameView Name,
		FRDGBufferRef Destination, uint32 DestinationOffset, FRDGBufferRef Source, uint32 SourceOffset, uint32 NumBytes) -> FRDGPassHandle;

	// Record after the caller's completion predicate succeeds. The pass declares the source buffer for transfer read.
	RENDERCORE_API auto EnqueueRDGBufferReadback(FRHICommandListImmediate& Commands,
		const FRDGBufferAccess& Source, FRHIGPUBufferReadback& Request, uint32 Offset, uint32 NumBytes) -> void;

	BEGIN_RDG_PARAMETERS(FRDGBufferReadbackParameters, RENDERCORE_API)
		RDG_PARAMETER_FIELD(Source, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
}
