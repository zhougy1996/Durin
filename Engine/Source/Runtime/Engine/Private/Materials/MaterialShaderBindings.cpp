#include "MaterialShaderSelection.h"
#if DURIN_WITH_EDITOR
#include "MaterialShaderMapCompileData.h"
#include "MaterialShaderMapLayout.h"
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

		auto UsesProvider(EProvider Role, const FMaterialCompilationOutput& Output) -> bool
		{
			if (Role == EProvider::Uniform) return true;
			return std::ranges::any_of(Output.SceneTextures, [Role](const auto& Read) {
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

	auto FMaterialShaderBindingLayout::Initialize(const FResolvedShaderBindings& Bindings,
		const FMaterialShaderEntryDescriptor& D, const FMaterialCompilationOutput& Output,
		const FMaterialRenderLayout& Layout)
		-> FShaderOperationResult
	{
		auto Resource = Bindings.Generated.begin();
		VisitResources(Layout, Output.CollectionLayouts.size(), [&](EStorage Storage, uint32 Index, EShaderParameterType) {
			const auto* Fact = *Resource++;
			if (!Fact) return;
			Entries.push_back({Fact->SetIndex, Fact->BindingIndex, Index, Fact->ConstantBufferSize, Fact->Type, Storage});
		});
		if (D.Providers.size() != Bindings.Pass.size()) return std::unexpected("Incomplete material pass providers");
		for (const auto& [Provider, Fact] : std::views::zip(D.Providers, Bindings.Pass))
		{
			if (!Fact) continue;
			if (Fact->ArraySize != 1) return std::unexpected("Unsupported material pass array");
			if (Provider.Role == EProvider::Static) continue;
			if (Provider.Role == EProvider::View)
				Entries.push_back({Fact->SetIndex, Fact->BindingIndex, 0, Fact->ConstantBufferSize, Fact->Type, EStorage::View});
			else
			{
				if (!UsesProvider(Provider.Role, Output)) return std::unexpected("Missing material pass provider");
				SceneMask |= 1u << uint8(Provider.Role);
				SceneEntries.push_back({Provider, Fact->SetIndex, Fact->BindingIndex, Fact->Type});
			}
		}
		return {};
	}

#if DURIN_WITH_EDITOR
	auto BindMaterialShaderOutput(FMaterialShaderMapCompileData& Translation, size_t JobIndex,
		const FShaderCompilerOutput& Product) -> FShaderOperationResult
	{
		const auto& Collections = Translation.Output.CollectionLayouts;
		for (auto& Plan : Translation.Stages)
		{
			auto& Shader = Plan.Shader;
			if (Shader.ResourceIndex != JobIndex) continue;
			const auto& D = Translation.Layout->Entries.at(Shader.Variant).Descriptor;
			auto Matches = Product.BindParameters({Translation.ResourceDeclarations, D.Fields(), D.FactoryFields()});
			if (!Matches || Matches->size() > 256)
				return std::unexpected(std::format("{}: {}", D.ShaderType,
					Matches ? "Too many material bindings" : Matches.error()));
			// Optimizers may prune reads, but cannot introduce resources outside this stage's graph.
			auto Member = Matches->begin();
			uint32 Rank = 0;
			bool Valid = true;
			VisitResources(Translation.UniformProgram->Layout, Collections.size(), [&](EStorage Storage, uint32 Index, EShaderParameterType) {
				const uint32 Current = Rank++;
				if (Member == Matches->end() || Member->MemberIndex != Current) return;
				++Member;
				if (Storage == EStorage::Collection)
					Valid &= std::ranges::contains(Plan.CollectionIDs, Collections[Index].CollectionId);
				if (Storage == EStorage::Sampler || Storage == EStorage::Texture)
					Valid &= std::ranges::contains(Plan.ResourceIndices, Index);
			});
			if (!Valid)
				return std::unexpected(std::format("{}: unexpected material resource", D.ShaderType));
			Shader.Bindings.Members = std::move(*Matches);
		}
		return {};
	}
#endif
}
