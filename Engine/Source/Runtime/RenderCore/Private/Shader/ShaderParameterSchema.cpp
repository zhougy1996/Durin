#include "Shader/ShaderParameterSchema.h"
#include "ShaderParameterSchemaInternal.h"
#include "ShaderParameterTraversal.h"
#include "RHIResources.h"
#include "ShaderFormat.h"

namespace Durin
{
	namespace
	{
		auto ResourceStride(EShaderParameterType Type) -> size_t
		{
			return Type == EShaderParameterType::UniformBuffer ? sizeof(FRHIUniformBufferRange) : sizeof(void*);
		}
	}

	auto Private::RegisterShaderParameters(const FShaderParametersMetadata& Metadata) -> std::expected<FRegisteredShaderParameters, std::string>
	{
		FRegisteredShaderParameters Layout;
		const auto Collect = [&](const FShaderParameterMemberMetadata& Member, uint32 Offset, auto Parents)
			-> std::expected<void, std::string> {
			std::string Name;
			for (const auto* Parent : Parents)
			{
				if (Parent->Type == EShaderParameterType::StructInclude) continue;
				if (!Parent->Name || !*Parent->Name) return std::unexpected("Missing shader parameter prefix");
				Name.append(Parent->Name).push_back('_');
			}
			if (!Member.Name || !*Member.Name) return std::unexpected("Missing shader parameter name");
			Name += Member.Name;
			const auto Type = Member.Type;
			const auto Binding = GetBindingType(Type);
			if (Member.ConstantMembers.size() > 2048
				|| Member.ConstantBufferSize > 16 * 1024 * 1024)
				return std::unexpected("Invalid shader parameter " + Name);
			const auto Stride = ResourceStride(Type);
			if (Offset % alignof(void*) || Member.Size < Stride
				|| (Member.ArraySize > 1 && Member.GetElementSize() != Stride))
				return std::unexpected("Invalid shader parameter storage for " + Name);
			const auto [Slot, Index] = Member.StaticUniform;
			if (Slot > ERHIUniformBufferStaticSlot::Count
				|| (Slot == ERHIUniformBufferStaticSlot::Count ? Index != INDEX_NONE_U32
					: Member.ArraySize != 1
						|| (Binding == ERHIBindingType::UniformBuffer ? Index != INDEX_NONE_U32 : Index >= 65536)))
				return std::unexpected("Invalid static uniform member " + Name);

			auto& Field = Layout.Fields.emplace_back();
			Field.ShaderName = std::move(Name);
			Field.Type = Type;
			Field.ArraySize = Member.ArraySize;
			Field.HostOffset = Offset;
			Field.bOptional = Member.bOptional;
			Field.StaticUniform = Member.StaticUniform;
			Field.ConstantBufferSize = Member.ConstantBufferSize;
			if (!Member.ConstantMembers.empty() || Field.ConstantBufferSize)
			{
				std::set<std::string_view> Names;
				uint32 End = 0;
				for (const auto& Constant : Member.ConstantMembers)
				{
					if (Constant.Name.empty() || Constant.Name.size() > 256 || !Names.insert(Constant.Name).second
						|| !Constant.Size || Constant.Offset < End || Constant.Offset > Field.ConstantBufferSize
						|| Constant.Size > Field.ConstantBufferSize - Constant.Offset)
						return std::unexpected("Invalid constant layout for " + Field.ShaderName);
					End = Constant.Offset + Constant.Size;
				}
				Field.ConstantLayoutHash = ShaderFormat::ConstantLayoutHash(Field.ConstantBufferSize, Member.ConstantMembers);
			}

			return {};
		};
		if (auto Result = VisitParameterMembers(Metadata, [](const auto& Field) { return Field.IsShaderMember(); }, Collect); !Result)
			return std::unexpected(Result.error());

		std::ranges::sort(Layout.Fields, {}, &FShaderParameterField::ShaderName);
		FXxHash128Builder Hash;
		Hash.UpdateValue(uint32{9});
		Hash.UpdateValue(static_cast<uint32>(Layout.Fields.size()));
		std::string_view Previous;
		for (const auto& Field : Layout.Fields)
		{
			if (Field.ShaderName == Previous)
				return std::unexpected("Duplicate shader parameter " + Field.ShaderName);
			Previous = Field.ShaderName;
			Hash.UpdateValue(static_cast<uint32>(Field.ShaderName.size()));
			Hash.Update(Field.ShaderName);
			Hash.UpdateValue(static_cast<uint8>(Field.Type));
			Hash.UpdateValue(Field.ArraySize);
			Hash.UpdateValue(static_cast<uint8>(Field.bOptional));
			Hash.UpdateValue(static_cast<uint8>(Field.StaticUniform.Slot));
			Hash.UpdateValue(Field.StaticUniform.ResourceIndex);
			Hash.UpdateValue(Field.ConstantBufferSize);
			Hash.UpdateValue(Field.ConstantLayoutHash);
		}
		Layout.Identity = Hash.Finalize();
		return Layout;
	}
}
