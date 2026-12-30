#include "Shader/ShaderParameterMap.h"
#include "Serialization/MemoryArchive.h"

namespace Durin
{
	auto FShaderParameterMap::AddParameterAllocation(const std::string& Name, const FShaderDescriptor& Resource)
		-> FShaderOperationResult
	{
		if (Name.empty() || Name.size() > 32768 || Name.contains('\0') || !ParameterMap.emplace(Name, FEntry{
			{Resource.SetIndex, Resource.BindingIndex, Resource.ArraySize, Resource.Type}, uint32(ParameterMap.size())}).second)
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
		return Found == ParameterMap.end() ? nullptr : &Found->second.Allocation;
	}

	auto FShaderBindingContent::Write(FMemoryWriter& Writer) const -> void
	{
		Writer.WriteInteger<uint64>(SchemaIdentity.HashLow);
		Writer.WriteInteger<uint64>(SchemaIdentity.HashHigh);
		Writer.WriteInteger<uint32>(uint32(Members.size()));
		for (const auto& M : Members)
		{
			Writer.WriteInteger<uint32>(M.MemberIndex);
			Writer.WriteInteger(uint32(M.Type));
			Writer.WriteInteger<uint32>(M.SetIndex);
			Writer.WriteInteger<uint32>(M.BindingIndex);
			Writer.WriteInteger<uint32>(M.ArraySize);
		}
	}

	auto FShaderBindingContent::Read(FMemoryReader& Reader, FXxHash128 Identity)
		-> std::expected<FShaderBindingContent, std::string>
	{
		FShaderBindingContent Content;
		auto& Members = Content.Members;
		uint32 Count;
		if (!Reader.ReadInteger<uint64>(Content.SchemaIdentity.HashLow) || !Reader.ReadInteger<uint64>(Content.SchemaIdentity.HashHigh) || Content.SchemaIdentity != Identity
			|| !Reader.ReadInteger<uint32>(Count) || Count > 4096 || (Identity.IsZero() && Count)) return std::unexpected("Invalid shader binding content");
		Members.reserve(Count);
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			FShaderBindingContent::FMember M;
			uint32 Type;
			if (!Reader.ReadInteger<uint32>(M.MemberIndex) || M.MemberIndex >= 4096
				|| (Index && M.MemberIndex <= Members.back().MemberIndex)
				|| !Reader.ReadInteger<uint32>(Type) || Type > uint32(EShaderParameterType::GraphTexelBufferUAV)
				|| !Reader.ReadInteger<uint32>(M.SetIndex) || !Reader.ReadInteger<uint32>(M.BindingIndex)
				|| !Reader.ReadInteger<uint32>(M.ArraySize) || !M.ArraySize) return std::unexpected("Invalid shader binding content");
			M.Type = EShaderParameterType(Type);
			Members.push_back(M);
		}
		return Content;
	}

	auto FShaderBindingContent::MatchDescriptors(std::span<const FShaderDescriptor> Descriptors) const
		-> std::expected<std::vector<const FShaderDescriptor*>, std::string>
	{
		if (Members.size() != Descriptors.size()) return std::unexpected("Incomplete shader interface");
		std::map<std::pair<uint32, uint32>, const FShaderDescriptor*> Slots;
		for (const auto& D : Descriptors) Slots.emplace(std::pair{D.SetIndex, D.BindingIndex}, &D);
		std::vector<const FShaderDescriptor*> Matched;
		Matched.reserve(Members.size());
		for (const auto& M : Members)
		{
			auto Slot = Slots.extract(std::pair{M.SetIndex, M.BindingIndex});
			if (M.SetIndex > 65535 || M.BindingIndex > 65535 || Slot.empty() || Slot.mapped()->Type != GetBindingType(M.Type) || Slot.mapped()->ArraySize != M.ArraySize)
				return std::unexpected("Incompatible or duplicate shader descriptor");
			Matched.push_back(Slot.mapped());
		}
		return Matched;
	}

	auto FShaderBindingContent::ResolveOwners(FShaderBindingOwners Owners, std::span<const FShaderDescriptor> Descriptors) const
		-> std::expected<FShaderBindingSlots, std::string>
	{
		auto Facts = MatchDescriptors(Descriptors);
		if (!Facts) return std::unexpected(Facts.error());
		FShaderBindingSlots Result;
		uint32 Rank = 0;
		size_t Active = 0;
		for (const auto& [Fields, Slots] : std::views::zip(Owners.InOrder(), Result.InOrder()))
		{
			Slots->reserve(Fields->size());
			for (const auto& Field : *Fields)
			{
				const auto Index = Rank++;
				if (Active == Members.size() || Members[Active].MemberIndex != Index)
				{
					if (!Field.bOptional) return std::unexpected("Missing shader binding " + Field.QualifiedName);
					Slots->push_back(nullptr);
					continue;
				}
				const auto& Member = Members[Active];
				const auto* Fact = (*Facts)[Active++];
				if (Member.Type != Field.Type || Member.ArraySize != Field.ArraySize || !Field.MatchesLayout(*Fact))
					return std::unexpected("Incompatible shader binding " + Field.QualifiedName);
				Slots->push_back(Fact);
			}
		}
		if (Active != Members.size()) return std::unexpected("Unclaimed shader binding");
		return Result;
	}

	auto FShaderParameterBindings::Relocate(const FRegisteredShaderParameters& Layout,
		std::span<const FShaderDescriptor* const> Fields) -> FShaderOperationResult
	{
		if (Layout.Traversal.size() != Fields.size()) return std::unexpected("Missing shader parameter traversal");
		// RDG pruning walks target offsets, independent of Cook layout and compiler order.
		for (const auto& Host : Layout.Traversal)
			if (const auto* D = Fields[Host.MemberIndex])
				Add({Host.Offset, D->SetIndex, D->BindingIndex, Layout.Fields[Host.MemberIndex].Type, D->ArraySize});
		return {};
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
