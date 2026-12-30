#include "ShaderBuildSession.h"
#include "MetalLibraryBuild.h"
#include "Modules/ModuleManager.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderData.h"
#include "Misc/TargetIdentity.h"
#include "ShaderBuild/ShaderPaths.h"
#include "ShaderBuilder.h"
#include "ShaderLibraryProducer.h"
#include "ShaderCookInput.h"
#include "ShaderSourceChanges.h"

namespace Durin
{

	class FShaderBuildModule final : public IShaderBuildModule
	{
	public:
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
			Builder->Sources().ApplySourceChanges(Changes);
			return Changes;
		}
		auto BuildSourceTree(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options)
			-> std::expected<std::shared_ptr<const FShaderSourceTree>, std::string> override
		{
			return Builder->Sources().BuildSourceTree(VirtualShaderPath, Options);
		}

		auto StartSourceTreeWarmup(std::string_view VirtualShaderPath, FShaderCompileOptions Options) -> void override
		{ Builder->StartSourceTreeWarmup(VirtualShaderPath, std::move(Options)); }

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
			FShaderPaths::InitDefaultMountPoints();
			SourceChanges = std::make_unique<FShaderSourceChanges>();
			Builder = std::make_unique<FShaderBuilder>();
			const auto TargetPlatform = ToShaderTargetPlatform(GetHostCookPlatform()).value();
			const auto Result = InitializeShaderData(
				FShaderDataConfiguration::Authored(TargetPlatform));
			requiref(Result,
				"Authored Shader data initialization failed: {}", std::string(Result.error()));
		}

		auto ShutdownModule() -> void override
		{
			Builder.reset();
			ShutdownShaderData();
		}
	private:
		std::unique_ptr<FShaderSourceChanges> SourceChanges;
		std::unique_ptr<FShaderBuilder> Builder;
	};
	IMPLEMENT_MODULE(FShaderBuildModule, ShaderBuild)
}
