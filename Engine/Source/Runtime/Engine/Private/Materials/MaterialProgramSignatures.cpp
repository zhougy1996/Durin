#include "Materials/MaterialIR.h"
#include "MaterialIRValidation.h"
#include "Hash/CanonicalHash.h"

namespace Durin
{
	MIR::FShaderFunctionCall::FShaderFunctionCall(FShaderFunction Definition,
		TArguments<MaterialProgramMaxNodeInputCount> InArguments)
		: FInstruction(Kind, Definition.Result.Type, Definition.Result.Stages), Arguments(InArguments)
	{
		using Type = EMaterialProgramValueType;
		if (!IsValidMaterialValueSemantics(Definition.Result) || Definition.Result.Type > Type::Float4
			|| Definition.Parameters.size() > MaterialProgramMaxNodeInputCount
			|| Definition.Body.empty() || Definition.Body.size() > MaterialProgramMaxStringBytes
			|| Definition.Body.contains('\0') || Definition.Body.contains('#')) return;

		// The detached definition owns all source bytes. Its digest participates in
		// snapshot, translation, selected program and stage source identities.
		FXxHash128Builder Hash;
		UpdateCanonicalHash(Hash, Definition.Result.Type);
		UpdateCanonicalHash(Hash, Definition.Result.Stages);
		UpdateCanonicalHash(Hash, static_cast<uint32>(Definition.Parameters.size()));
		for (const auto Parameter : Definition.Parameters)
		{
			if (Parameter > Type::Float4) return;
			UpdateCanonicalHash(Hash, Parameter);
		}
		UpdateCanonicalHashString(Hash, Definition.Body);
		Function = std::move(Definition);
		Identity = Hash.Finalize().ToString();
	}

