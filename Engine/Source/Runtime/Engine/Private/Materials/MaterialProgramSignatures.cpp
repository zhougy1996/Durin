#include "Materials/MaterialIR.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionPins.h"

namespace Durin
{
	auto GetMaterialSampleOutputs(FMaterialExpressionTextureSample Sample) -> std::span<const FMaterialSampleOutputDefinition>
	{
		using Output = EMaterialSampleOutput;
		using Type = EMaterialProgramValueType;
		static constexpr std::array Definitions{
			FMaterialSampleOutputDefinition{Output::RGB, "RGB", Type::Float3},
			FMaterialSampleOutputDefinition{Output::R, "R", Type::Float, 0},
			FMaterialSampleOutputDefinition{Output::G, "G", Type::Float, 1},
			FMaterialSampleOutputDefinition{Output::B, "B", Type::Float, 2},
			FMaterialSampleOutputDefinition{Output::A, "A", Type::Float, 3},
			FMaterialSampleOutputDefinition{Output::RGBA, "RGBA", Type::Float4},
			FMaterialSampleOutputDefinition{Output::Texture, "Texture", Type::Texture2D},
		};
		static const auto CubeDefinitions = [] {
			auto Values = Definitions;
			Values.back().Type = Type::TextureCube;
			return Values;
		}();
		const auto& Outputs = Sample.Dimension == EMaterialTextureDimension::TextureCube ? CubeDefinitions : Definitions;
		return std::span{Outputs}.first(Outputs.size() - (Sample.bParameter ? 0 : 1));
	}

	auto GetMaterialSampleOutputs(const MIR::FInstruction& Instruction) -> std::span<const FMaterialSampleOutputDefinition>
	{
		if (!IsMaterialSamplingNode(Instruction)) return {};
		const bool bCube = MIR::MatchesAny(Instruction, MIR::ETexture::TextureSampleCube, MIR::EAuthoring::TextureSampleParameterCube);
		return GetMaterialSampleOutputs(FMaterialExpressionTextureSample{
			bCube ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D,
			std::holds_alternative<MIR::EAuthoring>(Instruction)});
	}

	auto FindMaterialSampleOutput(const MIR::FInstruction& Instruction, int32 OutputIndex) -> const FMaterialSampleOutputDefinition*
	{
		for (const auto& Output : GetMaterialSampleOutputs(Instruction))
			if (static_cast<uint8>(Output.Id) == OutputIndex) return &Output;
		return nullptr;
	}

	auto IsMaterialSamplingNode(const MIR::FInstruction& Instruction) -> bool
	{
		return MIR::Matches(Instruction, MIR::ETexture::TextureSampleCube)
			|| MIR::Matches(Instruction, MIR::EAuthoring::TextureSampleParameterCube)
			|| MIR::Matches(Instruction, MIR::ETexture::TextureSample2D)
			|| MIR::Matches(Instruction, MIR::EAuthoring::TextureSampleParameter2D);
	}

