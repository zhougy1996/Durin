#include "MaterialIRBuilder.h"
#include "VertexFactory.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "MaterialTranslatedProgram.h"

namespace Durin
{
	auto GetMaterialShaderOutputLayout(const FMaterialShaderEntryDescriptor& D, const FMaterialStaticProperties& P) -> FMaterialRenderLayoutIdentity
	{
		const uint32 Tag = D.Frequency == EShaderFrequency::Vertex ? 0u : uint32(D.Entry) + 1
			+ (D.Entry == EMaterialShaderEntry::GBuffer && P.ShadingModel == EMaterialShadingModel::ClearCoat ? 0x100u : 0u);
		return {MaterialPassContractVersion, {0x4d415450, 0x4f555450, 1, Tag}};
	}
	static auto AccumulateMaterialContext(FMaterialProgramRequirements& Result, const MIR::FValue& Node) -> void
	{
		if (const auto* External = Node.As<MIR::FExternal>())
		{
			switch (External->Op)
			{
			case MIR::EExternal::Time:
			case MIR::EExternal::ViewOriginHigh:
			case MIR::EExternal::ViewOriginLow:
				Result.bMaterialView = true;
				break;
			case MIR::EExternal::CameraPosition:
			case MIR::EExternal::CameraVector:
				Result.bMaterialView = true;
				Result.bCameraPosition = true;
				break;
			case MIR::EExternal::ScreenPosition:
			case MIR::EExternal::ViewSize:
				Result.bMaterialView = true;
				Result.bViewport = true;
				break;
			case MIR::EExternal::ObjectPosition:
				Result.bMaterialPrimitive = true;
				Result.bBoundsCenter = true;
				break;
			case MIR::EExternal::VertexNormal: Result.bVertexNormal = true; break;
			default: break;
			}
		}
		else if (const auto* Transform = Node.As<MIR::FTransform>())
		{
			if (Transform->Spaces.Source == EMaterialCoordinateSpace::View
				|| Transform->Spaces.Destination == EMaterialCoordinateSpace::View)
			{
				Result.bMaterialView = true;
				Result.bViewTransforms = true;
			}
			if (Transform->Spaces.Source == EMaterialCoordinateSpace::Object
				|| Transform->Spaces.Destination == EMaterialCoordinateSpace::Object)
			{
				Result.bMaterialPrimitive = true;
				Result.bObjectTransforms = true;
			}
			if (Transform->Spaces.Source == EMaterialCoordinateSpace::Tangent
				|| Transform->Spaces.Destination == EMaterialCoordinateSpace::Tangent)
			{
				Result.bTangentFrame = true;
			}
		}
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

	static auto CollectEntryUse(FMaterialEntryRequirements& Requirements, const MIR::FValue& Node) -> void
	{
		AccumulateMaterialContext(Requirements.Context, Node);
		if (const auto* Read = Node.As<MIR::FSceneTextureRead>())
			Requirements.SceneTextures.push_back({Read->SceneTextureId, Read->Filter, true});
		if (const auto* Collection = Node.As<MIR::FCollectionParameter>())
			Requirements.CollectionIDs.push_back(Collection->CollectionId);
		if (const auto* Parameter = Node.As<MIR::FParameter>())
			Requirements.ParameterIDs.push_back(Parameter->GetId());
		if (Node.As<MIR::FVertexInterpolator>())
			Requirements.Interpolators.push_back(Node.GetSemantics());
	}

	static auto FinalizeResources(FMaterialEntryRequirements& Requirements, const FMaterialRenderLayout& Layout) -> void
	{
		const auto Unique = [](auto& Values) {
			std::ranges::sort(Values);
			Values.erase(std::ranges::unique(Values).begin(), Values.end());
		};
		std::ranges::sort(Requirements.SceneTextures, [](const auto& A, const auto& B) {
			return std::tie(A.InputId, A.Filter) < std::tie(B.InputId, B.Filter);
		});
		Requirements.SceneTextures.erase(std::ranges::unique(Requirements.SceneTextures).begin(), Requirements.SceneTextures.end());
		Unique(Requirements.ParameterIDs);
		Unique(Requirements.CollectionIDs);
		for (const auto& Field : Layout.Fields)
			if (Field.Storage == EMaterialRenderFieldStorage::Resource && std::ranges::binary_search(Requirements.ParameterIDs, Field.ParameterId))
				Requirements.ResourceIndices.push_back(uint16(Field.CompactIndex));
		Unique(Requirements.ResourceIndices);
	}

	static auto SelectRoots(const MIR::FModule& IR, const FMaterialShaderMapLayout& Selection, FLinkedMaterialEntry& Whole) -> void
	{
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
			if (Selection.GraphRoots.Attributes.contains(Definition.AttributeID))
				Whole.AttributeRoots.push_back(IR.GetAttribute(Definition.Property));
		for (const auto& Family : GetMaterialCustomOutputs())
			for (const auto& Slot : Family.Outputs)
			{
				const auto& Sources = IR.GetCustomOutputRoots();
				const auto Source = std::ranges::find(Sources, Slot.Id, &MIR::FModule::FAttributeRoot::AttributeID);
				if (!std::ranges::any_of(Selection.Entries, [&](const auto& Pair) {
					return std::ranges::contains(Pair.second.Roots.CustomOutputs, Slot.Id);
				})) continue;
				if (Source != Sources.end()) Whole.CustomOutputRoots.push_back(*Source);
				else Whole.CustomOutputRoots.push_back({.AttributeID = Slot.Id, .Type = Slot.Semantics.Type,
					.LegalStages = Slot.Semantics.Stages, .Literal = Slot.DefaultValue});
			}
	}

	auto AnalyzeMaterialEvaluation(const MIR::FModule& IR, const FMaterialShaderMapLayout& Selection)
		-> std::expected<FLinkedMaterialEvaluation, std::string>
	{
		using Stage = EMaterialEvaluationStage;
		FLinkedMaterialEvaluation Evaluation;
		Evaluation.Domain = IR.GetDomain();
		const bool PostProcess = IR.GetDomain() == EMaterialDomain::PostProcess;
		auto& Context = Evaluation.ModuleRequirements;
		Context.bMaterialView = Context.bViewport = PostProcess;
		auto& Whole = Evaluation.WholePixel;
		SelectRoots(IR, Selection, Whole);
		const auto& Values = IR.GetValues();
		std::vector<uint8> Live(Values.size());
		std::vector<bool> Visited(Values.size());
		std::string Error;

		// Pixel closures allocate shared crossings before vertex entries consume them.
		const auto Walk = [&](FLinkedMaterialEntry& Entry, Stage Use) {
			std::fill(Visited.begin(), Visited.end(), false);
			const bool Vertex = Use == Stage::Vertex;
			const uint8 Bit = Vertex ? 1 : 2;
			auto& Requirements = Entry.Requirements;
			Requirements.Context.bMaterialView = Requirements.Context.bViewport = PostProcess;
			const auto Visit = [&](this auto&& Self, uint32 Index) -> void {
				if (Visited[Index] || !Error.empty()) return;
				Visited[Index] = true;
				const auto& Node = Values[Index];
				if (!MaterialStagesContain(Node.LegalStages, Use))
				{
					Error = "Material value is unavailable in the requested shader stage.";
					return;
				}
				const bool Crossing = Node.As<MIR::FVertexInterpolator>() != nullptr;
				if (!Crossing)
					for (const auto Input : Node.GetUses()) Self(Input);
				if (!Error.empty()) return;
				Entry.Nodes.push_back(Index);
				CollectEntryUse(Requirements, Node);
				if (Live[Index] & Bit) return;
				if (!Live[Index])
				{
					Evaluation.LiveNodes.push_back(Index);
					AccumulateMaterialContext(Context, Node);
					if (!PostProcess && Node.As<MIR::FSceneTextureRead>())
						Error = "Scene textures require the PostProcess domain.";
					const auto* External = Node.As<MIR::FExternal>();
					if (PostProcess && (Context.bMaterialPrimitive || Context.bVertexNormal || Context.bTangentFrame
						|| Crossing || Node.As<MIR::FCustomDataRead>() || (External &&
							(External->Op == MIR::EExternal::CameraVector || External->Op == MIR::EExternal::WorldPosition
								|| External->Op == MIR::EExternal::UVChannel))))
						Error = "PostProcess evaluation cannot require mesh or primitive context.";
					if (const auto* Read = Node.As<MIR::FCustomDataRead>())
						for (uint32 Component = 0; Component <= static_cast<uint32>(Node.ResultType); ++Component)
							Evaluation.CustomDataSlots[Read->Op == MIR::ECustomData::InstanceCustomData][(Read->Index + Component) / 4] = true;
				}
				Live[Index] |= Bit;
				if (Vertex) Evaluation.VertexNodes.push_back(Index);
				else
				{
					Whole.Nodes.push_back(Index);
					if (Crossing)
					{
						if (Evaluation.Interpolators.size() == MaterialProgramMaxVertexInterpolators)
							Error = "Material exceeds the vertex interpolator bound.";
						else Evaluation.Interpolators.push_back({Index, Node.GetUses().front(), Node.GetSemantics()});
					}
				}
			};
			for (const auto* Group : {&Entry.AttributeRoots, &Entry.CustomOutputRoots})
				for (const auto& Root : *Group)
				{
					if (Root.LegalStages != Use)
					{
						Error = "Material output is unavailable in the requested shader stage.";
						continue;
					}
					if (Root.bExpression) Visit(Root.ExpressionIndex);
				}
			if (Vertex)
				for (const auto& Interpolator : Evaluation.Interpolators)
				{
					Requirements.Interpolators.push_back(Interpolator.Semantics);
					Visit(Interpolator.VertexValue);
				}
			else Evaluation.bVertexSuppliesSceneInstanceId |= Requirements.Context.bMaterialPrimitive;
		};

		for (const auto Use : {Stage::Pixel, Stage::Vertex})
		{
			for (const auto& [Name, Selected] : Selection.Entries)
			{
				const auto& Descriptor = *Selected.Descriptor;
				if ((Use == Stage::Vertex) != (Descriptor.Frequency == EShaderFrequency::Vertex)) continue;
				auto& Entry = Evaluation.Entries[Name];
				auto& Requirements = Entry.Requirements;
				Requirements.AttributeIDs = Selected.Roots.GetRequiredIDs();
				const auto Demands = [&](FGuid Id) { return std::ranges::binary_search(Requirements.AttributeIDs, Id); };
				for (const auto& Root : Whole.AttributeRoots)
					if (Demands(Root.AttributeID)) Entry.AttributeRoots.push_back(Root);
				for (const auto& Root : Whole.CustomOutputRoots)
					if (Demands(Root.AttributeID)) Entry.CustomOutputRoots.push_back(Root);
				const auto& Offset = IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset);
				Requirements.bUsesMask = Demands(FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_OpacityMask));
				Requirements.bUsesWPO = Demands(Offset.AttributeID) && (Offset.bExpression || Offset.Literal != FMaterialProgramLiteral{});
				if (Descriptor.Entry == EMaterialShaderEntry::PostProcess)
					Requirements.SceneTextures.push_back({EMaterialSceneTextureId::PostProcessInput0,
						Demands(FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Opacity))
							? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear, true});
				Walk(Entry, Use);
				if (!Error.empty()) return std::unexpected(Error);
			}
		}
		if (!Evaluation.Interpolators.empty() && Evaluation.VertexNodes.empty())
			return std::unexpected("Material interpolators require a vertex entry.");
		return Evaluation;
	}

	static auto DescribeMaterialEntry(const FMaterialShaderVariant& Variant, const FMaterialShaderEntryDescriptor& Descriptor,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment) -> FMaterialShaderEntryRequest
	{
		FMaterialShaderEntryRequest Request;
		Request.Shader = {
			.ShaderType = std::string(Descriptor.ShaderType), .EntryPoint = std::string(Descriptor.Name),
			.Target = Environment.Target, .PermutationId = Variant.PermutationId, .Frequency = Descriptor.Frequency,
			.PassContractVersion = Environment.PassContractVersion, .OutputLayout = GetMaterialShaderOutputLayout(Descriptor, Properties)};
		if (!Variant.VertexFactoryType.empty())
			Request.Mesh = FMaterialMeshPermutation{.VertexFactoryType = Variant.VertexFactoryType};
		return Request;
	}

	auto BuildMaterialCompilationOutput(const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment,
		const FLinkedMaterialEvaluation& Evaluation, const FMaterialShaderMapLayout& Shaders) -> FMaterialCompilationOutput
	{
		FMaterialCompilationOutput Result;
		Result.Domain = Evaluation.Domain;
		Result.bIncludeEditorPasses = Environment.bIncludeEditorPasses;
		Result.Quality = Environment.Quality;
		Result.FeatureLevel = Environment.FeatureLevel;
		Result.StaticProperties = CanonicalizeMaterialShaderProperties(Properties);
		Result.UniformExpressionSet.Layout = Layout;
		Result.UniformExpressionSet.ActiveParameters.assign(Parameters.begin(), Parameters.end());
		Result.Requirements = Evaluation.ModuleRequirements;
		auto& Schemas = Result.UniformExpressionSet.CollectionLayouts;
		Schemas.reserve(Collections.size());
		for (const auto& Collection : Collections)
			Schemas.push_back({.CollectionId = Collection.CollectionId, .UniformLayout = Collection.UniformLayout,
				.SchemaVersion = Collection.SchemaVersion});
		for (const auto& [Name, Plan] : Evaluation.Entries)
		{
			auto Entry = DescribeMaterialEntry(Name, *Shaders.Entries.at(Name).Descriptor, Properties, Environment);
			Entry.Requirements = Plan.Requirements;
			FinalizeResources(Entry.Requirements, Layout);
			if (auto Schema = BuildMaterialParameterSchema(Name.ShaderType, Layout, Collections))
				Entry.ParameterSchemaIdentity = Schema->Identity;
			Result.Entries.push_back(std::move(Entry));
		}
		std::ranges::sort(Result.Entries, [](const auto& A, const auto& B) { return MaterialShaderIdentityLess(A.Shader, B.Shader); });
		return Result;
	}

	static auto CheckMaterialCompilationOutput(auto& Output,
		const FShaderTargetIdentity& Target, const auto& Stages, const FMaterialShaderEntrySet& RequiredEntries, auto&& ProcessBindings, const FMaterialShaderMapLayout* Selected = nullptr)
		-> FMaterialLayoutValidationResult
	{
		const FMaterialLayoutValidationResult InvalidOutput{.Error = EMaterialLayoutError::InvalidReflection};
		if (GetMaterialTargetLabel(Target).empty() || Output.BindingSchemaVersion != MaterialBindingSchemaVersion || !IsSupportedMaterialQualityLevel(Output.Quality) || !IsSupportedMaterialFeatureLevel(Output.FeatureLevel)
			|| !ValidateMaterialConfiguration(Output.Domain, Output.StaticProperties)
			|| Output.StaticProperties != CanonicalizeMaterialShaderProperties(Output.StaticProperties)) return InvalidOutput;
		const auto& Collections = Output.UniformExpressionSet.CollectionLayouts;
		if (Collections.size() > MaterialParameterCollectionMaxPerMaterial)
			return {.Error = EMaterialLayoutError::ResourceLimit};
		FGuid Previous;
		for (const auto& Collection : Collections)
		{
			if (!Collection.CollectionId.IsValid() || (Previous.IsValid() && !(Previous < Collection.CollectionId))
				|| Collection.SchemaVersion != CurrentMaterialParameterCollectionSchemaVersion
				|| !ValidateCompiledMaterialLayout(Collection.UniformLayout))
				return {.Error = EMaterialLayoutError::InvalidField};
			Previous = Collection.CollectionId;
		}
		FMaterialCompilerEnvironment Environment; Environment.Target = Target; Environment.Quality = Output.Quality; Environment.FeatureLevel = Output.FeatureLevel;
		Environment.bIncludeEditorPasses = Output.bIncludeEditorPasses;
		if (!Selected && SelectMaterialShaderEntries(Output.StaticProperties, Environment.bIncludeEditorPasses, Output.Domain, &Environment) != RequiredEntries)
			return InvalidOutput;
		if (RequiredEntries.empty() || Output.Entries.size() > MaterialProgramMaxShaderEntries
			|| Output.Entries.size() != RequiredEntries.size() || Stages.size() != Output.Entries.size()) return InvalidOutput;
		bool HasVertex = false, HasFragment = false;
		std::vector<FMaterialShaderEntryRequest> Expected;
		for (const auto& Name : RequiredEntries)
		{
			const auto* Resolved = Selected ? &Selected->Entries.at(Name) : nullptr;
			const auto& Descriptor = Resolved ? *Resolved->Descriptor : *FindMaterialShaderEntry(Name.ShaderType);
			HasVertex |= Descriptor.Frequency == EShaderFrequency::Vertex;
			HasFragment |= Descriptor.Frequency == EShaderFrequency::Fragment;
			auto Entry = DescribeMaterialEntry(Name, Descriptor, Output.StaticProperties, Environment);
			Entry.Requirements.AttributeIDs = Resolved ? Resolved->Roots.GetRequiredIDs()
				: ResolveMaterialEntryRoots(Descriptor, Output.StaticProperties).GetRequiredIDs();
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
				|| !Canonical(Required.ParameterIDs) || !Canonical(Required.ResourceIndices) || !Canonical(Required.CollectionIDs)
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
			for (const auto Id : Required.ParameterIDs)
				if (std::ranges::find(Output.UniformExpressionSet.ActiveParameters, Id, &FMaterialCompilerParameterDeclaration::Id) == Output.UniformExpressionSet.ActiveParameters.end()) return Rejected;
			for (const auto Resource : Required.ResourceIndices)
				if (!std::ranges::any_of(Output.UniformExpressionSet.Layout.Fields, [&](const auto& F) {
					return F.Storage == EMaterialRenderFieldStorage::Resource && F.CompactIndex == Resource && std::ranges::contains(Required.ParameterIDs, F.ParameterId);
				})) return Rejected;
			for (const auto Id : Required.CollectionIDs)
				if (std::ranges::find(Output.UniformExpressionSet.CollectionLayouts, Id, &FMaterialParameterCollectionLayout::CollectionId) == Output.UniformExpressionSet.CollectionLayouts.end()) return Rejected;
			// Stage products occupy the same canonical full-key slots as their contracts.
			const auto& Shader = Stages[Index].Stage;
			if (!Shader || Shader.GetTarget() != Target || !Entry.MatchesVariant(Stages[Index].Variant)) return Rejected;
			if (Shader->SourceEntryPoint != Entry.Shader.EntryPoint || Shader->Frequency != Entry.Shader.Frequency) return Rejected;
			const auto Schema = BuildMaterialParameterSchema(Expected[Index].Shader.ShaderType, Output.UniformExpressionSet.Layout, Output.UniformExpressionSet.CollectionLayouts);
			if (!Schema || Entry.ParameterSchemaIdentity != Schema->Identity
				|| Entry.ParameterSchemaIdentity == FXxHash128{} || !ProcessBindings(Entry, Shader, *Schema))
				return Rejected;
            for (const auto& Binding : Entry.Bindings)
            {
                if (Binding.OwnerName == "Material" && (Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::Sampler))
                { if (!std::ranges::contains(Required.ResourceIndices, Binding.ResourceIndex)) return Rejected; }
                if (Binding.OwnerName == "Material" && Binding.Name.starts_with("MaterialCollection") && !std::ranges::contains(Required.CollectionIDs,
                    Output.UniformExpressionSet.CollectionLayouts[Binding.ResourceIndex].CollectionId)) return Rejected;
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

	auto FinalizeMaterialCompilationOutput(FMaterialCompilationOutput& Output,
		const FShaderTargetIdentity& Target, std::span<FMaterialCompiledShader> Stages, std::vector<FMaterialProgramDiagnostic>& Diagnostics, const FMaterialShaderMapLayout& Selected) -> bool
	{
		std::string Diagnostic;
		const auto Validation = CheckMaterialCompilationOutput(Output, Target, Stages, Selected.GetVariants(),
			[&](FMaterialShaderEntryRequest& Entry, const FShaderCode& Shader, const FShaderParameterSchema& Schema) {
				auto Bindings = ValidateMaterialShaderBindings(Shader->Reflection, Schema, Entry.Shader.Frequency);
				if (!Bindings) {
					Diagnostic = std::format("{}: {}", Entry.Shader.ShaderType, Bindings.error());
					return false;
				}
				Entry.Bindings = std::move(*Bindings);
				Entry.ParameterMapIdentity = GetMaterialParameterMapIdentity(Entry, Shader);
				return true;
			}, &Selected);
		if (!Validation) {
			if (Diagnostic.empty()) Diagnostic = std::format("{} [index {}]", GetMaterialLayoutErrorText(Validation.Error), Validation.FieldIndex);
			Diagnostics.push_back({.Message = std::move(Diagnostic)});
			return false;
		}
		return true;
	}

	auto ValidateMaterialShaderMap(const FMaterialShaderMap& Map) -> FMaterialLayoutValidationResult
	{
		if (!Map.ShaderMapId.IsValid() || Map.PassContractVersion != MaterialPassContractVersion)
			return {.Error = EMaterialLayoutError::InvalidIdentity};
		const auto Expected = CompileMaterialLayout(Map.GetUniformExpressionSet().ActiveParameters);
		if (!Expected) return Expected.Validation;
		if (Expected.Layout != Map.GetUniformExpressionSet().Layout) return {.Error = EMaterialLayoutError::InvalidField};
		return CheckMaterialCompilationOutput(Map.GetCompilationOutput(), Map.Target, Map.CompiledShaders, Map.RequiredEntries,
			[&](const FMaterialShaderEntryRequest& Entry, const FShaderCode& Shader, const FShaderParameterSchema& Schema) {
				const auto Bindings = ValidateMaterialShaderBindings(Shader->Reflection, Schema, Entry.Shader.Frequency);
				return Bindings && *Bindings == Entry.Bindings
					&& Entry.ParameterMapIdentity == GetMaterialParameterMapIdentity(Entry, Shader);
			});
	}


}
