#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "MaterialIRBuilder.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialFunctionTypes.h"

namespace Durin::MIR
{
	// One budget per authored graph, including all expanded function calls.
	class FValueBuilder
	{
	public:
		explicit FValueBuilder(FModuleBuilder& InModule) : Module(InModule) {}
		FValueBuilder(const FValueBuilder&) = delete;
		auto operator=(const FValueBuilder&) -> FValueBuilder& = delete;

		ENGINE_API auto Emit(FValue&& Value, std::span<const FValueRef> Inputs = {})
			-> std::expected<FValueRef, std::string>;
		auto Emit(FValue&& Value, std::initializer_list<FValueRef> Inputs)
		{
			return Emit(std::move(Value), std::span(Inputs));
		}
		auto BindRoot(FValueRef Root) -> std::optional<uint32>
		{
			if (!Root || Links == MaterialFunctionMaxExpandedLinks) return {};
			++Links;
			return Module.GetValues().IndexOf(*Root);
		}

	private:
		auto Intern(FValue&& Value) -> std::expected<FValueRef, std::string>;
		FModuleBuilder& Module;
		std::unordered_multimap<uint64, FValueRef> Interned;
		std::vector<uint32> Depths;
		size_t Nodes = 0;
		size_t Links = 0;
		size_t RemainingText = MaterialProgramMaxInputTextBytes;
	};
}
#endif
