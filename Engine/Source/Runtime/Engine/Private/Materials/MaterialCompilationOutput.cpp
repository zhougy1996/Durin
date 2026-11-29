#include "VertexFactory.h"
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

	static auto BuildMaterialEntryRequirements(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment, FMaterialProgramIdentity Identity, const FMaterialShaderEntrySet& Selected)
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
			std::vector<bool> Visited(IR.Nodes.size());
			std::function<void(uint32)> Visit = [&](uint32 Index) {
				if (Visited[Index]) return;
				Visited[Index] = true;
				if (!Vertex && MIR::Matches(IR.Nodes[Index].GetInstruction(), MIR::FVertexInterpolator{})) return;
				for (const auto Input : IR.Nodes[Index].Inputs) Visit(Input);
			};
			for (const auto Property : Descriptor.GetRequiredProperties(Properties))
			{
				const auto& Root = IR.GetAttribute(Property);
				Requirements.AttributeIDs.push_back(Root.AttributeID);
				if (Root.bExpression) Visit(Root.ExpressionIndex);
				if (Property == EMaterialProperty::MP_WorldPositionOffset)
					Requirements.bUsesWPO = Root.bExpression || Root.Literal != FMaterialProgramLiteral{};
				if (Property == EMaterialProperty::MP_OpacityMask) Requirements.bUsesMask = true;
			}
			for (const auto& Family : GetMaterialCustomOutputs())
				if (Family.Entry == Descriptor.Entry)
					for (const auto& Slot : Family.Outputs)
					{
						Requirements.AttributeIDs.push_back(Slot.Id);
						// Cooked admission reconstructs the pass contract without expression roots.
						const auto Root = std::ranges::find(IR.CustomOutputRoots, Slot.Id, &MIR::FModule::FAttributeRoot::AttributeID);
						if (Root != IR.CustomOutputRoots.end() && Root->bExpression) Visit(Root->ExpressionIndex);
					}
			// A shared geometry entry transports interpolators demanded by its selected
			// pixel passes. Pixel closures stop at the explicit interpolation boundary.
			if (Vertex)
			{
				std::vector<bool> Pixel(IR.Nodes.size());
				std::function<void(uint32)> VisitPixel = [&](uint32 Index) {
					if (Pixel[Index]) return; Pixel[Index] = true;
					if (MIR::Matches(IR.Nodes[Index].GetInstruction(), MIR::FVertexInterpolator{})) return;
					for (const auto Input : IR.Nodes[Index].Inputs) VisitPixel(Input);
				};
				for (const auto PixelEntry : Selected)
					if (const auto* PixelDescriptor = FindMaterialShaderEntry(PixelEntry); PixelDescriptor->Frequency == EShaderFrequency::Fragment)
						for (const auto Property : PixelDescriptor->GetRequiredProperties(Properties))
							if (const auto& Root = IR.GetAttribute(Property); Root.bExpression) VisitPixel(Root.ExpressionIndex);
				for (const auto& Root : IR.CustomOutputRoots)
					if (Root.bExpression) VisitPixel(Root.ExpressionIndex);
				for (uint32 Index = 0; Index < IR.Nodes.size(); ++Index)
					if (Pixel[Index] && MIR::Matches(IR.Nodes[Index].GetInstruction(), MIR::FVertexInterpolator{})) Visit(Index);
			}
			MIR::FModule ContextIR; ContextIR.Domain = IR.Domain; ContextIR.Nodes.clear();
			for (uint32 Index = 0; Index < IR.Nodes.size(); ++Index)
			{
				if (!Visited[Index]) continue;
				const auto& Node = IR.Nodes[Index]; ContextIR.Nodes.push_back(Node);
				if (MIR::Matches(Node.GetInstruction(), MIR::ESceneTexture::SceneTexture) || MIR::Matches(Node.GetInstruction(), MIR::ESceneTexture::SceneDepth))
				{
					const auto Read = Node.GetSceneTextureRead();
					Requirements.SceneTextures.push_back({Read.SceneTextureId, Read.Filter, true});
				}
				if (MIR::Matches(Node.GetInstruction(), MIR::FVertexInterpolator{})) Requirements.Interpolators.push_back(Node.GetSemantics());
				if (MIR::Matches(Node.GetInstruction(), MIR::FCollectionParameter{}))
					Requirements.CollectionIDs.push_back(Node.GetCollectionParameter().CollectionId);
				if (!MIR::Matches(Node.GetInstruction(), MIR::EParameter::Parameter) && !MIR::Matches(Node.GetInstruction(), MIR::EParameter::TextureParameter)) continue;
				Requirements.ParameterIDs.push_back(Node.GetParameterId());
				for (const auto& Field : Layout.Fields)
					if (Field.ParameterId == Node.GetParameterId() && Field.Storage == EMaterialRenderFieldStorage::Resource)
						Requirements.ResourceIndices.push_back(uint16(Field.CompactIndex));
			}
			Requirements.Context = BuildMaterialProgramRequirements(ContextIR);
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
		return BuildMaterialCompilationOutput(IR, Layout, Parameters, Collections, Properties, Environment, Identity,
			SelectMaterialShaderEntries(Properties, Environment.bIncludeEditorPasses, IR.Domain, &Environment));
	}
	auto BuildMaterialCompilationOutput(const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialCompilerParameterDeclaration> Parameters, std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment, FMaterialProgramIdentity Identity, const FMaterialShaderEntrySet& Selected)
		-> FMaterialCompilationOutput
	{
		auto Result = BuildMaterialEntryRequirements(IR, Layout, Parameters, Collections, Properties, Environment, Identity, Selected);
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
				Output.StaticProperties, Environment, Identity, Names);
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
