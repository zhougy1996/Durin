#include "Shader/ShaderParameterSchema.h"
#include "ShaderParameterSchemaInternal.h"

namespace Durin
{
	namespace
	{
		auto Canonicalize(FShaderParameterSchema Schema)
			-> std::expected<FShaderParameterSchema, std::string>
		{
			if (Schema.Version != 2 || Schema.Fields.size() > 4096)
				return std::unexpected("Unsupported or oversized shader parameter schema");
			std::ranges::sort(Schema.Fields, {}, &FShaderParameterField::QualifiedName);
			std::map<std::string, std::string> ShaderPaths;
			std::string Previous;
			FXxHash128Builder Hash;
			Hash.UpdateValue(Schema.Version);
			Hash.UpdateValue(static_cast<uint32>(Schema.Fields.size()));
			for (const auto& Field : Schema.Fields)
			{
				const auto [Existing, Inserted] = ShaderPaths.emplace(Field.ShaderName, Field.QualifiedName);
				if (!Inserted)
					return std::unexpected(std::format("Shader binding '{}' declared by both '{}' and '{}'",
						Field.ShaderName, Existing->second, Field.QualifiedName));
				if (Field.QualifiedName.empty() || Field.QualifiedName == Previous
					|| Field.QualifiedName.size() > 1024 || Field.QualifiedName.front() == '.'
					|| Field.QualifiedName.back() == '.' || Field.QualifiedName.find("..") != std::string::npos
					|| Field.ShaderName.empty() || !Field.ArraySize
					|| !IsValidBindingType(Field.Type)
					|| !IsValidBindingType(Field.RuntimeType) || Field.Scope > EShaderParameterBindingScope::Pass
					|| Field.ResourceShape > EShaderResourceShape::Last || Field.ConstantMembers.size() > 2048
					|| Field.ConstantBufferSize > 16 * 1024 * 1024
					|| (Field.Kind != EShaderParameterMemberKind::Resource && Field.Kind != EShaderParameterMemberKind::Value))
					return std::unexpected("Invalid or ambiguous shader parameter field");
				std::set<std::string> ConstantNames;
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
				Hash.UpdateValue(static_cast<uint8>(Field.RuntimeType));
				Hash.UpdateValue(static_cast<uint8>(Field.Scope));
				Hash.UpdateValue(Field.ProviderIndex);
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
			Schema.Identity = Hash.Finalize();
			return Schema;
		}

		auto Collect(const FShaderParametersMetadata& Metadata, std::string_view Prefix, std::string_view ShaderPrefix,
			std::vector<const FShaderParametersMetadata*>& Stack, FShaderParameterSchema& Schema,
			uint32 Offset = 0, std::vector<FShaderParameterBinding>* HostBindings = nullptr)
			-> std::expected<void, std::string>
		{
			if (std::ranges::contains(Stack, &Metadata) || Stack.size() >= 64)
				return std::unexpected("Shader parameter metadata cycle or excessive nesting");
			Stack.push_back(&Metadata);
			if (Metadata.IncludedParameters)
			{
				if (Metadata.IncludedParameters->StructSize > Metadata.StructSize)
					return std::unexpected("Included shader parameters exceed structure storage");
				auto Result = Collect(*Metadata.IncludedParameters, Prefix, ShaderPrefix, Stack, Schema, Offset, HostBindings);
				if (!Result) return Result;
			}
			for (const auto& Member : Metadata.Members)
			{
				if (!Member.Name || !*Member.Name || std::string_view(Member.Name).find('.') != std::string_view::npos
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
					auto Result = Collect(*Member.StructMetadata, Path, ChildPrefix, Stack, Schema, Offset + Member.Offset, HostBindings);
					if (!Result) return Result;
				}
				else
				{
					if (Member.StructMetadata || (Member.Kind != EShaderParameterMemberKind::Resource
						&& Member.Kind != EShaderParameterMemberKind::Value))
						return std::unexpected("Invalid shader parameter member kind");
					Schema.Fields.push_back({Path, ShaderName, Member.Kind,
						Member.Type == ERHIBindingType::UniformBufferDynamic ? ERHIBindingType::UniformBuffer : Member.Type,
						Member.ArraySize, Member.Kind == EShaderParameterMemberKind::Value ? Member.Size : 0, Member.bOptional || Member.bGraphResource,
						Member.ShaderType ? Member.ShaderType : "", Member.OwnerName ? Member.OwnerName : "", Member.Type, Member.Scope});
					if (HostBindings && Member.Kind == EShaderParameterMemberKind::Resource)
						HostBindings->push_back({Schema.Fields.back().ShaderName, Offset + Member.Offset,
							0, 0, Member.Type, Member.ArraySize, Member.bGraphResource,
							Member.OwnerName ? Member.OwnerName : "", Member.Scope});
					Schema.Fields.back().ResourceShape = InferShaderParameterResourceShape(
						Schema.Fields.back().ShaderType, Member.Type);
					Schema.Fields.back().ConstantBufferSize = Member.ConstantBufferSize;
					Schema.Fields.back().ConstantMembers.assign(Member.ConstantMembers.begin(), Member.ConstantMembers.end());
				}
			}
			Stack.pop_back();
			return {};
		}
	}

