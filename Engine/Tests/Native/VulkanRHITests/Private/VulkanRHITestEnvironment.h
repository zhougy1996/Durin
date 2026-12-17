#pragma once

#include "CoreMinimal.h"

#include "NativeRHIEnvironment.h"
#include "RHIInitialization.h"

namespace Durin { class FRHICommandList; }

namespace Durin::VulkanRHI
{
	enum class EPrimaryOrder { AFirst, BFirst, Combined, Serial };

	// Always enqueue A then B. Control translation independently of submission order.
	auto SubmitPrimaryPair(FRHICommandList&& A, FRHICommandList&& B, EPrimaryOrder Order) -> void;

	// Own one device under a fixed execution, validation and queue configuration.
	class FScopedVulkanTestDevice final
	{
	public:
		[[nodiscard]] auto Initialize(const char* ExecutionMode,
			ERHIInitializationMode InitializationMode = ERHIInitializationMode::Headless) -> bool;
		auto RunVariant(const std::function<void()>& Body) const -> void;

	private:
		std::optional<Testing::FScopedRHIEnvironment> Environment;
	};
}