	auto GetMaterialProgramNodeSignature(
		const MIR::FValue& Instruction)
		-> std::optional<FMaterialProgramNodeSignature>
	{
		using Type = EMaterialProgramValueType;
		const auto ResultType = Instruction.ResultType;
		static constexpr std::array Types{
			Type::Float, Type::Float2, Type::Float3, Type::Float4,
			Type::Texture2D, Type::TextureCube, Type::MaterialAttributes, Type::StaticBool};
		const auto One = [](Type Value) -> std::span<const Type> {
			return {&Types[static_cast<size_t>(Value)], 1};
		};
		const bool ValidArguments = Instruction.Visit([]<class T>(const T& Node) {
			if constexpr (std::derived_from<T, MIR::FInstruction>) return Node.Arguments.IsValid();
			else return true;
		});
		if (!ValidArguments) return std::nullopt;
		const bool bNumeric = ResultType >= Type::Float && ResultType <= Type::Float4;
		FMaterialProgramNodeSignature Signature;
		const auto Same = [&](uint8 Count, Type InputType) {
			Signature.InputCount = Count;
			std::fill_n(Signature.Inputs.begin(), Count, One(InputType));
		};
		if (const auto* Call = Instruction.As<MIR::FShaderFunctionCall>())
		{
			if (!Call->IsValid() || Call->GetDefinition().Result.Type != ResultType) return std::nullopt;
			for (const auto Parameter : Call->GetDefinition().Parameters)
				Signature.Inputs[Signature.InputCount++] = One(Parameter);
		}
		else if (Instruction.As<MIR::FVertexInterpolator>())
		{
			if (!bNumeric) return std::nullopt;
			Same(1, ResultType);
		}
		else if (const auto* External = Instruction.As<MIR::FExternal>())
		{
			switch (External->Op)
			{
			case MIR::EExternal::WorldPosition:
			case MIR::EExternal::CameraPosition:
			case MIR::EExternal::CameraVector:
			case MIR::EExternal::ObjectPosition:
			case MIR::EExternal::VertexNormal:
			case MIR::EExternal::ViewOriginHigh:
			case MIR::EExternal::ViewOriginLow:
				if (ResultType != Type::Float3) return std::nullopt;
				break;
			case MIR::EExternal::UVChannel:
				Same(1, Type::Float);
				[[fallthrough]];
			case MIR::EExternal::ScreenPosition:
			case MIR::EExternal::ViewSize:
				if (ResultType != Type::Float2) return std::nullopt;
				break;
			case MIR::EExternal::Time:
				if (ResultType != Type::Float) return std::nullopt;
				break;
			case MIR::EExternal::VertexColor:
				if (ResultType != Type::Float4) return std::nullopt;
				break;
			default: return std::nullopt;
			}
		}
		else if (const auto* Scene = Instruction.As<MIR::FSceneTextureRead>())
		{
			if (!IsValidMaterialSceneTextureRead(Scene->SceneTextureId, Scene->Filter)
				|| Scene->Op > MIR::ESceneTexture::SceneDepth
				|| (Scene->Op == MIR::ESceneTexture::SceneDepth && Scene->SceneTextureId != EMaterialSceneTextureId::SceneDepth))
				return std::nullopt;
			if (ResultType != (Scene->Op == MIR::ESceneTexture::SceneTexture ? Type::Float4 : Type::Float3)) return std::nullopt;
			Same(1, Type::Float2);
		}
		else if (const auto* Transform = Instruction.As<MIR::FTransform>())
		{
			if (Transform->Op > MIR::ETransform::TransformNormal || ResultType != Type::Float3) return std::nullopt;
			Same(1, Type::Float3);
		}
		else if (const auto* Parameter = Instruction.As<MIR::FParameter>())
		{
			if (Parameter->Op == MIR::EParameter::Parameter)
			{
				if (ResultType != Type::Float && ResultType != Type::Float4) return std::nullopt;
			}
			else if (Parameter->Op != MIR::EParameter::TextureParameter
				|| (ResultType != Type::Texture2D && ResultType != Type::TextureCube)) return std::nullopt;
		}
		else if (Instruction.As<MIR::FCollectionParameter>() || Instruction.As<MIR::FConstant>())
		{
			if (!bNumeric) return std::nullopt;
		}
		else if (const auto* Custom = Instruction.As<MIR::FCustomDataRead>())
		{
			if (!bNumeric || Custom->Op > MIR::ECustomData::InstanceCustomData || Custom->Index >= 32
				|| static_cast<uint32>(ResultType) + 1 > 32 - Custom->Index) return std::nullopt;
		}
		else if (const auto* Read = Instruction.As<MIR::FTextureRead>())
		{
			if (Read->Op > MIR::ETexture::TextureSampleCube || Read->Mode > EMaterialTextureReadMode::Grad) return std::nullopt;
			const auto ReadMode = Read->Mode;
			if (ResultType != Type::Float4) return std::nullopt;
			Signature.InputCount = 2;
			Signature.Inputs[0] = One(Read->Op == MIR::ETexture::TextureSampleCube ? Type::TextureCube : Type::Texture2D);
			Signature.Inputs[1] = One(Read->Op == MIR::ETexture::TextureSampleCube ? Type::Float3 : Type::Float2);
			if (ReadMode != EMaterialTextureReadMode::Implicit)
			{
				Signature.InputCount = ReadMode == EMaterialTextureReadMode::Grad ? 4 : 3;
				Signature.Inputs[2] = One(ReadMode == EMaterialTextureReadMode::Grad ? Signature.Inputs[1].front() : Type::Float);
				if (ReadMode == EMaterialTextureReadMode::Grad) Signature.Inputs[3] = Signature.Inputs[1];
			}
		}
		else if (const auto* Operator = Instruction.As<MIR::FOperator>())
		{
			switch (Operator->Op)
			{
			case MIR::EOperator::Cross:
			case MIR::EOperator::BlendNormalsRNM:
				if (ResultType != Type::Float3) return std::nullopt;
				Same(2, Type::Float3);
				break;
			case MIR::EOperator::Dot:
			case MIR::EOperator::Distance:
				if (ResultType != Type::Float) return std::nullopt;
				Signature.InputCount = 2;
				Signature.Inputs[0] = Signature.Inputs[1] = std::span(Types).first(4);
				break;
			case MIR::EOperator::Length:
				if (ResultType != Type::Float) return std::nullopt;
				Signature.InputCount = 1;
				Signature.Inputs[0] = std::span(Types).first(4);
				break;
			case MIR::EOperator::Reflect:
				if (!bNumeric || ResultType == Type::Float) return std::nullopt;
				Same(2, ResultType);
				break;
			case MIR::EOperator::Add:
			case MIR::EOperator::Subtract:
			case MIR::EOperator::Multiply:
			case MIR::EOperator::Divide:
			case MIR::EOperator::Minimum:
			case MIR::EOperator::Pow:
			case MIR::EOperator::Fmod:
			case MIR::EOperator::Step:
			case MIR::EOperator::Maximum:
				if (!bNumeric) return std::nullopt;
				Same(2, ResultType);
				break;
			case MIR::EOperator::Normalize:
			case MIR::EOperator::Negate:
			case MIR::EOperator::OneMinus:
			case MIR::EOperator::Absolute:
			case MIR::EOperator::Saturate:
			case MIR::EOperator::Sine:
			case MIR::EOperator::Cosine:
			case MIR::EOperator::Sqrt:
			case MIR::EOperator::Exp:
			case MIR::EOperator::Log:
			case MIR::EOperator::Floor:
			case MIR::EOperator::Ceil:
			case MIR::EOperator::Round:
			case MIR::EOperator::Frac:
			case MIR::EOperator::Sign:
				if (!bNumeric) return std::nullopt;
				Same(1, ResultType);
				break;
			case MIR::EOperator::SmoothStep:
			case MIR::EOperator::Clamp:
			case MIR::EOperator::Lerp:
				if (!bNumeric) return std::nullopt;
				Same(3, ResultType);
				if (Operator->Op == MIR::EOperator::Lerp && ResultType != Type::Float)
				{
					// Vector blends can carry a scalar weight.
					static constexpr std::array AlphaTypes{
						std::array{Type::Float, Type::Float2}, std::array{Type::Float, Type::Float3}, std::array{Type::Float, Type::Float4}};
					Signature.Inputs[2] = AlphaTypes[static_cast<size_t>(ResultType) - 1];
				}
				break;
			case MIR::EOperator::DecodeNormalRG:
				if (ResultType != Type::Float3) return std::nullopt;
				Same(1, Type::Float2);
				break;
			default: return std::nullopt;
			}
		}
		else if (const auto* Composite = Instruction.As<MIR::FComposite>())
		{
			if (Composite->Op > MIR::EComposite::Splat4) return std::nullopt;
			const bool Splat = Composite->Op >= MIR::EComposite::Splat2;
			const auto First = Splat ? MIR::EComposite::Splat2 : MIR::EComposite::MakeFloat2;
			const uint8 Width = static_cast<uint8>(Composite->Op) - static_cast<uint8>(First) + 2;
			if (ResultType != Types[Width - 1]) return std::nullopt;
			Same(Splat ? 1 : Width, Type::Float);
		}
		else if (Instruction.As<MIR::FSwizzle>())
		{
			if (!bNumeric) return std::nullopt;
			Signature.InputCount = 1;
			Signature.Inputs[0] = std::span(Types).first(4);
		}
		else return std::nullopt;
		if (Signature.InputCount != Instruction.GetUses().size()) return std::nullopt;
		return Signature;
	}

