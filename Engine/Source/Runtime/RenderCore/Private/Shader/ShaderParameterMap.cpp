#include "Shader/ShaderParameterMap.h"

namespace Durin
{
	auto FShaderParameterMap::AddParameterAllocation(const FShaderResourceBinding& Resource)
		-> FShaderOperationResult
	{
		const auto& Name = Resource.Name;
		if (Name.empty() || Name.contains('\0') || !ParameterMap.emplace(Name, FParameterAllocation{
			Resource.SetIndex, Resource.BindingIndex, Resource.ArraySize, Resource.Type}).second)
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

	auto FShaderParameterMap::FromReflection(const FShaderReflectionData& Reflection)
		-> std::expected<FShaderParameterMap, std::string>
	{
		FShaderParameterMap Map;
		for (const auto& Resource : Reflection.ResourceBindings)
		{
			auto Result = Map.AddParameterAllocation(Resource);
			if (!Result) return std::unexpected(Result.error());
		}
		return Map;
	}

	auto FShaderParameterBindings::Add(FShaderParameterBinding Binding) -> void
	{
		DescriptorCount += Binding.ArraySize;
		switch (Binding.Type)
		{
		case EShaderParameterType::UniformBuffer: UniformBuffers.push_back(std::move(Binding)); break;
		case EShaderParameterType::GraphUniformBuffer: GraphUniformBuffers.push_back(std::move(Binding)); break;
		default: Resources.push_back(std::move(Binding)); break;
		}
	}
}
