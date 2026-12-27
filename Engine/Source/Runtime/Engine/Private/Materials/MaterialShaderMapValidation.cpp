#include "MaterialShaderSelection.h"
#if DURIN_WITH_EDITOR
#include "MaterialTranslatedProgram.h"
#endif
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialCustomOutput.h"
#include "Shader/MaterialShader.h"

namespace Durin
{
	auto GetMaterialShaderOutputLayout(const FMaterialShaderEntryDescriptor& D, const FMaterialStaticProperties& P) -> FMaterialRenderLayoutIdentity
	{
		const uint32 Tag = D.Frequency == EShaderFrequency::Vertex ? 0u : uint32(D.Entry) + 1
			+ (D.Entry == EMaterialShaderEntry::GBuffer && P.ShadingModel == EMaterialShadingModel::ClearCoat ? 0x100u : 0u);
		return {MaterialPassContractVersion, {0x4d415450, 0x4f555450, 1, Tag}};
	}
	auto ResolveMaterialEntryRoots(const FMaterialShaderEntryDescriptor& Entry,
		const FMaterialStaticProperties& Properties) -> FMaterialEntryRootSelection
	{
		FMaterialEntryRootSelection Roots;
		for (const auto Property : Entry.GetRequiredProperties(Properties))
			Roots.Attributes.push_back(FMaterialAttributeDefinitionMap::GetID(Property));
		for (const auto& Family : GetMaterialCustomOutputs())
			if (Family.Entry == Entry.Entry)
				for (const auto& Slot : Family.Outputs) Roots.CustomOutputs.push_back(Slot.Id);
		return Roots;
	}

	auto FMaterialEntryRootSelection::GetRequiredIDs() const -> std::vector<FGuid>
	{
		auto IDs = Attributes;
		IDs.insert(IDs.end(), CustomOutputs.begin(), CustomOutputs.end());
		std::ranges::sort(IDs);
		IDs.erase(std::ranges::unique(IDs).begin(), IDs.end());
		return IDs;
	}

	auto DescribeMaterialEntry(const FMaterialShaderVariant& Variant, const FMaterialShaderEntryDescriptor& Descriptor,
		const FMaterialStaticProperties& Properties, FShaderTargetIdentity Target) -> FMaterialShaderEntryRequest
	{
		FMaterialShaderEntryRequest Request;
		Request.Shader = {
			.ShaderType = std::string(Descriptor.ShaderType), .EntryPoint = std::string(Descriptor.Name),
			.Target = Target, .PermutationId = Variant.PermutationId, .Frequency = Descriptor.Frequency,
			.PassContractVersion = MaterialPassContractVersion, .OutputLayout = GetMaterialShaderOutputLayout(Descriptor, Properties)};
		if (!Variant.VertexFactoryType.empty())
			Request.Mesh = FMaterialMeshPermutation{.VertexFactoryType = Variant.VertexFactoryType};
		return Request;
	}

