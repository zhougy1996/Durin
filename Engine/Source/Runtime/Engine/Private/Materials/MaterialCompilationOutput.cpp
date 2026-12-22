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
		return {MaterialProgramFormatVersion, {0x4d415450, 0x4f555450, 1, Tag}};
	}
	static auto AccumulateMaterialContext(FMaterialProgramRequirements& Result, const MIR::FNode& Node) -> void
	{
		if (const auto* External = std::get_if<MIR::EExternal>(&Node.Instruction))
		{
			switch (*External)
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
		else if (const auto* Transform = Node.FindTransform())
		{
			if (Transform->Source == EMaterialCoordinateSpace::View
				|| Transform->Destination == EMaterialCoordinateSpace::View)
			{
				Result.bMaterialView = true;
				Result.bViewTransforms = true;
			}
			if (Transform->Source == EMaterialCoordinateSpace::Object
				|| Transform->Destination == EMaterialCoordinateSpace::Object)
			{
				Result.bMaterialPrimitive = true;
				Result.bObjectTransforms = true;
			}
			if (Transform->Source == EMaterialCoordinateSpace::Tangent
				|| Transform->Destination == EMaterialCoordinateSpace::Tangent)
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

	static auto CollectEntryResources(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		FLinkedMaterialEntry& Entry, bool bVertex) -> void
	{
		auto& Requirements = Entry.Requirements;
		for (const auto Index : Entry.Nodes)
		{
			const auto& Node = IR.Nodes[Index];
			if (bVertex) AccumulateMaterialContext(Requirements.Context, Node);
			if (const auto* Read = std::get_if<MIR::FSceneTextureRead>(&Node.Instruction))
				Requirements.SceneTextures.push_back({Read->SceneTextureId, Read->Filter, true});
			if (!bVertex && std::holds_alternative<MIR::FVertexInterpolator>(Node.Instruction))
				Requirements.Interpolators.push_back(Node.GetSemantics());
			if (const auto* Collection = std::get_if<MIR::FCollectionParameter>(&Node.Instruction))
				Requirements.CollectionIDs.push_back(Collection->CollectionId);
			if (!MIR::Matches(Node.Instruction, MIR::EParameter::Parameter)
				&& !MIR::Matches(Node.Instruction, MIR::EParameter::TextureParameter)) continue;
			const auto Id = Node.GetParameterId();
			Requirements.ParameterIDs.push_back(Id);
			for (const auto& Field : Layout.Fields)
				if (Field.ParameterId == Id && Field.Storage == EMaterialRenderFieldStorage::Resource)
					Requirements.ResourceIndices.push_back(uint16(Field.CompactIndex));
		}
		const auto Unique = [](auto& Values) {
			std::ranges::sort(Values);
			Values.erase(std::ranges::unique(Values).begin(), Values.end());
		};
		std::ranges::sort(Requirements.SceneTextures, [](const auto& A, const auto& B) {
			return std::tie(A.InputId, A.Filter) < std::tie(B.InputId, B.Filter);
		});
		Requirements.SceneTextures.erase(std::ranges::unique(Requirements.SceneTextures).begin(), Requirements.SceneTextures.end());
		Unique(Requirements.ParameterIDs);
		Unique(Requirements.ResourceIndices);
		Unique(Requirements.CollectionIDs);
	}

	auto LinkMaterialEvaluation(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		const FMaterialShaderMapLayout* Selection) -> FLinkedMaterialEvaluation
	{
		FLinkedMaterialEvaluation Evaluation;
		Evaluation.Domain = IR.Domain;
		Evaluation.ModuleRequirements.bMaterialView = Evaluation.ModuleRequirements.bViewport = IR.Domain == EMaterialDomain::PostProcess;
		for (uint32 Index = 0; Index < IR.Nodes.size(); ++Index)
		{
			const auto& Node = IR.Nodes[Index];
			AccumulateMaterialContext(Evaluation.ModuleRequirements, Node);
			if (std::holds_alternative<MIR::FVertexInterpolator>(Node.Instruction))
				Evaluation.Interpolators.push_back({Index, Node.Inputs[0], Node.GetSemantics()});
			if (const auto* Read = std::get_if<MIR::FCustomDataRead>(&Node.Instruction))
				for (uint32 Component = 0; Component <= static_cast<uint32>(Node.ResultType); ++Component)
					Evaluation.CustomDataSlots[Read->Op == MIR::ECustomData::InstanceCustomData][(Read->Index + Component) / 4] = true;
		}

		// Vertex order is independent of the normalized pixel numbering.
		std::vector<bool> Visited(IR.Nodes.size());
		const auto VisitVertex = [&](this auto&& Visit, uint32 Index) -> void {
			if (Visited[Index]) return;
			Visited[Index] = true;
			for (const auto Input : IR.Nodes[Index].Inputs) Visit(Input);
			Evaluation.VertexNodes.push_back(Index);
		};
		const auto& Offset = IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset);
		if (Offset.bExpression) VisitVertex(Offset.ExpressionIndex);
		for (const auto& Interpolator : Evaluation.Interpolators) VisitVertex(Interpolator.VertexValue);

		const auto LinkPixel = [&](FLinkedMaterialEntry& Entry) {
			std::fill(Visited.begin(), Visited.end(), false);
			auto& Context = Entry.Requirements.Context;
			Context.bMaterialView = Context.bViewport = IR.Domain == EMaterialDomain::PostProcess;
			const auto VisitPixel = [&](this auto&& Visit, uint32 Index) -> void {
				if (Visited[Index]) return;
				Visited[Index] = true;
				const auto& Node = IR.Nodes[Index];
				Entry.Nodes.push_back(Index);
				AccumulateMaterialContext(Context, Node);
				if (!std::holds_alternative<MIR::FVertexInterpolator>(Node.Instruction))
					for (const auto Input : Node.Inputs) Visit(Input);
			};
			for (const auto* Roots : {&Entry.AttributeRoots, &Entry.CustomOutputRoots})
				for (const auto& Root : *Roots)
					if (Root.bExpression && Root.LegalStages == EMaterialEvaluationStage::Pixel)
						VisitPixel(Root.ExpressionIndex);
			std::ranges::sort(Entry.Nodes);
		};

		if (!Selection)
		{
			Evaluation.WholePixel.AttributeRoots = IR.AttributeRoots;
			Evaluation.WholePixel.CustomOutputRoots = IR.CustomOutputRoots;
			LinkPixel(Evaluation.WholePixel);
			return Evaluation;
		}
		const auto Mask = FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_OpacityMask);
		for (const auto& [Name, Selected] : Selection->Entries)
		{
			const auto& Descriptor = *Selected.Descriptor;
			const bool bVertex = Descriptor.Frequency == EShaderFrequency::Vertex;
			auto& Entry = Evaluation.Entries[Name];
			auto& Requirements = Entry.Requirements;
			Requirements.AttributeIDs = Selected.Roots.GetRequiredIDs();
			const auto Demands = [&](FGuid Id) { return std::ranges::contains(Selected.Roots.Attributes, Id); };
			Requirements.bUsesMask = Demands(Mask);
			Requirements.bUsesWPO = Demands(Offset.AttributeID) && (Offset.bExpression || Offset.Literal != FMaterialProgramLiteral{});
			Entry.AttributeRoots = IR.AttributeRoots;
			for (auto& Root : Entry.AttributeRoots)
			{
				// Vertex source also uses authored pixel specular to define a shared macro.
				if (Demands(Root.AttributeID) || (bVertex && Root.LegalStages == EMaterialEvaluationStage::Pixel)) continue;
				Root.bExpression = false;
				Root.Literal = FMaterialAttributeDefinitionMap::Find(Root.AttributeID)->DefaultValue;
			}
			for (const auto& Root : IR.CustomOutputRoots)
				if (std::ranges::contains(Selected.Roots.CustomOutputs, Root.AttributeID))
					Entry.CustomOutputRoots.push_back(Root);
			if (bVertex)
			{
				Entry.Nodes = Evaluation.VertexNodes;
				for (const auto& Interpolator : Evaluation.Interpolators)
					Requirements.Interpolators.push_back(Interpolator.Semantics);
			}
			else
			{
				LinkPixel(Entry);
				Evaluation.bVertexSuppliesSceneInstanceId |= Requirements.Context.bMaterialPrimitive;
			}
			if (Descriptor.Entry == EMaterialShaderEntry::PostProcess)
				Requirements.SceneTextures.push_back({EMaterialSceneTextureId::PostProcessInput0,
					Demands(FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Opacity))
						? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear, true});
			CollectEntryResources(IR, Layout, Entry, bVertex);
		}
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
			if (auto Schema = BuildMaterialParameterSchema(Name.ShaderType, Layout, Collections))
				Entry.ParameterSchemaIdentity = Schema->Identity;
			Result.Entries.push_back(std::move(Entry));
		}
		std::ranges::sort(Result.Entries, [](const auto& A, const auto& B) { return MaterialShaderIdentityLess(A.Shader, B.Shader); });
		return Result;
	}

	static auto CheckMaterialCompilationOutput(auto& Output,
		const FShaderTargetIdentity& Target, const auto& Stages, auto&& ProcessBindings, const FMaterialShaderMapLayout* Selected = nullptr)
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
		FMaterialShaderEntrySet External;
		if (!Selected) External = SelectMaterialShaderEntries(Output.StaticProperties, Environment.bIncludeEditorPasses, Output.Domain, &Environment);
		const auto& Names = Selected ? Selected->GetVariants() : External;
		if (Output.Entries.size() > MaterialProgramMaxShaderEntries || Output.Entries.size() != Names.size()
			|| Stages.size() != Output.Entries.size()) return InvalidOutput;
		std::vector<FMaterialShaderEntryRequest> Expected;
		for (const auto& Name : Names)
		{
			const auto* Resolved = Selected ? &Selected->Entries.at(Name) : nullptr;
			const auto& Descriptor = Resolved ? *Resolved->Descriptor : *FindMaterialShaderEntry(Name.ShaderType);
			auto Entry = DescribeMaterialEntry(Name, Descriptor, Output.StaticProperties, Environment);
			Entry.Requirements.AttributeIDs = Resolved ? Resolved->Roots.GetRequiredIDs()
				: ResolveMaterialEntryRoots(Descriptor, Output.StaticProperties).GetRequiredIDs();
			Entry.Requirements.bUsesMask = std::ranges::binary_search(Entry.Requirements.AttributeIDs,
				FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_OpacityMask));
			Expected.push_back(std::move(Entry));
		}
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
			const auto* Shader = &Stages[Index];
			if (Shader->Target != Target) return Rejected;
			if constexpr (requires { Shader->Variant; })
				if (!Entry.MatchesVariant(Shader->Variant)) return Rejected;
			if (Shader->SourceEntryPoint != Entry.Shader.EntryPoint || Shader->Frequency != Entry.Shader.Frequency) return Rejected;
			const auto Schema = BuildMaterialParameterSchema(Expected[Index].Shader.ShaderType, Output.UniformExpressionSet.Layout, Output.UniformExpressionSet.CollectionLayouts);
			if (!Schema || Entry.ParameterSchemaIdentity != Schema->Identity
				|| Entry.ParameterSchemaIdentity == FXxHash128{} || !ProcessBindings(Entry, *Shader, *Schema))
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
		const FShaderTargetIdentity& Target, std::span<const FMaterialCompiledShader> Stages, std::vector<FMaterialProgramDiagnostic>& Diagnostics, const FMaterialShaderMapLayout* Selected) -> bool
	{
		std::string Diagnostic;
		const auto Validation = CheckMaterialCompilationOutput(Output, Target, Stages,
			[&](FMaterialShaderEntryRequest& Entry, const FShaderCode& Shader, const FShaderParameterSchema& Schema) {
				auto Bindings = ValidateMaterialShaderBindings(Shader.Reflection, Schema,
					Entry.Shader.Frequency, Output.UniformExpressionSet.Layout, Output.UniformExpressionSet.CollectionLayouts);
				if (!Bindings) {
					Diagnostic = std::format("{}: {}", Entry.Shader.ShaderType, Bindings.error());
					return false;
				}
				Entry.Bindings = std::move(*Bindings);
				Entry.ParameterMapIdentity = GetMaterialParameterMapIdentity(Entry, Shader);
				return true;
			}, Selected);
		if (!Validation) {
			if (Diagnostic.empty()) Diagnostic = std::format("{} [index {}]", GetMaterialLayoutErrorText(Validation.Error), Validation.FieldIndex);
			Diagnostics.push_back({.Message = std::move(Diagnostic)});
			return false;
		}
		return true;
	}

	static auto CheckPublishedMaterialCompilationOutput(const FMaterialCompilationOutput& Output,
		const FShaderTargetIdentity& Target, const auto& Stages) -> FMaterialLayoutValidationResult
	{
		return CheckMaterialCompilationOutput(Output, Target, Stages,
			[&](const FMaterialShaderEntryRequest& Entry, const FShaderCode& Shader, const FShaderParameterSchema& Schema) {
				const auto Bindings = ValidateMaterialShaderBindings(Shader.Reflection, Schema,
					Entry.Shader.Frequency, Output.UniformExpressionSet.Layout, Output.UniformExpressionSet.CollectionLayouts);
				return Bindings && *Bindings == Entry.Bindings
					&& Entry.ParameterMapIdentity == GetMaterialParameterMapIdentity(Entry, Shader);
			});
	}

	auto ValidateMaterialCompilationOutput(const FMaterialCompilationOutput& Output,
		const FShaderTargetIdentity& Target, std::span<const FShaderCode> Stages) -> FMaterialLayoutValidationResult
	{ return CheckPublishedMaterialCompilationOutput(Output, Target, Stages); }

	auto ValidateMaterialCompilationOutput(const FMaterialCompilationOutput& Output,
		const FShaderTargetIdentity& Target, std::span<const FMaterialCompiledShader> Stages) -> FMaterialLayoutValidationResult
	{ return CheckPublishedMaterialCompilationOutput(Output, Target, Stages); }

}
