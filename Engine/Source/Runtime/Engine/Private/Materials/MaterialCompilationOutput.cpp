#include "VertexFactory.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "MaterialPreparedProgram.h"

namespace Durin
{
	auto GetMaterialShaderOutputLayout(const FMaterialShaderEntryDescriptor& D, const FMaterialStaticProperties& P) -> FMaterialRenderLayoutIdentity
	{
		const uint32 Tag = D.Frequency == EShaderFrequency::Vertex ? 0u : uint32(D.Entry) + 1
			+ (D.Entry == EMaterialShaderEntry::GBuffer && P.ShadingModel == EMaterialShadingModel::ClearCoat ? 0x100u : 0u);
		return {CurrentMaterialPassContractVersion, {0x4d415450, 0x4f555450, 1, Tag}};
	}
	auto GetMaterialCompilationProperties(const FMaterialStaticProperties& Properties, const FMaterialShaderEntrySet& Entries) -> std::set<EMaterialProperty>
	{
		std::set<EMaterialProperty> Demanded;
		for (const auto& Entry : Entries)
			for (const auto Property : FindMaterialShaderEntry(Entry)->GetRequiredProperties(Properties))
				Demanded.insert(Property);
		return Demanded;
	}

	static auto AccumulateMaterialContext(FMaterialProgramRequirements& Result, const MIR::FNode& Node) -> void
	{
		if (const auto* External = std::get_if<MIR::EExternal>(&Node.Instruction))
		{
			switch (*External)
			{
			case MIR::EExternal::Time: Result.bMaterialView = true; break;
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

	auto BuildMaterialProgramRequirements(const MIR::FModule& IR) -> FMaterialProgramRequirements
	{
		FMaterialProgramRequirements Result;
		Result.bMaterialView = Result.bViewport = IR.Domain == EMaterialDomain::PostProcess;
		for (const auto& Node : IR.Nodes) AccumulateMaterialContext(Result, Node);
		return Result;
	}


	auto AnalyzeMaterialEntries(const MIR::FModule& IR, const FMaterialStaticProperties& Properties,
		const FMaterialShaderEntrySet& Selected) -> FMaterialEntryAnalysis
	{
		FMaterialEntryAnalysis Analysis;
		for (uint32 Index = 0; Index < IR.Nodes.size(); ++Index)
		{
			const auto& Node = IR.Nodes[Index];
			if (MIR::Matches(Node.Instruction, MIR::FVertexInterpolator{}))
				Analysis.Interpolators.push_back(Index);
			if (const auto* Read = std::get_if<MIR::FCustomDataRead>(&Node.Instruction))
				for (uint32 Component = 0; Component <= static_cast<uint32>(Node.ResultType); ++Component)
					Analysis.CustomDataSlots[Read->Op == MIR::ECustomData::InstanceCustomData][(Read->Index + Component) / 4] = true;
		}

		// Vertex temporaries follow DAG postorder so unrelated pixel edits cannot
		// renumber them. Varying slots follow normalized module order across passes.
		std::vector<bool> Visited(IR.Nodes.size());
		const auto VisitVertex = [&](this auto&& Visit, uint32 Index) -> void {
			if (Visited[Index]) return;
			Visited[Index] = true;
			for (const auto Input : IR.Nodes[Index].Inputs) Visit(Input);
			Analysis.VertexNodes.push_back(Index);
		};
		const auto& Offset = IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset);
		if (Offset.bExpression) VisitVertex(Offset.ExpressionIndex);
		for (const auto Index : Analysis.Interpolators) VisitVertex(IR.Nodes[Index].Inputs[0]);

		const auto AnalyzePixel = [&](const FMaterialEntryAnalysis::FEntry* Entry) {
			std::fill(Visited.begin(), Visited.end(), false);
			FMaterialPixelClosure Closure;
			Closure.Context.bMaterialView = Closure.Context.bViewport = IR.Domain == EMaterialDomain::PostProcess;
			const auto VisitPixel = [&](this auto&& Visit, uint32 Index) -> void {
				if (Visited[Index]) return;
				Visited[Index] = true;
				const auto& Node = IR.Nodes[Index];
				Closure.Nodes.push_back(Index);
				AccumulateMaterialContext(Closure.Context, Node);
				if (!MIR::Matches(Node.Instruction, MIR::FVertexInterpolator{}))
					for (const auto Input : Node.Inputs) Visit(Input);
			};
			const auto VisitRoot = [&](const MIR::FModule::FAttributeRoot& Root) {
				if (Root.bExpression && Root.LegalStages == EMaterialEvaluationStage::Pixel)
					VisitPixel(Root.ExpressionIndex);
			};
			const auto Active = [&](const auto& Root) {
				return !Entry || std::ranges::contains(Entry->AttributeIDs, Root.AttributeID);
			};
			for (const auto& Root : IR.AttributeRoots) if (Active(Root)) VisitRoot(Root);
			for (const auto& Root : IR.CustomOutputRoots) if (Active(Root)) VisitRoot(Root);
			std::ranges::sort(Closure.Nodes);
			return Closure;
		};
		Analysis.AllPixel = AnalyzePixel(nullptr);
		for (const auto& Name : Selected)
		{
			const auto* Entry = FindMaterialShaderEntry(Name);
			auto& Contract = Analysis.Entries[Name];
			for (const auto Property : Entry->GetRequiredProperties(Properties))
				Contract.AttributeIDs.push_back(FMaterialAttributeDefinitionMap::GetID(Property));
			for (const auto& Family : GetMaterialCustomOutputs())
				if (Family.Entry == Entry->Entry)
					for (const auto& Slot : Family.Outputs) Contract.AttributeIDs.push_back(Slot.Id);
			if (Entry->Frequency != EShaderFrequency::Vertex)
			{
				Contract.Pixel = AnalyzePixel(&Contract);
				Analysis.bVertexSuppliesSceneInstanceId |= Contract.Pixel.Context.bMaterialPrimitive;
			}
		}
		return Analysis;
	}

	static auto BuildMaterialEntryRequirements(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment, FMaterialProgramIdentity Identity, const FMaterialShaderEntrySet& Selected, const FMaterialEntryAnalysis& Analysis)
		-> FMaterialCompilationOutput
	{
		FMaterialCompilationOutput Result;
		Result.Domain = IR.Domain; Result.bIncludeEditorPasses = Environment.bIncludeEditorPasses; Result.Quality = Environment.Quality; Result.FeatureLevel = Environment.FeatureLevel; Result.StaticProperties = CanonicalizeMaterialShaderProperties(Properties);
		Result.Layout = Layout; Result.ActiveParameters.assign(Parameters.begin(), Parameters.end());
		Result.Requirements = BuildMaterialProgramRequirements(IR);
		Result.CollectionLayouts.assign(Collections.begin(), Collections.end());
		for (auto& Collection : Result.CollectionLayouts) { Collection.AssetPath.clear(); Collection.DefaultPayload.clear(); }
		for (const auto& Entry : Selected)
		{
			const auto& Descriptor = *FindMaterialShaderEntry(Entry);
			const bool Vertex = Descriptor.Frequency == EShaderFrequency::Vertex;
			FMaterialShaderEntryRequest Request;
			Request.Shader = {.Material = {.RenderLayout = Layout.Identity, .ProgramIdentity = Identity, .BlendMode = Properties.BlendMode, .ShadingModel = Properties.ShadingModel, .OpacityMaskThreshold = CanonicalizeMaterialShaderProperties(Properties).OpacityMaskThreshold}, .ShaderType = std::string(Descriptor.ShaderType), .EntryPoint = std::string(Descriptor.Name), .Target = Environment.Target, .PermutationId = Descriptor.PermutationId, .Frequency = Descriptor.Frequency, .PassContractVersion = Environment.PassContractVersion, .OutputLayout = GetMaterialShaderOutputLayout(Descriptor, Properties)};
			if (Descriptor.VertexFactory) Request.Mesh = FMeshMaterialShaderPermutationIdentity{.Material = Request.Shader,
				.VertexFactoryType = std::string(Descriptor.VertexFactory()->GetName())};
			auto& Requirements = Request.Requirements;
			if (Descriptor.Entry == EMaterialShaderEntry::PostProcess) Requirements.SceneTextures.push_back({EMaterialSceneTextureId::PostProcessInput0, EMaterialSceneTextureFilter::Linear, true});
			const auto& Closure = Analysis.Entries.at(Entry);
			Requirements.AttributeIDs = Closure.AttributeIDs;
			const auto& Offset = IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset);
			Requirements.bUsesWPO = std::ranges::contains(Closure.AttributeIDs, Offset.AttributeID)
				&& (Offset.bExpression || Offset.Literal != FMaterialProgramLiteral{});
			Requirements.bUsesMask = std::ranges::contains(Closure.AttributeIDs, FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_OpacityMask));
			const auto& Nodes = Vertex ? Analysis.VertexNodes : Closure.Pixel.Nodes;
			Requirements.Context = Closure.Pixel.Context;
			if (Vertex)
				for (const auto Index : Analysis.Interpolators)
					Requirements.Interpolators.push_back(IR.Nodes[Index].GetSemantics());
			for (const auto Index : Nodes)
			{
				const auto& Node = IR.Nodes[Index];
				if (Vertex) AccumulateMaterialContext(Requirements.Context, Node);
				if (MIR::Matches(Node.GetInstruction(), MIR::ESceneTexture::SceneTexture) || MIR::Matches(Node.GetInstruction(), MIR::ESceneTexture::SceneDepth))
				{
					const auto Read = Node.GetSceneTextureRead();
					Requirements.SceneTextures.push_back({Read.SceneTextureId, Read.Filter, true});
				}
				if (!Vertex && MIR::Matches(Node.GetInstruction(), MIR::FVertexInterpolator{})) Requirements.Interpolators.push_back(Node.GetSemantics());
				if (MIR::Matches(Node.GetInstruction(), MIR::FCollectionParameter{}))
					Requirements.CollectionIDs.push_back(Node.GetCollectionParameter().CollectionId);
				if (!MIR::Matches(Node.GetInstruction(), MIR::EParameter::Parameter) && !MIR::Matches(Node.GetInstruction(), MIR::EParameter::TextureParameter)) continue;
				Requirements.ParameterIDs.push_back(Node.GetParameterId());
				for (const auto& Field : Layout.Fields)
					if (Field.ParameterId == Node.GetParameterId() && Field.Storage == EMaterialRenderFieldStorage::Resource)
						Requirements.ResourceIndices.push_back(uint16(Field.CompactIndex));
			}
			const auto Unique = [](auto& Values) { std::ranges::sort(Values); Values.erase(std::ranges::unique(Values).begin(), Values.end()); };
			std::ranges::sort(Requirements.SceneTextures, [](const auto& A, const auto& B) { return std::tie(A.InputId, A.Filter) < std::tie(B.InputId, B.Filter); });
			Requirements.SceneTextures.erase(std::ranges::unique(Requirements.SceneTextures).begin(), Requirements.SceneTextures.end());
			Unique(Requirements.AttributeIDs); Unique(Requirements.ParameterIDs); Unique(Requirements.ResourceIndices); Unique(Requirements.CollectionIDs);
			Result.Entries.push_back(std::move(Request));
		}
		std::ranges::sort(Result.Entries, [](const auto& A, const auto& B) { return MaterialShaderIdentityLess(A.Shader, B.Shader); });
		return Result;
	}