	auto BuildShaderParameterSchema(const FShaderParametersMetadata& Metadata)
		-> std::expected<FShaderParameterSchema, std::string>
	{
		FShaderParameterSchema Schema;
		std::vector<const FShaderParametersMetadata*> Stack;
		auto Result = Collect(Metadata, {}, {}, Stack, Schema);
		if (!Result) return std::unexpected(Result.error());
		return Canonicalize(std::move(Schema));
	}

	auto Private::BuildRegisteredShaderParameterSchema(const FShaderParametersMetadata& Metadata,
		std::vector<FShaderParameterBinding>& HostBindings) -> std::expected<FShaderParameterSchema, std::string>
	{
		FShaderParameterSchema Schema;
		std::vector<const FShaderParametersMetadata*> Stack;
		auto Result = Collect(Metadata, {}, {}, Stack, Schema, 0, &HostBindings);
		if (!Result) return std::unexpected(Result.error());
		return Canonicalize(std::move(Schema));
	}

	auto CanonicalizeShaderParameterSchema(FShaderParameterSchema Schema)
		-> std::expected<FShaderParameterSchema, std::string>
	{
		return Canonicalize(std::move(Schema));
	}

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

	auto ComposeShaderParameterSchemas(std::span<const FShaderParameterSchema> Schemas)
		-> std::expected<FShaderParameterSchema, std::string>
	{
		FShaderParameterSchema Combined;
		for (const auto& Schema : Schemas)
		{
			if (Schema.Version != Combined.Version) return std::unexpected("Unsupported shader parameter schema version");
			auto Validated = Canonicalize(Schema);
			if (!Validated || Validated->Identity != Schema.Identity)
				return std::unexpected("Invalid shader parameter schema identity");
			Combined.Fields.insert(Combined.Fields.end(), Schema.Fields.begin(), Schema.Fields.end());
		}
		return Canonicalize(std::move(Combined));
	}

	auto Private::BuildShaderParameterMapFromCanonicalSchema(const FShaderParameterSchema& Schema,
		EShaderFrequency Frequency, const FShaderReflectionData& Reflection)
		-> std::expected<FShaderParameterMap, std::string>
	{
		if ((Frequency != EShaderFrequency::Vertex && Frequency != EShaderFrequency::Fragment
			&& Frequency != EShaderFrequency::Compute) || !Reflection.PushConstantRanges.empty())
			return std::unexpected("Invalid shader frequency or unsupported push constants");
		FShaderParameterMap Map;
		std::set<std::pair<uint32, uint32>> Locations;
		std::set<std::string> Names;
		for (const auto& Binding : Reflection.ResourceBindings)
		{
			const auto Field = std::ranges::find(Schema.Fields, Binding.Name, &FShaderParameterField::ShaderName);
			const auto Stage = Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex
				: Frequency == EShaderFrequency::Fragment ? EShaderStageFlags::Fragment
				: EShaderStageFlags::Compute;
			if (Field == Schema.Fields.end() || Field->Kind != EShaderParameterMemberKind::Resource
				|| (Binding.Type != Field->Type && !(Binding.Type == ERHIBindingType::UniformBuffer
					&& Field->Type == ERHIBindingType::UniformBufferDynamic)) || Binding.ArraySize != Field->ArraySize
				|| (Field->ResourceShape != EShaderResourceShape::Unknown && Binding.ResourceShape != Field->ResourceShape)
                || (Field->ConstantBufferSize && (Binding.ConstantBufferSize != Field->ConstantBufferSize || Binding.ConstantMembers != Field->ConstantMembers))
                || Binding.StageFlags != Stage || !Names.insert(Binding.Name).second
				|| !Locations.emplace(Binding.SetIndex, Binding.BindingIndex).second)
				return std::unexpected("Reflected parameter is extra, duplicated or incompatible with its schema");
			auto Added = Map.AddParameterAllocation(Field->ShaderName,
				{Binding.SetIndex, Binding.BindingIndex, Binding.ArraySize, Binding.Type, Binding.ResourceShape, Binding.ConstantBufferSize, Binding.ConstantMembers});
			if (!Added) return std::unexpected(Added.error());
		}
		for (const auto& Field : Schema.Fields)
		{
			// Inline values require compiler constant-layout reflection before admission.
			if (Field.Kind != EShaderParameterMemberKind::Resource)
				return std::unexpected("Inline parameter allocation requires constant-layout reflection");
			if (!Field.bOptional && !Names.contains(Field.ShaderName))
				return std::unexpected("Required shader parameter is absent from reflection");
		}
        return Map;
    }

