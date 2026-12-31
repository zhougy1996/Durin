#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilingManager.h"
#include "Shader/ShaderCompiledOutput.h"
#include "MaterialShaderMapInputs.h"
#include "MaterialShaderMapLayout.h"
#include "MaterialIRBuilder.h"
#include "MaterialEvaluation.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialCustomOutput.h"
#include "Materials/MaterialCompiledLayout.h"

namespace Durin
{
	static auto SelectRoots(const MIR::FModule& IR, const FMaterialShaderMapLayout& Selection, FLinkedMaterialEntry& Whole) -> void
	{
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
			if (Selection.RequiredAttributes.contains(Definition.AttributeID))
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

	static auto AnalyzeMaterialEvaluation(const MIR::FModule& IR, const FMaterialShaderMapLayout& Selection)
		-> std::expected<FLinkedMaterialEvaluation, std::string>
	{
		using Stage = EMaterialEvaluationStage;
		FLinkedMaterialEvaluation Evaluation;
		const bool PostProcess = IR.GetDomain() == EMaterialDomain::PostProcess;
		FLinkedMaterialEntry Whole;
		SelectRoots(IR, Selection, Whole);
		const auto& Values = IR.GetValues();
		std::vector<uint8> Live(Values.size());
		std::vector<bool> Visited(Values.size());
		std::string Error;

		// Pixel closures allocate shared crossings before vertex entries consume them.
		const auto Walk = [&](FLinkedMaterialEntry& Entry, Stage Use) {
			std::fill(Visited.begin(), Visited.end(), false);
			const bool Vertex = Use == Stage::Vertex;
			Entry.bVertex = Vertex;
			const uint8 Bit = Vertex ? 1 : 2;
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
				const auto* External = Node.As<MIR::FExternal>();
				const auto* Transform = Node.As<MIR::FTransform>();
				const auto UsesSpace = [&](EMaterialCoordinateSpace Space) {
					return Transform && (Transform->Spaces.Source == Space || Transform->Spaces.Destination == Space);
				};
				Entry.bUsesMaterialTime |= External && External->Op == MIR::EExternal::Time;
				Entry.bMaterialPrimitive |= (External && External->Op == MIR::EExternal::ObjectPosition)
					|| UsesSpace(EMaterialCoordinateSpace::Object);
				if (Live[Index] & Bit) return;
				if (!Live[Index])
				{
					Evaluation.LiveNodes.push_back(Index);
					if (const auto* Read = Node.As<MIR::FSceneTextureRead>())
					{
						if (!PostProcess) Error = "Scene textures require the PostProcess domain.";
						Evaluation.SceneTextures.push_back({Read->SceneTextureId, Read->Filter});
					}
					if (PostProcess && (Entry.bMaterialPrimitive || UsesSpace(EMaterialCoordinateSpace::Tangent)
						|| (External && External->Op == MIR::EExternal::VertexNormal)
						|| Crossing || Node.As<MIR::FCustomDataRead>() || (External &&
							(External->Op == MIR::EExternal::CameraVector || External->Op == MIR::EExternal::WorldPosition
								|| External->Op == MIR::EExternal::UVChannel))))
						Error = "PostProcess evaluation cannot require mesh or primitive context.";
					if (const auto* Read = Node.As<MIR::FCustomDataRead>())
						for (uint32 Component = 0; Component <= static_cast<uint32>(Node.ResultType); ++Component)
							Evaluation.CustomDataSlots[Read->Op == MIR::ECustomData::InstanceCustomData][(Read->Index + Component) / 4] = true;
				}
				Live[Index] |= Bit;
				if (!Vertex && Crossing)
				{
					if (Evaluation.Interpolators.size() == MaterialProgramMaxVertexInterpolators)
						Error = "Material exceeds the vertex interpolator bound.";
					else Evaluation.Interpolators.push_back({Index, Node.GetUses().front(), Node.GetSemantics()});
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
				for (const auto& Interpolator : Evaluation.Interpolators) Visit(Interpolator.VertexValue);
			else Evaluation.bVertexSuppliesSceneInstanceId |= Entry.bMaterialPrimitive;
		};

		for (const auto Use : {Stage::Pixel, Stage::Vertex})
		{
			for (const auto& [Name, Selected] : Selection.Entries)
			{
				const auto& Descriptor = Selected.Descriptor;
				if ((Use == Stage::Vertex) != (Descriptor.Frequency == EShaderFrequency::Vertex)) continue;
				auto& Entry = Evaluation.Entries[Name];
				const auto IDs = Selected.Roots.GetRequiredIDs();
				const auto Demands = [&](FGuid Id) { return std::ranges::binary_search(IDs, Id); };
				for (const auto& Root : Whole.AttributeRoots)
					if (Demands(Root.AttributeID)) Entry.AttributeRoots.push_back(Root);
				for (const auto& Root : Whole.CustomOutputRoots)
					if (Demands(Root.AttributeID)) Entry.CustomOutputRoots.push_back(Root);
				const auto& Offset = IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset);
				Evaluation.bModifiesMeshPosition |= Demands(Offset.AttributeID) && (Offset.bExpression || Offset.Literal != FMaterialProgramLiteral{});
				if (Descriptor.Entry == EMaterialShaderEntry::PostProcess)
					Evaluation.SceneTextures.push_back({EMaterialSceneTextureId::PostProcessInput0,
						Demands(FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_Opacity))
							? EMaterialSceneTextureFilter::Point : EMaterialSceneTextureFilter::Linear});
				Walk(Entry, Use);
				if (!Error.empty()) return std::unexpected(Error);
			}
		}
		if (!Evaluation.Interpolators.empty() && std::ranges::none_of(Evaluation.Entries, [](const auto& Pair) { return Pair.second.bVertex; }))
			return std::unexpected("Material interpolators require a vertex entry.");
		return Evaluation;
	}

