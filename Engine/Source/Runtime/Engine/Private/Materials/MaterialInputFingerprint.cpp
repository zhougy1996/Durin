#include "MaterialInputFingerprint.h"
#include "Shader/MaterialShaderIdentity.h"
#include "MaterialInstructionEncoding.h"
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
			template<class T> auto Optional(const T& Item) -> void
			{
				Value(Item.has_value());
				if (Item) Value(*Item);
			}
			template<class T> auto Literal(T& Literal) -> void { Value(Literal.X); Value(Literal.Y); Value(Literal.Z); Value(Literal.W); }
			template<class T> auto Payload(T& V) -> void
			{
				using VType = std::remove_cv_t<T>;
				if constexpr (std::same_as<VType, FMaterialProgramLiteral>) Literal(V);
				else if constexpr (std::same_as<VType, std::string>) String(V, FName::StringBufferSize);
				else if constexpr (std::same_as<VType, MIR::FCustomDataRead>) Value(V.Index);
				else if constexpr (std::same_as<VType, MIR::FTextureRead>) { Value(V.Mode); }
				else if constexpr (std::same_as<VType, MIR::FSceneTextureRead>) { Value(V.SceneTextureId); Value(V.Filter); }
				else if constexpr (std::same_as<VType, MIR::FSwizzle>) { Value(V.Length); for (auto& Part : V.Components) Value(Part); }
				else if constexpr (std::same_as<VType, MIR::FCollectionParameter>) { Value(V.CollectionId); Value(V.ParameterId); }
				else if constexpr (std::same_as<VType, FMaterialTransformPayload>) { Value(V.Source); Value(V.Destination); }
				else static_assert(std::same_as<VType, std::monostate>);
			}
			auto Node(const MIR::FNode& Node) -> void
			{
				Value(EncodeInstruction(Node.Instruction));
				Value(Node.ResultType); Value(Node.LegalStages); Value(Node.ScalarBroadcastMask);
				// Validation represents an unexpanded function by one node with the call's input list.
				const auto Limit = MIR::Matches(Node.Instruction, MIR::EAuthoring::FunctionCall)
					? MaterialFunctionMaxInputs : MaterialProgramMaxNodeInputCount;
				Sequence(Node.Inputs, Limit, [&](auto V) { Value(V); });
				const auto Data = EncodeMaterialInstructionPayload(Node.Instruction);
				Value(static_cast<uint32>(Data.index()));
				std::visit([&](const auto& Item) { Payload(Item); }, Data);
			}
			template<class T> auto Surface(T& Input) -> void
			{ Value(Input.AttributeID); Value(Input.bExpression); Value(Input.ExpressionIndex); Value(Input.Type); Value(Input.LegalStages); Literal(Input.Literal); }
			auto IR(const MIR::FModule& IR) -> void
			{
				Value(IR.Version); Value(IR.Domain); Sequence(IR.Nodes, MaterialFunctionMaxExpandedNodes, [&](auto& V) { Node(V); });
				Value(IR.bAggregateAttributes); Value(IR.AggregateAttributesIndex);
				Sequence(IR.AttributeRoots, 64, [&](auto& Input) { Surface(Input); });
				Sequence(IR.CustomOutputRoots, 64, [&](auto& Input) { Surface(Input); });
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

	auto AppendMaterialIRFingerprint(FXxHash128Builder& Hash, const MIR::FModule& IR) -> bool
	{
		FInputFingerprint Fingerprint{Hash};
		Fingerprint.IR(IR);
		return Fingerprint.Good;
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
		Fingerprint.Sequence(Captured.Sources, MaterialFunctionMaxExpandedNodes, [&](const auto& Source) {
			Fingerprint.Value(Source.ExpressionIndex);
			Fingerprint.Optional(Source.InputIndex);
			Fingerprint.Optional(Source.UVFieldIndex);
		});
		Fingerprint.Sequence(Selected, MaterialProgramMaxShaderEntries, [&](const auto& Name) { Fingerprint.String(Name.ShaderType, 128); Fingerprint.Value(Name.PermutationId); Fingerprint.String(Name.VertexFactoryType, 128); });
		return Fingerprint.Good ? Fingerprint.Hash.Finalize() : FXxHash128{};
	}
}
