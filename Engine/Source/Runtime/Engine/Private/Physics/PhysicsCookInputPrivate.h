#pragma once

#include "CoreMinimal.h"
#include "Asset/AssetBuildTaskContext.h"
#include "Physics/PhysicsCookHelper.h"
#include "Serialization/MemoryArchive.h"
#if DURIN_WITH_EDITOR
	#include "Asset/PreparedBuild.h"
#endif

namespace Durin::DerivedData
{
	class ICache;
}

namespace Durin::PhysicsPrivate
{
#if DURIN_WITH_EDITOR
	ENGINE_API auto SetAsyncCacheForTests(std::shared_ptr<DerivedData::ICache> Cache) -> void;
	struct FCookLayout;
	using FCookBuildCompletion = AssetPrivate::TPreparedBuild<FCookLayout>;
	auto DispatchCookBuild(const FPhysicsCookInput& Input, DerivedData::IRequestOwner& Owner,
		FCookBuildCompletion::FCallback Completion) -> void;
	auto ConsumeCookBuild(FCookBuildCompletion Completion) -> std::expected<FPhysicsCookResult, std::string>;
#endif

	inline auto HashInput(FByteView Positions, FByteView Indices) -> FXxHash128
	{
		static_assert(std::endian::native == std::endian::little);
		static_assert(sizeof(FVector3f) == 12 && offsetof(FVector3f, y) == 4 && offsetof(FVector3f, z) == 8);
		static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559 && sizeof(uint32) == 4);
		FXxHash128Builder Hash;
		for (const auto& [Bytes, Stride] : {std::pair{Positions, size_t(12)}, std::pair{Indices, size_t(4)}})
		{
			FByteBuffer HeaderStorage;
			FMemoryWriter Header(HeaderStorage); Header.WriteInteger<uint64>(Bytes.size() / Stride); Hash.Update(HeaderStorage);
			Hash.Update(Bytes);
		}
		return Hash.Finalize();
	}
	inline auto CheckCookReservation(uint64 Positions, uint64 Indices, uint64 MaximumWorkingSetBytes) -> bool
	{
		FAssetBuildMemoryEstimate Memory{MaximumWorkingSetBytes};
		return Memory.Add(1, 1024 * 1024) && Memory.Add(Positions, 512) && Memory.Add(Indices, 192);
	}
	inline auto CheckCookInput(uint64 Positions, uint64 Indices, EBodySetupCollisionSourceMode Mode,
		uint64 MaximumWorkingSetBytes) -> std::expected<void, std::string>
	{
		if (Mode != EBodySetupCollisionSourceMode::ConvexHullFromLOD0 && Mode != EBodySetupCollisionSourceMode::TriangleMeshFromLOD0)
			return std::unexpected(MakeAssetBuildDiagnostic("Physics cook source mode is invalid.", "Cook"));
		if (!CheckCookReservation(Positions, Indices, MaximumWorkingSetBytes))
			return std::unexpected(MakeAssetBuildDiagnostic("Physics cook input and working set exceed the reservation.", "Cook"));
		if (!Positions || !Indices || Indices % 3)
			return std::unexpected(MakeAssetBuildDiagnostic(std::format("Physics cook input is malformed ({} vertices, {} indices).", Positions, Indices), "Cook"));
		return {};
	}
}