	static auto CollectActiveCollections(const MIR::FBuildResult& Input, const FLinkedMaterialEvaluation& Evaluation,
		const FMaterialResourceLimits& Limits, std::vector<FMaterialParameterCollectionLayout>& Active) -> FShaderOperationResult
	{
		for (const auto Index : Evaluation.LiveNodes)
		{
			const auto& Node = Input.IR.GetValues()[Index];
			const auto* Reference = Node.As<MIR::FCollectionParameter>();
			if (!Reference) continue;
			const auto Collection = std::ranges::find(Input.Collections,
				Reference->CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
			if (!Reference->CollectionId.IsValid() || !Reference->ParameterId.IsValid()
				|| Collection == Input.Collections.end())
			{
				return std::unexpected("Material IR parameter is missing or has an incompatible binding type.");
			}
			const auto Field = std::ranges::find(Collection->UniformLayout.Fields,
				Reference->ParameterId, &FMaterialCollectionField::ParameterId);
			const auto Expected = Node.ResultType == EMaterialProgramValueType::Float ? EMaterialParameterType::Scalar
				: Node.ResultType == EMaterialProgramValueType::Float2 ? EMaterialParameterType::Vector2
				: Node.ResultType == EMaterialProgramValueType::Float3 ? EMaterialParameterType::Vector
				: EMaterialParameterType::Vector4;
			if (Node.ResultType > EMaterialProgramValueType::Float4
				|| Field == Collection->UniformLayout.Fields.end()
				|| Field->Type != Expected)
			{
				return std::unexpected("Material IR parameter is missing or has an incompatible binding type.");
			}
			if (std::ranges::contains(Active, Reference->CollectionId, &FMaterialParameterCollectionLayout::CollectionId))
				continue;
			if (Active.size() >= MaterialParameterCollectionMaxPerMaterial)
				return std::unexpected("A material program may use at most four parameter collections.");
			if (Collection->SchemaVersion != CurrentMaterialParameterCollectionSchemaVersion
				|| !ValidateCollectionLayout(Collection->UniformLayout, Limits))
				return std::unexpected("Invalid material parameter collection.");
			Active.push_back(*Collection);
		}
		if (Active.size() + 5 > Limits.UniformBuffers)
			return std::unexpected("Active material collections exceed the uniform buffer bound.");
		std::ranges::sort(Active, {}, &FMaterialParameterCollectionLayout::CollectionId);
		return {};
	}

	auto FShaderCompilingManager::TranslateMaterialJobs(uint64 Id, FMaterialJobs& Material,
		const MIR::FBuildResult& Graph,
		FMaterialShaderMapInputs&& Inputs) -> std::expected<std::list<FCompileJob>, std::string>
	{
		const auto& Selection = *Inputs.Layout;
		if (Selection.Entries.size() > ShaderCompiledOutput::MaximumMapShaders ||
			std::ranges::any_of(Selection.Entries | std::views::keys, [](const auto& Variant) {
				return Variant.ShaderType.size() > 128 || Variant.VertexFactoryType.size() > 128;
			}))
			return std::unexpected("Material shader selection exceeds the supported bounds.");
		auto Analysis = AnalyzeMaterialEvaluation(Graph.IR, Selection);
		if (!Analysis) return std::unexpected(std::move(Analysis.error()));
		auto& Evaluation = *Analysis;
		auto& Map = *Material.Map;
		auto& Output = Map.CompilationOutput;
		if (auto Valid = CollectActiveCollections(Graph, Evaluation, Inputs.ResourceLimits, Output.CollectionLayouts); !Valid)
			return std::unexpected(std::move(Valid.error()));
		auto Uniforms = CompileMaterialPreshader(Graph.IR, Evaluation, Inputs.ResourceLimits);
		if (!Uniforms)
		{
			const auto& Error = Uniforms.error();
			return std::unexpected(std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Error.Error),
				Error.ParameterId.IsValid() ? std::format(" [parameter {}]", Error.ParameterId.ToString()) : "", Error.FieldIndex));
		}