	namespace
	{
		auto WithStages(FMaterialValueSemantics Value,
			std::span<const FMaterialValueSemantics> Inputs,
			EMaterialEvaluationStage Operation = EMaterialEvaluationStage::Both)
			-> std::optional<FMaterialValueSemantics>
		{
			Value.Stages = Operation;
			for (const auto& Input : Inputs)
				Value.Stages = IntersectMaterialStages(Value.Stages, Input.Stages);
			if (Value.Stages == EMaterialEvaluationStage::None
				|| !IsValidMaterialValueSemantics(Value)) return std::nullopt;
			return Value;
		}
	}

	static auto ResolveStages(const MIR::FValue& Instruction,
		std::span<const FMaterialValueSemantics> Inputs)
		-> std::optional<FMaterialValueSemantics>
	{
		using Stage = EMaterialEvaluationStage;
		const auto ResultType = Instruction.ResultType;
		const FMaterialValueSemantics Result{ResultType};
		if (const auto* Call = Instruction.As<MIR::FShaderFunctionCall>())
			return WithStages(Result, Inputs, Call->GetDefinition().Result.Stages);
		if (Instruction.As<MIR::FVertexInterpolator>())
		{
			if (!MaterialStagesContain(Inputs.front().Stages, Stage::Vertex)) return std::nullopt;
			return FMaterialValueSemantics{ResultType, Stage::Pixel};
		}
		if (const auto* Transform = Instruction.As<MIR::FTransform>())
		{
			using Space = EMaterialCoordinateSpace;
			const auto [Source, Destination] = Transform->Spaces;
			if (Source < Space::Object || Source > Space::Tangent
				|| Destination < Space::Object || Destination > Space::Tangent
				|| Source == Destination) return std::nullopt;
			const bool bTangent = Source == Space::Tangent || Destination == Space::Tangent;
			if (bTangent && Transform->Op == MIR::ETransform::TransformPosition) return std::nullopt;
			return WithStages(Result, Inputs, bTangent ? Stage::Pixel : Stage::Both);
		}
		if (const auto* Operator = Instruction.As<MIR::FOperator>())
		{
			if ((Operator->Op == MIR::EOperator::Dot || Operator->Op == MIR::EOperator::Distance)
				&& Inputs[0].Type != Inputs[1].Type) return std::nullopt;
			if (Operator->Op == MIR::EOperator::DecodeNormalRG || Operator->Op == MIR::EOperator::BlendNormalsRNM)
				return WithStages(Result, Inputs, Stage::Pixel);
		}
		if (const auto* External = Instruction.As<MIR::FExternal>())
		{
			if (External->Op == MIR::EExternal::VertexNormal) return WithStages(Result, Inputs, Stage::Vertex);
			if (External->Op == MIR::EExternal::CameraVector || External->Op == MIR::EExternal::ScreenPosition)
				return WithStages(Result, Inputs, Stage::Pixel);
		}
		const auto* Read = Instruction.As<MIR::FTextureRead>();
		if (Instruction.As<MIR::FSceneTextureRead>() || (Read && Read->Mode != EMaterialTextureReadMode::Level))
			return WithStages(Result, Inputs, Stage::Pixel);
		return WithStages(Result, Inputs);
	}

