#if DURIN_WITH_EDITOR
#include "MaterialIRBuilder.h"
#include "VertexFactory.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "MaterialTranslatedProgram.h"

namespace Durin
{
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

	static auto CollectEntryUse(FMaterialEntryRequirements& Requirements, const MIR::FValue& Node) -> void
	{
		AccumulateMaterialContext(Requirements.Context, Node);
		if (const auto* Read = Node.As<MIR::FSceneTextureRead>())
			Requirements.SceneTextures.push_back({Read->SceneTextureId, Read->Filter, true});
		if (const auto* Collection = Node.As<MIR::FCollectionParameter>())
			Requirements.CollectionIDs.push_back(Collection->CollectionId);
		if (Node.As<MIR::FVertexInterpolator>())
			Requirements.Interpolators.push_back(Node.GetSemantics());
	}

	static auto FinalizeResources(FMaterialEntryRequirements& Requirements) -> void
	{
		const auto Unique = [](auto& Values) {
			std::ranges::sort(Values);
			Values.erase(std::ranges::unique(Values).begin(), Values.end());
		};
		std::ranges::sort(Requirements.SceneTextures, [](const auto& A, const auto& B) {
			return std::tie(A.InputId, A.Filter) < std::tie(B.InputId, B.Filter);
		});
		Requirements.SceneTextures.erase(std::ranges::unique(Requirements.SceneTextures).begin(), Requirements.SceneTextures.end());
		Unique(Requirements.CollectionIDs);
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
			Entry.bVertex = Vertex;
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

	auto BuildMaterialCompilationOutput(FMaterialTranslatedProgram& Result, FUniformProgram Uniforms,
		std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment) -> FShaderOperationResult
	{
		const auto& Evaluation = Result.Evaluation;
		const auto& Shaders = *Result.Selection;
		Result.Domain = Evaluation.Domain;
		Result.bIncludeEditorPasses = Environment.bIncludeEditorPasses;
		Result.Quality = Environment.Quality;
		Result.FeatureLevel = Environment.FeatureLevel;
		Result.StaticProperties = CanonicalizeMaterialShaderProperties(Properties);
		Result.Requirements = Evaluation.ModuleRequirements;
		Result.UniformProgram = std::move(Uniforms);
		auto& Schemas = Result.CollectionLayouts;
		Schemas.reserve(Collections.size());
		for (const auto& Collection : Collections)
			Schemas.push_back({.CollectionId = Collection.CollectionId, .UniformLayout = Collection.UniformLayout,
				.SchemaVersion = Collection.SchemaVersion});
		Result.ResourceDeclarations = BuildMaterialResourceDeclarations(*Result.UniformProgram, Schemas);
		for (const auto& [Name, Plan] : Evaluation.Entries)
		{
			auto Entry = DescribeMaterialEntry(Name, *Shaders.Entries.at(Name).Descriptor, Properties, Environment.Target);
			Entry.Requirements = Plan.Requirements;
			FinalizeResources(Entry.Requirements);
			const auto& Descriptor = *Shaders.Entries.at(Name).Descriptor;
			if (Descriptor.ParameterSignature.IsZero())
				return std::unexpected("Invalid material parameter registration: " + Name.ShaderType);
			Entry.Content.SchemaIdentity = MaterialBindingSignature(Descriptor, Result.UniformProgram->Layout, Schemas);
			Result.Entries.push_back(std::move(Entry));
		}
		std::ranges::sort(Result.Entries, [](const auto& A, const auto& B) { return MaterialShaderIdentityLess(A.Shader, B.Shader); });
		return {};
	}
}
#endif
