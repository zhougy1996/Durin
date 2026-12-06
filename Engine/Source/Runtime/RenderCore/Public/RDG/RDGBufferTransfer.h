#pragma once

#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FRHIGPUBufferReadback;

	constexpr auto RDGCopySource(FRDGBufferParameter Range) -> FRDGBufferAccess
	{
		return {Range.Buffer, Range.Offset, Range.Size, ERDGUse::Read, ERHIAccess::TransferRead};
	}

	// Both ranges cover the same number of bytes. Only the destination interval is overwritten.
	RENDERCORE_API auto AddCopyBufferPass(FRDGBuilder& Graph, std::string_view Name,
		FRDGBufferParameter Source, FRDGBufferParameter Destination) -> FRDGPassHandle;

	// Record after the caller's completion predicate succeeds. The source range must be covered by a transfer read declared by the executing pass.
	RENDERCORE_API auto EnqueueRDGBufferReadback(FRHICommandListImmediate& Commands,
		const FRDGBufferAccess& Source, FRHIGPUBufferReadback& Request) -> void;

	BEGIN_RDG_PARAMETERS(FRDGBufferReadbackParameters, RENDERCORE_API)
		RDG_PARAMETER_FIELD(Source, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
}
