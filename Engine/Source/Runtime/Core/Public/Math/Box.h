#pragma once

#include "Misc/CoreStd.h"

#include "Math/Operations.h"

namespace Durin
{
	// Accumulates a finite axis-aligned bounding box and tracks whether it contains data.
	struct FBox
	{
		FVector3 Min{0.0};
		FVector3 Max{0.0};
		bool bIsValid = false;

		FBox() = default;
		FBox(const FVector3& InMin, const FVector3& InMax)
			: Min(InMin), Max(InMax), bIsValid(InMin.x <= InMax.x && InMin.y <= InMax.y && InMin.z <= InMax.z)
		{
		}

		auto Reset() -> void
		{
			Min = FVector3(0.0);
			Max = FVector3(0.0);
			bIsValid = false;
		}

		auto AddPoint(const FVector3& Point) -> void
		{
			if (!std::isfinite(Point.x) || !std::isfinite(Point.y) || !std::isfinite(Point.z)) return;
			if (!bIsValid)
			{
				Min = Point;
				Max = Point;
				bIsValid = true;
				return;
			}
			Min = Math::Min(Min, Point);
			Max = Math::Max(Max, Point);
		}

		auto AddBox(const FBox& Other) -> void
		{
			if (!Other.bIsValid) return;
			AddPoint(Other.Min);
			AddPoint(Other.Max);
		}

		// Axis-aligned bounds of an affine transform, including signed scale and shear.
		auto TransformBy(const FMatrix& Matrix) const -> FBox
		{
			if (!bIsValid) return {};
			FVector3 Lower(Matrix[3]), Upper(Matrix[3]);
			for (int Axis = 0; Axis < 3; ++Axis)
			{
				const FVector3 Column(Matrix[Axis]);
				Lower += Math::Min(Column * Min[Axis], Column * Max[Axis]);
				Upper += Math::Max(Column * Min[Axis], Column * Max[Axis]);
			}
			return {Lower, Upper};
		}

		auto GetCenter() const -> FVector3 { return (Min + Max) * 0.5; }
		auto GetExtent() const -> FVector3 { return (Max - Min) * 0.5; }
	};
}
