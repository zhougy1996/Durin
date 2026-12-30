#include "ShaderCompileUtilities.h"
#include "ShaderBuildVersion.h"
#include "ShaderCaptureLimits.h"
#include "Hash/CanonicalHash.h"

#include "Hash/XxHash.h"
#include "Misc/FileFingerprintCache.h"
#include "Misc/FileHelper.h"
#include "ShaderBuild/ShaderPaths.h"
#include "SlangSessionEnvironment.h"

namespace Durin::ShaderCompileUtilities
{
	namespace
	{
		constexpr std::string_view GShaderSourceTreeSignatureVersion = "DurinShaderPortableSourceTree_v1";
		constexpr std::string_view GShaderDependencyKeyVersion = "DurinShaderDependencyKey_v5";
		auto HashTarget(FXxHash128Builder& Builder, const FShaderTargetIdentity& Target) -> void
		{
			UpdateCanonicalHash(Builder, Target.Platform);
			UpdateCanonicalHash(Builder, Target.Backend);
			UpdateCanonicalHash(Builder, Target.IntermediateFormat);
			UpdateCanonicalHash(Builder, Target.OutputFormat);
			UpdateCanonicalHash(Builder, Target.SettingsDigest.HashLow);
			UpdateCanonicalHash(Builder, Target.SettingsDigest.HashHigh);
		}
	}

	auto CaptureSourceArtifacts(const FShaderMetaData& MetaData) -> std::expected<std::shared_ptr<const FShaderSourceArtifacts>, std::string>
	{
		if (MetaData.Dependencies.size() != MetaData.PortableDependencies.size()
			|| MetaData.Dependencies.size() > ShaderCaptureLimits::MaximumFiles)
			return std::unexpected(std::string("Captured shader paths or bytes exceed canonical input limits."));
		std::map<std::string, FByteBuffer> Files;
		uint64 TotalBytes = 0;
		for (size_t Index = 0; Index < MetaData.Dependencies.size(); ++Index)
		{
			const auto& Expected = MetaData.Dependencies[Index];
			const auto& Portable = MetaData.PortableDependencies[Index];
			if (Expected.FileSize > ShaderCaptureLimits::MaximumFileBytes
				|| Expected.FileSize > ShaderCaptureLimits::MaximumTotalBytes - TotalBytes)
				return std::unexpected(std::string("Captured shader paths or bytes exceed canonical input limits."));
			TotalBytes += Expected.FileSize;
			auto Loaded = FFileHelper::LoadFileToArray(Expected.NormalizedPath,
				{.MaximumBytes = ShaderCaptureLimits::MaximumFileBytes, .ExpectedBytes = Expected.FileSize});
			if (!Loaded)
			{
				if (Loaded.error().NativeError == std::errc::message_size)
					return std::unexpected(std::format("Shader virtual dependency '{}' resolves to conflicting content.", (Portable.VirtualPath)));
				return std::unexpected((std::move(Loaded.error())).GetMessage());
			}
			auto& Bytes = *Loaded;
			if (FXxHash64::HashBuffer(Bytes) != Expected.ContentHash || Expected.ContentHash != Portable.ContentHash)
				return std::unexpected(std::format("Shader virtual dependency '{}' resolves to conflicting content.", (Portable.VirtualPath)));
			// Portable module identities omit .slang; the captured filesystem needs the filename.
			const auto Filename = Portable.VirtualPath + (Expected.NormalizedPath.ends_with(".slang") ? ".slang" : "");
			Files.emplace(Filename, std::move(Bytes));
		}
		std::vector<std::string> Roots;
		for (const auto& Mount : FShaderPaths::GetRegisteredMountPoints()) Roots.push_back(Mount.VirtualRoot);
		return std::make_shared<const FShaderSourceArtifacts>(std::move(Files), std::move(Roots));
	}

	auto NormalizeMacros(const FShaderCompileOptions& Options, std::vector<FShaderMacroDefinition>& OutMacros) -> FShaderOperationResult
	{
		return FSlangSessionEnvironment::NormalizeMacros(Options, OutMacros);
	}

	auto SourceTreeSignature(std::span<const FShaderPortableDependency> Dependencies) -> FXxHash128
	{
		FXxHash128Builder Builder;
		UpdateCanonicalHashString(Builder, GShaderSourceTreeSignatureVersion);
		UpdateCanonicalHash(Builder, uint64(Dependencies.size()));
		for (const auto& Dependency : Dependencies)
		{
			UpdateCanonicalHashString(Builder, Dependency.VirtualPath);
			UpdateCanonicalHash(Builder, Dependency.ContentHash);
		}
		return Builder.Finalize();
	}