	template<class TSelection>
	static auto CheckMaterialCompilationOutput(const auto& Output, const FMaterialRenderLayout& Layout,
		const FShaderTargetIdentity& Target, const auto& Stages, const FMaterialShaderEntrySet& RequiredEntries, TSelection&& Resolve)
		-> FMaterialLayoutValidationResult
	{
		const FMaterialLayoutValidationResult InvalidOutput{.Error = EMaterialLayoutError::InvalidShaderInterface};
		if (GetMaterialTargetLabel(Target).empty() || !IsSupportedMaterialQualityLevel(Output.Quality) || !IsSupportedMaterialFeatureLevel(Output.FeatureLevel)
			|| !ValidateMaterialConfiguration(Output.Domain, Output.StaticProperties)
			|| Output.StaticProperties != CanonicalizeMaterialShaderProperties(Output.StaticProperties)) return InvalidOutput;
		const auto& Collections = Output.CollectionLayouts;
		if (Collections.size() > MaterialParameterCollectionMaxPerMaterial)
			return {.Error = EMaterialLayoutError::ResourceLimit};
		FGuid Previous;
		for (const auto& Collection : Collections)
		{
			if (!Collection.CollectionId.IsValid() || (Previous.IsValid() && !(Previous < Collection.CollectionId))
				|| Collection.SchemaVersion != CurrentMaterialParameterCollectionSchemaVersion
				|| !ValidateCollectionLayout(Collection.UniformLayout))
				return {.Error = EMaterialLayoutError::InvalidField};
			Previous = Collection.CollectionId;
		}
		if (RequiredEntries.empty() || Output.Entries.size() > MaterialProgramMaxShaderEntries
			|| Output.Entries.size() != RequiredEntries.size() || Stages.size() != Output.Entries.size()) return InvalidOutput;
		bool HasVertex = false, HasFragment = false;
		std::vector<FMaterialShaderEntryRequest> Expected;
		for (const auto& Name : RequiredEntries)
		{
			const auto& [Descriptor, Roots] = Resolve(Name);
			HasVertex |= Descriptor.Frequency == EShaderFrequency::Vertex;
			HasFragment |= Descriptor.Frequency == EShaderFrequency::Fragment;
			auto Entry = DescribeMaterialEntry(Name, Descriptor, Output.StaticProperties, Target);
			Entry.Requirements.AttributeIDs = Roots.GetRequiredIDs();
			Entry.Requirements.bUsesMask = std::ranges::binary_search(Entry.Requirements.AttributeIDs,
				FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_OpacityMask));
			Expected.push_back(std::move(Entry));
		}
		if (!HasFragment || (Output.Domain == EMaterialDomain::Surface && !HasVertex)) return InvalidOutput;
		std::ranges::sort(Expected, [](const auto& A, const auto& B) { return MaterialShaderIdentityLess(A.Shader, B.Shader); });
		const auto Canonical = [](const auto& Values) {
			return std::ranges::is_sorted(Values) && std::adjacent_find(Values.begin(), Values.end()) == Values.end();
		};
		for (size_t Index = 0; Index < Output.Entries.size(); ++Index)
		{
			const FMaterialLayoutValidationResult Rejected{.Error = EMaterialLayoutError::InvalidShaderInterface, .FieldIndex = static_cast<uint32>(Index)};
			auto& Entry = Output.Entries[Index]; const auto& Required = Entry.Requirements;
			if (Entry.Shader != Expected[Index].Shader || Entry.Mesh != Expected[Index].Mesh
				|| Required.AttributeIDs != Expected[Index].Requirements.AttributeIDs
				|| !Canonical(Required.ResourceIndices) || !Canonical(Required.CollectionIDs)
				|| (Output.Domain == EMaterialDomain::Surface && !Required.SceneTextures.empty()) || Required.Interpolators.size() > MaterialProgramMaxVertexInterpolators) return Rejected;
			if ((Required.bUsesWPO && Entry.Shader.Frequency != EShaderFrequency::Vertex)
				|| Required.bUsesMask != Expected[Index].Requirements.bUsesMask
				|| !std::ranges::all_of(Required.Interpolators, IsValidMaterialValueSemantics)) return Rejected;
			if (Output.Domain == EMaterialDomain::PostProcess && (!Required.Context.bMaterialView || !Required.Context.bViewport
				|| Required.Context.bMaterialPrimitive || Required.Context.bObjectTransforms || Required.Context.bBoundsCenter
				|| Required.Context.bTangentFrame || Required.Context.bVertexNormal || !Required.Interpolators.empty())) return Rejected;
			for (size_t S = 0; S < Required.SceneTextures.size(); ++S)
			{
				const auto& Read = Required.SceneTextures[S];
				if (!Read.bRequired || !IsValidMaterialSceneTextureRead(Read.InputId, Read.Filter)
					|| (S && std::tie(Required.SceneTextures[S-1].InputId, Required.SceneTextures[S-1].Filter) >= std::tie(Read.InputId, Read.Filter))) return Rejected;
			}
			if (!Required.ResourceIndices.empty() && Required.ResourceIndices.back() >= Layout.Resources.size())
				return Rejected;
			for (const auto Id : Required.CollectionIDs)
				if (std::ranges::find(Output.CollectionLayouts, Id, &FMaterialParameterCollectionLayout::CollectionId) == Output.CollectionLayouts.end()) return Rejected;
			// Stage products occupy the same canonical full-key slots as their contracts.
			const auto& Shader = Stages[Index].Stage;
			if (!Shader || Shader.GetTarget() != Target) return Rejected;
			if (Shader->SourceEntryPoint != Entry.Shader.EntryPoint || Shader->Frequency != Entry.Shader.Frequency) return Rejected;
		}
		return {};
	}

#if DURIN_WITH_EDITOR
	auto FinalizeMaterialCompilationOutput(FMaterialTranslatedProgram& Output, std::span<const FMaterialCompiledShader> Stages,
		std::span<const FShaderCompilerOutput> Products,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> bool
	{
		const auto& Selected = *Output.Selection;
		const auto Validation = CheckMaterialCompilationOutput(Output, Output.UniformProgram->Layout,
			Output.Target, Stages, Selected.GetVariants(), [&](const auto& Name) {
				const auto& Entry = Selected.Entries.at(Name);
				return std::tie(*Entry.Descriptor, Entry.Roots);
			});
		if (!Validation)
		{
			Diagnostics.push_back({.Message = std::format("{} [index {}]",
				GetMaterialLayoutErrorText(Validation.Error), Validation.FieldIndex)});
			return false;
		}
		for (size_t Index = 0; Index < Output.Entries.size(); ++Index)
		{
			auto& Entry = Output.Entries[Index];
			const auto& D = *Selected.Entries.at(Entry.GetVariant()).Descriptor;
			auto Matches = Products[Index].BindParameters({Output.ResourceDeclarations, D.Fields(), D.FactoryFields()});
			if (!Matches || Matches->size() > 256)
			{
				Diagnostics.push_back({.Message = std::format("{}: {}", Entry.Shader.ShaderType,
					Matches ? "Too many material bindings" : Matches.error())});
				return false;
			}
			for (const auto& Match : *Matches)
			{
				const auto& A = Match.Allocation;
				Entry.Content.Members.push_back({Match.MemberIndex, EShaderParameterType(A.Type),
					A.SetIndex, A.BaseIndex, A.Size});
			}
		}
		return true;
	}

#endif

	auto CheckCookedMaterialEntries(FMaterialShaderMap& Map) -> FMaterialLayoutValidationResult
	{
		if (!Map.GetUniformProgram() || !Map.ShaderMapId.IsValid() || Map.PassContractVersion != MaterialPassContractVersion)
			return {.Error = EMaterialLayoutError::InvalidIdentity};
		const auto& Output = Map.GetCompilationOutput();
		Map.RequiredEntries = SelectMaterialShaderEntries(Output.StaticProperties, Output.Domain, Output.GetShaderSelection(Map.Target));
		return CheckMaterialCompilationOutput(Output, Map.GetUniformExpressionSet().Layout,
			Map.Target, Map.CompiledShaders, Map.RequiredEntries, [&](const auto& Name) {
				const auto& Descriptor = *FindMaterialShaderEntry(Name.ShaderType);
				return std::pair<const FMaterialShaderEntryDescriptor&, FMaterialEntryRootSelection>{
					Descriptor, ResolveMaterialEntryRoots(Descriptor, Output.StaticProperties)};
			});
	}
}
