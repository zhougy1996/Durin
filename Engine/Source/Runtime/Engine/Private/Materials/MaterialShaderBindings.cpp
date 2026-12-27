#include "MaterialShaderSelection.h"
#if DURIN_WITH_EDITOR
#include "MaterialTranslatedProgram.h"
#endif
#include "Shader/MaterialShader.h"
#include "Materials/MaterialShaderMap.h"
#include "Hash/CanonicalHash.h"

namespace Durin
{
	namespace
	{
		using EStorage = FMaterialShaderBindingLayout::EStorage;
		using EProvider = EMaterialPassProvider;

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

		auto UsesProvider(EProvider Role, const FMaterialEntryRequirements& Required) -> bool
		{
			if (Role == EProvider::Uniform) return true;
			return std::ranges::any_of(Required.SceneTextures, [Role](const auto& Read) {
				using Id = EMaterialSceneTextureId;
				const auto Source = MaterialSceneTextures[size_t(Read.InputId)].GBuffer;
				switch (Role)
				{
				case EProvider::PostProcessInput0: return Read.InputId == Id::PostProcessInput0;
				case EProvider::PostProcessInput2: return Read.InputId == Id::PostProcessInput2;
				case EProvider::PostProcessInput3: return Read.InputId == Id::PostProcessInput3;
				case EProvider::MaterialSceneDepth: return Read.InputId == Id::SceneDepth || Read.InputId == Id::DeviceDepth;
				case EProvider::MaterialGBufferMaterial: return Source == EMaterialGBufferRead::Material;
				case EProvider::MaterialGBufferNormals: return Source == EMaterialGBufferRead::Normals;
				case EProvider::MaterialGBufferSurface: return Source != EMaterialGBufferRead::None;
				case EProvider::MaterialAmbientOcclusion: return Read.InputId == Id::AmbientOcclusion;
				case EProvider::PointSampler: return Read.Filter == EMaterialSceneTextureFilter::Point;
				case EProvider::LinearSampler: return Read.Filter == EMaterialSceneTextureFilter::Linear;
				default: return false;
				}
			});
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

#if DURIN_WITH_EDITOR
	auto BuildMaterialResourceDeclarations(const FUniformExpressionSet& Uniforms,
		std::span<const FMaterialParameterCollectionLayout> Collections) -> std::vector<FShaderParameterField>
	{
		const auto& Layout = Uniforms.Layout;
		std::vector<FShaderParameterField> Fields;
		VisitResources(Layout, Collections.size(), [&](EStorage Storage, uint32 Index, EShaderParameterType Type) {
			auto& Field = Fields.emplace_back();
			Field.Type = Type;
			Field.bOptional = true;
			switch (Storage)
			{
			case EStorage::Material:
				Field.ShaderName = "Material";
				Field.ShaderType = "MaterialUniform";
				Field.ConstantBufferSize = Layout.UniformPayloadSize;
				Field.ConstantMembers.push_back({"Reserved", 0, MaterialUniformHeaderBytes});
				for (uint32 I = 0; I < Layout.OutputSlotCount(); ++I)
					Field.ConstantMembers.push_back({std::format("Output{}", I), MaterialUniformHeaderBytes + 16 * I, 16});
				break;
			case EStorage::Texture:
				Field.ShaderName = std::format("MaterialTexture{}", Index);
				Field.ResourceShape = TextureShape(Layout.Resources[Index]);
				Field.ShaderType = Field.ResourceShape == EShaderResourceShape::TextureCube ? "TextureCube<float4>" : "Texture2D<float4>";
				break;
			case EStorage::Sampler:
				Field.ShaderName = std::format("MaterialSampler{}", Index);
				Field.ShaderType = "SamplerState";
				break;
			case EStorage::Collection:
			{
				const auto& Collection = Collections[Index].UniformLayout;
				Field.ShaderName = std::format("MaterialCollection{}", Index);
				Field.ShaderType = std::format("MaterialCollectionUniform{}", Index);
				Field.ConstantBufferSize = Collection.UniformPayloadSize;
				Field.ConstantMembers.push_back({"Reserved", 0, MaterialUniformHeaderBytes});
				for (uint32 I = 0; I < Collection.Fields.size(); ++I)
					Field.ConstantMembers.push_back({std::format("Value{}", I), Collection.Fields[I].Offset, 16});
				break;
			}
			default: check(false);
			}
			Field.QualifiedName = Field.ShaderName;
		});
		return Fields;
	}

#endif
	auto FMaterialShaderBindingLayout::Initialize(const FMaterialShaderEntryDescriptor& D,
		const FMaterialShaderEntryRequest& Entry, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections, const FShaderCode& Stage) -> FShaderOperationResult
	{
		const auto& Members = Entry.Content.Members;
		const auto& Required = Entry.Requirements;
		auto Descriptors = Entry.Content.MatchDescriptors(Stage->Descriptors);
		if (!Descriptors) return std::unexpected(Descriptors.error());
		auto Physical = Descriptors->begin();
		auto Next = Members.begin();
		uint32 Rank = 0;
		bool Valid = true;
		const auto Consume = [&](EShaderParameterType Type, uint32 Count, bool Optional, auto&& Project) {
			const uint32 Index = Rank++;
			if (Next == Members.end() || Next->MemberIndex != Index)
			{
				if (!Optional) Valid = false;
				return;
			}
			const auto& M = *Next++;
			const auto& Fact = **Physical++;
			if (M.Type != Type || M.ArraySize != Count || !Project(M, Fact))
				Valid = false;
		};
		VisitResources(Layout, Collections.size(), [&](EStorage Storage, uint32 Index, EShaderParameterType Type) {
			Consume(Type, 1, true, [&](const auto& M, const auto& Fact) {
				if (Fact.StaticUniform.Slot != ERHIUniformBufferStaticSlot::Count) return false;
				if (Storage == EStorage::Material && Fact.ConstantBufferSize != Layout.UniformPayloadSize) return false;
				if (Storage == EStorage::Collection && (!std::ranges::contains(Required.CollectionIDs, Collections[Index].CollectionId)
					|| Fact.ConstantBufferSize != Collections[Index].UniformLayout.UniformPayloadSize)) return false;
				if ((Storage == EStorage::Sampler || Storage == EStorage::Texture)
					&& !std::ranges::contains(Required.ResourceIndices, Index)) return false;
				if (Storage == EStorage::Texture && Fact.ResourceShape != TextureShape(Layout.Resources[Index])) return false;
				Entries.push_back({M.SetIndex, M.BindingIndex, Index, Fact.ConstantBufferSize, Fact.Type, Storage});
				return true;
			});
		});
		for (uint32 Index = 0; Index < D.Fields().size(); ++Index)
		{
			const auto& Field = D.Fields()[Index];
			const auto Provider = D.Providers[Index];
			Consume(Field.Type, Field.ArraySize, Field.bOptional, [&](const auto& M, const auto& Fact) {
				if (Field.StaticUniform != Fact.StaticUniform || M.ArraySize != 1) return false;
				if (Provider.Role == EProvider::Static) return true;
				if (Provider.Role == EProvider::View)
					Entries.push_back({M.SetIndex, M.BindingIndex, 0, Fact.ConstantBufferSize, Fact.Type, EStorage::View});
				else
				{
					if (!UsesProvider(Provider.Role, Required)) return false;
					SceneMask |= 1u << uint8(Provider.Role);
					SceneEntries.push_back({Provider, M.SetIndex, M.BindingIndex, Fact.Type});
				}
				return true;
			});
		}
		if (D.FactoryParameters)
		{
			FShaderBindingContent Factory{D.FactoryParameters->Identity};
			const uint32 Base = Rank;
			for (const auto& Field : D.FactoryFields())
				Consume(Field.Type, Field.ArraySize, Field.bOptional, [&](auto M, const auto& Fact) {
					M.MemberIndex -= Base;
					Factory.Members.push_back(M);
					return Fact.StaticUniform == Field.StaticUniform;
				});
			auto Resolved = FShaderParameterBindings::Resolve(*D.FactoryParameters, Factory);
			if (!Resolved) return std::unexpected(Resolved.error());
			FactoryParameters = std::move(*Resolved);
		}
		if (!Valid || Next != Members.end()) return std::unexpected("Invalid material binding or missing provider");
		bUsesMaterialView = Required.Context.bMaterialView;
		bValid = true;
		return {};
	}
}
