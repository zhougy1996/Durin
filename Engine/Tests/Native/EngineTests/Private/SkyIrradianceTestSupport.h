#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "RHIGPUReadback.h"
#include "RHICommandList.h"
#include "Resources/EnvironmentLightingResources.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	inline void ReadSkySH(FRHICommandListImmediate& Commands, const FSkyLightingGeneration& Sky, FSkyIrradianceSH& Rows)
	{
		auto* Buffer = Sky.IrradianceSH.GetReference();
		ASSERT_TRUE(Buffer);
		ASSERT_EQ(Buffer->GetSize(), sizeof(Rows));
		FRHIGPUBufferReadback Request;
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.Transition({Buffer, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead});
		Request.EnqueueCopy(Commands, Buffer);
		Commands.Transition({Buffer, ERHIAccess::TransferRead, ERHIAccess::GraphicsShaderRead});
		Commands.EndGPUSubmission();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_TRUE(Request.Wait(Commands));
		const void* Data = Request.Lock(sizeof(Rows));
		ASSERT_TRUE(Data);
		std::memcpy(Rows.data(), Data, sizeof(Rows));
		Request.Unlock();
	}

	inline auto EvaluateSkySH(const FSkyIrradianceSH& Rows, FVector3f N) -> FVector3f
	{
		FVector3f Result;
		for (uint32 C = 0; C < 3; ++C)
		{
			const auto& A = Rows[C];
			const auto& B = Rows[C + 3];
			Result[C] = std::max(0.f, A.w + A.x * N.x + A.y * N.y + A.z * N.z
				+ B.x * N.x * N.y + B.y * N.y * N.z + B.z * N.z * N.z + B.w * N.z * N.x
				+ Rows[6][C] * (N.x * N.x - N.y * N.y));
		}
		return Result;
	}
}
