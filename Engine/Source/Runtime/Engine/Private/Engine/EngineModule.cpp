#include "Materials/MaterialShaderMapRegistry.h"
#include "Modules/ModuleManager.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilingManager.h"
#endif
#include "Shader/GlobalShader.h"
#include "RHIGlobals.h"
#include "Collision/CollisionDebugSubsystem.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "Materials/MaterialParameterCollection.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildSession.h"
#include "Physics/PhysicsBuildFunction.h"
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
			RHIReleaseResourcesHandle = GetRHIReleaseResourcesDelegate().AddStatic(&ReleaseShaderMaps);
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
#if DURIN_WITH_EDITOR
			FShaderCompilingManager::Get().Shutdown();
#endif
			GetRHIReleaseResourcesDelegate().Remove(RHIReleaseResourcesHandle);
			ReleaseShaderMaps();
#if DURIN_WITH_EDITOR
			PhysicsPrivate::ShutdownBuildSessions();
#endif
			MaterialParameterCollections.reset();
			CollisionDebug.reset();
			WorldPartition.reset();
		}
	private:
		static auto ReleaseShaderMaps() -> void
		{
#if DURIN_WITH_EDITOR
			FShaderCompilingManager::Get().CancelAndDrainShaderMaps();
#endif
			FMaterialShaderMapRegistry::Clear();
			GetGlobalShaderMap().Shutdown_RenderThread();
		}
		FDelegateHandle RHIReleaseResourcesHandle;
		std::unique_ptr<FWorldSubsystemRegistration> WorldPartition;
		std::unique_ptr<FWorldSubsystemRegistration> CollisionDebug;
		std::unique_ptr<FWorldSubsystemRegistration> MaterialParameterCollections;
	};
	IMPLEMENT_MODULE(FEngineModule, Engine)
}