	auto GetMaterialProgramNodeSignature(
		const MIR::FInstruction& Instruction, EMaterialProgramValueType ResultType)
		-> std::optional<FMaterialProgramNodeSignature>
	{
		using Type = EMaterialProgramValueType;
		static constexpr std::array Types{
			Type::Float, Type::Float2, Type::Float3, Type::Float4,
			Type::Texture2D, Type::TextureCube, Type::MaterialAttributes, Type::StaticBool};
		const auto One = [](Type Value) -> std::span<const Type> {
			return {&Types[static_cast<size_t>(Value)], 1};
		};
		const auto ReadMode = MIR::GetTextureReadMode(Instruction);
		if (ReadMode > EMaterialTextureReadMode::Grad) return std::nullopt;
		const bool bNumeric = ResultType >= Type::Float && ResultType <= Type::Float4;
		FMaterialProgramNodeSignature Signature;
		const auto Same = [&](uint8 Count, Type InputType) {
			Signature.InputCount = Count;
			std::fill_n(Signature.Inputs.begin(), Count, One(InputType));
		};
		if (MIR::Matches(Instruction, MIR::FVertexInterpolator{}))
		{
			if (!bNumeric) return std::nullopt;
			Same(1, ResultType);
		}
		else if (MIR::Matches(Instruction, MIR::EAuthoring::StaticBool))
		{
			if (ResultType != Type::StaticBool) return std::nullopt;
		}
		else if (MIR::Matches(Instruction, MIR::EAuthoring::StaticSwitch))
		{
			if (!bNumeric) return std::nullopt;
			Signature.InputCount = 3;
			Signature.Inputs[0] = One(Type::StaticBool);
			Signature.Inputs[1] = Signature.Inputs[2] = One(ResultType);
		}
		else if (MIR::Matches(Instruction, MIR::EAuthoring::QualitySwitch))
		{
			if (!bNumeric) return std::nullopt;
			Same(3, ResultType);
		}
		else if (MIR::Matches(Instruction, MIR::EAuthoring::FeatureLevelSwitch))
		{
			if (!bNumeric) return std::nullopt;
			Same(4, ResultType);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EExternal::WorldPosition, MIR::EExternal::CameraPosition, MIR::EExternal::ProceduralSkyRadiance,
			MIR::EExternal::CameraVector, MIR::EExternal::ObjectPosition, MIR::EExternal::VertexNormal))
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
		else if (MIR::Matches(Instruction, MIR::EAuthoring::TextureCoordinates))
		{
			if (ResultType != Type::Float2) return std::nullopt;
			Same(1, Type::Float);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EAuthoring::TextureSampleParameterCube, MIR::EAuthoring::TextureSampleParameter2D))
		{
			if (ResultType != Type::Float4) return std::nullopt;
			Same(1, MIR::Matches(Instruction, MIR::EAuthoring::TextureSampleParameterCube) ? Type::Float3 : Type::Float2);
			if (ReadMode != EMaterialTextureReadMode::Implicit)
			{
				Signature.InputCount = ReadMode == EMaterialTextureReadMode::Grad ? 3 : 2;
				Signature.Inputs[1] = One(ReadMode == EMaterialTextureReadMode::Grad ? Signature.Inputs[0].front() : Type::Float);
				if (ReadMode == EMaterialTextureReadMode::Grad) Signature.Inputs[2] = Signature.Inputs[0];
			}
		}
		else if (MIR::Matches(Instruction, MIR::EAuthoring::BlendMaterialAttributes))
		{
			if (ResultType != Type::MaterialAttributes) return std::nullopt;
			Signature.InputCount = 3;
			Signature.Inputs[0] = One(Type::MaterialAttributes);
			Signature.Inputs[1] = One(Type::MaterialAttributes);
			Signature.Inputs[2] = One(Type::Float);
			return Signature;
		}
		else if (MIR::Matches(Instruction, MIR::FMakeMaterialAttributes{}))
		{
			if (ResultType != Type::MaterialAttributes) return std::nullopt;
			Signature.InputCount = uint8(FMaterialAttributeDefinitionMap::GetDefinitions().size());
			for (uint8 Index = 0; Index < Signature.InputCount; ++Index)
				Signature.Inputs[Index] = One(GetMaterialSurfaceOutputType(
					FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property));
		}
		else if (MIR::MatchesAny(Instruction, MIR::EAuthoring::GetMaterialAttributes, MIR::EAuthoring::SetMaterialAttributes))
		{
			if (ResultType != Type::MaterialAttributes) return std::nullopt;
			Same(1, Type::MaterialAttributes);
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
			const uint8 Width = static_cast<uint8>(std::get<MIR::EComposite>(Instruction))
				- static_cast<uint8>(MIR::EComposite::MakeFloat2) + 2;
			if (ResultType != Types[Width - 1]) return std::nullopt;
			Same(Width, Type::Float);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EComposite::Splat2, MIR::EComposite::Splat3, MIR::EComposite::Splat4))
		{
			const uint8 Width = static_cast<uint8>(std::get<MIR::EComposite>(Instruction))
				- static_cast<uint8>(MIR::EComposite::Splat2) + 2;
			if (ResultType != Types[Width - 1]) return std::nullopt;
			Same(1, Type::Float);
		}
		else if (MIR::Matches(Instruction, MIR::EAuthoring::AppendVector))
		{
			if (!bNumeric || ResultType == Type::Float) return std::nullopt;
			Signature.InputCount = 2;
			Signature.Inputs[0] = std::span(Types).first(4);
			Signature.Inputs[1] = std::span(Types).first(3);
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
		auto IsSpatial(const FMaterialValueSemantics& Value) -> bool
		{
			return Value.Kind != EMaterialSpatialKind::None;
		}

		auto SameSpatial(const FMaterialValueSemantics& Left,
			const FMaterialValueSemantics& Right) -> bool
		{
			return Left.Kind == Right.Kind && Left.Space == Right.Space;
		}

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

	auto ResolveMaterialProgramNodeSemantics(const MIR::FInstruction& Instruction,
		EMaterialProgramValueType ResultType,
		std::span<const FMaterialValueSemantics> Inputs)
		-> std::optional<FMaterialValueSemantics>
	{
		const auto Signature = GetMaterialProgramNodeSignature(Instruction, ResultType);
		if (!Signature || Inputs.size() != Signature->InputCount) return std::nullopt;
		for (size_t Index = 0; Index < Inputs.size(); ++Index)
			if (!IsValidMaterialValueSemantics(Inputs[Index])
				|| (!std::ranges::contains(Signature->Inputs[Index], Inputs[Index].Type)
					&& !(MaterialNumericInputAllowsScalarBroadcast(Instruction, static_cast<uint32>(Index))
						&& Inputs[Index].Type == EMaterialProgramValueType::Float
						)))
				return std::nullopt;

		const auto ReadMode = MIR::GetTextureReadMode(Instruction);
		FMaterialValueSemantics Result{.Type = ResultType};

		using Kind = EMaterialSpatialKind;
		using Space = EMaterialCoordinateSpace;
		using Stage = EMaterialEvaluationStage;
		const auto NonSpatial = [&](Stage Operation = Stage::Both) {
			if (std::ranges::any_of(Inputs, IsSpatial))
				return std::optional<FMaterialValueSemantics>{};
			return WithStages(Result, Inputs, Operation);
		};

		if (MIR::Matches(Instruction, MIR::FVertexInterpolator{}))
		{
			if (!MaterialStagesContain(Inputs[0].Stages, Stage::Vertex)) return std::nullopt;
			Result = Inputs[0];
			Result.Stages = Stage::Pixel;
			return Result;
		}
		else if (MIR::Matches(Instruction, MIR::EExternal::WorldPosition))
		{
			Result.Kind = Kind::Position; Result.Space = Space::World;
			return WithStages(Result, Inputs);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EExternal::CameraPosition, MIR::EExternal::ObjectPosition))
		{
			Result.Kind = Kind::Position; Result.Space = Space::World;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EExternal::CameraVector))
		{
			Result.Kind = Kind::Direction; Result.Space = Space::World;
			return WithStages(Result, Inputs, Stage::Pixel);
		}
		else if (MIR::Matches(Instruction, MIR::EExternal::VertexNormal))
		{
			Result.Kind = Kind::Normal; Result.Space = Space::World;
			return WithStages(Result, Inputs, Stage::Vertex);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EExternal::ProceduralSkyRadiance, MIR::ESceneTexture::SceneTexture, MIR::ESceneTexture::SceneDepth))
		{
			return WithStages(Result, Inputs, Stage::Pixel);
		}
		else if (MIR::Matches(Instruction, MIR::EExternal::ScreenPosition))
		{
			Result.Kind = Kind::ScreenCoordinate; Result.Space = Space::Screen;
			return WithStages(Result, Inputs, Stage::Pixel);
		}
		else if (MIR::Matches(Instruction, MIR::EExternal::ViewSize))
		{
			return WithStages(Result, Inputs);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EExternal::Time, MIR::FConstant{}, MIR::EParameter::Parameter,
			MIR::FCollectionParameter{}, MIR::ECustomData::PrimitiveCustomData, MIR::ECustomData::InstanceCustomData,
			MIR::EParameter::TextureParameter))
		{
			return WithStages(Result, Inputs);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EExternal::UVChannel, MIR::EAuthoring::TextureCoordinates))
		{
			return NonSpatial();
		}
		else if (MIR::MatchesAny(Instruction, MIR::ETexture::TextureSampleCube, MIR::EAuthoring::TextureSampleParameterCube))
		{
			const uint32 CoordinateSlot = MIR::Matches(Instruction, MIR::ETexture::TextureSampleCube) ? 1 : 0;
			for (uint32 Slot = CoordinateSlot; Slot < Inputs.size(); ++Slot)
				if (IsSpatial(Inputs[Slot]) && Inputs[Slot].Kind != Kind::Direction && Inputs[Slot].Kind != Kind::Normal)
					return std::nullopt;
			return WithStages(Result, Inputs, ReadMode == EMaterialTextureReadMode::Level ? Stage::Both : Stage::Pixel);
		}
		else if (MIR::MatchesAny(Instruction, MIR::ETexture::TextureSample2D, MIR::EAuthoring::TextureSampleParameter2D))
		{
			return NonSpatial(ReadMode == EMaterialTextureReadMode::Level ? Stage::Both : Stage::Pixel);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::DecodeNormalRG))
		{
			if (IsSpatial(Inputs[0])) return std::nullopt;
			Result.Kind = Kind::Normal; Result.Space = Space::Tangent;
			return WithStages(Result, Inputs, Stage::Pixel);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::BlendNormalsRNM))
		{
			if (Inputs[0].Kind != Kind::Normal || Inputs[0].Space != Space::Tangent
				|| !SameSpatial(Inputs[0], Inputs[1])) return std::nullopt;
			Result.Kind = Kind::Normal; Result.Space = Space::Tangent;
			return WithStages(Result, Inputs, Stage::Pixel);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Dot))
		{
			if (Inputs[0].Type != Inputs[1].Type) return std::nullopt;
			if (!IsSpatial(Inputs[0]) && !IsSpatial(Inputs[1])) return NonSpatial();
			if ((Inputs[0].Kind != Kind::Direction && Inputs[0].Kind != Kind::Normal)
				|| (Inputs[1].Kind != Kind::Direction && Inputs[1].Kind != Kind::Normal)
				|| Inputs[0].Space != Inputs[1].Space) return std::nullopt;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Cross))
		{
			if (!IsSpatial(Inputs[0]) && !IsSpatial(Inputs[1])) return NonSpatial();
			if ((Inputs[0].Kind != Kind::Direction && Inputs[0].Kind != Kind::Normal)
				|| (Inputs[1].Kind != Kind::Direction && Inputs[1].Kind != Kind::Normal)
				|| Inputs[0].Space != Inputs[1].Space) return std::nullopt;
			Result.Kind = Kind::Direction; Result.Space = Inputs[0].Space;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Length))
		{
			if (Inputs[0].Kind == Kind::Position
				|| Inputs[0].Kind == Kind::ScreenCoordinate) return std::nullopt;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Distance))
		{
			if (Inputs[0].Type != Inputs[1].Type) return std::nullopt;
			if (!IsSpatial(Inputs[0]) && !IsSpatial(Inputs[1])) return NonSpatial();
			if (!SameSpatial(Inputs[0], Inputs[1])
				|| (Inputs[0].Kind != Kind::Position
					&& Inputs[0].Kind != Kind::ScreenCoordinate)) return std::nullopt;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Reflect))
		{
			if (Inputs[0].Type != Inputs[1].Type) return std::nullopt;
			if (!IsSpatial(Inputs[0]) && !IsSpatial(Inputs[1])) return NonSpatial();
			if (Inputs[0].Kind != Kind::Direction || Inputs[1].Kind != Kind::Normal
				|| Inputs[0].Space != Inputs[1].Space) return std::nullopt;
			Result.Kind = Kind::Direction; Result.Space = Inputs[0].Space;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Add))
		{
			if (!IsSpatial(Inputs[0]) && !IsSpatial(Inputs[1])) return NonSpatial();
			if (Inputs[0].Space != Inputs[1].Space
				&& IsSpatial(Inputs[0]) && IsSpatial(Inputs[1])) return std::nullopt;
			if (Inputs[0].Kind == Kind::Position && Inputs[1].Kind == Kind::Direction)
				Result = Inputs[0];
			else if (Inputs[0].Kind == Kind::Direction && Inputs[1].Kind == Kind::Position)
				Result = Inputs[1];
			else if (Inputs[0].Kind == Kind::Direction && Inputs[1].Kind == Kind::Direction)
				Result = Inputs[0];
			else if (Inputs[0].Kind == Kind::ScreenCoordinate && Inputs[1].Kind == Kind::None)
				Result = Inputs[0];
			else if (Inputs[1].Kind == Kind::ScreenCoordinate && Inputs[0].Kind == Kind::None)
				Result = Inputs[1];
			else return std::nullopt;
			Result.Type = ResultType;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Subtract))
		{
			if (!IsSpatial(Inputs[0]) && !IsSpatial(Inputs[1])) return NonSpatial();
			if (Inputs[0].Kind == Kind::Position && Inputs[1].Kind == Kind::Position
				&& Inputs[0].Space == Inputs[1].Space)
				{ Result.Kind = Kind::Direction; Result.Space = Inputs[0].Space; }
			else if (Inputs[0].Kind == Kind::Position && Inputs[1].Kind == Kind::Direction
				&& Inputs[0].Space == Inputs[1].Space) Result = Inputs[0];
			else if (Inputs[0].Kind == Kind::Direction && Inputs[1].Kind == Kind::Direction
				&& Inputs[0].Space == Inputs[1].Space) Result = Inputs[0];
			else if (Inputs[0].Kind == Kind::ScreenCoordinate
				&& Inputs[1].Kind == Kind::ScreenCoordinate) {}
			else if (Inputs[0].Kind == Kind::ScreenCoordinate
				&& Inputs[1].Kind == Kind::None) Result = Inputs[0];
			else return std::nullopt;
			Result.Type = ResultType;
			return WithStages(Result, Inputs);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EOperator::Multiply, MIR::EOperator::Divide))
		{
			if (!IsSpatial(Inputs[0]) && !IsSpatial(Inputs[1])) return NonSpatial();
			const bool LeftScalar = Inputs[0].Type == EMaterialProgramValueType::Float
				&& !IsSpatial(Inputs[0]);
			const bool RightScalar = Inputs[1].Type == EMaterialProgramValueType::Float
				&& !IsSpatial(Inputs[1]);
			if (MIR::Matches(Instruction, MIR::EOperator::Divide) && !RightScalar) return std::nullopt;
			if (!(LeftScalar ^ RightScalar)) return std::nullopt;
			Result = LeftScalar ? Inputs[1] : Inputs[0]; Result.Type = ResultType;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Negate))
		{
			if (Inputs[0].Kind == Kind::Position
				|| Inputs[0].Kind == Kind::ScreenCoordinate) return std::nullopt;
			Result = Inputs[0]; Result.Type = ResultType;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Normalize))
		{
			if (Inputs[0].Kind == Kind::Position
				|| Inputs[0].Kind == Kind::ScreenCoordinate) return std::nullopt;
			Result = Inputs[0]; Result.Type = ResultType;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::EOperator::Lerp))
		{
			if (IsSpatial(Inputs[2])) return std::nullopt;
			if (!IsSpatial(Inputs[0]) && !IsSpatial(Inputs[1])) return NonSpatial();
			if (!SameSpatial(Inputs[0], Inputs[1])) return std::nullopt;
			Result = Inputs[0]; Result.Type = ResultType;
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::FSwizzle{}))
		{
			if (!IsSpatial(Inputs[0])) return NonSpatial();
			// Payload-specific identity checking is performed by the emitter/IR validator.
			return WithStages(Result, Inputs);
		}
		else if (MIR::Matches(Instruction, MIR::FMakeMaterialAttributes{}))
		{
			if (Inputs.size() != FMaterialAttributeDefinitionMap::GetDefinitions().size()) return std::nullopt;
			for (size_t Index = 0; Index < Inputs.size(); ++Index)
			{
				const auto Expected = GetMaterialSurfaceOutputSemantics(
					FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property);
				if (FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property == EMaterialProperty::MP_WorldPositionOffset)
				{
					if (!IsMaterialWorldPositionOffsetSemantics(Inputs[Index])) return std::nullopt;
					continue;
				}
				if (Inputs[Index].Type != Expected.Type
					|| Inputs[Index].Kind != Expected.Kind
					|| Inputs[Index].Space != Expected.Space
					|| !MaterialStagesContain(Inputs[Index].Stages, Expected.Stages))
					return std::nullopt;
			}
			Result.Stages = Stage::Both;
			return Result;
		}
		else if (MIR::MatchesAny(Instruction, MIR::EAuthoring::GetMaterialAttributes, MIR::EAuthoring::SetMaterialAttributes))
		{
			return WithStages(Result, Inputs, Stage::Pixel);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EAuthoring::FunctionInput, MIR::EAuthoring::FunctionOutput, MIR::EAuthoring::FunctionCall))
		{
			return WithStages(Result, Inputs);
		}
		else if (MIR::MatchesAny(Instruction, MIR::ETransform::TransformPosition, MIR::ETransform::TransformDirection, MIR::ETransform::TransformNormal))
		{
			const auto& Spaces = std::get<MIR::FTransform>(Instruction).Spaces;
			if (Spaces.Source == Spaces.Destination
				|| Spaces.Source == Space::None || Spaces.Destination == Space::None
				|| Spaces.Source == Space::Screen || Spaces.Destination == Space::Screen)
				return std::nullopt;
			const Kind Expected = MIR::Matches(Instruction, MIR::ETransform::TransformPosition) ? Kind::Position
				: MIR::Matches(Instruction, MIR::ETransform::TransformDirection) ? Kind::Direction : Kind::Normal;
			if (Inputs[0].Kind != Expected || Inputs[0].Space != Spaces.Source
				|| (Expected == Kind::Position && (Spaces.Source == Space::Tangent
					|| Spaces.Destination == Space::Tangent))) return std::nullopt;
			Result.Kind = Expected; Result.Space = Spaces.Destination;
			const bool bTangent = Spaces.Source == Space::Tangent
				|| Spaces.Destination == Space::Tangent;
			return WithStages(Result, Inputs, bTangent ? Stage::Pixel : Stage::Both);
		}
		else if (MIR::MatchesAny(Instruction, MIR::EOperator::Minimum, MIR::EOperator::Maximum, MIR::EOperator::OneMinus,
			MIR::EOperator::Absolute, MIR::EOperator::Saturate, MIR::EOperator::Clamp,
			MIR::EOperator::Sine, MIR::EOperator::Cosine, MIR::EOperator::Pow,
			MIR::EOperator::Sqrt, MIR::EOperator::Exp, MIR::EOperator::Log,
			MIR::EOperator::Floor, MIR::EOperator::Ceil, MIR::EOperator::Round,
			MIR::EOperator::Frac, MIR::EOperator::Fmod, MIR::EOperator::Step,
			MIR::EOperator::SmoothStep, MIR::EOperator::Sign, MIR::EComposite::MakeFloat2,
			MIR::EComposite::MakeFloat3, MIR::EComposite::MakeFloat4, MIR::EComposite::Splat2,
			MIR::EComposite::Splat3, MIR::EComposite::Splat4, MIR::EAuthoring::AppendVector))
		{
			return NonSpatial();
		}
		else if (MIR::MatchesAny(Instruction, MIR::EAuthoring::BlendMaterialAttributes, MIR::EAuthoring::StaticBool, MIR::EAuthoring::StaticSwitch,
			MIR::EAuthoring::QualitySwitch, MIR::EAuthoring::FeatureLevelSwitch))
		{
			// Authoring-only operations must be eliminated before IR validation.
			return std::nullopt;
		}
		return std::nullopt;
	}
}
