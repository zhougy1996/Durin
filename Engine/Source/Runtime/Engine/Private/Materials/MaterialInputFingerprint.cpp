#include "MaterialInputFingerprint.h"
#include "Shader/MaterialShaderIdentity.h"
#include "Hash/CanonicalHash.h"

namespace Durin::MaterialBuildPrivate
{
	namespace
	{
		struct FInputFingerprint
		{
			FXxHash128Builder& Hash;
			bool Good = true;

			template<class T> auto Value(const T& V) -> void
			{
				if constexpr (std::same_as<T, float>) UpdateCanonicalHash(Hash, std::bit_cast<uint32>(V == 0.f ? 0.f : V));
				else if constexpr (std::same_as<T, FGuid>)
				{
					Value(V.A); Value(V.B); Value(V.C); Value(V.D);
				}
				else if constexpr (std::same_as<T, FMaterialFieldKey>)
				{
					const auto* Name = V.GetName();
					Value(Name != nullptr);
					if (Name) String(V.ToString(), FName::StringBufferSize);
					else Value(V.GetCollectionMemberId());
				}
				else UpdateCanonicalHash(Hash, V);
			}
			auto String(std::string_view Text, uint64 Limit = MaterialProgramMaxStringBytes) -> void
			{
				if (Text.size() > Limit) Good = false;
				else UpdateCanonicalHashString(Hash, Text);
			}
			template<class T, class F> auto Sequence(const T& Items, uint32 Limit, F Visit) -> void
			{
				if (Items.size() > Limit) { Good = false; return; }
				Value(static_cast<uint32>(Items.size()));
				for (const auto& Item : Items) Visit(Item);
			}
			auto Literal(const FMaterialProgramLiteral& V, EMaterialProgramValueType Type) -> void
			{
				Value(V.X);
				if (Type >= EMaterialProgramValueType::Float2) Value(V.Y);
				if (Type >= EMaterialProgramValueType::Float3) Value(V.Z);
				if (Type >= EMaterialProgramValueType::Float4) Value(V.W);
			}

			auto Node(const MIR::FValue& Node, std::span<const uint32> Slots = {}) -> void
			{
				Value(Node.GetKind());
				Value(Node.ResultType);
				Value(Node.LegalStages);
				Node.GetOperation().Visit([&]<class T>(const T& V) {
					if constexpr (requires { V.Op; }) Value(V.Op);
					if constexpr (std::is_enum_v<T>) Value(V);
					else if constexpr (std::same_as<T, MIR::FConstant>) Literal(V.Literal, Node.ResultType);
					else if constexpr (std::same_as<T, MIR::FParameter>) String(V.GetName(), FName::StringBufferSize);
					else if constexpr (std::same_as<T, MIR::FShaderFunctionCall>) String(V.GetIdentity());
					else if constexpr (std::same_as<T, MIR::FCustomDataRead>) Value(V.Index);
					else if constexpr (std::same_as<T, MIR::FTextureRead>) Value(V.Mode);
					else if constexpr (std::same_as<T, MIR::FSceneTextureRead>) { Value(V.SceneTextureId); Value(V.Filter); }
					else if constexpr (std::same_as<T, MIR::FSwizzle>)
					{
						Value(V.Length);
						for (size_t I = 0; I < V.Length && I < V.Components.size(); ++I) Value(V.Components[I]);
					}
					else if constexpr (std::same_as<T, MIR::FCollectionParameter>) { Value(V.CollectionId); Value(V.ParameterId); }
					else if constexpr (std::same_as<T, MIR::FTransform>) { Value(V.Spaces.Source); Value(V.Spaces.Destination); }
					else static_assert(std::same_as<T, MIR::FOperator> || std::same_as<T, MIR::FVertexInterpolator>
						|| std::same_as<T, std::monostate>);
				});
				Sequence(Node.GetUses(), MaterialProgramMaxNodeInputCount, [&](auto V) { Value(Slots.empty() ? V : Slots[V]); });
			}

