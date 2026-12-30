#if DURIN_WITH_EDITOR
#include "MaterialShaderMapInputs.h"
#include "MaterialShaderMapLayout.h"
#include "MaterialShaderReload.h"
#include "MaterialBuildVersion.h"
#include "MaterialCachedData.h"
#include "MaterialPreshaderValidation.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialParameters.h"
#include "Shader/ShaderData.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/MaterialShaderIdentity.h"
#include "Serialization/BinaryFormat.h"
#include "Misc/StringHelper.h"
#include "Hash/XxHash.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "TargetPlatform.h"
#include <glm/detail/setup.hpp>

namespace Durin
{
	static auto GetMaterialBuildVersion() -> uint64
	{
		static const uint64 Version = [] {
			FBinaryWriter Writer;
			Writer.WriteString("Durin.Engine.MaterialProgram");
			Writer.WriteU32(MaterialBuildPrivate::MaterialCompilerRevision);
			Writer.WriteU32(MaterialBuildPrivate::GeneratorAlgorithmRevision);
			Writer.WriteU32(GLM_VERSION_MAJOR);
			Writer.WriteU32(GLM_VERSION_MINOR);
			Writer.WriteU32(GLM_VERSION_PATCH);
			const uint64 Hash = FXxHash64::HashBuffer(Writer.TakeBytes()).HashValue;
			return Hash ? Hash : uint64{1};
		}();
		return Version;
	}

	auto StartMaterialCompilerEnvironmentWarmup() -> void
	{
		if (auto* ShaderBuild = IShaderBuildModule::Get())
			ShaderBuild->StartSourceTreeWarmup(MaterialEnvironmentPath,
				MakeMaterialShaderMacroOptions(GetRuntimeShaderTarget(), {.OpacityMaskThreshold = 0.5f}));
	}

	static auto BuildAuthoredShaderMapId(const FMaterialShaderMapInputs& Inputs, FGuid BaseMaterialId,
		FXxHash128 ExpressionDependencies, std::string_view CompilerIdentity) -> FMaterialShaderMapId
	{
		const auto Target = GetMaterialTargetLabel(Inputs.Selection.Target);
		if (!BaseMaterialId.IsValid() || Target.empty() || CompilerIdentity.empty()
			|| !IsSupportedMaterialQualityLevel(Inputs.Selection.Quality) || !IsSupportedMaterialFeatureLevel(Inputs.Selection.FeatureLevel))
			return {};
		FBinaryWriter Key;
		Key.WriteString("Durin.AuthoredMaterialShaderMap.v7");
		Key.WriteGuid(BaseMaterialId);
		Key.WriteHash128(Inputs.Layout->ContractHash);
		Key.WriteU64(GetMaterialBuildVersion());
		Key.WriteU32(MaterialBuildPrivate::CompileAdapterVersion);
		Key.WriteString(CompilerIdentity);
		Key.WriteString(Target);
		Key.WriteU32(Inputs.ResourceLimits.SampledImages);
		Key.WriteU32(Inputs.ResourceLimits.Samplers);
		Key.WriteU32(Inputs.ResourceLimits.UniformBuffers);
		Key.WriteU32(Inputs.ResourceLimits.StageResources);
		Key.WriteU32(Inputs.ResourceLimits.UniformBufferBytes);
		Key.WriteU32(MaterialPassContractVersion);
		Key.WriteHash128(ExpressionDependencies);
		Key.WriteU8(uint8(Inputs.Selection.Quality));
		Key.WriteU8(uint8(Inputs.Selection.FeatureLevel));
		Key.WriteU32(static_cast<uint32>(Inputs.StaticBools.size()));
		for (const auto& [Name, Value] : Inputs.StaticBools)
		{
			Key.WriteString(Name);
			Key.WriteU8(Value);
		}
		Key.WriteU32(static_cast<uint32>(Inputs.Dependencies.size()));
		for (const auto& Dependency : Inputs.Dependencies)
		{
			Key.WriteString(Dependency.VirtualPath);
			Key.WriteHash128(Dependency.ContentHash);
		}
		return {.Digest = FXxHash128::HashBuffer(Key.GetBytes())};
	}

