#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	namespace
	{
		struct FMaterialTargetProfile
		{
			std::string_view Label;
			const FShaderTargetIdentity& Target;
		};
		const FMaterialTargetProfile Profiles[] = {
			{"vulkan-spirv-1.5", VulkanShaderTarget},
			{"metal-msl-2.0", MetalShaderTarget},
			{"metal-library-1", MetalLibraryShaderTarget}
		};
	}

	auto GetMaterialTargetLabel(const FShaderTargetIdentity& Target) -> std::string_view
	{
		for (const auto& Profile : Profiles)
			if (Target == Profile.Target) return Profile.Label;
		return {};
	}

	auto ParseMaterialTargetLabel(std::string_view Label) -> std::optional<FShaderTargetIdentity>
	{
		for (const auto& Profile : Profiles)
			if (Label == Profile.Label) return Profile.Target;
		return std::nullopt;
	}
}