			auto Surface(const MIR::FModule::FAttributeRoot& Input, std::span<const uint32> Slots = {}) -> void
			{
				Value(Input.AttributeID);
				Value(Input.Type);
				Value(Input.LegalStages);
				Value(Input.bExpression);
				if (Input.bExpression) Value(Slots.empty() ? Input.ExpressionIndex : Slots[Input.ExpressionIndex]);
				else Literal(Input.Literal, Input.Type);
			}
			auto IR(const MIR::FModule& IR) -> void
			{
				Value(IR.Domain); Sequence(IR.GetValues().View(), MaterialFunctionMaxExpandedNodes, [&](auto& V) { Node(V); });
				Sequence(IR.GetAttributeRoots(), UINT32_MAX, [&](auto& Input) { Surface(Input); });
				Sequence(IR.GetCustomOutputRoots(), UINT32_MAX, [&](auto& Input) { Surface(Input); });
			}
			template<class T> auto Parameters(T& Items) -> void
			{ Sequence(Items, MaterialRenderMaxFieldCount, [&](auto& V) { Value(V.Id); Value(V.Type); Value(V.TextureDimension); }); }
			template<class T> auto Layout(T& Layout) -> void
			{
				Value(Layout.Identity.Version); Value(Layout.Identity.Id); Value(Layout.UniformPayloadSize); Value(Layout.UniformFieldCount); Value(Layout.ResourceFieldCount);
				Sequence(Layout.Fields, MaterialRenderMaxFieldCount, [&](auto& Field) { Value(Field.ParameterId); Value(Field.Storage); Value(Field.Type); Value(Field.CompactIndex); Value(Field.Offset); Value(Field.Size); });
			}
			template<class T> auto Collections(T& Items) -> void
			{ Sequence(Items, MaterialParameterCollectionMaxPerMaterial, [&](auto& V) { Value(V.CollectionId); Value(V.SchemaVersion); Layout(V.UniformLayout); }); }
			template<class T> auto Properties(T& Properties) -> void
			{ Value(Properties.GeometryUsage); Value(Properties.PassUsage); Value(Properties.BlendMode); Value(Properties.ShadingModel); Value(Properties.bTwoSided); Value(Properties.OpacityMaskThreshold); Value(Properties.RefractionMethod); Value(Properties.RefractionDepthBias); Value(Properties.bBlendableOutputAlpha); }
			template<class T> auto Limits(T& Limits) -> void
			{ Value(Limits.SampledImages); Value(Limits.Samplers); Value(Limits.UniformBuffers); Value(Limits.StageResources); Value(Limits.UniformBufferBytes); }

		};
	}

	auto HashMaterialNode(const MIR::FValue& Node) -> uint64
	{
		FXxHash128Builder Hash;
		FInputFingerprint{Hash}.Node(Node);
		return Hash.Finalize().HashLow;
	}

	auto HashSelectedMaterial(const MIR::FModule& Module, const FLinkedMaterialEvaluation& Evaluation, FXxHash128 Configuration) -> FXxHash128
	{
		FXxHash128Builder Hash;
		UpdateCanonicalHashString(Hash, "Durin.SelectedMaterial");
		UpdateCanonicalHash(Hash, Configuration);
		FInputFingerprint Fingerprint{Hash};
		Fingerprint.Value(Module.Domain);
		// Local positions encode sharing without hashing capture indices or walking children again.
		std::vector<uint32> Slots(Module.GetValues().size());
		for (uint32 I = 0; I < Evaluation.LiveNodes.size(); ++I) Slots[Evaluation.LiveNodes[I]] = I;
		Fingerprint.Sequence(Evaluation.LiveNodes, MaterialFunctionMaxExpandedNodes,
			[&](uint32 I) { Fingerprint.Node(Module.GetValues()[I], Slots); });
		for (const auto& [Variant, Entry] : Evaluation.Entries)
		{
			Fingerprint.Sequence(Entry.Nodes, MaterialFunctionMaxExpandedNodes, [&](uint32 I) { Fingerprint.Value(Slots[I]); });
			for (const auto* Group : {&Entry.AttributeRoots, &Entry.CustomOutputRoots})
				Fingerprint.Sequence(*Group, UINT32_MAX, [&](const auto& Root) { Fingerprint.Surface(Root, Slots); });
		}
		check(Fingerprint.Good);
		return Hash.Finalize();
	}

	auto HashMaterialInput(const MIR::FGraphSnapshot& Captured, const FMaterialCompilerEnvironment& Environment, const FMaterialShaderEntrySet& Selected) -> FXxHash128
	{
		auto Parameters = Captured.Parameters;
		std::ranges::sort(Parameters, {}, &FMaterialCompilerParameterDeclaration::Id);
		std::vector<FMaterialParameterCollectionLayout> Collections;
		for (const auto& Item : Captured.Collections) Collections.push_back({.CollectionId = Item.CollectionId, .UniformLayout = Item.UniformLayout, .SchemaVersion = Item.SchemaVersion});
		std::ranges::sort(Collections, {}, &FMaterialParameterCollectionLayout::CollectionId);
		const auto Properties = CanonicalizeMaterialShaderProperties(Captured.StaticProperties);
		FXxHash128Builder Hash;
		FInputFingerprint Fingerprint{Hash};
		Fingerprint.String("Durin.MaterialCapture");
		Fingerprint.IR(Captured.IR);
		Fingerprint.Parameters(Parameters);
		Fingerprint.Collections(Collections);
		Fingerprint.Properties(Properties);
		Fingerprint.Limits(Environment.ResourceLimits);
		Fingerprint.Value(Environment.bIncludeEditorPasses);
		Fingerprint.Value(Environment.Quality);
		Fingerprint.Value(Environment.FeatureLevel);
		Fingerprint.String(GetMaterialTargetLabel(Environment.Target), 128);
		Fingerprint.Sequence(Environment.StaticBools, MaterialMaxStaticBoolDeclarations, [&](const auto& Item) {
			Fingerprint.Value(Item.DeclarationId); Fingerprint.Value(Item.Value);
		});
		Fingerprint.Sequence(Selected, MaterialProgramMaxShaderEntries, [&](const auto& Name) { Fingerprint.String(Name.ShaderType, 128); Fingerprint.Value(Name.PermutationId); Fingerprint.String(Name.VertexFactoryType, 128); });
		return Fingerprint.Good ? Fingerprint.Hash.Finalize() : FXxHash128{};
	}
}
