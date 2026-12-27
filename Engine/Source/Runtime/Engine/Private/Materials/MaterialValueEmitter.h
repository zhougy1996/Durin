#pragma once

#include "Materials/MaterialIR.h"
#include "Materials/MaterialFunctionTypes.h"

namespace Durin::MIR
{
	// Handles identify emission occurrences. Only module indices survive the build.
	class FValueEmitter
	{
	public:
		explicit FValueEmitter(FModule& InModule) : Module(InModule) {}
		FValueEmitter(const FValueEmitter&) = delete;
		auto operator=(const FValueEmitter&) -> FValueEmitter& = delete;

		ENGINE_API auto Emit(FOperationView Operation, EMaterialProgramValueType Type, std::span<const uint32> Uses)
			-> std::expected<uint32, std::string>;
		auto Count() const -> size_t { return Occurrences.size(); }
		auto ValueIndex(uint32 Handle) const -> uint32 { return Occurrences.at(Handle).Index; }
		auto GetValue(uint32 Handle) const -> const FValue& { return Module.GetValues()[ValueIndex(Handle)]; }
		auto BindRoot(uint32 Handle) -> std::optional<uint32>
		{
			if (Links == MaterialFunctionMaxExpandedLinks) return {};
			++Links;
			return ValueIndex(Handle);
		}

	private:
		struct FOccurrence { uint32 Index; uint32 Depth; };
		FModule& Module;
		std::vector<FOccurrence> Occurrences;
		std::unordered_multimap<uint64, uint32> Interned;
		size_t Links = 0;
		size_t RemainingText = MaterialProgramMaxInputTextBytes;
	};
}