	auto ResolveMaterialProgramNodeSemantics(const MIR::FValue& Instruction,
		std::span<const FMaterialValueSemantics> Inputs)
		-> std::expected<FMaterialValueSemantics, std::string>
	{
		const auto Signature = GetMaterialProgramNodeSignature(Instruction);
		if (!Signature || Inputs.size() != Signature->InputCount)
			return std::unexpected("Expression instruction, result type, or input count is invalid.");
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
			if (!IsValidMaterialValueSemantics(Inputs[Index])
				|| !std::ranges::contains(Signature->Inputs[Index], Inputs[Index].Type))
				return std::unexpected("Expression input has an incompatible type.");
		if (const auto* Mask = Instruction.As<MIR::FSwizzle>())
		{
			if (Mask->Length != static_cast<uint32>(Instruction.ResultType) + 1)
				return std::unexpected("Swizzle selection does not match its result width.");
			for (uint8 Lane = 0; Lane < Mask->Length; ++Lane)
				if (Mask->Components[Lane] > static_cast<uint32>(Inputs.front().Type))
					return std::unexpected("Swizzle selection exceeds the source width.");
		}
		const auto Result = ResolveStages(Instruction, Inputs);
		if (!Result) return std::unexpected("Expression input has an incompatible value type or evaluation stage.");
		return *Result;
	}

	auto MaterialBuildPrivate::ValidateInstruction(const MIR::FValue& Node, const MIR::FValueList& Nodes)
		-> std::expected<EMaterialEvaluationStage, std::string>
	{
		// Both builders and detached validation check edges before indexing.
		const auto Uses = Node.GetUses();
		std::array<FMaterialValueSemantics, MaterialProgramMaxNodeInputCount> Inputs;
		std::ranges::transform(Uses, Inputs.begin(), [&](uint32 Index) { return Nodes[Index].GetSemantics(); });
		const auto Semantics = ResolveMaterialProgramNodeSemantics(Node, std::span(Inputs).first(Uses.size()));
		if (!Semantics) return std::unexpected(Semantics.error());
		if (const auto* Constant = Node.As<MIR::FConstant>())
		{
			const auto& V = Constant->Literal;
			const std::array Values{V.X, V.Y, V.Z, V.W};
			for (uint32 Lane = 0; Lane <= static_cast<uint32>(Node.ResultType); ++Lane)
				if (!std::isfinite(Values[Lane])) return std::unexpected("Expression constant must be finite.");
		}
		else if (const auto* Read = Node.As<MIR::FTextureRead>(); Read && Read->Op == MIR::ETexture::TextureSampleCube)
		{
			if (const auto* Direction = Nodes[Uses[1]].As<MIR::FConstant>();
				Direction && Direction->Literal.X == 0 && Direction->Literal.Y == 0 && Direction->Literal.Z == 0)
				return std::unexpected("TextureCube direction must be nonzero.");
		}
		return Semantics->Stages;
	}
}
