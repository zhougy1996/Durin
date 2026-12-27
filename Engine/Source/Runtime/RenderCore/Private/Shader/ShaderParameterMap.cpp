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

	auto FShaderParameterBindings::Find(std::string_view Name) const -> const FShaderParameterBinding*
	{
		for (const auto& List : {GetResources(), GetUniformBuffers(), GetGraphUniformBuffers()})
		{
			const auto It = std::ranges::find(List, Name, &FShaderParameterBinding::Name);
			if (It != List.end()) return &*It;
		}
		return nullptr;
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

	auto FShaderParameterBindings::BindRegistered(std::span<const FShaderParameterBinding> Fields,
		const FShaderParameterMap& Map) -> void
	{
		for (auto Binding : Fields)
			if (const auto* Allocation = Map.FindParameterAllocation(Binding.Name))
			{
				Binding.SetIndex = Allocation->SetIndex;
				Binding.BindingIndex = Allocation->BaseIndex;
				Add(std::move(Binding));
			}
	}

	auto FShaderParameterBindings::Bind(const FShaderParametersMetadata* Metadata, const FShaderParameterMap& ParameterMap)
		-> FShaderOperationResult
	{
		*this = {};
		if (!Metadata) return {};
		std::vector<const FShaderParametersMetadata*> Stack;
		std::map<std::string, std::string> Paths;
		auto Visit = [&](auto&& Self, const FShaderParametersMetadata& Struct, uint32 Offset,
			std::string_view Prefix, std::string_view ParentPath) -> FShaderOperationResult {
			if (Stack.size() >= 64 || std::ranges::contains(Stack, &Struct))
				return std::unexpected("Cyclic or excessively nested shader parameter metadata");
			Stack.push_back(&Struct);
			if (Struct.IncludedParameters)
			{
				if (Struct.IncludedParameters->StructSize > Struct.StructSize)
					return std::unexpected("Included shader parameter layout exceeds parent storage");
				auto Result = Self(Self, *Struct.IncludedParameters, Offset, Prefix, ParentPath);
				if (!Result) return Result;
			}
			for (const auto& Member : Struct.Members)
			{
				if (!Member.Name || !*Member.Name || Member.Offset > Struct.StructSize
					|| Member.Size > Struct.StructSize - Member.Offset || !Member.ArraySize)
					return std::unexpected("Invalid shader parameter metadata member");
				const std::string Name = std::format("{}{}", Prefix, Member.Name);
				const auto Path = ParentPath.empty() ? std::string(Member.Name) : std::format("{}.{}", ParentPath, Member.Name);
				if (Member.Kind == EShaderParameterMemberKind::Struct || Member.Kind == EShaderParameterMemberKind::StructInclude)
				{
					if (!Member.StructMetadata || Member.ArraySize != 1 || Member.StructMetadata->StructSize > Member.Size)
						return std::unexpected("Invalid nested shader parameter structure");
					auto Result = Self(Self, *Member.StructMetadata, Offset + Member.Offset,
						Member.Kind == EShaderParameterMemberKind::StructInclude ? std::string(Prefix) : Name + "_", Path);
					if (!Result) return Result;
					continue;
				}
				if (Member.Kind != EShaderParameterMemberKind::Resource)
					return std::unexpected("Inline shader parameters require constant-layout binding support");
				const auto [Existing, Inserted] = Paths.emplace(Name, Path);
				if (!Inserted) return std::unexpected(std::format("Shader binding '{}' declared by both '{}' and '{}'", Name, Existing->second, Path));
				const auto* Allocation = ParameterMap.FindParameterAllocation(Name);
				if (!Allocation)
				{
					if (Member.bOptional || IsGraphParameter(Member.Type)) continue;
					return std::unexpected(std::format("Shader parameter '{}' was not found in compiler allocations", Name));
				}
				if (Allocation->Type != GetBindingType(Member.Type) || Allocation->Size != Member.ArraySize)
					return std::unexpected(std::format("Shader parameter '{}' kind or array does not match compiler allocation", Name));
				Add({Name, Offset + Member.Offset, Allocation->SetIndex, Allocation->BaseIndex,
					Member.Type, Allocation->Size, Member.OwnerName ? Member.OwnerName : "", Member.Scope});
			}
			Stack.pop_back();
			return {};
		};
		auto Result = Visit(Visit, *Metadata, 0, {}, {});
		if (!Result) *this = {};
		return Result;
	}
}
