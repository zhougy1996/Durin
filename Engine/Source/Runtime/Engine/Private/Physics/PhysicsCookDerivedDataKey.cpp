#include "Physics/PhysicsCookDerivedDataKey.h"

#if DURIN_WITH_EDITOR
#include "DerivedDataBuildDefinition.h"
#include "TargetPlatform.h"

namespace Durin
{
	auto MakePhysicsCookSessionDefinition(EBodySetupCollisionSourceMode Mode,
		uint64 BuilderVersion, uint32 WeldToleranceBits, EAssetPayloadTargetPlatform TargetPlatform) -> std::expected<DerivedData::FBuildDefinition, DerivedData::FBuildDefinitionError>
	{
		const auto Target = ResolveTargetPlatform(static_cast<ECookTargetPlatform>(TargetPlatform));
		if (!Target || !Target->SupportsCollisionPayload())
			return std::unexpected(DerivedData::FBuildDefinitionError{DerivedData::EBuildDefinitionError::InvalidConstant, "TargetPlatform"});
		if (!BuilderVersion) return std::unexpected(DerivedData::FBuildDefinitionError{DerivedData::EBuildDefinitionError::InvalidConstant, "BuilderVersion"});
		DerivedData::FBuildDefinitionBuilder Builder("Durin.Physics.Collision");
		Builder.AddConstant("BuilderVersion", BuilderVersion);
		Builder.AddConstant("TargetPlatform", uint64(TargetPlatform))
			.AddConstant("SourceMode", uint64(Mode))
			.AddConstant("WeldToleranceBits", uint64(WeldToleranceBits)).AddInput("Geometry", "CapturedGeometry");
		return std::move(Builder).Build();
	}
	auto GetPhysicsCookBuildDescriptor() -> DerivedData::FBuildFunctionDescriptor
	{
		return {"Durin.Physics.Collision", PhysicsCollisionBuildFunctionVersion, PhysicsCollisionConstantsSchemaVersion,
			"Physics.CollisionOutput", PhysicsCollisionOutputSchemaVersion,
			DerivedData::FCacheBucket::FromString(PhysicsCollisionCacheBucket)};
	}

}
#endif
