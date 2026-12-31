#include "Shader/ShaderParameterMap.h"

namespace Durin
{
	auto FShaderParameterMap::AddParameterAllocation(std::string Name, FParameterAllocation Allocation)
		-> FShaderOperationResult
	{
		if (Name.empty() || Name.size() > 32768 || Name.contains('\0')
			|| !ParameterMap.emplace(std::move(Name), Allocation).second)
			return std::unexpected("Empty or duplicate shader parameter name");
		return {};
	}

	auto FShaderParameterMap::GetRetainedSize() const -> uint64
	{
		uint64 Bytes = sizeof(*this);
		for (const auto& [Name, Allocation] : ParameterMap)
			Bytes += sizeof(FAllocationTable::value_type) + 3 * sizeof(void*) + Name.capacity();
		return Bytes;
	}

	auto FShaderParameterMap::FindParameterAllocation(std::string_view Name) const -> const FParameterAllocation*
	{
		const auto Found = ParameterMap.find(Name);
		return Found == ParameterMap.end() ? nullptr : &Found->second;
	}
}