	auto BuildShaderMetaData(
		const std::vector<std::string>& InDependencyPaths,
		FFileFingerprintCache& FileFingerprintCache,
		FShaderMetaData& OutMetaData) -> FShaderOperationResult
	{
		OutMetaData = {};

		for (const std::string& DependencyPath : InDependencyPaths)
		{
			auto Fingerprint = FileFingerprintCache.Get(DependencyPath);
			if (!Fingerprint)
			{
				return std::unexpected((std::move(Fingerprint.error())).GetMessage());
			}

			std::string VirtualPath;
			if (!FShaderPaths::TryMakeVirtualSourcePath(
				Fingerprint->NormalizedPath, VirtualPath))
			{
				return std::unexpected(std::format("Shader dependency '{}' has no registered virtual identity.", (Fingerprint->NormalizedPath)));
			}
			OutMetaData.Dependencies.push_back(std::move(*Fingerprint));
			OutMetaData.PortableDependencies.push_back({
				.VirtualPath = std::move(VirtualPath),
				.ContentHash = OutMetaData.Dependencies.back().ContentHash});
		}
		std::vector<size_t> Order(OutMetaData.Dependencies.size());
		std::iota(Order.begin(), Order.end(), size_t{0});
		std::ranges::sort(Order, [&](size_t A, size_t B) {
			return OutMetaData.PortableDependencies[A].VirtualPath
				< OutMetaData.PortableDependencies[B].VirtualPath;
		});
		FShaderMetaData Sorted;
		Sorted.Dependencies.reserve(Order.size());
		Sorted.PortableDependencies.reserve(Order.size());
		for (size_t Index : Order)
		{
			const FShaderPortableDependency& Dependency =
				OutMetaData.PortableDependencies[Index];
			if (!Sorted.PortableDependencies.empty()
				&& Sorted.PortableDependencies.back().VirtualPath
					== Dependency.VirtualPath)
			{
				if (Sorted.PortableDependencies.back().ContentHash
					!= Dependency.ContentHash)
				{
					return std::unexpected(std::format("Shader virtual dependency '{}' resolves to conflicting content.", (Dependency.VirtualPath)));
				}
				continue;
			}
			Sorted.Dependencies.push_back(
				std::move(OutMetaData.Dependencies[Index]));
			Sorted.PortableDependencies.push_back(
				std::move(OutMetaData.PortableDependencies[Index]));
		}

		Sorted.SourceTreeSignature = SourceTreeSignature(Sorted.PortableDependencies);
		OutMetaData = std::move(Sorted);
		return {};
	}

	auto BuildDependencyKey(const FShaderCompileOptions& Options, std::string_view SourceHint,
		std::string_view Generated) -> FShaderDependencyKey
	{
		FXxHash128Builder Builder;
		UpdateCanonicalHashString(Builder, GShaderDependencyKeyVersion);
		HashTarget(Builder, Options.Target);
		UpdateCanonicalHashString(Builder, Options.VirtualShaderPath);
		UpdateCanonicalHashString(Builder, Options.CompilerEnvironment);
		UpdateCanonicalHash(Builder, ShaderBuildPrivate::BuildVersion(Options.CompilerEnvironment));
		// Local discovery depends on the physical search order, including shadowing.
		const auto& Mounts = FShaderPaths::GetRegisteredMountPoints();
		UpdateCanonicalHash(Builder, uint64(Mounts.size()));
		for (const auto& Mount : Mounts)
		{
			UpdateCanonicalHashString(Builder, Mount.VirtualRoot);
			UpdateCanonicalHashString(Builder, Mount.SourceDir);
		}
		UpdateCanonicalHashString(Builder, SourceHint);
		UpdateCanonicalHashString(Builder, Generated);
		UpdateCanonicalHash(Builder, uint64(Options.Macros.size()));
		for (const auto& Macro : Options.Macros)
		{
			UpdateCanonicalHashString(Builder, Macro.Name);
			UpdateCanonicalHash(Builder, Macro.HasValue());
			if (Macro.Value)
			{
				UpdateCanonicalHashString(Builder, *Macro.Value);
			}
		}
		return {Builder.Finalize()};
	}
} // namespace Durin::ShaderCompileUtilities
