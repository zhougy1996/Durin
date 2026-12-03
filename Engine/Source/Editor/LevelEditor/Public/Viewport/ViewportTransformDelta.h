#pragma once

#include "Math/Operations.h"
#include "Math/Transform.h"

namespace Durin::LevelEditor
{
	// One consumed handle step: world-space motion and rotation, and additive scale along the handle axes.
	struct FViewportTransformDelta
	{
		FVector3 Translation{0.0};
		FQuat Rotation = FQuatConstants::Identity;
		FVector3 Scale{0.0};

		static FViewportTransformDelta Between(const FTransform& Previous, const FTransform& Next)
		{
			FViewportTransformDelta Delta;
			Delta.Translation = Next.Translation - Previous.Translation;
			if (Next.Rotation != Previous.Rotation)
				Delta.Rotation = Math::Normalize(Next.Rotation * Math::Inverse(Previous.Rotation));
			Delta.Scale = Next.Scale3D - Previous.Scale3D;
			return Delta;
		}

		bool IsIdentity() const
		{
			return Translation == FVector3(0.0) && Rotation == FQuatConstants::Identity && Scale == FVector3(0.0);
		}

		FTransform ApplyTo(FTransform Frame) const
		{
			Frame.Translation += Translation;
			if (Rotation != FQuatConstants::Identity) Frame.Rotation = Math::Normalize(Rotation * Frame.Rotation);
			Frame.Scale3D += Scale;
			return Frame;
		}
	};
}
