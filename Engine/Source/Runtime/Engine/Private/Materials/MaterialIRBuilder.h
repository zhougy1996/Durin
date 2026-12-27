#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialIR.h"

namespace Durin::MIR
{
	// Root descriptions live only during construction. Freeze captures their
	// final values, so no mutable reference can escape into a reader.
	struct FModuleRoots
	{
		using FAttributeRoot = FModule::FAttributeRoot;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		std::vector<FAttributeRoot> AttributeRoots;
		std::vector<FAttributeRoot> CustomOutputRoots;

		ENGINE_API FModuleRoots();
		ENGINE_API auto Attribute(EMaterialProperty Property) -> FAttributeRoot&;
		ENGINE_API auto CustomOutput(FGuid Id) -> FAttributeRoot&;
	};

	class FModuleBuilder
	{
	public:
		ENGINE_API FModuleBuilder();
		ENGINE_API ~FModuleBuilder();
		FModuleBuilder(const FModuleBuilder&) = delete;
		auto operator=(const FModuleBuilder&) -> FModuleBuilder& = delete;
		ENGINE_API auto GetValues() const -> const FValueList&;
		ENGINE_API auto Append(FValue&& Value) -> const FValue&;
		[[nodiscard]] ENGINE_API auto Freeze(const FModuleRoots& Roots) && -> FModule;

	private:
		std::unique_ptr<FModule::FStorage> Storage;
	};
}
#endif
