#include "BuildServiceBackendPrivate.h"
#include "CacheDispatchPrivate.h"
#include "ShaderBuildSession.h"
#include "MetalLibraryBuild.h"
#include "ShaderBuildTestSupport.h"
#include "Modules/ModuleManager.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderData.h"
#include "RHIGlobals.h"
#include "ShaderBuild/ShaderPaths.h"
#include "ShaderBuilder.h"
#include "ShaderLibraryProducer.h"
#include "ShaderCookInput.h"
#include "ShaderSourceChanges.h"

namespace Durin
{

	class FShaderBuildModule;
	static FShaderBuildModule* ActiveModule = nullptr;
	class FShaderBuildModule final : public IShaderBuildModule
	{
	public:
		auto ResetService(DerivedData::Private::FBuildBackendOptions Options, ShaderBuildPrivate::EModuleCacheReset Modules) -> void
		{
			AdvanceShaderReloadGeneration();
			StopBuilds();
			ShaderBuildPrivate::ResetShaderCompilerForTests(*Compiler, Modules);
			StartBuilds(std::move(Options));
		}
		auto CompileMounted(std::string_view Path, const FShaderCompileOptions& CompileOptions,
			FShaderBuildRequestOptions Options, FShaderBuildCompletion Completion)
			-> FShaderBuildHandle override
		{ return Builder->CompileMounted(Path, CompileOptions, std::move(Options), std::move(Completion)); }

		auto CompileGenerated(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
			FShaderBuildCompletion Completion) -> FShaderBuildHandle override
		{ return Builder->CompileGenerated(std::move(Request), std::move(Options), std::move(Completion)); }

		auto GetBuildVersion() const -> uint64 override { return Builder->GetBuildVersion(); }
		auto GetCompileAdapterVersion() const -> FShaderCompileAdapterVersion override
		{
			const auto Descriptor = GetShaderBuildDescriptor();
			return {Descriptor.Version, Descriptor.ConstantsSchema, Descriptor.OutputSchema};
		}
		auto GetCompilerEnvironmentIdentity() -> std::string override
		{
			return Builder->GetCompilerEnvironmentIdentity();
		}

		auto TakeSourceChanges() -> FShaderSourceChangeBatch override
		{
			auto Changes = SourceChanges->Take();
			Builder->ApplySourceChanges(Changes);
			return Changes;
		}
		auto BuildSourceDependencyManifest(
			std::string_view VirtualShaderPath,
			const FShaderCompileOptions& Options,
			std::vector<FShaderSourceDependencyFingerprint>& OutDependencies) -> FShaderOperationResult override
		{
			return Builder->BuildSourceDependencyManifest(VirtualShaderPath, Options, OutDependencies);
		}

		auto BuildSourceTree(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options)
			-> std::expected<std::shared_ptr<const FShaderSourceTree>, std::string> override
		{
			std::shared_future<void> Pending;
			{
				std::lock_guard Lock(WarmupMutex);
				if (Warmup.valid() && !Options.SourceArtifacts && WarmupOptions->VirtualShaderPath == VirtualShaderPath
					&& WarmupOptions->Target == Options.Target
					&& std::ranges::equal(WarmupOptions->Macros, Options.Macros, [](const auto& A, const auto& B) {
						return A.Name == B.Name && A.Value == B.Value;
					}))
					Pending = Warmup;
			}
			if (Pending.valid()) Pending.wait();
			// Re-enter the cache so source changes applied during warmup are respected.
			return Builder->BuildSourceTree(VirtualShaderPath, Options);
		}

		auto StartSourceTreeWarmup(std::string_view VirtualShaderPath, FShaderCompileOptions Options) -> void override
		{
			std::lock_guard Lock(WarmupMutex);
			if (Warmup.valid() || VirtualShaderPath.empty() || Options.SourceArtifacts) return;
			Options.VirtualShaderPath = VirtualShaderPath;
			try
			{
				WarmupOptions = Options;
				Warmup = std::async(std::launch::async, [Builder = Builder.get(), Options = std::move(Options)] {
					static_cast<void>(Builder->BuildSourceTree(Options.VirtualShaderPath, Options));
				}).share();
			}
			catch (const std::system_error& Error)
			{
				DURIN_WARN("Shader source warmup could not start: {}", Error.what());
			}
		}

