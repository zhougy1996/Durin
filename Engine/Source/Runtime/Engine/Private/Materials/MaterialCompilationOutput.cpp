#if DURIN_WITH_EDITOR
#include "MaterialIRBuilder.h"
#include "VertexFactory.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "MaterialTranslatedProgram.h"
#include "MaterialShaderSelection.h"
#include "MaterialPreshaderValidation.h"

namespace Durin
{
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
				if (const auto* Collection = Node.As<MIR::FCollectionParameter>())
					Entry.CollectionIDs.push_back(Collection->CollectionId);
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

	auto BuildMaterialCompilationOutput(FMaterialTranslatedProgram& Result, FPreparedMaterialProgram& Prepared,
		const FMaterialCompilerEnvironment& Environment) -> FShaderOperationResult
	{
		auto& Evaluation = Prepared.Evaluation;
		auto& Output = Result.Output;
		const auto& Shaders = *Result.Selection;
		Output.Domain = Evaluation.Domain;
		Output.bIncludeEditorPasses = Environment.bIncludeEditorPasses;
		Output.Quality = Environment.Quality;
		Output.FeatureLevel = Environment.FeatureLevel;
		Output.StaticProperties = Shaders.ShaderProperties;
		Output.bModifiesMeshPosition = Evaluation.bModifiesMeshPosition;
		Output.SceneTextures = std::move(Evaluation.SceneTextures);
		std::ranges::sort(Output.SceneTextures);
		Output.SceneTextures.erase(std::ranges::unique(Output.SceneTextures).begin(), Output.SceneTextures.end());
		Result.UniformProgram = std::move(Prepared.Uniforms);
		Output.CollectionLayouts = std::move(Prepared.ActiveCollections);
		const auto& Schemas = Output.CollectionLayouts;
		Result.ResourceDeclarations = BuildMaterialResourceDeclarations(*Result.UniformProgram, Schemas);
		for (auto& [Name, Plan] : Evaluation.Entries)
		{
			auto& Stage = Result.Stages.emplace_back();
			Stage.ResourceIndices = std::move(Plan.ResourceIndices);
			Stage.CollectionIDs = std::move(Plan.CollectionIDs);
			auto& Entry = Stage.Shader;
			Entry.Variant = Name;
			Entry.bUsesMaterialTime = Environment.bIncludeEditorPasses && Plan.bUsesMaterialTime;
			const auto& Descriptor = Shaders.Entries.at(Name).Descriptor;
			if (Descriptor.ParameterSignature.IsZero())
				return std::unexpected("Invalid material parameter registration: " + Name.ShaderType);
			Entry.Bindings.SchemaIdentity = MaterialBindingSignature(Descriptor, Result.UniformProgram->Layout, Schemas);
		}
		return {};
	}
}
#endif
