#pragma once

#include "CoreMinimal.h"
#include "Engine/ProjectConfig.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Project/Project.h"
#include "Shader/IShaderBuildModule.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FScopedCookProject
	{
	public:
		FScopedCookProject() : PreviousProject(GetCurrentProject() ? GetCurrentProject()->ProjectFile : ""), PreviousFile(FPaths::ProjectFile()) {}
		~FScopedCookProject()
		{
			EXPECT_TRUE(InitializeCurrentProject({.bOpenProjectBrowser = PreviousProject.empty(), .RequestedProjectFile = PreviousProject,
				.bRecordInteractiveHistory = false}));
			EXPECT_TRUE(FPaths::SetProjectFile(PreviousFile));
			std::string Error;
			EXPECT_TRUE(ReloadProjectConfig(Error)) << Error;
		}
		auto Open(const std::filesystem::path& Root, std::string_view Settings) -> void
		{
			const std::string Descriptor = R"({"ProjectName":"CookPrimaryFixture"})";
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Descriptor)), Root / "Fixture.dproject"));
			std::filesystem::create_directories(Root / "Configs");
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Settings)), Root / "Configs/Project.yaml"));
			Reopen(Root);
		}

		auto Reopen(const std::filesystem::path& Root) -> void
		{
			const auto Result = InitializeCurrentProject({.RequestedProjectFile = (Root / "Fixture.dproject").generic_string(), .bRecordInteractiveHistory = false});
			ASSERT_TRUE(Result) << Result.error().Message;
			std::string Error;
			ASSERT_TRUE(ReloadProjectConfig(Error)) << Error;
		}
	private:
		std::string PreviousProject, PreviousFile;
	};


	class FCookShaderStub final : public Durin::IShaderBuildModule
	{
	public:
		uint32 Libraries = 0;
		Durin::FShaderCompletion InputCompletion;
		Durin::FShaderCompletion LibraryCompletion;
		auto GetBuildVersion() const -> uint64 override { return 0x123456789abcdef0ull; }
		auto GetCompileAdapterVersion() const -> Durin::FShaderCompileAdapterVersion override { return {3, 2, 6}; }
		auto CompileMounted(std::string_view, const Durin::FShaderCompileOptions&, Durin::FShaderBuildRequestOptions, Durin::FShaderBuildCompletion)
			-> Durin::FShaderBuildHandle override
		{ ADD_FAILURE() << "Unexpected Shader job preparation in Cook fixture."; return {}; }
		auto CompileGenerated(Durin::FGeneratedShaderCompileRequest, Durin::FShaderBuildRequestOptions, Durin::FShaderBuildCompletion)
			-> Durin::FShaderBuildHandle override
		{ ADD_FAILURE() << "Unexpected Shader job preparation in Cook fixture."; return {}; }
		auto GetCompilerEnvironmentIdentity() -> std::string override { return "cook-fixture-compiler-v1"; }
		auto GetCookInputIdentity(std::string& OutIdentity,
			const std::function<bool()>& IsCancelled) -> Durin::FShaderCompletion override
		{
			OutIdentity.clear();
			if (IsCancelled && IsCancelled())
				return Durin::FShaderCompletion::Canceled();
			if (!InputCompletion) return InputCompletion;
			OutIdentity = "cook-fixture-input-v1";
			return {};
		}
		auto BuildSourceDependencyManifest(std::string_view, const Durin::FShaderCompileOptions&,
			std::vector<Durin::FShaderSourceDependencyFingerprint>&) -> Durin::FShaderOperationResult override { return std::unexpected("ShaderBuild module is unavailable."); }
		auto BuildSourceTree(std::string_view, const Durin::FShaderCompileOptions&)
			-> std::expected<std::shared_ptr<const Durin::FShaderSourceTree>, std::string> override { return std::unexpected("ShaderBuild module is unavailable."); }
		auto GetStats() const -> Durin::FShaderBuildStats override { return {}; }
		auto BuildCookedLibrary(Durin::EShaderTargetPlatform, Durin::EShaderTargetProfile, Durin::FByteBuffer& Out, std::shared_ptr<const Durin::FShaderSourceArtifacts> Sources, const std::function<bool()>&, const Durin::FMaterialShaderCodeTable&) -> Durin::FShaderCompletion override
		{
			EXPECT_EQ(Sources, nullptr);
			++Libraries;
			Out.clear();
			if (!LibraryCompletion) return LibraryCompletion;
			Out = {std::byte{1}, std::byte{2}, std::byte{3}};
			return {};
		}
	};

	// Substitute only the implementation in these synchronous Cook fixtures.
	class FScopedCookShaderModule
	{
	public:
		FScopedCookShaderModule()
		{
			auto& Manager = Durin::FModuleManager::Get();
			Manager.AddModule("ShaderBuild", "<cook-shader-fixture>");
			Info = Manager.FindModule("ShaderBuild");
			OriginalState = Info->State.load();
			Original = std::move(Info->Module);
			Info->Module = std::make_unique<FCookShaderStub>();
			Info->State = Durin::EModuleState::Active;
		}
		~FScopedCookShaderModule()
		{
			Info->Module = std::move(Original);
			Info->State = OriginalState;
		}
		auto Get() -> FCookShaderStub& { return static_cast<FCookShaderStub&>(*Info->Module); }
	private:
		Durin::FModuleManager::FModuleInfoPtr Info;
		Durin::EModuleState OriginalState;
		std::unique_ptr<Durin::IModuleInterface> Original;
	};
}
