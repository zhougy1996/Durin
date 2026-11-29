#include "Modules/ModuleManager.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/GlobalShader.h"
#include "RHIGlobals.h"
#include "Collision/CollisionDebugSubsystem.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "Materials/MaterialParameterCollection.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildSession.h"
#include "Physics/PhysicsBuildFunction.h"
#include "Materials/MaterialTranslation.h"
#include "Materials/MaterialShaderMap.h"
#endif

namespace Durin
{
	// Publishes native Engine services before any host initializes a World.
	class FEngineModule : public IModuleInterface
	{
	public:
		auto SupportsDynamicReloading() const -> bool override { return false; }
		auto StartupModule() -> void override
		{
			RHIReleaseResourcesHandle = GetRHIReleaseResourcesDelegate().AddLambda([] { GetGlobalShaderMap().Shutdown_RenderThread(); });
#if DURIN_WITH_EDITOR
			(void)DerivedData::GetBuild();
#endif
			WorldPartition = std::make_unique<FWorldSubsystemRegistration>(FSubsystemDescriptor{
				.Type = DWorldPartitionSubsystem::StaticClass(), .Provider = FModuleStartup::GetModuleName()});
			CollisionDebug = std::make_unique<FWorldSubsystemRegistration>(FSubsystemDescriptor{
				.Type = DCollisionDebugSubsystem::StaticClass(), .Provider = FModuleStartup::GetModuleName()});
			MaterialParameterCollections = std::make_unique<FWorldSubsystemRegistration>(FSubsystemDescriptor{
				.Type = DMaterialParameterCollectionSubsystem::StaticClass(),
				.Provider = FModuleStartup::GetModuleName()});
		}
		auto ShutdownModule() -> void override
		{
			FShaderCompilingManager::Get().Shutdown();
			GetRHIReleaseResourcesDelegate().Remove(RHIReleaseResourcesHandle);
			GetGlobalShaderMap().Shutdown_RenderThread();
#if DURIN_WITH_EDITOR
			PhysicsPrivate::ShutdownBuildSessions();
			MaterialBuildPrivate::ReleaseTranslationSession();
			FMaterialShaderMap::ClearCache();
#endif
			MaterialParameterCollections.reset();
			CollisionDebug.reset();
			WorldPartition.reset();
		}
	private:
		FDelegateHandle RHIReleaseResourcesHandle;
		std::unique_ptr<FWorldSubsystemRegistration> WorldPartition;
		std::unique_ptr<FWorldSubsystemRegistration> CollisionDebug;
		std::unique_ptr<FWorldSubsystemRegistration> MaterialParameterCollections;
	};
	IMPLEMENT_MODULE(FEngineModule, Engine)
}
