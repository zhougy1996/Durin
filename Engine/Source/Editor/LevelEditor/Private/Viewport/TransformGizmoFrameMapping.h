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
		const FTransform& Reference;
		FVector3 ScaleRatio{1.0};
		bool bRotatePerObject;

		FFrameMapping(const FTransform& Frame, const FTransform& Reference, bool bRotatePerObject)
			: Basis(Frame), Reference(Reference), bRotatePerObject(bRotatePerObject)
		{
			Basis.Scale3D = FVector3(1.0);
			if (Frame.Scale3D != Reference.Scale3D)
			{
				ScaleRatio = Frame.Scale3D / Reference.Scale3D;
				if (!bRotatePerObject) Scale = Math::ScaleMatrix(ScaleRatio);
			}
		}

		bool ToWorld(const FTransform& Relative, FTransform& World) const
		{
			auto Local = Relative;
			if (Scale && !TryMakeTransformFromMatrix(*Scale * Relative.ToMatrix(), Local)) return false;
			if (bRotatePerObject)
			{
				World = Local;
				World.Translation = Basis.Translation + Reference.Rotation * Relative.Translation;
				World.Rotation = Basis.Rotation * Relative.Rotation;
				World.Scale3D *= ScaleRatio;
			}
			else World = FTransform::Combine(Basis, Local);
			return true;
		}
	};
}