	auto ResolveMaterialShaderMapInputs(const DMaterialInterface& Material, const FMaterialCompilationConfiguration& Configuration,
		std::optional<FShaderTargetIdentity> CookTarget) -> std::expected<FMaterialShaderMapInputs, std::string>
	{
		MaterialReload::Discover();
		FResolvedMaterialProperties MaterialProperties;
		if (auto Result = ResolveMaterialProperties(Material, MaterialProperties); !Result) return std::unexpected(Result.error());
		const auto* BaseMaterial = Cast<DMaterial>(MaterialProperties.Root.ResolveObjectPtr());
		if (!BaseMaterial) return std::unexpected("Material compiler root is unavailable.");
		if (auto Valid = ValidateMaterialConfiguration(BaseMaterial->GetDomain(), MaterialProperties.Properties); !Valid)
			return std::unexpected(Valid.error());
		FMaterialShaderMapInputs Inputs;
		auto* ShaderBuild = IShaderBuildModule::Get();
		if (!ShaderBuild) return std::unexpected("ShaderBuild module is unavailable.");
		const auto SelectedTarget = CookTarget ? *CookTarget : GetRuntimeShaderTarget();
		const auto Platform = ToCookTargetPlatform(SelectedTarget.Platform);
		const auto Resolved = Platform ? ResolveTargetPlatform(*Platform)
			: nullptr;
		if (!Resolved || (Resolved->GetShaderTarget() != SelectedTarget && Resolved->GetCookedShaderTarget() != SelectedTarget)) return std::unexpected("Material shader target is unsupported.");
		if (GetMaterialTargetLabel(SelectedTarget).empty()) return std::unexpected("Unsupported material target profile.");
		if (const auto* Capabilities = !CookTarget && GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr)
			Inputs.ResourceLimits = GetMaterialResourceLimits(Capabilities);
		const uint64 ShaderBuildVersion = ShaderBuild->GetBuildVersion();
		if (!ShaderBuildVersion)
			return std::unexpected("Shader build identity is unavailable.");
		const auto Adapter = ShaderBuild->GetCompileAdapterVersion();
		std::string CompilerIdentity = std::format("ShaderBuild:{:016x};adapter={}:{}:{}",
			ShaderBuildVersion, Adapter.FunctionVersion, Adapter.ConstantsSchema, Adapter.OutputSchema);
		const auto Producer = ShaderBuild->GetTargetProducerIdentity(SelectedTarget);
		if (!Producer) return std::unexpected(Producer.error());
		CompilerIdentity += ";producer=" + *Producer;
		Inputs.Selection = {SelectedTarget, Configuration.Quality, Configuration.FeatureLevel, !CookTarget};
		Inputs.Layout = AcquireMaterialShaderMapLayout(MaterialProperties.ShaderProperties, Inputs.Selection, BaseMaterial->GetDomain());
		const auto& Options = Inputs.Layout->ManifestOptions;
		auto BaseTree = ShaderBuild->BuildSourceTree(MaterialEnvironmentPath, Options);
		if (!BaseTree) return std::unexpected(std::move(BaseTree.error()));
		const auto& Base = **BaseTree;
		Inputs.Dependencies.push_back({Base.Fingerprint.VirtualPath, Base.Fingerprint.ContentHash});
		for (const auto& Root : Inputs.Layout->SourceRoots)
		{
			if (std::ranges::binary_search(Base.DependencyPaths, Root)) continue;
			FShaderSourceDependencyFingerprint Extra;
			if (auto R = ShaderBuild->BuildSourceTreeFingerprint(Root, Options, Extra); !R) return std::unexpected(R.error());
			Inputs.Dependencies.push_back({Extra.VirtualPath, Extra.ContentHash});
		}
		// File-backed functions contribute to both the authored key and the Cook recipe.
		const auto Summary = BaseMaterial->GetCachedExpressionData();
		if (Summary->Error) return std::unexpected(Summary->Error->Message);
		for (const auto& Path : Summary->ShaderFunctions)
		{
			const auto Body = MaterialReload::LoadFunctionBody(Path);
			if (!Body) return std::unexpected(Body.error());
			const auto Hash = FXxHash128::HashBuffer(*Body);
			auto It = std::ranges::find(Inputs.Dependencies, Path, &FMaterialCompilerDependency::VirtualPath);
			if (It == Inputs.Dependencies.end()) Inputs.Dependencies.push_back({Path, Hash});
			else It->ContentHash = Hash;
		}
		for (const auto& Parameter : Summary->Parameters)
		{
			if (Parameter.GetType() != EMaterialParameterType::StaticSwitch) continue;
			FMaterialParameterMetadata Effective;
			if (!Material.ResolveParameterValueByInfo(Parameter.GetType(), Parameter.GetParameterInfo(), Effective))
				return std::unexpected("Cannot resolve static switch " + Parameter.Name.ToString());
			Inputs.StaticBools.emplace(StringUtils::FoldAscii(Parameter.Name.ToString()), Effective.Value.GetStaticSwitch());
		}
		std::ranges::sort(Inputs.Dependencies, {}, &FMaterialCompilerDependency::VirtualPath);
		Inputs.Id = BuildAuthoredShaderMapId(Inputs, BaseMaterial->GetStateId(), Summary->DependencyHash, CompilerIdentity);
		if (!Inputs.Id.IsValid()) return std::unexpected("Material compilation requires a valid shader map ID.");
		return Inputs;
	}
}
#endif
