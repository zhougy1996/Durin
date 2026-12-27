#pragma once

#include "CoreMinimal.h"

#include "VulkanRHIAPI.h"

namespace Durin { class FYamlNodeView; }

namespace Durin::VulkanRHI
{
	// Classifies why a Vulkan requirement may be activated or rejected.
	enum class EVulkanRequirementClass : uint8
	{
		RequiredRuntime,
		PlatformRequired,
		OptionalFeature,
		OptionalDiagnostic,
		PromotedCore,
	};

	struct FVulkanRequirementState
	{
		std::string Name;
		EVulkanRequirementClass Class = EVulkanRequirementClass::OptionalFeature;
		bool bSupported = false;
		bool bRequested = false;
		bool bActivated = false;
	};

	struct FVulkanInstanceNegotiationInput
	{
		uint32 LoaderApiVersion = 0;
		std::vector<std::string> AvailableExtensions;
		std::vector<std::string> AvailableLayers;
		std::vector<std::string> PlatformRequiredExtensions;
		bool bRequestDiagnostics = false;
	};

	struct FVulkanInstanceNegotiationResult
	{
		uint32 ApiVersion = 0;
		std::vector<FVulkanRequirementState> Requirements;
		std::vector<std::string> EnabledExtensions;
		std::vector<std::string> EnabledLayers;
		// Human-readable startup diagnostics; callers do not parse these reasons.
		std::vector<std::string> RejectionReasons;

		auto IsSuccess() const -> bool { return RejectionReasons.empty(); }
	};

	struct FVulkanValidationPolicy
	{
		bool bRequestDiagnostics = false;
		bool bInvalidSetting = false;
	};

	VULKANRHI_API auto ResolveVulkanValidationPolicy(
		FYamlNodeView ConfiguredMode,
		bool bShippingBuild) -> FVulkanValidationPolicy;
	VULKANRHI_API auto GetRequiredInstanceExtensions(bool bWindowed) -> std::vector<std::string>;
	VULKANRHI_API auto NegotiateVulkanInstance(const FVulkanInstanceNegotiationInput& Input)
		-> FVulkanInstanceNegotiationResult;

}