		auto GetNativeLibraryProducerIdentity() -> std::expected<std::string, std::string> override
		{ return GetMetalLibraryProducerIdentity(); }

		auto GetTargetProducerIdentity(const FShaderTargetIdentity& Target) -> std::expected<std::string, std::string> override
		{
			if (Target != MetalLibraryShaderTarget) return IShaderBuildModule::GetTargetProducerIdentity(Target);
			auto Native = GetMetalLibraryProducerIdentity();
			if (!Native) return std::unexpected(Native.error());
			return std::format("{};metal-library={};native={}", GetCompilerEnvironmentIdentity(), MetalLibraryBuildVersion, *Native);
		}

		auto GetCookInputIdentity(std::string& OutIdentity, const std::function<bool()>& IsCancelled) -> FShaderCompletion override
		{ return BuildCookShaderInputIdentity(*Builder, OutIdentity, IsCancelled); }

		auto GetStats() const -> FShaderBuildStats override
		{
			return Builder->GetStats();
		}

		auto BuildCookedLibrary(
			EShaderTargetPlatform TargetPlatform,
			EShaderTargetProfile TargetProfile,
			FByteBuffer& OutBytes,
			std::shared_ptr<const FShaderSourceArtifacts> Artifacts,
			const std::function<bool()>& IsCancelled,
			const FMaterialShaderCodeTable& MaterialCode) -> FShaderCompletion override
		{
			return ProduceCookedShaderLibrary(
				*Builder, TargetPlatform, TargetProfile, OutBytes, std::move(Artifacts), IsCancelled, MaterialCode);
		}

		// Resident until normal editor/tool shutdown; dynamic reloading is unsupported.
		auto StartupModule() -> void override
		{
			ActiveModule = this;
			FShaderPaths::InitDefaultMountPoints();
			SourceChanges = std::make_unique<FShaderSourceChanges>();
			Compiler = ShaderBuildPrivate::MakeShaderCompilerState();
			StartBuilds();
			const auto Backend = ResolveRHIBackend(std::getenv("DURIN_RHI_BACKEND"));
			requiref(Backend.has_value(), "Invalid RHI backend for ShaderBuild startup");
			const auto TargetPlatform = *Backend == ERHIBackend::Metal
				? EShaderTargetPlatform::MacOS : EShaderTargetPlatform::Win64;
			const auto Result = InitializeShaderData(
				FShaderDataConfiguration::Authored(TargetPlatform));
			requiref(Result,
				"Authored Shader data initialization failed: {}", std::string(Result.error()));
		}

		auto ShutdownModule() -> void override
		{
			ActiveModule = nullptr;
			StopBuilds();
			Compiler.reset();
			ShutdownShaderData();
		}
	private:
		auto StartBuilds(DerivedData::Private::FBuildBackendOptions Options = {}) -> void
		{
			BuildService = std::make_shared<FShaderBuildService>(Compiler, std::move(Options));
			Builder = std::make_unique<FShaderBuilder>(BuildService);
		}
		auto StopBuilds() -> void
		{
			if (Warmup.valid())
			{
				Warmup.wait();
				Warmup = {};
			}
			if (Builder) Builder->Close();
			if (BuildService) BuildService->Close();
			Builder.reset();
			BuildService.reset();
		}
		std::shared_ptr<ShaderBuildPrivate::FShaderCompilerState> Compiler;
		std::shared_ptr<FShaderBuildService> BuildService;
		std::unique_ptr<FShaderSourceChanges> SourceChanges;
		std::unique_ptr<FShaderBuilder> Builder;
		std::mutex WarmupMutex;
		std::optional<FShaderCompileOptions> WarmupOptions;
		std::shared_future<void> Warmup;
	};
	namespace ShaderBuildPrivate
	{
		auto ResetServiceForTests(DerivedData::Private::FBuildBackendOptions Options) -> void
		{ ResetServiceForTests(std::move(Options), EModuleCacheReset::Clear); }
		auto ResetServiceForTests(DerivedData::Private::FBuildBackendOptions Options, ShaderBuildPrivate::EModuleCacheReset Modules) -> void
		{
			require(ActiveModule);
			ActiveModule->ResetService(std::move(Options), Modules);
		}
	}

	IMPLEMENT_MODULE(FShaderBuildModule, ShaderBuild)
}
