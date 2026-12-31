#pragma once

#include "Shader/ShaderParameterMetadata.h"

namespace Durin::Private
{
	// Inline structures contribute their host offset. Uniform references and resource
	// arrays stay single leaves so each consumer retains its own binding semantics.
	template<typename Filter, typename Visitor>
	auto VisitParameterMembers(const FShaderParametersMetadata& Root, Filter Include, Visitor Visit)
		-> std::expected<void, std::string>
	{
		using FMember = FShaderParameterMemberMetadata;
		std::array<const FMember*, FShaderParametersMetadata::MaxDepth> Parents;
		const auto Traverse = [&](auto&& Self, const FShaderParametersMetadata& Struct, uint32 Base, uint32 Depth)
			-> std::expected<void, std::string> {
			if (Depth == Parents.size())
				return std::unexpected("Parameter metadata cycle or excessive nesting");

			// Generated declarations normally arrive in offset order. Only unordered
			// tables need scratch storage to check overlap.
			uint32 End = 0;
			bool bOrdered = true;
			for (const auto& Member : Struct.Members)
			{
				if (!Member.Size || !Member.ArraySize || Member.Size % Member.ArraySize
					|| Member.Offset > Struct.StructSize || Member.Size > Struct.StructSize - Member.Offset)
					return std::unexpected("Invalid parameter member extent");
				bOrdered &= Member.Offset >= End;
				End = Member.Offset + Member.Size;
			}
			if (!bOrdered)
			{
				std::vector<const FMember*> Sorted;
				for (const auto& Field : Struct.Members) Sorted.push_back(&Field);
				std::ranges::sort(Sorted, {}, &FMember::Offset);
				End = 0;
				for (const auto* Field : Sorted)
				{
					if (Field->Offset < End) return std::unexpected("Overlapping parameter members");
					End = Field->Offset + Field->Size;
				}
			}

			for (const auto& Member : Struct.Members)
			{
				if (!Include(Member)) continue;
				const uint32 Offset = Base + Member.Offset;
				if (Member.IsStruct())
				{
					const auto* Child = Member.StructMetadata;
					if (!Child || Child->StructSize != Member.GetElementSize()
						|| (Member.Type != EShaderParameterType::PassStruct && Member.ArraySize != 1)
						|| (Child->StructAlignment && Offset % Child->StructAlignment))
						return std::unexpected("Invalid nested parameter layout");
					Parents[Depth] = &Member;
					for (uint32 Index = 0; Index < Member.ArraySize; ++Index)
					{
						if (auto Result = Self(Self, *Child, Offset + Index * Child->StructSize, Depth + 1); !Result)
							return Result;
					}
					continue;
				}
				if (Member.Type == EShaderParameterType::GraphUniformBuffer)
				{
					if (!Member.StructMetadata || !Member.StructMetadata->UniformSlot || Member.ArraySize != 1)
						return std::unexpected("Invalid graph uniform reference");
				}
				else if (Member.StructMetadata)
					return std::unexpected("Unexpected nested parameter metadata");
				if (auto Result = Visit(Member, Offset, std::span(Parents).first(Depth)); !Result)
					return Result;
			}
			return {};
		};
		return Traverse(Traverse, Root, 0, 0);
	}
}
