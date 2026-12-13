#include "ShaderLibraryProducer.h"
#include "ShaderCore.h"
#include "MetalLibraryBuild.h"
#include "Hash/CanonicalHash.h"
#include "ShaderBuildVersion.h"
#include "Shader/ShaderCompiledOutput.h"

#include "Shader/Shader.h"
#include "ShaderBuilder.h"
#include "TargetPlatform.h"

namespace Durin
{
	namespace
	{
		auto MakeCompileOptions(
			std::span<const FShaderType* const> Types,
			FShaderTargetIdentity Target,
			FShaderCompileOptions& OutOptions) -> bool
		{
			OutOptions = {};
			OutOptions.Target = Target;
			if (Types.empty() || Types.front() == nullptr) return false;
			OutOptions.VirtualShaderPath = Types.front()->GetVirtualShaderPath();
			for (const FShaderType* Type : Types)
			{
				if (Type == nullptr || Type->GetVirtualShaderPath()
					!= OutOptions.VirtualShaderPath) return false;
				OutOptions.EntryPoints.push_back(Type->GetEntryPoint().data());
				OutOptions.Frequencies.push_back(Type->GetFrequency());
				Type->ModifyCompilationEnvironment({Type, Type->GetVirtualShaderPath(), Type->GetEntryPoint(), Type->GetFrequency(), OutOptions.Target}, OutOptions);
			}
			return !OutOptions.VirtualShaderPath.empty();
		}
	}

	auto ProduceCookedShaderLibrary(
		FShaderBuilder& Builder,
		EShaderTargetPlatform TargetPlatform,
		EShaderTargetProfile TargetProfile,
		FByteBuffer& OutBytes,
		std::shared_ptr<const FShaderSourceArtifacts> Artifacts,
		const std::function<bool()>& IsCancelled,
		const FMaterialShaderCodeTable& MaterialCode) -> FShaderCompletion
	{
		OutBytes.clear();
		if (IsCancelled && IsCancelled()) return FShaderCompletion::Canceled();
		const auto Platform = ToCookTargetPlatform(TargetPlatform);
		const auto Profile = TargetProfile == EShaderTargetProfile::Game ? ECookTargetProfile::Game
			: TargetProfile == EShaderTargetProfile::EditorValidation ? ECookTargetProfile::EditorValidation : ECookTargetProfile::Invalid;
		if (!Platform) return std::unexpected(std::string("Shader entry-point request is invalid."));
		const auto Resolved = ResolveTargetPlatform(*Platform);
		if (!Resolved || Profile == ECookTargetProfile::Invalid) return std::unexpected(std::string("Shader entry-point request is invalid."));
		std::string NativeProducer;
		if (Resolved->GetCookedShaderTarget() == MetalLibraryShaderTarget && TargetProfile == EShaderTargetProfile::Game)
		{
			const auto Native = GetMetalLibraryProducerIdentity(IsCancelled);
			if (!Native) return FShaderCompletion::Failure(Native.error());
			NativeProducer = *Native;
		}
		std::vector<FShaderRuntimeRequest> Inventory;
		if (auto Result = FreezeShaderRuntimeInventory(TargetPlatform, TargetProfile, Inventory); !Result) return Result;
		if (Inventory.empty())
			return std::unexpected(std::string("Cooked Shader inventory is empty."));
		std::vector<FShaderCookedLibraryRecord> Records;
		Records.reserve(Inventory.size());
		for (const FShaderRuntimeRequest& Request : Inventory)
		{
			if (IsCancelled && IsCancelled()) { return FShaderCompletion::Canceled(); }
			std::vector<const FShaderType*> Types;
			if (auto Result = GetShaderRuntimeRequestBuildTypes(Request, Types); !Result)
				return Result;
			FShaderCompileOptions Options;
			if (!MakeCompileOptions(Types, TargetProfile == EShaderTargetProfile::Game ? Resolved->GetCookedShaderTarget() : Resolved->GetShaderTarget(), Options))
				return std::unexpected(std::string("Shader request build types do not match canonical members."));
			Options.Target = TargetProfile == EShaderTargetProfile::Game ? Resolved->GetCookedShaderTarget() : Resolved->GetShaderTarget();
			Options.SourceArtifacts = Artifacts;
			FShaderCompilerOutput Output = Builder.GetOrCompile(
				Options.VirtualShaderPath, Options);
			if (!Output)
			{
				return {Output.Status, FormatShaderCompilerErrors(Output.Errors)};
			}
			FXxHash128 RuntimeIdentity;
			if (auto Result = BuildShaderRuntimeRequestIdentity(Request, RuntimeIdentity); !Result) return Result;
			FXxHash128Builder Production;
			Production.Update("DurinCookedShaderProduction_v1");
			Production.UpdateValue(RuntimeIdentity);
			Production.Update(Builder.GetCompilerEnvironmentIdentity());
			if (!NativeProducer.empty())
			{
				UpdateCanonicalHash(Production, MetalLibraryBuildVersion);
				UpdateCanonicalHashString(Production, NativeProducer);
			}
			UpdateCanonicalHash(Production, Builder.GetBuildVersion());
			UpdateCanonicalHash(Production, ShaderBuildPrivate::LibraryProductionRevision);
			const auto Descriptor = GetShaderBuildDescriptor();
			UpdateCanonicalHash(Production, Descriptor.Version);
			UpdateCanonicalHash(Production, Descriptor.ConstantsSchema);
			UpdateCanonicalHash(Production, Descriptor.OutputSchema);
			UpdateCanonicalHash(Production, ShaderCompiledOutput::PayloadSchemaVersion);
			UpdateCanonicalHash(Production, ShaderCookedLibrarySchemaVersion);
			for (const FShaderCode& Shader : Output.CompiledShaders)
				Production.UpdateValue(Shader.CodeHash);
			Records.push_back({Request, Production.Finalize(), std::move(Output)});
		}
		FByteBuffer Candidate;
		const auto Encoded = EncodeShaderCookedLibrary(TargetPlatform, TargetProfile, Records, Candidate, MaterialCode);
		if (IsCancelled && IsCancelled()) return FShaderCompletion::Canceled();
		if (!Encoded) return Encoded;
		OutBytes = std::move(Candidate);
		return {};
	}
}
