#include "Shader/ShaderParameterSchema.h"
#include "ShaderParameterSchemaInternal.h"
#include "RHIResources.h"

namespace Durin
{
	static auto ComputeShaderParameterSignature(std::span<const FShaderParameterField> Fields)
		-> std::expected<FXxHash128, std::string>
	{
		if (Fields.size() > 4096)
			return std::unexpected("Unsupported or oversized shader parameter schema");
		std::map<std::string_view, std::string_view> ShaderPaths;
		std::string_view Previous;
		FXxHash128Builder Hash;
		Hash.UpdateValue(uint32{4});
		Hash.UpdateValue(static_cast<uint32>(Fields.size()));
		for (const auto& Field : Fields)
		{
			const auto [Existing, Inserted] = ShaderPaths.emplace(Field.ShaderName, Field.QualifiedName);
			if (!Inserted)
				return std::unexpected(std::format("Shader binding '{}' declared by both '{}' and '{}'",
					Field.ShaderName, Existing->second, Field.QualifiedName));
			if (Field.QualifiedName.empty() || Field.QualifiedName <= Previous
				|| Field.QualifiedName.size() > 1024 || Field.QualifiedName.front() == '.'
				|| Field.QualifiedName.back() == '.' || Field.QualifiedName.find("..") != std::string::npos
				|| Field.ShaderName.empty() || !Field.ArraySize
				|| !IsValidBindingType(GetBindingType(Field.Type))
				|| Field.Scope > EShaderParameterBindingScope::Pass
				|| Field.ResourceShape > EShaderResourceShape::Last || Field.ConstantMembers.size() > 2048
				|| Field.ConstantBufferSize > 16 * 1024 * 1024
				|| (Field.Kind != EShaderParameterMemberKind::Resource && Field.Kind != EShaderParameterMemberKind::Value))
				return std::unexpected("Invalid or ambiguous shader parameter field");
			const auto [Slot, Index] = Field.StaticUniform;
			if (Slot > ERHIUniformBufferStaticSlot::Count
				|| (Slot == ERHIUniformBufferStaticSlot::Count ? Index != INDEX_NONE_U32
					: Field.ArraySize != 1
						|| (GetBindingType(Field.Type) == ERHIBindingType::UniformBuffer ? Index != INDEX_NONE_U32 : Index >= 65536)))
				return std::unexpected("Invalid static uniform member " + Field.QualifiedName);
			std::set<std::string_view> ConstantNames;
			uint32 PreviousEnd = 0;
			for (const auto& Member : Field.ConstantMembers) {
				if (Member.Name.empty() || Member.Name.size() > 256 || !ConstantNames.insert(Member.Name).second
					|| !Member.Size || Member.Offset < PreviousEnd || Member.Offset > Field.ConstantBufferSize
					|| Member.Size > Field.ConstantBufferSize - Member.Offset)
					return std::unexpected("Invalid shader constant member layout");
				PreviousEnd = Member.Offset + Member.Size;
			}
			Previous = Field.QualifiedName;
			for (const auto* Name : {&Field.QualifiedName, &Field.ShaderName})
			{
				Hash.UpdateValue(static_cast<uint32>(Name->size()));
				Hash.Update(*Name);
			}
			Hash.UpdateValue(static_cast<uint8>(Field.Kind));
			Hash.UpdateValue(static_cast<uint8>(Field.Type));
			Hash.UpdateValue(Field.ArraySize);
			Hash.UpdateValue(Field.ValueSize);
			Hash.UpdateValue(static_cast<uint8>(Field.bOptional));
			Hash.UpdateValue(static_cast<uint8>(Field.Scope));
			Hash.UpdateValue(static_cast<uint8>(Field.StaticUniform.Slot));
			Hash.UpdateValue(Field.StaticUniform.ResourceIndex);
			Hash.UpdateValue(static_cast<uint8>(Field.ResourceShape)); Hash.UpdateValue(Field.ConstantBufferSize);
			Hash.UpdateValue(static_cast<uint32>(Field.ConstantMembers.size()));
			for (const auto& M : Field.ConstantMembers) {
				Hash.UpdateValue(static_cast<uint32>(M.Name.size())); Hash.Update(M.Name);
				Hash.UpdateValue(M.Offset); Hash.UpdateValue(M.Size);
			}
			for (const auto* Text : {&Field.ShaderType, &Field.OwnerName})
			{
				Hash.UpdateValue(static_cast<uint32>(Text->size())); Hash.Update(*Text);
			}
		}
		return Hash.Finalize();
	}

