#include "MaterialShaderSelection.h"
#include "Shader/MaterialShader.h"
#include "Materials/MaterialShaderMap.h"
#include "Hash/CanonicalHash.h"
#include "ShaderFormat.h"

namespace Durin
{
	namespace
	{
		using EStorage = FMaterialShaderBindingLayout::EStorage;

		// Portable ranks start with the uniform expression set, then shader and VF members.
		void VisitResources(const FMaterialRenderLayout& Layout, size_t Collections, auto&& Visit)
		{
			Visit(EStorage::Material, 0u, EShaderParameterType::UniformBuffer);
			for (uint32 I = 0; I < Layout.Resources.size(); ++I)
			{
				Visit(EStorage::Texture, I, EShaderParameterType::Texture);
				Visit(EStorage::Sampler, I, EShaderParameterType::Sampler);
			}
			for (uint32 I = 0; I < Collections; ++I)
				Visit(EStorage::Collection, I, EShaderParameterType::UniformBuffer);
		}

		auto TextureShape(EMaterialTextureDimension Dimension) -> EShaderResourceShape
		{
			return Dimension == EMaterialTextureDimension::TextureCube
				? EShaderResourceShape::TextureCube : EShaderResourceShape::Texture2D;
		}
	}

	auto MaterialBindingSignature(const FMaterialShaderEntryDescriptor& D, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections) -> FXxHash128
	{
		FXxHash128Builder Hash;
		Hash.Update("MaterialBindingContent_v1");
		UpdateCanonicalHashString(Hash, D.ShaderType);
		UpdateCanonicalHash(Hash, D.ParameterSignature);
		const auto Guid = [&](const FGuid& Id) {
			for (auto Word : {Id.A, Id.B, Id.C, Id.D}) UpdateCanonicalHash(Hash, Word);
		};
		Guid(Layout.Identity.Id);
		for (const auto& Collection : Collections)
		{
			Guid(Collection.CollectionId);
			Guid(Collection.UniformLayout.Identity.Id);
		}
		return Hash.Finalize();
	}

	auto BuildMaterialResourceDeclarations(const FUniformExpressionSet& Uniforms,
		std::span<const FMaterialParameterCollectionLayout> Collections,
		std::string* OutSource) -> std::vector<FShaderParameterField>
	{
		const auto& Layout = Uniforms.Layout;
		std::vector<FShaderParameterField> Fields;
		std::vector<FShaderConstantMember> Members;
		VisitResources(Layout, Collections.size(), [&](EStorage Storage, uint32 Index, EShaderParameterType Type) {
			auto& Field = Fields.emplace_back();
			Field.Type = Type;
			Field.bOptional = true;
			switch (Storage)
			{
			case EStorage::Texture:
				Field.ShaderName = std::format("MaterialTexture{}", Index);
				Field.ResourceShape = TextureShape(Layout.Resources[Index]);
				if (OutSource)
					*OutSource += std::format("{} {};\n",
						Field.ResourceShape == EShaderResourceShape::TextureCube ? "TextureCube<float4>" : "Texture2D<float4>",
						Field.ShaderName);
				return;
			case EStorage::Sampler:
				Field.ShaderName = std::format("MaterialSampler{}", Index);
				if (OutSource) *OutSource += std::format("SamplerState {};\n", Field.ShaderName);
				return;
			case EStorage::Material:
				Field.ShaderName = "Material";
				Field.ConstantBufferSize = Layout.UniformPayloadSize;
				Members = {{"Reserved", 0, MaterialUniformHeaderBytes}};
				for (uint32 I = 0; I < Layout.OutputSlotCount(); ++I)
					Members.push_back({std::format("Output{}", I), MaterialUniformHeaderBytes + 16 * I, 16});
				break;
			case EStorage::Collection:
			{
				const auto& Collection = Collections[Index].UniformLayout;
				Field.ShaderName = std::format("MaterialCollection{}", Index);
				Field.ConstantBufferSize = Collection.UniformPayloadSize;
				Members = {{"Reserved", 0, MaterialUniformHeaderBytes}};
				for (uint32 I = 0; I < Collection.Fields.size(); ++I)
					Members.push_back({std::format("Value{}", I), Collection.Fields[I].Offset, 16});
				break;
			}
			default: check(false); return;
			}
			Field.ConstantLayoutHash = ShaderFormat::ConstantLayoutHash(Field.ConstantBufferSize, Members);
			if (OutSource)
			{
				const auto UniformType = Storage == EStorage::Material ? "MaterialUniform" : std::format("MaterialCollectionUniform{}", Index);
				*OutSource += std::format("struct {}\n{{\n", UniformType);
				for (const auto& Member : Members)
					*OutSource += std::format("    float4 {};\n", Member.Name);
				*OutSource += "};\n";
				*OutSource += std::format("ConstantBuffer<{}> {};\n", UniformType, Field.ShaderName);
			}
		});
		return Fields;
	}

	void FMaterialShaderBindingLayout::Initialize(const FResolvedShaderBindings& Bindings,
		size_t CollectionCount, const FMaterialRenderLayout& Layout)
	{
		auto Resource = Bindings.Generated.begin();
		VisitResources(Layout, CollectionCount, [&](EStorage Storage, uint32 Index, EShaderParameterType) {
			const auto* Fact = *Resource++;
			if (!Fact) return;
			Entries.push_back({Fact->SetIndex, Fact->BindingIndex, Index, Fact->ConstantBufferSize, Fact->Type, Storage});
		});
	}
}
