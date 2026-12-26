#pragma once

#include "HAL/PlatformLibrary.h"
#include "Misc/FilePath.h"
#include "HAL/PlatformProcess.h"
#include "NativeTestEnvironmentVariable.h"
#include "Shader/IShaderBuildModule.h"

#include "Modules/ModuleManager.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "HAL/PlatformMisc.h"
#include "Misc/FileHelper.h"
#include "Misc/MountPaths.h"
#include "Misc/Paths.h"
#include "NativeTestSupport.h"
#include "Shader/ShaderData.h"
#include "Shader/GlobalShader.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"
#include "Shader/Shader.h"
#include "ShaderCore.h"
#include "gtest/gtest.h"

namespace Durin
{
	static auto QualifyCompleteGameLibrary(bool Metal) -> void
	{
	Durin::Testing::FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", Metal ? "metal" : "vulkan");
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		FShaderOperationResult Error;
		std::string MountError;
		ASSERT_TRUE(FMountPaths::InitDefaultMountPoints(&MountError)) << MountError;
		ASSERT_TRUE(FModuleManager::Get().LoadModule("RenderCore"));
		const auto RendererPath = FilePathFromUtf8(FPlatformProcess::ExecutablePath()).parent_path()
			/ std::format("{}{}-Renderer{}", FPlatformMisc::FLibraryPrefix,
				DURIN_RUNTIME_VARIANT, FPlatformMisc::FLibraryExtension);
		const auto RendererLibrary = FPlatformLibrary::Load(RendererPath);
		ASSERT_TRUE(RendererLibrary) << RendererLibrary.error().ToString();
		const FModuleHandle RendererHandle = *RendererLibrary;
		ASSERT_TRUE(FModuleManager::Get().LoadModule("ShaderBuild"));

		std::string CancelledIdentity = "stale";
		const auto CancelledCapture = GetShaderCookInputIdentity(CancelledIdentity, [] { return true; });
		EXPECT_EQ(CancelledCapture.Status, EShaderBuildStatus::Canceled);
		EXPECT_TRUE(CancelledIdentity.empty());

		FShaderCompletion CookCompletion;
		Durin::FByteBuffer First;
		Durin::FByteBuffer Second;
		ASSERT_TRUE(([&] {
			return (CookCompletion = BuildCookedShaderLibrary((Metal ? EShaderTargetPlatform::MacOS : EShaderTargetPlatform::Win64), EShaderTargetProfile::Game, First))
				&& (CookCompletion = BuildCookedShaderLibrary((Metal ? EShaderTargetPlatform::MacOS : EShaderTargetPlatform::Win64), EShaderTargetProfile::Game, Second));
		})()) << CookCompletion.Error;
		EXPECT_EQ(First, Second);

		std::vector<FShaderRuntimeRequest> Requests;
		ASSERT_TRUE((Error = FreezeShaderRuntimeInventory((Metal ? EShaderTargetPlatform::MacOS : EShaderTargetPlatform::Win64), EShaderTargetProfile::Game, Requests))) << std::string(Error.error());
		ASSERT_FALSE(Requests.empty());
		FShaderCookedLibrary Library;
		ASSERT_TRUE((Error = FShaderCookedLibrary::OpenBytes(std::make_shared<const Durin::FByteBuffer>(First), (Metal ? EShaderTargetPlatform::MacOS : EShaderTargetPlatform::Win64), EShaderTargetProfile::Game, Requests, Library))) << std::string(Error.error());
		EXPECT_EQ(Library.GetRecordCount(), Requests.size());

		std::vector<const FShaderType*> RuntimeTypes;
		ASSERT_TRUE((Error = GetShaderRuntimeRequestBuildTypes(Requests.front(), RuntimeTypes))) << std::string(Error.error());
		const std::filesystem::path CookRoot =
			Testing::GetTestWorkDirectory() / "CookedShaderRuntime";
		std::filesystem::create_directories(
			CookRoot / std::filesystem::path(ShaderCookedLibraryRelativePath).parent_path());
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(
			First, CookRoot / ShaderCookedLibraryRelativePath));
		EXPECT_FALSE(FModuleManager::Get().UnloadModule("ShaderBuild"));
		EXPECT_NE(IShaderBuildModule::Get(), nullptr);
		ASSERT_TRUE(FModuleManager::Get().UnloadModule("ShaderBuild", true));
		EXPECT_EQ(IShaderBuildModule::Get(), nullptr);
		ASSERT_TRUE((Error = InitializeShaderData(FShaderDataConfiguration::Cooked(
				std::filesystem::absolute(CookRoot).lexically_normal(),
				Metal ? EShaderTargetPlatform::MacOS : EShaderTargetPlatform::Win64)))) << std::string(Error.error());
		for (const auto& Request : Requests)
		{
			ASSERT_TRUE((Error = GetShaderRuntimeRequestBuildTypes(Request, RuntimeTypes))) << std::string(Error.error());
			FShaderCompilerOutput RuntimeOutput;
			ASSERT_TRUE((Error = LoadCookedShaderRuntimeRequest(Request.Name, RuntimeTypes, RuntimeOutput))) << Request.Name << ": " << std::string(Error.error());
			EXPECT_TRUE(RuntimeOutput);
			for (const auto* Type : RuntimeTypes)
			{
				EXPECT_NE(Type->GetCategory(), EShaderTypeCategory::Material);
				EXPECT_NE(Type->GetCategory(), EShaderTypeCategory::MeshMaterial);
			}
			FShaderMapBase RuntimeMap;
			ASSERT_TRUE((Error = RuntimeMap.Initialize(RuntimeTypes, RuntimeOutput)))
				<< Request.Name << ": " << Error.error();
		}
		class FVerifyCookedGlobals final : public FRunnable
		{
		public:
			auto Run() -> uint32 override
			{
				auto& Map = GetGlobalShaderMap();
				CompileGlobalShaderMap();
				const auto& Types = FGlobalShaderType::GetTypeList();
				const auto Find = [&](std::string_view Name) {
					return std::ranges::find_if(Types, [Name](const auto* Type) { return Type->GetName() == Name; });
				};
				const auto PostProcessVertex = Find("FPostProcessVertexShader");
				EXPECT_NE(PostProcessVertex, Types.end());
				if (PostProcessVertex != Types.end()) EXPECT_TRUE(Map.HasShader(**PostProcessVertex));
				const auto EditorType = Find("FEditorGridVertexShader");
				EXPECT_NE(EditorType, Types.end());
				if (EditorType != Types.end()) EXPECT_FALSE(Map.HasShader(**EditorType));
				Map.Shutdown_RenderThread();
				return 0;
			}
		} Verify;
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Verify, "VerifyCookedGlobals", 0,
			EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_TRUE(Thread);
		Thread->WaitForCompletion();
		ShutdownShaderData();
		EXPECT_TRUE(FPlatformLibrary::Unload(RendererHandle));
	}
}