	namespace
	{
		auto InferShaderParameterResourceShape(std::string_view Type, ERHIBindingType Kind) -> EShaderResourceShape
		{
			using S = EShaderResourceShape;
			if (IsTexelBufferBinding(Kind)) return S::Unknown;
			if (IsBufferBinding(Kind)) return S::Buffer;
			if (Kind != ERHIBindingType::Texture && Kind != ERHIBindingType::StorageImage) return S::Unknown;
			if (Type.starts_with("RW")) Type.remove_prefix(2);
			if (Type.starts_with("TextureCubeArray")) return S::TextureCubeArray;
			if (Type.starts_with("TextureCube")) return S::TextureCube;
			if (Type.starts_with("Texture2DMSArray")) return S::Texture2DMSArray;
			if (Type.starts_with("Texture2DMS")) return S::Texture2DMS;
			if (Type.starts_with("Texture2DArray")) return S::Texture2DArray;
			if (Type.starts_with("Texture1DArray")) return S::Texture1DArray;
			if (Type.starts_with("Texture2D")) return S::Texture2D;
			if (Type.starts_with("Texture1D")) return S::Texture1D;
			if (Type.starts_with("Texture3D")) return S::Texture3D;
			if (Type.starts_with("Buffer")) return S::Buffer;
			return S::Unknown;
		}

		auto ResourceStride(EShaderParameterType Type) -> size_t
		{
			return Type == EShaderParameterType::UniformBuffer ? sizeof(FRHIUniformBufferRange) : sizeof(void*);
		}

		auto Collect(const FShaderParametersMetadata& Metadata, std::string_view Prefix, std::string_view ShaderPrefix,
			std::vector<const FShaderParametersMetadata*>& Stack, FRegisteredShaderParameters& Layout, uint32 Offset)
			-> std::expected<void, std::string>
		{
			if (std::ranges::contains(Stack, &Metadata) || Stack.size() >= 64)
				return std::unexpected("Shader parameter metadata cycle or excessive nesting");
			Stack.push_back(&Metadata);
			if (Metadata.IncludedParameters)
			{
				if (Metadata.IncludedParameters->StructSize > Metadata.StructSize)
					return std::unexpected("Included shader parameters exceed structure storage");
				auto Result = Collect(*Metadata.IncludedParameters, Prefix, ShaderPrefix, Stack, Layout, Offset);
				if (!Result) return Result;
			}
			for (const auto& Member : Metadata.Members)
			{
				if (Layout.Fields.size() >= 4096 || !Member.Name || !*Member.Name || std::string_view(Member.Name).find('.') != std::string_view::npos
					|| !Member.ArraySize || Member.Offset > Metadata.StructSize
					|| Member.Size > Metadata.StructSize - Member.Offset)
					return std::unexpected("Invalid shader parameter member layout or name");
				const std::string Path = Prefix.empty() ? Member.Name : std::format("{}.{}", Prefix, Member.Name);
				const std::string ShaderName = std::format("{}{}", ShaderPrefix, Member.Name);
				if (Member.Kind == EShaderParameterMemberKind::Struct || Member.Kind == EShaderParameterMemberKind::StructInclude)
				{
					if (!Member.StructMetadata || Member.ArraySize != 1 || Member.StructMetadata->StructSize > Member.Size)
						return std::unexpected("Invalid nested shader parameter metadata");
					const auto ChildPrefix = Member.Kind == EShaderParameterMemberKind::StructInclude ? std::string(ShaderPrefix) : ShaderName + "_";
					auto Result = Collect(*Member.StructMetadata, Path, ChildPrefix, Stack, Layout, Offset + Member.Offset);
					if (!Result) return Result;
				}
				else
				{
					if (Member.StructMetadata || (Member.Kind != EShaderParameterMemberKind::Resource
						&& Member.Kind != EShaderParameterMemberKind::Value))
						return std::unexpected("Invalid shader parameter member kind");
					Layout.Fields.push_back({Path, ShaderName, Member.Kind,
						Member.Type,
						Member.ArraySize, Member.Kind == EShaderParameterMemberKind::Value ? Member.Size : 0, Member.bOptional || IsGraphParameter(Member.Type),
						Member.ShaderType ? Member.ShaderType : "", Member.OwnerName ? Member.OwnerName : "", Member.Scope});
					if (Member.Kind == EShaderParameterMemberKind::Resource)
					{
						if (Member.Type > EShaderParameterType::GraphTexelBufferUAV
							|| Member.ArraySize > Member.Size / ResourceStride(Member.Type) || (Offset + Member.Offset) % alignof(void*)
							|| (Member.Type == EShaderParameterType::GraphUniformBuffer && Member.ArraySize != 1))
							return std::unexpected("Invalid shader parameter storage for " + Path);
						Layout.Traversal.push_back({Offset + Member.Offset, uint32(Layout.Fields.size() - 1)});
					}
					Layout.Fields.back().ResourceShape = InferShaderParameterResourceShape(
						Layout.Fields.back().ShaderType, GetBindingType(Member.Type));
					Layout.Fields.back().ConstantBufferSize = Member.ConstantBufferSize;
					Layout.Fields.back().ConstantMembers.assign(Member.ConstantMembers.begin(), Member.ConstantMembers.end());
				}
			}
			Stack.pop_back();
			return {};
		}
	}

