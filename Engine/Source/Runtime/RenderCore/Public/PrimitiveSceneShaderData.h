#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "Rendering/PrimitiveCustomData.h"
#include "Math/Operations.h"

namespace Durin
{
	// Zero winding excludes degenerate transforms before drawing. Only parameter packing needs the inverse.
	inline auto GetMeshWinding(const FMatrix& LocalToWorld) -> int8
	{
		const auto D = Math::LinearDeterminant(LocalToWorld);
		if (!Math::IsFinite(LocalToWorld) || !std::isfinite(D) || std::abs(D) <= DoubleSmallNumber) return 0;
		return D < 0.0 ? -1 : 1;
	}

	struct FPersistentPrimitiveIndex
	{
		uint32 Index = INDEX_NONE_U32;
		auto IsValid() const -> bool { return Index != INDEX_NONE_U32; }
		auto operator==(const FPersistentPrimitiveIndex&) const -> bool = default;
	};

	// GPUScene primitive upload layout.
	struct FPrimitiveSceneShaderData
	{
		static constexpr uint32 DataStrideInFloat4s = 25;
		static constexpr uint32 HeaderOffset = 16;
		static constexpr uint32 CustomDataOffset = 17;
		std::array<FVector4f, DataStrideInFloat4s> Data{};
		auto IsActive() const -> bool { return std::bit_cast<uint32>(Data[HeaderOffset].z) != 0; }
		RENDERCORE_API auto SetCustomData(const FPrimitiveCustomData& CustomData) -> void;
	};
	static_assert(sizeof(FPrimitiveSceneShaderData) == 25 * 16);

	class FPrimitiveUniformShaderParametersBuilder
	{
	public:
		auto WorldBounds(const FBox& Value) -> FPrimitiveUniformShaderParametersBuilder& { Bounds = Value; return *this; }
		auto CustomPrimitiveData(const FPrimitiveCustomData& Value) -> FPrimitiveUniformShaderParametersBuilder& { CustomData = Value; return *this; }
		auto InstanceSceneData(uint32 Offset, uint32 Count) -> FPrimitiveUniformShaderParametersBuilder&
		{ InstanceOffset = Offset; InstanceCount = Count; return *this; }
		RENDERCORE_API auto Build(const FMatrix& Transform) const -> std::optional<FPrimitiveSceneShaderData>;
	private:
		FBox Bounds;
		FPrimitiveCustomData CustomData;
		uint32 InstanceOffset = INDEX_NONE_U32;
		uint32 InstanceCount = 0;
	};
}
