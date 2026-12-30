#include "Asset/CookSchema.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshCustomVersion.h"
#include "Collision/CollisionGeometry.h"
#include "Serialization/MemoryArchive.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "StaticMesh/IMeshBuilderModule.h"
#include "StaticMeshDerivedDataKey.h"
#include "StaticMesh/StaticMeshDerivedData.h"
#include "Physics/PhysicsCookDerivedDataKey.h"
#include "DerivedDataBuildDefinition.h"
#endif

namespace Durin
{
	auto DStaticMesh::AppendToClassSchema(FObjectCookContext& Context) -> void
	{
		Context.VersionCoveredClasses.insert("Durin::DStaticMesh");
		Context.UsedCustomVersions.insert(FStaticMeshSourceVersion::Guid);
		AssetPrivate::AppendCookSchemaVersion(Context, "static-mesh", 5);
#if DURIN_WITH_EDITORONLY_DATA
		const auto* Module = IMeshBuilderModule::Get();
		const auto Version = Module ? Module->GetBuildVersion() : 0;
		if (Version)
		{
			FByteBuffer RecipeStorage;
			FMemoryWriter Recipe(RecipeStorage);
			Recipe.WriteInteger<uint64>(Version);
			Recipe.WriteInteger<uint32>(StaticMeshRenderBuildFunctionVersion);
			Recipe.WriteInteger<uint32>(StaticMeshRenderConstantsSchemaVersion);
			Recipe.WriteInteger<uint32>(StaticMeshRenderOutputSchemaVersion);
			Recipe.WriteInteger<uint32>(StaticMeshPayloadSchemaVersion);
			const auto Physics = GetPhysicsCookBuildDescriptor();
			Recipe.WriteInteger<uint64>(FCollisionCookedData::GetBuildVersion());
			Recipe.WriteInteger<uint32>(Physics.Version);
			Recipe.WriteInteger<uint32>(Physics.ConstantsSchema);
			Recipe.WriteInteger<uint32>(Physics.OutputSchema);
			Recipe.WriteInteger<uint32>(PhysicsCollisionPayloadSchemaVersion);
			Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion, "recipe/static-mesh", {}, std::move(RecipeStorage)});
			return;
		}
#endif
		Context.Result = {EObjectCookError::InvalidInput, "Cook recipe provider 'static-mesh' is unavailable."};
	}
}
