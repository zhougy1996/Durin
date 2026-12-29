#pragma once

#include "CoreMinimal.h"
#include "RHIGlobals.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	// Logical regions span encoder switches within one context.
	class FMetalEncoderLabels
	{
	public:
		void Push(std::string_view Name);
		void Pop();
		void Attach(MTL::CommandBuffer& Command, MTL::CommandEncoder& Encoder, const char* Kind, FName Pass = {});
		void Detach();

	private:
		const bool bEnabled = IsRHICommandDiagnosticsEnabled();
		MTL::CommandEncoder* Current = nullptr;
		std::vector<NS::SharedPtr<NS::String>> Groups;
	};
}
