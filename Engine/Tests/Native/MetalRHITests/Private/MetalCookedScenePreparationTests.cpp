#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRenderingEnvironment.h"
#include "../../MaterialTestCompilation.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialShaderMap.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Shader/MaterialShader.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Materials/Material.h"
#include "Modules/ModuleManager.h"
#include "Shader/IShaderBuildModule.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialInstance.h"
#include "MetalShaderStatistics.h"
#include "Misc/FileHelper.h"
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
		auto* Source = NewObject<DMaterial>();
		AddToRoot(Source);
		constexpr auto Level = ERHIFeatureLevel::ES3_1;
		FMaterialCompilerEnvironment Environment;
		const auto BuiltEnvironment = BuildDefaultMaterialCompilerEnvironment(Environment, MetalLibraryShaderTarget);
		ASSERT_TRUE(BuiltEnvironment) << BuiltEnvironment.error();
		Environment.bIncludeEditorPasses = false;
		Environment.FeatureLevel = Level;
		Environment.Quality = GetMaterialQualityLevel();
		auto CompileProgram = [&](DMaterialInterface& Material, FMaterialStaticProperties& Properties) -> std::shared_ptr<const FMaterialShaderMap> {
			Environment.BaseMaterialId = Source->GetStateId();
			auto Snapshot = SnapshotMaterialCompilerInput(Material, Environment);
			if (!Snapshot) return {};
			Properties = Snapshot.Snapshot->StaticProperties;
			return Testing::CompileMaterial(*Snapshot.Snapshot);
		};
		FMaterialStaticProperties Properties, MaskedProperties, InstanceProperties;
		auto Program = CompileProgram(*Source, Properties);
		ASSERT_TRUE(Program);
		auto* InstanceSource = NewObject<DMaterialInstanceConstant>();
		AddToRoot(InstanceSource);
		ASSERT_TRUE(InstanceSource->SetParentEditorOnly(Source));
		auto InstanceProgram = CompileProgram(*InstanceSource, InstanceProperties);
		ASSERT_TRUE(InstanceProgram);
		auto Mask = Properties; Mask.BlendMode = EMaterialBlendMode::Masked; Mask.bTwoSided = true;
		ASSERT_TRUE(Source->SetStaticProperties(Mask));
		auto MaskedProgram = CompileProgram(*Source, MaskedProperties);
		ASSERT_TRUE(MaskedProgram);
		RemoveFromRoot(InstanceSource); MarkObjectHierarchyAsGarbage(InstanceSource);
		RemoveFromRoot(Source); MarkObjectHierarchyAsGarbage(Source); CollectGarbage(Durin::EObjectFlags::Standalone);
		FByteBuffer Fixed;
		const auto Built = BuildCookedShaderLibrary(EShaderTargetPlatform::MacOS, EShaderTargetProfile::Game, Fixed);
		ASSERT_TRUE(Built) << Built.Error;
		const auto Root = std::filesystem::absolute(Testing::CreateTestFixtureDirectory("CompilerFreePreparedMetalScene"));
		std::filesystem::create_directories(Root / "Shaders");
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Fixed, Root / ShaderCookedLibraryRelativePath));
		FModuleManager::Get().UnloadModule("ShaderBuild", true);
		ASSERT_EQ(IShaderBuildModule::Get(), nullptr);
		ShutdownShaderData();
		ASSERT_TRUE(InitializeShaderData(FShaderDataConfiguration::Cooked(Root, EShaderTargetPlatform::MacOS)));
		Testing::FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
		{
			Testing::FScopedRenderingEnvironment Rendering;
			const auto& Types = FShaderType::GetTypeList();
			const auto Fragment = std::ranges::find_if(Types, [](auto* Type) {
				return Type->GetName() == "FSurfaceFragmentShader";
			});
			ASSERT_NE(Fragment, Types.end());
			const auto* Factory = FStaticMeshBatchBinding::StaticType();
			ASSERT_TRUE(Factory);
			FMaterialShaderTypes Pass;
			ASSERT_TRUE(Pass.SelectMeshPass(*Factory, static_cast<const FMeshMaterialShaderType&>(**Fragment)));
			EnqueueRenderCommand("LoadCookedMetalMaterials", [&](FRHICommandListImmediate& Commands) {
				FMetalShaderCreationScope Creations;
				for (const auto& Map : {Program, MaskedProgram, InstanceProgram})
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
			Program.reset();
			MaskedProgram.reset();
			InstanceProgram.reset();
		}
		ShutdownShaderData();
	}
}
