#pragma once

#include "CoreMinimal.h"
#include "Math/Operations.h"
#include "Rendering/PrimitiveCustomData.h"

namespace Durin
{
	inline constexpr uint32 MaximumStaticMeshRenderInstances = 4096;

	struct FStaticMeshRenderInstance
	{
		uint32 Id = 0;
		FMatrix LocalToPrimitive{1.0};
		FPrimitiveCustomData CustomData;
		auto operator==(const FStaticMeshRenderInstance&) const -> bool = default;
	};
	using FStaticMeshRenderInstances = std::shared_ptr<const std::vector<FStaticMeshRenderInstance>>;

	inline auto ValidateStaticMeshRenderInstances(std::span<const FStaticMeshRenderInstance> Instances) -> bool
	{
		if (Instances.size() > MaximumStaticMeshRenderInstances) return false;
		std::unordered_set<uint32> Ids;
		for (const auto& Instance : Instances)
		{
			FMatrix Inverse;
			const auto& Transform = Instance.LocalToPrimitive;
			if (Instance.Id == 0 || !Ids.insert(Instance.Id).second || !Instance.CustomData.IsValid()
				|| !Math::IsFinite(Transform) || !Math::TryInverse(Transform, Inverse)
				|| Transform[0][3] != 0.0 || Transform[1][3] != 0.0 || Transform[2][3] != 0.0
				|| Transform[3][3] != 1.0) return false;
		}
		return true;
	}
}
