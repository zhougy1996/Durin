#pragma once

#include "CoreMinimal.h"
#include "RHIGlobals.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	// One logical stack survives encoder and command buffer switches.
	class FMetalBreadcrumbs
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
