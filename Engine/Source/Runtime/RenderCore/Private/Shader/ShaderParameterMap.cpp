#include "Shader/ShaderParameterMap.h"
#include "Serialization/BinaryFormat.h"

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

	auto FShaderBindingContent::Write(FBinaryWriter& Writer) const -> void
	{
		Writer.WriteU64(SchemaIdentity.HashLow);
		Writer.WriteU64(SchemaIdentity.HashHigh);
		Writer.WriteU32(uint32(Members.size()));
		for (const auto& M : Members)
		{
			Writer.WriteU32(M.MemberIndex);
			Writer.WriteU32(uint32(M.Type));
			Writer.WriteU32(M.SetIndex);
			Writer.WriteU32(M.BindingIndex);
			Writer.WriteU32(M.ArraySize);
		}
	}

	auto FShaderBindingContent::Read(FBinaryReader& Reader, FXxHash128 Identity)
		-> std::expected<FShaderBindingContent, std::string>
	{
		FShaderBindingContent Content;
		auto& Members = Content.Members;
		uint32 Count;
		if (!Reader.ReadU64(Content.SchemaIdentity.HashLow) || !Reader.ReadU64(Content.SchemaIdentity.HashHigh) || Content.SchemaIdentity != Identity
			|| !Reader.ReadU32(Count) || Count > 4096 || (Identity.IsZero() && Count)) return std::unexpected("Invalid shader binding content");
		Members.reserve(Count);
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			FShaderBindingContent::FMember M;
			uint32 Type;
			if (!Reader.ReadU32(M.MemberIndex) || M.MemberIndex >= 4096
				|| (Index && M.MemberIndex <= Members.back().MemberIndex)
				|| !Reader.ReadU32(Type) || Type > uint32(EShaderParameterType::GraphTexelBufferUAV)
				|| !Reader.ReadU32(M.SetIndex) || !Reader.ReadU32(M.BindingIndex)
				|| !Reader.ReadU32(M.ArraySize) || !M.ArraySize) return std::unexpected("Invalid shader binding content");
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
			if (Slot.empty() || Slot.mapped()->Type != GetBindingType(M.Type) || Slot.mapped()->ArraySize != M.ArraySize)
				return std::unexpected("Incompatible or duplicate shader descriptor");
			Matched.push_back(Slot.mapped());
		}
		return Matched;
	}

	auto FShaderParameterBindings::Resolve(const FRegisteredShaderParameters& Layout, const FShaderBindingContent& Content)
		-> std::expected<FShaderParameterBindings, std::string>
	{
		if (Layout.Identity != Content.SchemaIdentity
			|| Layout.Traversal.size() != Layout.Fields.size())
			return std::unexpected("Incompatible shader parameter layout");
		std::vector<const FShaderBindingContent::FMember*> ByMember(Layout.Traversal.size());
		std::set<std::pair<uint32, uint32>> Locations;
		for (const auto& Member : Content.Members)
		{
			if (Member.SetIndex > 65535 || Member.BindingIndex > 65535
				|| Member.MemberIndex >= ByMember.size() || ByMember[Member.MemberIndex]
				|| !Locations.emplace(Member.SetIndex, Member.BindingIndex).second)
				return std::unexpected("Invalid or duplicate shader binding");
			ByMember[Member.MemberIndex] = &Member;
		}

		// RDG pruning walks target offsets, independent of Cook layout and compiler order.
		FShaderParameterBindings Bound;
		for (const auto& Host : Layout.Traversal)
		{
			const auto& Field = Layout.Fields[Host.MemberIndex];
			const auto* Member = ByMember[Host.MemberIndex];
			if (!Member && Field.bOptional) continue;
			if (!Member || Member->Type != Field.Type || Member->ArraySize != Field.ArraySize)
				return std::unexpected("Missing or incompatible shader binding " + Field.QualifiedName);
			Bound.Add({Host.Offset, Member->SetIndex, Member->BindingIndex, Field.Type, Member->ArraySize});
		}
		return Bound;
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
