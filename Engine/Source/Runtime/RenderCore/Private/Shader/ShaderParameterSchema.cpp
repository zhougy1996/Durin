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
		struct FDeclaration
		{
			std::string ShaderName;
			const FShaderParameterMemberMetadata* Member;
			uint32 Offset;
		};
		std::vector<FDeclaration> Declarations;
		const auto Collect = [&](const FShaderParameterMemberMetadata& Member, uint32 Offset, auto Parents)
			-> std::expected<void, std::string> {
			if (Declarations.size() >= 4096) return std::unexpected("Too many shader parameter fields");
			std::string Name;
			for (const auto* Parent : Parents)
			{
				if (Parent->Type == EShaderParameterType::StructInclude) continue;
				if (!Parent->Name || !*Parent->Name) return std::unexpected("Missing shader parameter prefix");
				Name.append(Parent->Name).push_back('_');
			}
			if (!Member.Name || !*Member.Name) return std::unexpected("Missing shader parameter name");
			Name += Member.Name;
			Declarations.push_back({std::move(Name), &Member, Offset});
			return {};
		};
		if (auto Result = VisitParameterMembers(Metadata, [](const auto& Field) { return Field.IsShaderMember(); }, Collect); !Result)
			return std::unexpected(Result.error());

		// The emitted name determines portable rank. Only traversal depends on the target host.
		std::ranges::sort(Declarations, {}, &FDeclaration::ShaderName);
		FRegisteredShaderParameters Layout;
		Layout.Fields.reserve(Declarations.size());
		Layout.Traversal.reserve(Declarations.size());
		FXxHash128Builder Hash;
		Hash.UpdateValue(uint32{7});
		Hash.UpdateValue(static_cast<uint32>(Declarations.size()));
		for (auto& [Name, Member, Offset] : Declarations)
		{
			if (!Layout.Fields.empty() && Layout.Fields.back().ShaderName == Name)
				return std::unexpected("Duplicate shader parameter " + Name);
			const bool bValue = Member->Type == EShaderParameterType::Value;
			const auto Type = bValue ? EShaderParameterType::UniformBuffer : Member->Type;
			const auto Binding = GetBindingType(Type);
			if (!IsValidBindingType(Binding) || Member->ConstantMembers.size() > 2048
				|| Member->ConstantBufferSize > 16 * 1024 * 1024)
				return std::unexpected("Invalid shader parameter " + Name);
			if (!bValue)
			{
				if (Member->GetElementSize() < ResourceStride(Type) || Offset % alignof(void*))
					return std::unexpected("Invalid shader parameter storage for " + Name);
				Layout.Traversal.push_back({Offset, uint32(Layout.Fields.size())});
			}
			const auto [Slot, Index] = Member->StaticUniform;
			if (Slot > ERHIUniformBufferStaticSlot::Count
				|| (Slot == ERHIUniformBufferStaticSlot::Count ? Index != INDEX_NONE_U32
					: Member->ArraySize != 1
						|| (Binding == ERHIBindingType::UniformBuffer ? Index != INDEX_NONE_U32 : Index >= 65536)))
				return std::unexpected("Invalid static uniform member " + Name);

			auto& Field = Layout.Fields.emplace_back();
			Field.ShaderName = std::move(Name);
			Field.Type = Type;
			Field.ArraySize = Member->ArraySize;
			Field.ValueSize = bValue ? Member->Size : 0;
			Field.bOptional = Member->bOptional;
			Field.StaticUniform = Member->StaticUniform;
			Field.ConstantBufferSize = Member->ConstantBufferSize;
			if (!Member->ConstantMembers.empty() || Field.ConstantBufferSize)
			{
				std::set<std::string_view> Names;
				uint32 End = 0;
				for (const auto& Constant : Member->ConstantMembers)
				{
					if (Constant.Name.empty() || Constant.Name.size() > 256 || !Names.insert(Constant.Name).second
						|| !Constant.Size || Constant.Offset < End || Constant.Offset > Field.ConstantBufferSize
						|| Constant.Size > Field.ConstantBufferSize - Constant.Offset)
						return std::unexpected("Invalid constant layout for " + Field.ShaderName);
					End = Constant.Offset + Constant.Size;
				}
				Field.ConstantLayoutHash = ShaderFormat::ConstantLayoutHash(Field.ConstantBufferSize, Member->ConstantMembers);
			}

			Hash.UpdateValue(static_cast<uint32>(Field.ShaderName.size()));
			Hash.Update(Field.ShaderName);
			Hash.UpdateValue(static_cast<uint8>(Type));
			Hash.UpdateValue(Field.ArraySize);
			Hash.UpdateValue(Field.ValueSize);
			Hash.UpdateValue(static_cast<uint8>(Field.bOptional));
			Hash.UpdateValue(static_cast<uint8>(Slot));
			Hash.UpdateValue(Index);
			Hash.UpdateValue(Field.ConstantBufferSize);
			Hash.UpdateValue(Field.ConstantLayoutHash);
		}
		Layout.Identity = Hash.Finalize();
		std::ranges::sort(Layout.Traversal, {}, &FRegisteredShaderParameters::FHostMember::Offset);
		return Layout;
	}
}
