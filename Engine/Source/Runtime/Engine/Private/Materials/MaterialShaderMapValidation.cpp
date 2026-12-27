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

	template<bool ReconstructSelection>
	static auto CheckMaterialCompilationOutput(auto& Output, const FMaterialRenderLayout& Layout, FMaterialParameterSchemas& Schemas,
		const FShaderTargetIdentity& Target, const auto& Stages, const FMaterialShaderEntrySet& RequiredEntries, auto&& ProcessBindings)
		-> FMaterialLayoutValidationResult
	{
		const FMaterialLayoutValidationResult InvalidOutput{.Error = EMaterialLayoutError::InvalidReflection};
		if (GetMaterialTargetLabel(Target).empty() || Output.BindingSchemaVersion != MaterialBindingSchemaVersion || !IsSupportedMaterialQualityLevel(Output.Quality) || !IsSupportedMaterialFeatureLevel(Output.FeatureLevel)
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
		if constexpr (ReconstructSelection)
		{
			if (SelectMaterialShaderEntries(Output.StaticProperties, Output.Domain, Output.GetShaderSelection(Target)) != RequiredEntries)
				return InvalidOutput;
		}
		bool HasVertex = false, HasFragment = false;
		std::vector<FMaterialShaderEntryRequest> Expected;
		for (const auto& Name : RequiredEntries)
		{
			const auto* Registered = FindMaterialShaderEntry(Name.ShaderType);
			if (!Registered) return InvalidOutput;
			const auto& Descriptor = *Registered;
			HasVertex |= Descriptor.Frequency == EShaderFrequency::Vertex;
			HasFragment |= Descriptor.Frequency == EShaderFrequency::Fragment;
			auto Entry = DescribeMaterialEntry(Name, Descriptor, Output.StaticProperties, Target);
			Entry.Requirements.AttributeIDs = ResolveMaterialEntryRoots(Descriptor, Output.StaticProperties).GetRequiredIDs();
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
			const FMaterialLayoutValidationResult Rejected{.Error = EMaterialLayoutError::InvalidReflection, .FieldIndex = static_cast<uint32>(Index)};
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
			bool UsesMaterial = false, UsesNormals = false, UsesSurface = false;
			for (size_t S = 0; S < Required.SceneTextures.size(); ++S)
			{
				const auto& Read = Required.SceneTextures[S];
				if (!Read.bRequired || !IsValidMaterialSceneTextureRead(Read.InputId, Read.Filter)
					|| (S && std::tie(Required.SceneTextures[S-1].InputId, Required.SceneTextures[S-1].Filter) >= std::tie(Read.InputId, Read.Filter))) return Rejected;
				const auto Source = MaterialSceneTextures[size_t(Read.InputId)].GBuffer;
				UsesMaterial |= Source == EMaterialGBufferRead::Material;
				UsesNormals |= Source == EMaterialGBufferRead::Normals;
				UsesSurface |= Source != EMaterialGBufferRead::None;
			}
			if (!Required.ResourceIndices.empty() && Required.ResourceIndices.back() >= Layout.Resources.size())
				return Rejected;
			for (const auto Id : Required.CollectionIDs)
				if (std::ranges::find(Output.CollectionLayouts, Id, &FMaterialParameterCollectionLayout::CollectionId) == Output.CollectionLayouts.end()) return Rejected;
			// Stage products occupy the same canonical full-key slots as their contracts.
			const auto& Shader = Stages[Index].Stage;
			if (!Shader || Shader.GetTarget() != Target || !Entry.MatchesVariant(Stages[Index].Variant)) return Rejected;
			if (Shader->SourceEntryPoint != Entry.Shader.EntryPoint || Shader->Frequency != Entry.Shader.Frequency) return Rejected;
			const auto Schema = Schemas.FindOrBuild(Expected[Index].Shader.ShaderType, Layout, Collections);
			if (!Schema || Entry.ParameterSchemaIdentity != (*Schema)->Identity
				|| Entry.ParameterSchemaIdentity == FXxHash128{} || !ProcessBindings(Entry, Shader, **Schema))
				return Rejected;
            for (const auto& Binding : Entry.Bindings)
            {
                if (Binding.OwnerName == "Material" && (Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::Sampler))
                { if (!std::ranges::contains(Required.ResourceIndices, Binding.ResourceIndex)) return Rejected; }
                if (Binding.OwnerName == "Material" && Binding.Name.starts_with("MaterialCollection") && !std::ranges::contains(Required.CollectionIDs,
                    Output.CollectionLayouts[Binding.ResourceIndex].CollectionId)) return Rejected;
                const auto HasScene = [&](EMaterialSceneTextureId Id, std::optional<EMaterialSceneTextureFilter> Filter = {}) {
                    return std::ranges::any_of(Required.SceneTextures, [&](const auto& Read) { return Read.InputId == Id && (!Filter || Read.Filter == *Filter); });
                };
                if ((Binding.Name == "PostProcessInput0" && !HasScene(EMaterialSceneTextureId::PostProcessInput0))
                    || (Binding.Name == "PostProcessInput2" && !HasScene(EMaterialSceneTextureId::PostProcessInput2))
                    || (Binding.Name == "PostProcessInput3" && !HasScene(EMaterialSceneTextureId::PostProcessInput3))
                    || (Binding.Name == "MaterialGBufferMaterial" && !UsesMaterial)
                    || (Binding.Name == "MaterialGBufferNormals" && !UsesNormals)
                    || (Binding.Name == "MaterialGBufferSurface" && !UsesSurface)
                    || (Binding.Name == "MaterialAmbientOcclusion" && !HasScene(EMaterialSceneTextureId::AmbientOcclusion))
                    || (Binding.Name == "MaterialSceneDepth" && !HasScene(EMaterialSceneTextureId::SceneDepth)
                        && !HasScene(EMaterialSceneTextureId::DeviceDepth))
                    || (Binding.Name == "MaterialScenePointSampler" && !std::ranges::any_of(Required.SceneTextures, [](const auto& Read) { return Read.Filter == EMaterialSceneTextureFilter::Point; }))
                    || (Binding.Name == "MaterialSceneLinearSampler" && !std::ranges::any_of(Required.SceneTextures, [](const auto& Read) { return Read.Filter == EMaterialSceneTextureFilter::Linear; }))) return Rejected;
            }
		}
		return {};
	}

#if DURIN_WITH_EDITOR
	auto FinalizeMaterialCompilationOutput(FMaterialTranslatedProgram& Output, std::span<FMaterialCompiledShader> Stages,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> bool
	{
		std::string Diagnostic;
		const auto& Selected = *Output.Selection;
		const auto Validation = CheckMaterialCompilationOutput<false>(Output, Output.UniformProgram->Layout, Output.ParameterSchemas, Output.Target, Stages, Selected.GetVariants(),
			[&](FMaterialShaderEntryRequest& Entry, const FShaderCode& Shader, const FMaterialParameterSchema& Schema) {
				auto Bindings = ValidateMaterialShaderBindings(Shader->Reflection, Schema, Entry.Shader.Frequency);
				if (!Bindings) {
					Diagnostic = std::format("{}: {}", Entry.Shader.ShaderType, Bindings.error());
					return false;
				}
				Entry.Bindings = std::move(*Bindings);
				Entry.ParameterMapIdentity = GetMaterialParameterMapIdentity(Entry, Shader);
				return true;
			});
		if (!Validation) {
			if (Diagnostic.empty()) Diagnostic = std::format("{} [index {}]", GetMaterialLayoutErrorText(Validation.Error), Validation.FieldIndex);
			Diagnostics.push_back({.Message = std::move(Diagnostic)});
			return false;
		}
		return true;
	}

#endif

	auto ValidateMaterialShaderMap(const FMaterialShaderMap& Map) -> FMaterialLayoutValidationResult
	{
		if (!Map.GetUniformProgram() || !Map.ShaderMapId.IsValid() || Map.PassContractVersion != MaterialPassContractVersion)
			return {.Error = EMaterialLayoutError::InvalidIdentity};
		FMaterialParameterSchemas Schemas;
		return CheckMaterialCompilationOutput<true>(Map.GetCompilationOutput(), Map.GetUniformExpressionSet().Layout, Schemas, Map.Target, Map.CompiledShaders, Map.RequiredEntries,
			[&](const FMaterialShaderEntryRequest& Entry, const FShaderCode& Shader, const FMaterialParameterSchema& Schema) {
				const auto Bindings = ValidateMaterialShaderBindings(Shader->Reflection, Schema, Entry.Shader.Frequency);
				return Bindings && *Bindings == Entry.Bindings
					&& Entry.ParameterMapIdentity == GetMaterialParameterMapIdentity(Entry, Shader);
			});
	}
}
