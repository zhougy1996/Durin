#pragma once

#include "CoreMinimal.h"

namespace Durin::MaterialNumeric
{
	enum class EOperator : uint8
	{
		Add,
		Subtract,
		Multiply,
		Divide,
		Minimum,
		Maximum,
		Negate,
		OneMinus,
		Absolute,
		Saturate,
		Normalize,
		Clamp,
		Lerp,
		DecodeNormalRG,
		BlendNormalsRNM,
		Sine,
		Cosine,
		Dot,
		Cross,
		Length,
		Distance,
		Pow,
		Sqrt,
		Exp,
		Log,
		Floor,
		Ceil,
		Round,
		Frac,
		Fmod,
		Step,
		SmoothStep,
		Sign,
		Reflect,
	};
}