	auto BuildMaterialCompilationOutput(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment, FMaterialProgramIdentity Identity)
		-> FMaterialCompilationOutput
	{
		const auto Selected = SelectMaterialShaderEntries(Properties, Environment.bIncludeEditorPasses, IR.Domain, &Environment);
		return BuildMaterialCompilationOutput(IR, Layout, Parameters, Collections, Properties, Environment, Identity,
			Selected, AnalyzeMaterialEntries(IR, Properties, Selected));
	}
	auto BuildMaterialCompilationOutput(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment, FMaterialProgramIdentity Identity, const FMaterialShaderEntrySet& Selected, const FMaterialEntryAnalysis& Analysis)
		-> FMaterialCompilationOutput
	{
		auto Result = BuildMaterialEntryRequirements(IR, Layout, Parameters, Collections, Properties, Environment, Identity, Selected, Analysis);
		for (auto& Entry : Result.Entries)
			if (auto Schema = BuildMaterialParameterSchema(Entry.Shader.ShaderType, Layout, Collections))
				Entry.ParameterSchemaIdentity = Schema->Identity;
		return Result;
	}

	static auto CheckMaterialCompilationOutput(auto& Output,
		FMaterialProgramIdentity Identity, std::string_view Target, const auto& Stages, auto&& ProcessBindings, const FMaterialShaderEntrySet* Selected = nullptr)
		-> FMaterialLayoutValidationResult
	{
		const FMaterialLayoutValidationResult InvalidOutput{.Error = EMaterialLayoutError::InvalidReflection};
		if (Output.BindingSchemaVersion != MaterialBindingSchemaVersion || !IsSupportedMaterialQualityLevel(Output.Quality) || !IsSupportedMaterialFeatureLevel(Output.FeatureLevel)
			|| !ValidateMaterialConfiguration(Output.Domain, Output.StaticProperties)
			|| Output.StaticProperties != CanonicalizeMaterialShaderProperties(Output.StaticProperties)) return InvalidOutput;
		FMaterialCompilerEnvironment Environment; Environment.Target = Target; Environment.Quality = Output.Quality; Environment.FeatureLevel = Output.FeatureLevel;
		Environment.bIncludeEditorPasses = Output.bIncludeEditorPasses;
		MIR::FModule ExpectedIR; ExpectedIR.Domain = Output.Domain;
		const auto BuildExpected = [&](const FMaterialShaderEntrySet& Names) {
			return BuildMaterialEntryRequirements(ExpectedIR, Output.Layout, Output.ActiveParameters, Output.CollectionLayouts,
				Output.StaticProperties, Environment, Identity, Names, AnalyzeMaterialEntries(ExpectedIR, Output.StaticProperties, Names));
		};
		const auto Expected = Selected ? BuildExpected(*Selected) : BuildExpected(
			SelectMaterialShaderEntries(Output.StaticProperties, Environment.bIncludeEditorPasses, Output.Domain, &Environment));
		if (Output.Entries.size() > MaterialProgramMaxShaderEntries || Output.Entries.size() != Expected.Entries.size() || Stages.size() != Output.Entries.size()) return InvalidOutput;
		const auto Canonical = [](const auto& Values) {
			return std::ranges::is_sorted(Values) && std::adjacent_find(Values.begin(), Values.end()) == Values.end();
		};
		for (size_t Index = 0; Index < Output.Entries.size(); ++Index)
		{
			const FMaterialLayoutValidationResult Rejected{.Error = EMaterialLayoutError::InvalidReflection, .FieldIndex = static_cast<uint32>(Index)};
			auto& Entry = Output.Entries[Index]; const auto& Required = Entry.Requirements;
			if (Entry.Shader != Expected.Entries[Index].Shader || Entry.Mesh != Expected.Entries[Index].Mesh
				|| Required.AttributeIDs != Expected.Entries[Index].Requirements.AttributeIDs
				|| !Canonical(Required.ParameterIDs) || !Canonical(Required.ResourceIndices) || !Canonical(Required.CollectionIDs)
				|| (Output.Domain == EMaterialDomain::Surface && !Required.SceneTextures.empty()) || Required.Interpolators.size() > MaterialProgramMaxVertexInterpolators) return Rejected;
			if ((Required.bUsesWPO && Entry.Shader.Frequency != EShaderFrequency::Vertex)
				|| Required.bUsesMask != Expected.Entries[Index].Requirements.bUsesMask
				|| !std::ranges::all_of(Required.Interpolators, IsValidMaterialValueSemantics)) return Rejected;
			if (Output.Domain == EMaterialDomain::PostProcess && (!Required.Context.bMaterialView || !Required.Context.bViewport
				|| Required.Context.bMaterialPrimitive || Required.Context.bObjectTransforms || Required.Context.bBoundsCenter
				|| Required.Context.bTangentFrame || Required.Context.bVertexNormal || !Required.Interpolators.empty())) return Rejected;
			for (size_t S = 0; S < Required.SceneTextures.size(); ++S)
			{
				const auto& Read = Required.SceneTextures[S];
				if (!Read.bRequired || Read.InputId > EMaterialSceneTextureId::SceneDepth || Read.Filter > EMaterialSceneTextureFilter::Linear
					|| (Read.InputId == EMaterialSceneTextureId::SceneDepth && Read.Filter != EMaterialSceneTextureFilter::Point)
					|| (S && std::tie(Required.SceneTextures[S-1].InputId, Required.SceneTextures[S-1].Filter) >= std::tie(Read.InputId, Read.Filter))) return Rejected;
			}
			for (const auto Id : Required.ParameterIDs)
				if (std::ranges::find(Output.ActiveParameters, Id, &FMaterialCompilerParameterDeclaration::Id) == Output.ActiveParameters.end()) return Rejected;
			for (const auto Resource : Required.ResourceIndices)
				if (!std::ranges::any_of(Output.Layout.Fields, [&](const auto& F) {
					return F.Storage == EMaterialRenderFieldStorage::Resource && F.CompactIndex == Resource && std::ranges::contains(Required.ParameterIDs, F.ParameterId);
				})) return Rejected;
			for (const auto Id : Required.CollectionIDs)
				if (std::ranges::find(Output.CollectionLayouts, Id, &FMaterialParameterCollectionLayout::CollectionId) == Output.CollectionLayouts.end()) return Rejected;
			// Stage products occupy the same canonical full-key slots as their contracts.
			const auto* Shader = &Stages[Index];
			if constexpr (requires { Shader->ShaderType; })
				if (Shader->ShaderType != Entry.Shader.ShaderType) return Rejected;
			if (Shader->SourceEntryPoint != Entry.Shader.EntryPoint || Shader->Frequency != Entry.Shader.Frequency) return Rejected;
			const auto Schema = BuildMaterialParameterSchema(Expected.Entries[Index].Shader.ShaderType, Output.Layout, Output.CollectionLayouts);
			if (!Schema || Entry.ParameterSchemaIdentity != Schema->Identity
				|| Entry.ParameterSchemaIdentity == FXxHash128{} || !ProcessBindings(Entry, *Shader, *Schema))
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
                    || (Binding.Name == "MaterialSceneDepth" && !HasScene(EMaterialSceneTextureId::SceneDepth))
                    || (Binding.Name == "MaterialScenePointSampler" && !std::ranges::any_of(Required.SceneTextures, [](const auto& Read) { return Read.Filter == EMaterialSceneTextureFilter::Point; }))
                    || (Binding.Name == "MaterialSceneLinearSampler" && !std::ranges::any_of(Required.SceneTextures, [](const auto& Read) { return Read.Filter == EMaterialSceneTextureFilter::Linear; }))) return Rejected;
            }
		}
		return {};
	}

	auto FinalizeMaterialCompilationOutput(FMaterialCompilationOutput& Output, FMaterialProgramIdentity Identity,
		std::string_view Target, std::span<const FMaterialCompiledShader> Stages, std::vector<FMaterialProgramDiagnostic>& Diagnostics, const FMaterialShaderEntrySet* Selected) -> bool
	{
		std::string Diagnostic;
		const auto Validation = CheckMaterialCompilationOutput(Output, Identity, Target, Stages,
			[&](FMaterialShaderEntryRequest& Entry, const FShaderCode& Shader, const FShaderParameterSchema& Schema) {
				auto Bindings = ValidateMaterialShaderBindings(Shader.Reflection, Schema,
					Entry.Shader.Frequency, Output.Layout, Output.CollectionLayouts);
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

	static auto CheckPublishedMaterialCompilationOutput(const FMaterialCompilationOutput& Output, FMaterialProgramIdentity Identity,
		std::string_view Target, const auto& Stages) -> FMaterialLayoutValidationResult
	{
		return CheckMaterialCompilationOutput(Output, Identity, Target, Stages,
			[&](const FMaterialShaderEntryRequest& Entry, const FShaderCode& Shader, const FShaderParameterSchema& Schema) {
				const auto Bindings = ValidateMaterialShaderBindings(Shader.Reflection, Schema,
					Entry.Shader.Frequency, Output.Layout, Output.CollectionLayouts);
				return Bindings && *Bindings == Entry.Bindings
					&& Entry.ParameterMapIdentity == GetMaterialParameterMapIdentity(Entry, Shader);
			});
	}

	auto ValidateMaterialCompilationOutput(const FMaterialCompilationOutput& Output, FMaterialProgramIdentity Identity,
		std::string_view Target, std::span<const FShaderCode> Stages) -> FMaterialLayoutValidationResult
	{ return CheckPublishedMaterialCompilationOutput(Output, Identity, Target, Stages); }

	auto ValidateMaterialCompilationOutput(const FMaterialCompilationOutput& Output, FMaterialProgramIdentity Identity,
		std::string_view Target, std::span<const FMaterialCompiledShader> Stages) -> FMaterialLayoutValidationResult
	{ return CheckPublishedMaterialCompilationOutput(Output, Identity, Target, Stages); }

}
