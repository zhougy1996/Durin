#pragma once

#include "Math/Operations.h"
#include "Math/TransformDecomposition.h"

namespace Durin::LevelEditor
{
	inline auto SameTransform(const FTransform& A, const FTransform& B) -> bool
	{
		constexpr double Epsilon = 1.e-8;
		return Math::Length(A.Translation - B.Translation) <= Epsilon
			&& Math::Length(A.Scale3D - B.Scale3D) <= Epsilon
			&& 1.0 - std::abs(Math::Dot(Math::Normalize(A.Rotation), Math::Normalize(B.Rotation))) <= Epsilon;
	}

	struct FFrameMapping
	{
		FTransform Basis;
		std::optional<FMatrix> Scale;

		FFrameMapping(const FTransform& Frame, const FTransform& Reference)
			: Basis(Frame)
		{
			Basis.Scale3D = FVector3(1.0);
			if (Frame.Scale3D != Reference.Scale3D)
				Scale = Math::ScaleMatrix(Frame.Scale3D / Reference.Scale3D);
		}

		bool ToWorld(const FTransform& Relative, FTransform& World) const
		{
			auto Local = Relative;
			if (Scale && !TryMakeTransformFromMatrix(*Scale * Relative.ToMatrix(), Local)) return false;
			World = FTransform::Combine(Basis, Local);
			return true;
		}
	};
}
