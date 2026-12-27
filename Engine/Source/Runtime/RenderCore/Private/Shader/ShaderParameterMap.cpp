#include "Shader/ShaderParameterMap.h"

namespace Durin
{
	auto FShaderParameterMap::AddParameterAllocation(std::string_view Name, const FParameterAllocation& Allocation)
		-> FShaderOperationResult
	{
		if (Name.empty() || !Allocation.Size || ParameterMap.contains(Name)
			|| !IsValidBindingType(Allocation.Type)
			|| Allocation.ResourceShape > EShaderResourceShape::Last || Allocation.ConstantBufferSize > 16 * 1024 * 1024)
			return std::unexpected("Invalid or duplicate shader parameter allocation");
		if (std::ranges::any_of(ParameterMap, [&](const auto& Pair) {
			return Pair.second.SetIndex == Allocation.SetIndex && Pair.second.BaseIndex == Allocation.BaseIndex;
		})) return std::unexpected("Overlapping shader parameter resource allocations");
		if (Allocation.ConstantMembers.size() > 2048) return std::unexpected("Oversized shader constant layout");
		std::set<std::string_view> Names;
		uint32 End = 0;
		for (const auto& M : Allocation.ConstantMembers) {
			if (M.Name.empty() || M.Name.size() > 256 || !Names.insert(M.Name).second || !M.Size || M.Offset < End
				|| M.Offset > Allocation.ConstantBufferSize || M.Size > Allocation.ConstantBufferSize - M.Offset)
				return std::unexpected("Invalid shader constant allocation");
			End = M.Offset + M.Size;
		}
		ParameterMap.emplace(std::string(Name), Allocation);
		return {};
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
			auto Result = Map.AddParameterAllocation(Resource.Name,
				{Resource.SetIndex, Resource.BindingIndex, Resource.ArraySize, Resource.Type, Resource.ResourceShape, Resource.ConstantBufferSize, Resource.ConstantMembers});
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

	auto FShaderParameterBindings::BindRegistered(std::span<const FShaderParameterHostBinding> Fields,
		const FShaderParameterMap& Map) -> void
	{
		for (const auto& Field : Fields)
			if (const auto* Allocation = Map.FindParameterAllocation(Field.Name))
				Add({Field.Offset, Allocation->SetIndex, Allocation->BaseIndex, Field.Type, Allocation->Size});
	}
}