	auto Private::RegisterShaderParameters(const FShaderParametersMetadata& Metadata,
		FResolveShaderStaticUniform ResolveStaticUniform) -> std::expected<FRegisteredShaderParameters, std::string>
	{
		FRegisteredShaderParameters Layout;
		std::vector<const FShaderParametersMetadata*> Stack;
		if (auto Result = Collect(Metadata, {}, {}, Stack, Layout, 0); !Result)
			return std::unexpected(Result.error());

		const bool HasGraphResources = std::ranges::any_of(Layout.Fields,
			[](const auto& Member) { return Member.Kind == EShaderParameterMemberKind::Resource && IsGraphParameter(Member.Type); });
		if (!HasGraphResources)
			std::ranges::sort(Layout.Traversal, {}, &FRegisteredShaderParameters::FHostMember::Offset);

		size_t PreviousEnd = 0;
		for (const auto& Member : Layout.Traversal)
		{
			const auto& Field = Layout.Fields[Member.MemberIndex];
			if (Member.Offset < PreviousEnd)
				return std::unexpected("Overlapping or out-of-order shader resource " + Field.QualifiedName);
			PreviousEnd = Member.Offset + Field.ArraySize * ResourceStride(Field.Type);
		}

		// Translate declaration indices once, without retaining a second set of names.
		std::vector<uint32> Order;
		for (uint32 Index = 0; Index < Layout.Fields.size(); ++Index) Order.push_back(Index);
		std::ranges::sort(Order, {}, [&](uint32 Index) -> std::string_view { return Layout.Fields[Index].QualifiedName; });
		auto Declarations = std::move(Layout.Fields);
		Layout.Fields.reserve(Order.size());
		std::vector<uint32> Ranks(Order.size());
		for (uint32 Index : Order)
		{
			Ranks[Index] = uint32(Layout.Fields.size());
			auto& Field = Layout.Fields.emplace_back(std::move(Declarations[Index]));
			if (ResolveStaticUniform && !ResolveStaticUniform(Field))
				return std::unexpected("Invalid static uniform member " + Field.QualifiedName);
		}
		for (auto& Member : Layout.Traversal) Member.MemberIndex = Ranks[Member.MemberIndex];
		auto Signature = ComputeShaderParameterSignature(Layout.Fields);
		if (!Signature) return std::unexpected(Signature.error());
		Layout.Identity = *Signature;
		return Layout;
	}
}
