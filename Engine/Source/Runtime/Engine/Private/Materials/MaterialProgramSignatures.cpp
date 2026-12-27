#include "MaterialIRBuilder.h"
#include "Materials/MaterialIR.h"
#include "MaterialIRValidation.h"
#include "Hash/CanonicalHash.h"

namespace Durin
{
	MIR::FShaderFunctionCall::FShaderFunctionCall(FShaderFunction Definition)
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
		Data = std::make_shared<const FData>(std::move(Definition), Hash.Finalize().ToString());
	}

	auto GetMaterialProgramNodeSignature(
		MIR::FOperationView Instruction, EMaterialProgramValueType ResultType)
		-> std::optional<FMaterialProgramNodeSignature>
	{
		using Type = EMaterialProgramValueType;
		static constexpr std::array Types{
			Type::Float, Type::Float2, Type::Float3, Type::Float4,
			Type::Texture2D, Type::TextureCube, Type::MaterialAttributes, Type::StaticBool};
		const auto One = [](Type Value) -> std::span<const Type> {
			return {&Types[static_cast<size_t>(Value)], 1};
		};
		const auto* Read = Instruction.As<MIR::FTextureRead>();
		const auto ReadMode = Read ? Read->Mode : EMaterialTextureReadMode::Implicit;
		if (ReadMode > EMaterialTextureReadMode::Grad) return std::nullopt;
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
		else if (MIR::Matches(Instruction, MIR::FVertexInterpolator{}))
		{
			if (!bNumeric) return std::nullopt;
			Same(1, ResultType);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EExternal::WorldPosition, MIR::EExternal::CameraPosition,
			MIR::EExternal::CameraVector, MIR::EExternal::ObjectPosition, MIR::EExternal::VertexNormal,
			MIR::EExternal::ViewOriginHigh, MIR::EExternal::ViewOriginLow))
		{
			if (ResultType != Type::Float3) return std::nullopt;
		}
		else if (MIR::MatchesAny(Instruction, MIR::ESceneTexture::SceneTexture, MIR::ESceneTexture::SceneDepth))
		{
			if (ResultType != (MIR::Matches(Instruction, MIR::ESceneTexture::SceneTexture) ? Type::Float4 : Type::Float3)) return std::nullopt;
			Same(1, Type::Float2);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EExternal::ScreenPosition, MIR::EExternal::ViewSize))
		{
			if (ResultType != Type::Float2) return std::nullopt;
		}
		else if (MIR::Matches(Instruction, MIR::EExternal::Time))
		{
			if (ResultType != Type::Float) return std::nullopt;
		}
		else if (MIR::Matches(Instruction, MIR::EExternal::VertexColor))
		{
			if (ResultType != Type::Float4) return std::nullopt;
		}
		else if (MIR::MatchesAny(Instruction, MIR::ETransform::TransformPosition, MIR::ETransform::TransformDirection, MIR::ETransform::TransformNormal))
		{
			if (ResultType != Type::Float3) return std::nullopt;
			Same(1, Type::Float3);
		}
		else if (MIR::Matches(Instruction, MIR::EParameter::Parameter))
		{
			if (ResultType != Type::Float && ResultType != Type::Float4) return std::nullopt;
		}
		else if (MIR::MatchesAny(Instruction, MIR::FCollectionParameter{}, MIR::ECustomData::PrimitiveCustomData, MIR::ECustomData::InstanceCustomData))
		{
			if (!bNumeric) return std::nullopt;
		}
		else if (MIR::Matches(Instruction, MIR::FConstant{}))
		{
			if (!bNumeric) return std::nullopt;
		}
		else if (MIR::Matches(Instruction, MIR::EParameter::TextureParameter))
		{
			if (ResultType != Type::Texture2D && ResultType != Type::TextureCube) return std::nullopt;
		}
		else if (MIR::Matches(Instruction, MIR::EExternal::UVChannel))
		{
			if (ResultType != Type::Float2) return std::nullopt;
			Same(1, Type::Float);
		}
		else if (MIR::MatchesAny(Instruction, MIR::ETexture::TextureSampleCube, MIR::ETexture::TextureSample2D))
		{
			if (ResultType != Type::Float4) return std::nullopt;
			Signature.InputCount = 2;
			Signature.Inputs[0] = One(MIR::Matches(Instruction, MIR::ETexture::TextureSampleCube) ? Type::TextureCube : Type::Texture2D);
			Signature.Inputs[1] = One(MIR::Matches(Instruction, MIR::ETexture::TextureSampleCube) ? Type::Float3 : Type::Float2);
			if (ReadMode != EMaterialTextureReadMode::Implicit)
			{
				Signature.InputCount = ReadMode == EMaterialTextureReadMode::Grad ? 4 : 3;
				Signature.Inputs[2] = One(ReadMode == EMaterialTextureReadMode::Grad ? Signature.Inputs[1].front() : Type::Float);
				if (ReadMode == EMaterialTextureReadMode::Grad) Signature.Inputs[3] = Signature.Inputs[1];
			}
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::BlendNormalsRNM))
		{
			if (ResultType != Type::Float3) return std::nullopt;
			Same(2, Type::Float3);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EOperator::Dot, MIR::EOperator::Distance))
		{
			if (ResultType != Type::Float) return std::nullopt;
			Signature.InputCount = 2;
			Signature.Inputs[0] = Signature.Inputs[1] = std::span(Types).first(4);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Length))
		{
			if (ResultType != Type::Float) return std::nullopt;
			Signature.InputCount = 1;
			Signature.Inputs[0] = std::span(Types).first(4);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Cross))
		{
			if (ResultType != Type::Float3) return std::nullopt;
			Same(2, Type::Float3);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Reflect))
		{
			if (!bNumeric || ResultType == Type::Float) return std::nullopt;
			Same(2, ResultType);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EOperator::Add, MIR::EOperator::Subtract, MIR::EOperator::Multiply,
			MIR::EOperator::Divide, MIR::EOperator::Minimum, MIR::EOperator::Maximum))
		{
			if (!bNumeric) return std::nullopt;
			Same(2, ResultType);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EOperator::Normalize, MIR::EOperator::Negate, MIR::EOperator::OneMinus,
			MIR::EOperator::Absolute, MIR::EOperator::Saturate, MIR::EOperator::Sine,
			MIR::EOperator::Cosine, MIR::EOperator::Sqrt, MIR::EOperator::Exp,
			MIR::EOperator::Log, MIR::EOperator::Floor, MIR::EOperator::Ceil,
			MIR::EOperator::Round, MIR::EOperator::Frac, MIR::EOperator::Sign))
		{
			if (!bNumeric) return std::nullopt;
			Same(1, ResultType);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EOperator::Pow, MIR::EOperator::Fmod, MIR::EOperator::Step))
		{
			if (!bNumeric) return std::nullopt;
			Same(2, ResultType);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::SmoothStep))
		{
			if (!bNumeric) return std::nullopt;
			Same(3, ResultType);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EOperator::Clamp, MIR::EOperator::Lerp))
		{
			if (!bNumeric) return std::nullopt;
			Same(3, ResultType);
			if (MIR::Matches(Instruction, MIR::EOperator::Lerp) && ResultType != Type::Float)
			{
				// Previously encoded vector blends can carry a scalar weight.
				static constexpr std::array AlphaTypes{
					std::array{Type::Float, Type::Float2}, std::array{Type::Float, Type::Float3}, std::array{Type::Float, Type::Float4}};
				Signature.Inputs[2] = AlphaTypes[static_cast<size_t>(ResultType) - 1];
			}
		}
		else if (MIR::MatchesAny(Instruction, MIR::EComposite::MakeFloat2, MIR::EComposite::MakeFloat3, MIR::EComposite::MakeFloat4))
		{
			const uint8 Width = static_cast<uint8>(*Instruction.As<MIR::EComposite>())
				- static_cast<uint8>(MIR::EComposite::MakeFloat2) + 2;
			if (ResultType != Types[Width - 1]) return std::nullopt;
			Same(Width, Type::Float);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EComposite::Splat2, MIR::EComposite::Splat3, MIR::EComposite::Splat4))
		{
			const uint8 Width = static_cast<uint8>(*Instruction.As<MIR::EComposite>())
				- static_cast<uint8>(MIR::EComposite::Splat2) + 2;
			if (ResultType != Types[Width - 1]) return std::nullopt;
			Same(1, Type::Float);
		}
		else if (MIR::Matches(Instruction, MIR::FSwizzle{}))
		{
			if (!bNumeric) return std::nullopt;
			Signature.InputCount = 1;
			Signature.Inputs[0] = std::span(Types).first(4);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::DecodeNormalRG))
		{
			if (ResultType != Type::Float3) return std::nullopt;
			Same(1, Type::Float2);
		}
		else
		{
			return std::nullopt;
		}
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

	static auto ResolveStages(MIR::FOperationView Instruction,
		EMaterialProgramValueType ResultType,
		std::span<const FMaterialValueSemantics> Inputs)
		-> std::optional<FMaterialValueSemantics>
	{
		using Stage = EMaterialEvaluationStage;
		const FMaterialValueSemantics Result{ResultType};
		if (const auto* Call = Instruction.As<MIR::FShaderFunctionCall>())
			return WithStages(Result, Inputs, Call->GetDefinition().Result.Stages);
		if (MIR::Matches(Instruction, MIR::FVertexInterpolator{}))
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
		if (MIR::MatchesAny(Instruction, MIR::EOperator::Dot, MIR::EOperator::Distance)
			&& Inputs[0].Type != Inputs[1].Type) return std::nullopt;
		if (MIR::Matches(Instruction, MIR::EExternal::VertexNormal))
			return WithStages(Result, Inputs, Stage::Vertex);
		if (MIR::MatchesAny(Instruction, MIR::EExternal::CameraVector, MIR::EExternal::ScreenPosition,
			MIR::ESceneTexture::SceneTexture, MIR::ESceneTexture::SceneDepth, MIR::EOperator::DecodeNormalRG,
			MIR::EOperator::BlendNormalsRNM)
			|| (Instruction.As<MIR::FTextureRead>() && Instruction.As<MIR::FTextureRead>()->Mode != EMaterialTextureReadMode::Level))
			return WithStages(Result, Inputs, Stage::Pixel);
		return WithStages(Result, Inputs);
	}

	auto ResolveMaterialProgramNodeSemantics(MIR::FOperationView Instruction,
		EMaterialProgramValueType ResultType,
		std::span<const FMaterialValueSemantics> Inputs)
		-> std::optional<FMaterialValueSemantics>
	{
		const auto Signature = GetMaterialProgramNodeSignature(Instruction, ResultType);
		if (!Signature || Inputs.size() != Signature->InputCount) return std::nullopt;
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
			if (!IsValidMaterialValueSemantics(Inputs[Index])
				|| !std::ranges::contains(Signature->Inputs[Index], Inputs[Index].Type))
				return std::nullopt;
		return ResolveStages(Instruction, ResultType, Inputs);
	}

	auto MaterialBuildPrivate::GetInstructionSignature(const MIR::FValue& Node) -> std::optional<FMaterialProgramNodeSignature>
	{
		auto Signature = GetMaterialProgramNodeSignature(Node.GetOperation(), Node.ResultType);
		if (!Signature || Signature->InputCount != Node.GetUses().size()) return std::nullopt;
		return Signature;
	}

	auto MaterialBuildPrivate::ValidateInstruction(const MIR::FValue& Node, const FMaterialProgramNodeSignature& Signature,
		const MIR::FValueList& Nodes, std::span<const uint32> PreviousDepths, uint32& Depth)
		-> std::expected<EMaterialEvaluationStage, std::string>
	{
		std::array<FMaterialValueSemantics, MaterialProgramMaxNodeInputCount> Inputs;
		Depth = 1;
		for (uint32 Slot = 0; Slot < Node.GetUses().size(); ++Slot)
		{
			const auto Index = Node.GetUses()[Slot];
			if (Index >= PreviousDepths.size()) return std::unexpected("Material IR inputs must refer to an earlier expression.");
			const auto& Input = Nodes[Index];
			if (!std::ranges::contains(Signature.Inputs[Slot], Input.ResultType))
				return std::unexpected("Expression input has an incompatible type.");
			Depth = std::max(Depth, PreviousDepths[Index] + 1);
			Inputs[Slot] = Input.GetSemantics();
		}
		if (Depth > MaterialProgramMaxDepth) return std::unexpected("Expression Build exceeds the IR depth bound.");
		if (const auto* Constant = Node.As<MIR::FConstant>())
		{
			const auto& V = Constant->Literal;
			const std::array Values{V.X, V.Y, V.Z, V.W};
			for (uint32 Lane = 0; Lane <= static_cast<uint32>(Node.ResultType); ++Lane)
				if (!std::isfinite(Values[Lane])) return std::unexpected("Expression constant must be finite.");
		}
		else if (MIR::Matches(Node.GetOperation(), MIR::ETexture::TextureSampleCube))
		{
			if (const auto* Direction = Nodes[static_cast<const MIR::FSample&>(Node).Coordinates()].As<MIR::FConstant>();
				Direction && Direction->Literal.X == 0 && Direction->Literal.Y == 0 && Direction->Literal.Z == 0)
				return std::unexpected("TextureCube direction must be nonzero.");
		}
		else if (const auto* Mask = Node.As<MIR::FSwizzle>())
		{
			if (Mask->Length != static_cast<uint32>(Node.ResultType) + 1)
				return std::unexpected("Swizzle selection does not match its result width.");
			for (uint8 Lane = 0; Lane < Mask->Length; ++Lane)
				if (Mask->Components[Lane] > static_cast<uint32>(Nodes[static_cast<const MIR::TUnary<MIR::FSwizzle>&>(Node).Source()].ResultType))
					return std::unexpected("Swizzle selection exceeds the source width.");
		}
		const auto Semantics = ResolveStages(Node.GetOperation(), Node.ResultType, std::span(Inputs).first(Node.GetUses().size()));
		if (!Semantics) return std::unexpected("Expression input has an incompatible value type or evaluation stage.");
		return Semantics->Stages;
	}
}
