#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRenderingEnvironment.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "NativePackageUnloadTestSupport.h"
#include "NativeRenderingThreadEnvironment.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include "Asset/Cook.h"
#include "Asset/Load.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/PackageSerialization.h"
#include "AssetRegistry/Scan.h"
#include "Misc/MountPathTestSupport.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestSupport.h"
#include "Materials/MaterialShaderMap.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Shader/MaterialShader.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Materials/Material.h"
#include "Materials/MaterialDiagnostic.h"
#include "Materials/MaterialProperties.h"
#include <gtest/gtest.h>
#include "Modules/ModuleManager.h"
#include "Shader/IShaderBuildModule.h"
#include "Materials/MaterialInstance.h"
#include "MetalShaderStatistics.h"
#include "Shader/ShaderData.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	TEST(FMetalCookedScenePreparationTests, CookedMaterialStagesLoadWithoutCompiler)
	{
		Testing::FScopedTaskEnvironment Workers({.bGameThreadExecutor = true});
		FModuleManager::Get().LoadModule("RenderCore");
		const auto Root = std::filesystem::absolute(Testing::CreateTestFixtureDirectory("CompilerFreePreparedMetalScene"));
		const auto Output = Root / "Cooked";
		FPackagePath BasePath, InstancePath, MaskedPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/MetalScene/Base", BasePath));
		ASSERT_TRUE(FPackagePath::TryCreate("/MetalScene/Instance", InstancePath));
		ASSERT_TRUE(FPackagePath::TryCreate("/MetalScene/Masked", MaskedPath));
		{
			Testing::FScopedRenderingThread Thread;
			FScopedOfflinePreparation Offline;
			std::filesystem::create_directories(Root / "Authored");
			const std::array Mounts{FMountPoint{.VirtualRoot = "/MetalScene/", .Owner = EMountOwner::Test,
				.Root = Root / "Authored", .bAutoScan = true, .bContentWritable = true}};
			Testing::FScopedMountRegistryFixture Registry(Mounts);
			ASSERT_TRUE(Registry.IsValid());
			DMaterial* Base{};
			DMaterial* Masked{};
			DMaterialInstanceConstant* Instance{};
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(BasePath, Base));
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(InstancePath, Instance));
			ASSERT_TRUE(CreatePackageLeafAssetForTesting(MaskedPath, Masked));
			ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
			auto Properties = Masked->GetStaticProperties();
			Properties.BlendMode = EMaterialBlendMode::Masked;
			Properties.bTwoSided = true;
			ASSERT_TRUE(Masked->SetStaticProperties(Properties));
			ASSERT_TRUE(SavePackage(Base->GetPackage()));
			ASSERT_TRUE(SavePackage(Instance->GetPackage()));
			ASSERT_TRUE(SavePackage(Masked->GetPackage()));
			ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));

			FRendererModule Renderer;
			FModuleTestHarness Lifecycle("MetalCookRenderer");
			Lifecycle.Start(Renderer);
			const FCookRequest Request{.OutputRoot = Output, .TargetPlatform = ECookTargetPlatform::MacOS,
				.TargetProfile = ECookTargetProfile::Game, .ExplicitRoots = {InstancePath, MaskedPath}};
			FCookRunResult Result;
			const auto Cooked = FCookCoordinator().Run(Request, Result);
			Lifecycle.Shutdown();
			ASSERT_TRUE(Cooked) << FormatCookRunError(Result);
			for (const auto& Path : {InstancePath, BasePath, MaskedPath})
				ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
		}
		FModuleManager::Get().UnloadModule("ShaderBuild", true);
		ASSERT_EQ(IShaderBuildModule::Get(), nullptr);
		ShutdownShaderData();
		ASSERT_TRUE(InitializeShaderData(FShaderDataConfiguration::Cooked(Output / "Content", EShaderTargetPlatform::MacOS)));
		Testing::FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		{
			Testing::FScopedRenderingEnvironment Rendering;
			Testing::FScopedAssetRuntimeForTests Runtime;
			ASSERT_TRUE(Runtime.RestartCooked(Output, "MetalScene"));
			ASSERT_TRUE(RefreshAssetRegistry(EAssetRegistryScanMode::FullValidation));
			constexpr auto Level = ERHIFeatureLevel::ES3_1;
			std::vector<std::shared_ptr<const FMaterialShaderMap>> Programs;
			for (const auto& Path : {BasePath, MaskedPath, InstancePath})
			{
				auto* Material = LoadObject<DMaterialInterface>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
				ASSERT_TRUE(Material);
				Material->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
				ASSERT_TRUE(Material->GetGameThreadShaderMap(Level))
					<< FormatMaterialProgramDiagnostics(Material->GetMaterialResourceDiagnostics(Level));
				Programs.push_back(Material->GetGameThreadShaderMap(Level));
				ASSERT_TRUE(Programs.back());
			}
			const auto& Types = FShaderType::GetTypeList();
			const auto Fragment = std::ranges::find(Types, "FSurfaceFragmentShader", &FShaderType::GetName);
			ASSERT_NE(Fragment, Types.end());
			const auto* Factory = FStaticMeshBatchBinding::StaticType();
			ASSERT_TRUE(Factory);
			FMaterialShaderTypes Pass;
			ASSERT_TRUE(Pass.SelectMeshPass(*Factory, static_cast<const FMeshMaterialShaderType&>(**Fragment)));
			EnqueueRenderCommand("LoadCookedMetalMaterials", [&](FRHICommandListImmediate& Commands) {
				FMetalShaderCreationScope Creations;
				for (const auto& Map : Programs)
				{
					FMaterialShaders Stages;
					ASSERT_TRUE(Map->TryGetShaders(Pass, Factory, Stages));
					for (auto Frequency : {EShaderFrequency::Vertex, EShaderFrequency::Fragment})
					{
						auto* Stage = Stages.GetShader(Frequency);
						ASSERT_TRUE(Stage);
						ASSERT_TRUE(Stage->GetOrCreateRHIShader());
					}
				}
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				EXPECT_EQ(Creations.Take().SourceCompileAttempts, 0u);
			});
			FlushRenderingCommands();
			EXPECT_EQ(IShaderBuildModule::Get(), nullptr);
		}
		ShutdownShaderData();
	}
}
