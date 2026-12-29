#pragma once

#include "CoreMinimal.h"
#include "RHIBreadcrumbs.h"
#include "RHIGlobals.h"
#include "MetalGPUTiming.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	// One logical stack survives encoder and command buffer switches.
	class FMetalBreadcrumbs
	{
	public:
		struct FEntry
		{
			NS::SharedPtr<NS::String> Label;
			FMetalTimingSample Timing;
		};
		auto Active() -> std::span<FEntry> { return Groups; }
		void Push(const FRHIBreadcrumbData& Event);
		void Pop();
		void Attach(MTL::CommandBuffer& Command, MTL::CommandEncoder& Encoder, const char* Kind, FName Pass = {});
		void Detach();

	private:
		const bool bEnabled = IsRHICommandDiagnosticsEnabled();
		MTL::CommandEncoder* Current = nullptr;
		std::vector<FEntry> Groups;
	};
}