		Material.Layout = std::move(Inputs.Layout);
		Map.Target = Inputs.Selection.Target;
		Map.Dependencies = std::move(Inputs.Dependencies);
		Map.UniformProgram = std::move(*Uniforms);
		Output.Domain = Graph.IR.GetDomain();
		Output.bIncludeEditorPasses = Inputs.Selection.bIncludeEditorPasses;
		Output.Quality = Inputs.Selection.Quality;
		Output.FeatureLevel = Inputs.Selection.FeatureLevel;
		Output.StaticProperties = Selection.ShaderProperties;
		Output.bModifiesMeshPosition = Evaluation.bModifiesMeshPosition;
		Output.SceneTextures = std::move(Evaluation.SceneTextures);
		std::ranges::sort(Output.SceneTextures);
		Output.SceneTextures.erase(std::ranges::unique(Output.SceneTextures).begin(), Output.SceneTextures.end());
		const auto& Schemas = Output.CollectionLayouts;
		std::string ResourceDeclarations;
		Material.Fields = BuildMaterialResourceDeclarations(*Map.UniformProgram, Schemas, &ResourceDeclarations);
		std::list<FCompileJob> Requests;
		Material.Jobs.reserve(Selection.Entries.size());
		for (const auto& [Variant, Entry] : Selection.Entries)
		{
			const auto& D = Entry.Descriptor;
			if (D.ParameterSignature.IsZero())
				return std::unexpected("Invalid material parameter registration: " + Variant.ShaderType);
			const auto Signature = MaterialBindingSignature(D, Map.UniformProgram->Layout, Schemas);
			auto Request = GenerateMaterialShaderJob(Map, Selection, Variant, Entry, ResourceDeclarations, Graph.IR, Evaluation);
			if (!Request) return std::unexpected("Failed to generate material shader entry: " + Variant.ShaderType + ". " + Request.error());
			Material.Jobs.push_back({&D, Entry.Key, Signature,
				Output.bIncludeEditorPasses && Evaluation.Entries.at(Variant).bUsesMaterialTime});
			Requests.push_back({Id, Requests.size(), std::move(*Request)});
		}
		return Requests;
	}
}
#endif
