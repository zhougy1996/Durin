#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Physics/PhysicsDerivedData.h"
#include "DerivedDataBuildDefinition.h"

namespace Durin
{
	inline constexpr uint32 PhysicsCollisionOutputSchemaVersion = 3;
	inline constexpr uint32 PhysicsCollisionBuildFunctionVersion = 3;
	inline constexpr uint32 PhysicsCollisionConstantsSchemaVersion = 3;
	// Bucket identity is stable; definition keys intentionally invalidate old entries.
	inline constexpr std::string_view PhysicsCollisionCacheBucket =
		"StaticMeshCollision";
	ENGINE_API auto MakePhysicsCookSessionDefinition(EBodySetupCollisionSourceMode Mode,
		uint64 BuilderVersion, uint32 WeldToleranceBits = 0,
		EAssetPayloadTargetPlatform TargetPlatform = EAssetPayloadTargetPlatform::Win64)
		-> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>;
	ENGINE_API auto GetPhysicsCookBuildDescriptor() -> DerivedData::FBuildFunctionDescriptor;
}
#endif
