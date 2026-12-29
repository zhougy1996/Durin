#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialIR.h"

namespace Durin::MIR
{
	class FModuleBuilder
	{
	public:
		FModuleBuilder();
		~FModuleBuilder();
		FModuleBuilder(const FModuleBuilder&) = delete;
		auto operator=(const FModuleBuilder&) -> FModuleBuilder& = delete;
		auto GetValues() const -> const FValueList&;
		[[nodiscard]] auto Freeze() && -> FModule;
		auto Attribute(EMaterialProperty Property) -> FModule::FAttributeRoot&;
		auto CustomOutputs() -> std::vector<FModule::FAttributeRoot>&;
		EMaterialDomain Domain = EMaterialDomain::Surface;

	private:
		friend class FValueBuilder;
		auto Append(FValue&& Value) -> const FValue&;
		std::unique_ptr<FModule::FStorage> Storage;
	};
}
#endif