	auto BuildShaderParameterMapFromSchema(const FShaderParameterSchema& Schema,
		EShaderFrequency Frequency, const FShaderReflectionData& Reflection)
		-> std::expected<FShaderParameterMap, std::string>
	{
		auto Canonical = Canonicalize(Schema);
		if (!Canonical || Canonical->Identity != Schema.Identity || Canonical->Fields != Schema.Fields)
			return std::unexpected("Invalid parameter schema");
		return Private::BuildShaderParameterMapFromCanonicalSchema(Schema, Frequency, Reflection);
	}

    auto BuildShaderParameterAllocationMap(const FShaderParameterSchema& Schema,
        const FShaderParameterProduct& Product, const FShaderReflectionData& Reflection)
        -> std::expected<FShaderParameterAllocationMap, std::string>
    {
        if (Product.ShaderType.empty()) return std::unexpected("Parameter product has no shader type");
        auto Parameters = BuildShaderParameterMapFromSchema(Schema, Product.Frequency, Reflection);
        if (!Parameters) return std::unexpected(Parameters.error());
        FShaderParameterAllocationMap Map;
        Map.SchemaIdentity = Schema.Identity;
        Map.Product = Product;
        Map.Parameters = std::move(*Parameters);
		FXxHash128Builder Hash;
		const auto String = [&](std::string_view Value) {
			Hash.UpdateValue(static_cast<uint32>(Value.size())); Hash.Update(Value);
		};
		Hash.UpdateValue(Map.Version);
		Hash.UpdateValue(Map.SchemaIdentity.HashLow); Hash.UpdateValue(Map.SchemaIdentity.HashHigh);
		Hash.UpdateValue(static_cast<uint32>(Product.Target.Platform));
		Hash.UpdateValue(static_cast<uint32>(Product.Target.Backend));
		Hash.UpdateValue(static_cast<uint32>(Product.Target.IntermediateFormat));
		Hash.UpdateValue(static_cast<uint32>(Product.Target.OutputFormat));
		Hash.UpdateValue(Product.Target.SettingsDigest.HashLow); Hash.UpdateValue(Product.Target.SettingsDigest.HashHigh);
		String(Product.ShaderType); String(Product.VertexFactoryType);
		Hash.UpdateValue(Product.PermutationId); Hash.UpdateValue(static_cast<uint8>(Product.Frequency));
		Hash.UpdateValue(Product.CompileKey.HashLow); Hash.UpdateValue(Product.CompileKey.HashHigh);
		Hash.UpdateValue(static_cast<uint32>(Map.Parameters.GetParameterAllocations().size()));
		for (const auto& [Name, Allocation] : Map.Parameters.GetParameterAllocations())
		{
			String(Name);
			Hash.UpdateValue(Allocation.SetIndex); Hash.UpdateValue(Allocation.BaseIndex);
			Hash.UpdateValue(static_cast<uint8>(Allocation.Type)); Hash.UpdateValue(Allocation.Size);
            Hash.UpdateValue(static_cast<uint8>(Allocation.ResourceShape)); Hash.UpdateValue(Allocation.ConstantBufferSize);
            Hash.UpdateValue(static_cast<uint32>(Allocation.ConstantMembers.size()));
            for (const auto& M : Allocation.ConstantMembers) { String(M.Name); Hash.UpdateValue(M.Offset); Hash.UpdateValue(M.Size); }
		}
		Map.Identity = Hash.Finalize();
		return Map;
	}

	auto ValidateShaderParameterAllocationMap(const FShaderParameterSchema& Schema,
		const FShaderParameterProduct& Product, const FShaderParameterAllocationMap& Map,
		const FShaderReflectionData& Reflection) -> std::expected<void, std::string>
	{
		auto Expected = BuildShaderParameterAllocationMap(Schema, Product, Reflection);
		if (!Expected) return std::unexpected(Expected.error());
		if (Map != *Expected) return std::unexpected("Shader parameter allocation map does not match the accepted product");
		return {};
	}
}
