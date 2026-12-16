#pragma once

#include "CoreMinimal.h"

#include "RHIGlobals.h"
#include "RHIInitialization.h"

namespace Durin { class FRHICommandList; }

namespace Durin::VulkanRHI
{
	enum class EPrimaryOrder { AFirst, BFirst, Combined, Serial };

	// Always enqueue A then B. Control translation independently of submission order.
	auto SubmitPrimaryPair(FRHICommandList&& A, FRHICommandList&& B, EPrimaryOrder Order) -> void;

	// Supplies the explicit initialization mode required by Vulkan integration tests.
	auto GetVulkanTestInitializationContext() -> FRHIInitializationContext;

	// Own one device under a fixed execution, validation and queue configuration.
	class FScopedVulkanTestDevice final
	{
	public:
		FScopedVulkanTestDevice() = default;
		~FScopedVulkanTestDevice();
		FScopedVulkanTestDevice(const FScopedVulkanTestDevice&) = delete;
		auto operator=(const FScopedVulkanTestDevice&) -> FScopedVulkanTestDevice& = delete;

		[[nodiscard]] auto Initialize(const char* ExecutionMode,
			FRHIInitializationContext Context = GetVulkanTestInitializationContext()) -> bool;
		auto Shutdown() -> void;
		auto RunVariant(const std::function<void()>& Body) const -> void;

	private:
		std::optional<std::string> PreviousMode;
		FDynamicRHI* Device = nullptr;
	};
}
