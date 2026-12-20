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

	inline auto BuildStaticMeshInstanceIndex(std::span<const FStaticMeshRenderInstance> Instances)
		-> std::optional<std::unordered_map<uint32, size_t>>
	{
		if (Instances.size() > MaximumStaticMeshRenderInstances) return {};
		std::unordered_map<uint32, size_t> Index;
		Index.reserve(Instances.size());
		for (const auto& Instance : Instances)
		{
			FMatrix Inverse;
			const auto& Transform = Instance.LocalToPrimitive;
			if (Instance.Id == 0 || !Index.emplace(Instance.Id, Index.size()).second || !Instance.CustomData.IsValid()
				|| !Math::IsFinite(Transform) || !Math::TryInverse(Transform, Inverse)
				|| Transform[0][3] != 0.0 || Transform[1][3] != 0.0 || Transform[2][3] != 0.0
				|| Transform[3][3] != 1.0) return {};
		}
		return Index;
	}
}
