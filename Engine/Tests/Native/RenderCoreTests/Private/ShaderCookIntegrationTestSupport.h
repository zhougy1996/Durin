#include "Materials/MaterialShaderMap.h"
#include "ShaderCore.h"
#include "Shader/ShaderMapPreparation.h"
#pragma once

#include "HAL/PlatformLibrary.h"
#include "HAL/PlatformProcess.h"
#include "NativeRHIBackendTestSupport.h"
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
#include "Shader/MaterialShader.h"
#include "VertexFactory.h"
#include "gtest/gtest.h"

namespace Durin
{
	static auto QualifyCompleteGameLibrary(bool Metal) -> void
	{
	Durin::Testing::FScopedRHIBackendOverride Backend(Metal ? "metal" : "vulkan");
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		FShaderOperationResult Error;
		FShaderCompletion ShaderResult;
		std::string MountError;
		ASSERT_TRUE(FMountPaths::InitDefaultMountPoints(&MountError)) << MountError;
		ASSERT_TRUE(FModuleManager::Get().LoadModule("RenderCore"));
		const auto RendererPath = std::filesystem::u8path(FPlatformProcess::ExecutablePath()).parent_path()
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


		const std::array<std::string_view, 4> FragmentNames{
			"FSurfaceFragmentShader", "FGBufferFragmentShader", "FSurfaceMaskedShadowFragmentShader", "FSurfaceOpaqueShadowFragmentShader"};
		std::array<const FShaderType*, 4> FragmentTypes{};
		std::array<std::vector<FShaderCode>, 3> MaterialStages;
		for (size_t Pass = 0; Pass < FragmentNames.size(); ++Pass)
		{
			const auto& Types = FShaderType::GetTypeList();
			const auto Found = std::ranges::find_if(Types, [&](const auto* Type) { return Type->GetName() == FragmentNames[Pass]; });
			ASSERT_NE(Found, Types.end());
			FragmentTypes[Pass] = *Found;
			if (Pass == 3) continue;
			FShaderMapBase Compiled;
			FShaderCompileOptions Options;
			Options.Target = Metal ? MetalLibraryShaderTarget : VulkanShaderTarget;
			Options.bForceRecompile = true;
			Options.Macros.emplace_back("DURIN_MATERIAL_BLEND_MODE", Pass == 2 ? "1" : "0");
			Options.Macros.emplace_back("DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS", std::to_string(std::bit_cast<uint32>(0.4f)));
			ASSERT_TRUE((ShaderResult = InitializeShaderMapFromTypesSync(Compiled, std::span(&FragmentTypes[Pass], 1), Options))) << ShaderResult.Error;
			MaterialStages[Pass].push_back(Compiled.GetCode()->GetCompiledShader(0));
		}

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
		const size_t FactoryRequests = std::ranges::count_if(Requests,
			[](const auto& Request) { return Request.Owner == "MeshVertexFactory"; });
		EXPECT_EQ(FactoryRequests, 6u);
		EXPECT_GT(Requests.size(), FactoryRequests);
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
		FModuleManager::Get().ShutdownModule("ShaderBuild");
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
			FShaderMapBase RuntimeMap;
			ASSERT_TRUE((Error = RuntimeMap.Initialize(RuntimeTypes, RuntimeOutput)))
				<< Request.Name << ": " << std::string(Error.error());
			if (Request.Owner == "MeshVertexFactory")
			{
				const auto& Factories = FVertexFactoryType::GetTypeList();
				const auto Factory = std::ranges::find_if(Factories, [&](const auto* Type) {
					return Request.Name.starts_with(std::format("MeshVertex.{}.", Type->GetName()));
				});
				ASSERT_NE(Factory, Factories.end());
				FMeshMaterialShaderMap Map;
				FMaterialShaderTypes VertexStages;
				for (const auto* Type : RuntimeTypes) VertexStages.AddShaderType(Type);
				ASSERT_TRUE((ShaderResult = FMeshMaterialShaderMap::TryCompileSync({
					.Identity = {.ProgramIdentity = {.Digest = {.HashLow = 17, .HashHigh = 23}}},
					.Target = (Metal ? MetalLibraryShaderTarget : VulkanShaderTarget),
					.VertexFactoryType = *Factory,
					.ShaderTypes = VertexStages,
					.FixedShaderRuntimeRequest = Request.Name,
					.bCreateRHIShaders = false}, Map))) << Request.Name << ": " << ShaderResult.Error;
				EXPECT_TRUE(Map);
				const size_t Pass = static_cast<size_t>(Request.Name.back() - '0');
				ASSERT_LT(Pass, 4u);
				const FMaterialShaderMapId Program{.Digest = {.HashLow = 17, .HashHigh = 23}};
				const size_t FragmentPass = Pass == 3 ? 1 : Pass;
				const std::array<const FShaderType*, 2> ComposedTypes{
					RuntimeTypes.front(), FragmentTypes[FragmentPass]};
				std::vector<FMaterialShaderEntryRequest> Entries;
				std::vector<FShaderCode> ComposedStages;
				for (const auto* Type : ComposedTypes)
				{
					const auto* Description = FindMaterialShaderEntry(Type->GetName());
					ASSERT_NE(Description, nullptr);
					FMaterialShaderEntryRequest Entry{.Shader = {
						.Material = {.ProgramIdentity = Program}, .ShaderType = std::string(Type->GetName()),
						.EntryPoint = std::string(Type->GetEntryPoint()), .Target = (Metal ? MetalLibraryShaderTarget : VulkanShaderTarget),
						.Frequency = Type->GetFrequency(), .PassContractVersion = MaterialProgramFormatVersion,
						.OutputLayout = GetMaterialShaderOutputLayout(*Description, {})}};
					if (Description->VertexFactory) Entry.Mesh = FMaterialMeshPermutation{.VertexFactoryType = std::string((*Factory)->GetName())};
					Entries.push_back(std::move(Entry));
				}
				ComposedStages = {RuntimeOutput.CompiledShaders.front(), MaterialStages[FragmentPass].front()};
                for (size_t I = 0; I < Entries.size(); ++I) {
                    const auto Schema = BuildMaterialParameterSchema(Entries[I].Shader.ShaderType, {}, {});
                    ASSERT_TRUE(Schema); Entries[I].ParameterSchemaIdentity = Schema->Identity;
                    const auto Logical = ValidateMaterialShaderBindings(ComposedStages[I].Reflection, Entries[I].Shader.ShaderType,
                        Entries[I].Shader.Frequency, {}, {});
                    ASSERT_TRUE(Logical); Entries[I].Bindings = *Logical;
                    Entries[I].ParameterMapIdentity = GetMaterialParameterMapIdentity(Entries[I], ComposedStages[I]);
                }
				if (MaterialShaderIdentityLess(Entries[1].Shader, Entries[0].Shader))
				{
					std::swap(Entries[0], Entries[1]); std::swap(ComposedStages[0], ComposedStages[1]);
				}
				auto Accepted = std::make_shared<FMaterialShaderMap>();
				Accepted->ShaderMapId = Program;
				Accepted->Target = Entries.front().Shader.Target;
				Accepted->CompilationOutput.Entries = std::move(Entries);
				for (size_t Index = 0; Index < ComposedStages.size(); ++Index)
					Accepted->CompiledShaders.push_back({std::move(ComposedStages[Index]), Accepted->CompilationOutput.Entries[Index].GetVariant()});
				auto ComposedShaderTypes = VertexStages;
				ComposedShaderTypes.AddShaderType(ComposedTypes[1]);
				ASSERT_TRUE((ShaderResult = FMeshMaterialShaderMap::TryCompileSync({
					.Identity = {.ProgramIdentity = Program}, .Target = (Metal ? MetalLibraryShaderTarget : VulkanShaderTarget),
					.VertexFactoryType = *Factory, .MeshPassKey = static_cast<uint32>(Pass),
					.ShaderTypes = ComposedShaderTypes, .FixedShaderRuntimeRequest = Request.Name,
					.AcceptedMap = Accepted, .bUseFixedVertexStage = Pass == 2, .bCreateRHIShaders = false}, Map))) << Request.Name << ": " << ShaderResult.Error;
				if (Pass == 2)
				{
					auto OpaqueTypes = VertexStages;
					OpaqueTypes.AddShaderType(FragmentTypes[3]);
					ASSERT_TRUE((ShaderResult = FMeshMaterialShaderMap::TryCompileSync({
						.Identity = {.ProgramIdentity = Program}, .Target = (Metal ? MetalLibraryShaderTarget : VulkanShaderTarget),
						.VertexFactoryType = *Factory, .MeshPassKey = 2,
						.ShaderTypes = OpaqueTypes, .FixedShaderRuntimeRequest = Request.Name,
						.FixedFragmentRuntimeRequest = "Surface.OpaqueShadow",
						.bCreateRHIShaders = false}, Map))) << ShaderResult.Error;
				}
			}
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
