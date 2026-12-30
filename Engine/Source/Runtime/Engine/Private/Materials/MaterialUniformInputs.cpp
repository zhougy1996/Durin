#include "Materials/MaterialUniformInputs.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	FMaterialUniformInputs::FMaterialUniformInputs(FUniformProgram InProgram)
		: Program(std::move(InProgram))
	{
		if (!Program) return;
		// Finite publication reserves infinity for an unwritten input. It never reaches execution.
		Missing = Program->NumericParameters.size();
		Numeric.resize(Missing, FLanes{std::numeric_limits<float>::infinity()});
		Textures.resize(Program->TextureParameters.size());
	}

	auto FMaterialUniformInputs::SetParameter(const FMaterialInputIndex& Input, const FMaterialParameterValue& Value) -> bool
	{
		if (!Program || !Program->Matches(Input, Value)) return false;
		if (Input.IsTexture())
		{
			const auto& Texture = Value.GetTexture();
			if (!Texture.IsValid()) return false;
			Textures[Input.Index] = Texture;
			return true;
		}
		FVector4 Vector;
		switch (Input.Type)
		{
		case EMaterialParameterType::Scalar: Vector = FVector4(Value.GetScalar(), 0, 0, 0); break;
		case EMaterialParameterType::Vector2: Vector = FVector4(Value.GetVector2(), 0, 0); break;
		case EMaterialParameterType::Vector: Vector = FVector4(Value.GetVector(), 0); break;
		case EMaterialParameterType::Vector4: Vector = Value.GetVector4(); break;
		default: return false;
		}
		FLanes Packed;
		for (uint32 Lane = 0; Lane < Packed.size(); ++Lane)
		{
			if (!(std::abs(Vector[Lane]) <= std::numeric_limits<float>::max())) return false;
			Packed[Lane] = static_cast<float>(Vector[Lane]);
		}
		if (!std::isfinite(Numeric[Input.Index][0])) --Missing;
		Numeric[Input.Index] = Packed;
		return true;
	}
}
