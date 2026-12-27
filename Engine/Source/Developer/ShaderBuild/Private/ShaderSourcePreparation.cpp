#include "ShaderBuilder.h"
#include "Threading/RunnableThread.h"
#include "ShaderBuildVersion.h"
#include "ShaderCaptureLimits.h"
#include "Hash/CanonicalHash.h"

#include "ShaderCompileUtilities.h"
#include "Shader/ShaderCompiledOutput.h"
#include "ShaderDependencyManifestStore.h"
#include "SlangShaderDependencyResolver.h"

#include "Misc/FileFingerprintCache.h"
#include "Misc/FileHelper.h"
#include "ShaderBuild/ShaderPaths.h"

namespace Durin
{
	namespace
	{
		auto IsActiveCompilerTarget(const FShaderTargetIdentity& Target) -> bool
		{
			if (Target == VulkanShaderTarget) return true;
		#if defined(__APPLE__)
			return IsMetalShaderTarget(Target);
		#else
			return false;
		#endif
		}

		auto BuildRequestKey(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options, const std::vector<FShaderMacroDefinition>& Macros) -> FXxHash128
		{
			FXxHash128Builder Builder;
			UpdateCanonicalHashString(Builder, "DurinShaderCompileRequest_v3");
			UpdateCanonicalHashString(Builder, VirtualShaderPath);
			UpdateCanonicalHashString(Builder, Options.CompilerEnvironment);
			UpdateCanonicalHash(Builder, ShaderBuildPrivate::BuildVersion(Options.CompilerEnvironment));
			UpdateCanonicalHash(Builder, Options.Target.Platform);
			UpdateCanonicalHash(Builder, Options.Target.Backend);
			UpdateCanonicalHash(Builder, Options.Target.IntermediateFormat);
			UpdateCanonicalHash(Builder, Options.Target.OutputFormat);
			UpdateCanonicalHash(Builder, Options.Target.SettingsDigest.HashLow);
			UpdateCanonicalHash(Builder, Options.Target.SettingsDigest.HashHigh);
			UpdateCanonicalHash(Builder, Options.bForceRecompile);
			UpdateCanonicalHash(Builder, static_cast<uint64>(Options.EntryPoints.size()));
			for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
			{
				UpdateCanonicalHashString(Builder, Options.EntryPoints[Index]);
				if (Index < Options.Frequencies.size()) UpdateCanonicalHash(Builder, Options.Frequencies[Index]);
			}
			UpdateCanonicalHash(Builder, static_cast<uint64>(Macros.size()));
			for (const FShaderMacroDefinition& Macro : Macros)
			{
				UpdateCanonicalHashString(Builder, Macro.Name);
				UpdateCanonicalHash(Builder, Macro.HasValue());
				if (Macro.Value) UpdateCanonicalHashString(Builder, *Macro.Value);
			}
			return Builder.Finalize();
		}

		auto BuildOutputKey(const FShaderVariantKey& VariantKey, const FShaderCompileOptions& Options) -> FXxHash128
		{
			// In-process LRU/flight identity only. The session constructs its portable
			// action once on an LRU miss; force policy never changes this identity.
			FXxHash128Builder Hash;
			UpdateCanonicalHashString(Hash, "ShaderOutputMemory_v1");
			UpdateCanonicalHash(Hash, VariantKey.Value);
			UpdateCanonicalHash(Hash, uint64(Options.StaticUniforms.size()));
			for (const auto& [Name, Member] : Options.StaticUniforms)
			{
				UpdateCanonicalHashString(Hash, Name);
				UpdateCanonicalHash(Hash, Member.Slot);
				UpdateCanonicalHash(Hash, Member.ResourceIndex);
			}
			UpdateCanonicalHash(Hash, uint64(Options.EntryPoints.size()));
			for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
			{
				UpdateCanonicalHashString(Hash, Options.EntryPoints[Index]);
				UpdateCanonicalHash(Hash, Options.Frequencies[Index]);
			}
			if (Options.SourceArtifacts)
			{
				const auto& Roots = Options.SourceArtifacts->GetSearchRoots();
				UpdateCanonicalHash(Hash, uint64(Roots.size()));
				for (const auto& Root : Roots) UpdateCanonicalHashString(Hash, Root);
			}
			else
			{
				const auto& Mounts = FShaderPaths::GetRegisteredMountPoints();
				UpdateCanonicalHash(Hash, uint64(Mounts.size()));
				for (const auto& Mount : Mounts) UpdateCanonicalHashString(Hash, Mount.VirtualRoot);
			}
			return Hash.Finalize();
		}

		auto HasValidUniqueEntryPoints(const FShaderCompileOptions& Options) -> bool
		{
			if (Options.EntryPoints.empty()
				|| Options.EntryPoints.size() != Options.Frequencies.size()
				|| Options.EntryPoints.size()
					> ShaderCompiledOutput::MaximumEntryPoints) return false;
			std::set<std::pair<std::string_view, uint32>> Entries;
			for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
			{
				const std::string_view Entry = Options.EntryPoints[Index];
				const uint32 Frequency =
					static_cast<uint32>(Options.Frequencies[Index]);
				if (Entry.empty()
					|| Frequency > static_cast<uint32>(EShaderFrequency::RayMiss)
					|| !Entries.emplace(Entry, Frequency).second) return false;
			}
			return true;
		}

		using FArtifactResult = std::expected<std::shared_ptr<const FShaderSourceArtifacts>, std::string>;

		auto CapturedMetaData(std::vector<std::string> Paths, const FShaderSourceArtifacts& Artifacts)
			-> std::expected<FShaderMetaData, std::string>
		{
			std::ranges::sort(Paths);
			Paths.erase(std::unique(Paths.begin(), Paths.end()), Paths.end());
			FShaderMetaData Result;
			for (const auto& Path : Paths)
			{
				const auto Found = Artifacts.GetFiles().find(Path);
				if (Found == Artifacts.GetFiles().end())
					return std::unexpected(std::format("Shader dependency '{}' was not captured.", (Path)));
				const auto ContentHash = FXxHash64::HashBuffer(Found->second);
				auto Identity = Path.ends_with(".slang") ? Path.substr(0, Path.size() - 6) : Path;
				std::string MountedIdentity;
				if (FShaderPaths::TryMakeVirtualSourcePath(Path, MountedIdentity)) Identity = std::move(MountedIdentity);
				Result.PortableDependencies.push_back({Identity, ContentHash});
			}
			std::ranges::sort(Result.PortableDependencies, {}, &FShaderPortableDependency::VirtualPath);
			for (size_t Index = 1; Index < Result.PortableDependencies.size(); ++Index)
				if (Result.PortableDependencies[Index - 1].VirtualPath == Result.PortableDependencies[Index].VirtualPath
					&& Result.PortableDependencies[Index - 1].ContentHash != Result.PortableDependencies[Index].ContentHash)
					return std::unexpected(std::format("Shader virtual dependency '{}' resolves to conflicting content.", (Result.PortableDependencies[Index].VirtualPath)));
			Result.PortableDependencies.erase(std::unique(Result.PortableDependencies.begin(), Result.PortableDependencies.end()),
				Result.PortableDependencies.end());
			FXxHash128Builder Hash;
			UpdateCanonicalHashString(Hash, "DurinShaderPortableSourceTree_v1");
			UpdateCanonicalHash(Hash, uint64(Result.PortableDependencies.size()));
			for (const auto& Dependency : Result.PortableDependencies)
			{
				UpdateCanonicalHashString(Hash, Dependency.VirtualPath);
				UpdateCanonicalHash(Hash, Dependency.ContentHash);
			}
			Result.SourceTreeSignature = Hash.Finalize();
			return Result;
		}


		auto SourceText(const FSharedByteBuffer& Bytes) -> std::string_view
		{
			return Bytes.size() == 0 ? std::string_view{} : std::string_view(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
		}

		auto IsDecimalChar(char Ch) -> bool { return (Ch >= '0' && Ch <= '9') || Ch == '.'; }

		// A narrow proof for a replacement of one decimal literal in an ordinary return expression.
		auto IsReturnLiteralEdit(std::string_view Before, std::string_view After) -> bool
		{
			if (Before.find_first_of("#\\\"") != std::string_view::npos || Before.contains("__") || Before.contains('%')) return false;
			const auto Prefix = size_t(std::ranges::mismatch(Before, After).in1 - Before.begin());
			if (!Prefix || Prefix == Before.size() || Prefix == After.size()) return false;
			const auto OldTail = Before.substr(Prefix) | std::views::reverse;
			const auto NewTail = After.substr(Prefix) | std::views::reverse;
			const auto Suffix = size_t(std::ranges::mismatch(OldTail, NewTail).in1 - OldTail.begin());
			const auto LineStart = Before.rfind('\n', Prefix - 1);
			const auto LineEnd = Before.find('\n', Prefix);
			if (LineStart == std::string_view::npos || LineEnd == std::string_view::npos || Before.size() - Suffix > LineEnd) return false;
			const auto Line = Before.substr(LineStart + 1, LineEnd - LineStart - 1);
			const auto First = Line.find_first_not_of(" \t");
			if (First == std::string_view::npos || !Line.substr(First).starts_with("return ")
				|| Line.find_last_not_of(" \t\r") != Line.rfind(';')) return false;
			size_t Begin = Prefix;
			while (Begin > LineStart + 1 && IsDecimalChar(Before[Begin - 1])) --Begin;
			const auto IsLiteral = [&](std::string_view Text) {
				size_t End = Text.size() - Suffix;
				while (End < Text.size() && IsDecimalChar(Text[End])) ++End;
				if (End <= Begin || End >= Text.size() || std::string_view(" \t()+-*/,;").find(Text[End]) == std::string_view::npos)
					return false;
				const auto Token = Text.substr(Begin, End - Begin);
				return Token.size() >= 3 && Token.front() != '.' && Token.back() != '.'
					&& std::ranges::count(Token, '.') == 1 && std::ranges::all_of(Token, IsDecimalChar);
			};
			return std::string_view(" \t()+-*/,").contains(Before[Begin - 1]) && IsLiteral(Before) && IsLiteral(After);
		}

		auto CollectMacroNames(const FShaderSourceArtifacts& Artifacts, std::vector<std::string_view>& Names) -> bool
		{
			for (const auto& [Path, Bytes] : Artifacts.GetFiles())
			{
				auto Text = SourceText(Bytes);
				if (Text.contains('\\') || Text.contains("/*") || Text.contains("%:") || Text.contains('\0')) return false;
				while (!Text.empty())
				{
					const auto End = Text.find('\n');
					auto Line = Text.substr(0, End);
					Text.remove_prefix(End == std::string_view::npos ? Text.size() : End + 1);
					const auto Hash = Line.find('#');
					if (Hash == std::string_view::npos) continue;
					if (Hash != Line.find_first_not_of(" \t")) return false;
					Line.remove_prefix(Hash + 1);
					const auto Start = Line.find_first_not_of(" \t");
					if (Start == std::string_view::npos) return false;
					Line.remove_prefix(Start);
					const auto Directive = Line.substr(0, Line.find_first_of(" \t\r"));
					if (Directive == "define")
					{
						Line.remove_prefix(Directive.size());
						const auto NameStart = Line.find_first_not_of(" \t");
						if (NameStart == std::string_view::npos) return false;
						Line.remove_prefix(NameStart);
						const auto Name = Line.substr(0, Line.find_first_of(" \t\r("));
						if (Name.empty() || Name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string_view::npos)
							return false;
						Names.push_back(Name);
					}
					else if (Directive != "include" && Directive != "if" && Directive != "ifdef" && Directive != "ifndef"
						&& Directive != "elif" && Directive != "else" && Directive != "endif" && Directive != "undef") return false;
				}
			}
			return true;
		}
	}

	auto FShaderBuilder::BuildSourceDependencyManifest(
		std::string_view VirtualShaderPath,
		const FShaderCompileOptions& Options,
		std::vector<FShaderSourceDependencyFingerprint>& OutDependencies) -> FShaderOperationResult
	{
		OutDependencies.clear();

		if (VirtualShaderPath.empty())
		{
			return std::unexpected(std::string("Shader type virtual shader path must not be empty"));
		}
		if (Options.SourceArtifacts)
		{
			std::vector<std::string> Paths;
			if (auto Result = DependencyResolver.Resolve(Options.SourceArtifacts->GetFiles().contains(std::string(VirtualShaderPath))
				? std::string(VirtualShaderPath) : std::string(VirtualShaderPath) + ".slang", Options, Paths); !Result)
				return Result;
			for (const auto& Path : Paths)
			{
				const auto Found = Options.SourceArtifacts->GetFiles().find(Path);
				if (Found == Options.SourceArtifacts->GetFiles().end())
				{
					OutDependencies.clear();
					return std::unexpected(std::format("Shader dependency '{}' was not captured.", (Path)));
				}
				OutDependencies.push_back({Path, FXxHash128::HashBuffer(Found->second)});
			}
			return {};
		}
		FShaderCompileOptions EffectiveOptions = Options;
		EffectiveOptions.VirtualShaderPath = std::string(VirtualShaderPath);
		EffectiveOptions.CompilerEnvironment = CompilerEnvironmentIdentity;
		std::vector<FShaderMacroDefinition> NormalizedMacros;
		if (auto Result = ShaderCompileUtilities::NormalizeMacros(EffectiveOptions, NormalizedMacros); !Result)
			return Result;
		// Reuse the validated metadata used to compute the source-tree fingerprint.
		FShaderMetaData MetaData;
		if (auto Result = ResolveSourceMetaData(VirtualShaderPath, FShaderPaths::SourcePath(VirtualShaderPath),
			EffectiveOptions, NormalizedMacros, MetaData); !Result)
			return Result;

		const auto& Portable = MetaData.PortableDependencies;
		std::vector<FShaderSourceDependencyFingerprint> Dependencies;
		Dependencies.reserve(Portable.size());
		for (size_t Index = 0; Index < Portable.size(); ++Index)
		{
			auto ContentHash = FFileHelper::HashFileXx128(MetaData.Dependencies[Index].NormalizedPath);
			if (!ContentHash)
				return std::unexpected((std::move(ContentHash.error())).GetMessage());
			Dependencies.push_back({Portable[Index].VirtualPath, *ContentHash});
		}
		OutDependencies = std::move(Dependencies);
		return {};
	}

	auto FShaderBuilder::TryRefreshSourceTree(std::string_view Path, const FShaderDependencyKey& Key,
		const FShaderSourceChangeBatch& Changes, const FCachedSourceTree& Previous,
		std::span<const FShaderMacroDefinition> Macros, FShaderMetaData& OutMetaData)
		-> std::shared_ptr<const FShaderSourceArtifacts>
	{
		if (!Previous.Artifacts || !Changes.bComplete || !Changes.bContentOnly || Changes.Paths.empty()) return {};
		const auto ManifestPath = FShaderDependencyManifestStore::MakePath(Path, Key);
		FShaderMetaData Old;
		if (!ManifestStore.Load(ManifestPath, Old) || Old.SourceTreeSignature != Previous.Source->Fingerprint.ContentHash) return {};
		for (const auto& Changed : Changes.Paths)
			if (std::ranges::find(Old.PortableDependencies, Changed, &FShaderPortableDependency::VirtualPath) == Old.PortableDependencies.end())
				return {};

		std::vector<std::string_view> MacroNames;
		if (!CollectMacroNames(*Previous.Artifacts, MacroNames)) return {};
		for (const auto& Macro : Macros)
		{
			if (Macro.Name.empty() || Macro.Name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos)
				return {};
			MacroNames.push_back(Macro.Name);
		}

		std::vector<std::string> Paths;
		for (const auto& Dependency : Old.Dependencies) Paths.push_back(Dependency.NormalizedPath);
		FFileFingerprintCache FreshFiles;
		FShaderMetaData Refreshed;
		if (!ShaderCompileUtilities::BuildShaderMetaData(Paths, FreshFiles, Refreshed)
			|| Refreshed.PortableDependencies.size() != Old.PortableDependencies.size()) return {};
		auto Artifacts = ShaderCompileUtilities::CaptureSourceArtifacts(Refreshed);
		if (!Artifacts || (*Artifacts)->GetFiles().size() != Previous.Artifacts->GetFiles().size()) return {};
		for (const auto& [File, Bytes] : (*Artifacts)->GetFiles())
		{
			const auto Found = Previous.Artifacts->GetFiles().find(File);
			if (Found == Previous.Artifacts->GetFiles().end()) return {};
			const auto Before = SourceText(Found->second);
			const auto After = SourceText(Bytes);
			if (Before == After) continue;
			if (!File.ends_with(".slang") || !std::ranges::contains(Changes.Paths, std::string_view(File).substr(0, File.size() - 6))
				|| !IsReturnLiteralEdit(Before, After)
				|| std::ranges::any_of(MacroNames, [&](std::string_view Name) { return Before.contains(Name) || After.contains(Name); })) return {};
		}
		if (!ManifestStore.Save(ManifestPath, Refreshed)) return {};
		OutMetaData = std::move(Refreshed);
		return std::move(*Artifacts);
	}

	auto FShaderBuilder::ApplySourceChanges(const FShaderSourceChangeBatch& Changes) -> void
	{
		const bool bCanRecheckFiles = Changes.bComplete && Changes.bContentOnly;
		if (bCanRecheckFiles && Changes.Paths.empty()) return;

		std::lock_guard Lock(SourceTreeFingerprintCacheMutex);
		LastSourceChanges = std::make_shared<const FShaderSourceChangeBatch>(Changes);
		FileFingerprintCache.Clear();
		for (auto& [Key, Tree] : SourceTreeFingerprintCache)
		{
			if (Tree.Validation == ESourceTreeValidation::Reparse) continue;
			if (bCanRecheckFiles)
			{
				const bool bAffected = std::ranges::any_of(Changes.Paths, [&](const auto& Path) {
					return std::ranges::binary_search(Tree.Source->DependencyPaths, Path);
				});
				if (!bAffected) continue;
				if (Tree.Validation == ESourceTreeValidation::Current && Tree.Artifacts)
				{
					Tree.Validation = ESourceTreeValidation::RecheckKnownFiles;
					Tree.PendingChanges = LastSourceChanges;
					continue;
				}
			}
			// A structural edit, missing evidence, or another edit to an unverified tree needs a new closure.
			Tree.Validation = ESourceTreeValidation::Reparse;
			Tree.PendingChanges.reset();
		}
	}

	auto FShaderBuilder::BuildSourceTreeFingerprint(
		std::string_view VirtualShaderPath,
		const FShaderCompileOptions& Options,
		FShaderSourceDependencyFingerprint& OutFingerprint) -> FShaderOperationResult
	{
		OutFingerprint = {};
		auto Tree = BuildSourceTree(VirtualShaderPath, Options);
		if (!Tree) return std::unexpected(std::move(Tree.error()));
		OutFingerprint = (*Tree)->Fingerprint;
		return {};
	}

	auto FShaderBuilder::BuildSourceTree(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options)
		-> std::expected<std::shared_ptr<const FShaderSourceTree>, std::string>
	{
		if (VirtualShaderPath.empty())
		{
			return std::unexpected(std::string("Shader type virtual shader path must not be empty"));
		}
		if (Options.SourceArtifacts)
		{
			std::vector<FShaderSourceDependencyFingerprint> Dependencies;
			if (auto Result = BuildSourceDependencyManifest(VirtualShaderPath, Options, Dependencies); !Result)
				return std::unexpected(std::move(Result.error()));
			FXxHash128Builder Hash;
			Hash.Update("DurinCapturedShaderSources_v1");
			FShaderSourceTree Tree;
			Tree.DependencyPaths.reserve(Dependencies.size());
			for (const auto& Dependency : Dependencies)
			{
				UpdateCanonicalHash(Hash, static_cast<uint64>(Dependency.VirtualPath.size()));
				Hash.Update(Dependency.VirtualPath);
				UpdateCanonicalHash(Hash, Dependency.ContentHash);
				std::string_view Path = Dependency.VirtualPath;
				if (Path.ends_with(".slang")) Path.remove_suffix(6);
				Tree.DependencyPaths.emplace_back(Path);
			}
			std::ranges::sort(Tree.DependencyPaths);
			Tree.DependencyPaths.erase(std::ranges::unique(Tree.DependencyPaths).begin(), Tree.DependencyPaths.end());
			Tree.Fingerprint = {std::string(VirtualShaderPath), Hash.Finalize()};
			return std::make_shared<const FShaderSourceTree>(std::move(Tree));
		}
		FShaderCompileOptions EffectiveOptions = Options;
		EffectiveOptions.VirtualShaderPath = std::string(VirtualShaderPath);
		EffectiveOptions.CompilerEnvironment = CompilerEnvironmentIdentity;
		std::vector<FShaderMacroDefinition> NormalizedMacros;
		if (auto Result = ShaderCompileUtilities::NormalizeMacros(EffectiveOptions, NormalizedMacros); !Result)
			return std::unexpected(std::move(Result.error()));
		FShaderDependencyKey DependencyKey;
		ShaderCompileUtilities::BuildDependencyKey(
			VirtualShaderPath, NormalizedMacros,
			EffectiveOptions.CompilerEnvironment, EffectiveOptions.Target, DependencyKey);
		for (;;)
		{
			std::shared_ptr<const FShaderSourceChangeBatch> ObservedBatch;
			FCachedSourceTree Previous;
			bool bFresh;
			{
				std::lock_guard Lock(SourceTreeFingerprintCacheMutex);
				ObservedBatch = LastSourceChanges;
				// An uncached tree has no verified closure to compare with earlier batches.
				bFresh = ObservedBatch != nullptr;
				if (const auto Found = SourceTreeFingerprintCache.find(DependencyKey.Value); Found != SourceTreeFingerprintCache.end())
				{
					if (Found->second.Validation == ESourceTreeValidation::Current)
						return Found->second.Source;
					Previous = Found->second;
				}
			}

			auto Cached = ResolveSourceTree(DependencyKey, EffectiveOptions, NormalizedMacros, Previous, bFresh);
			std::lock_guard Lock(SourceTreeFingerprintCacheMutex);
			// Dependency resolution runs outside the cache lock. Retry if a batch arrived meanwhile.
			if (ObservedBatch != LastSourceChanges) continue;
			const auto Found = SourceTreeFingerprintCache.find(DependencyKey.Value);
			if (Found != SourceTreeFingerprintCache.end() && Found->second.Validation == ESourceTreeValidation::Current)
			{
				return Found->second.Source;
			}
			if (!Cached) return std::unexpected(std::move(Cached.error()));
			if (Found != SourceTreeFingerprintCache.end())
			{
				SourceTreeSnapshotBytes -= Found->second.SnapshotBytes;
				SourceTreeFingerprintCache.erase(Found);
			}
			if (SourceTreeFingerprintCache.size() >= GMaximumSourceTreeFingerprintEntries)
			{
				const auto Evicted = SourceTreeFingerprintCache.begin();
				SourceTreeSnapshotBytes -= Evicted->second.SnapshotBytes;
				SourceTreeFingerprintCache.erase(Evicted);
			}
			if (Cached->SnapshotBytes > GMaximumSourceTreeSnapshotBytes - SourceTreeSnapshotBytes)
			{
				Cached->Artifacts.reset();
				Cached->SnapshotBytes = 0;
			}
			SourceTreeSnapshotBytes += Cached->SnapshotBytes;
			return SourceTreeFingerprintCache.emplace(DependencyKey.Value, std::move(*Cached)).first->second.Source;
		}
	}

	auto FShaderBuilder::ResolveSourceTree(const FShaderDependencyKey& Key, const FShaderCompileOptions& Options,
		const std::vector<FShaderMacroDefinition>& Macros, const FCachedSourceTree& Previous, bool bFresh)
		-> std::expected<FCachedSourceTree, std::string>
	{
		const auto& Path = Options.VirtualShaderPath;
		FShaderMetaData MetaData;
		auto Artifacts = Previous.PendingChanges
			? TryRefreshSourceTree(Path, Key, *Previous.PendingChanges, Previous, Macros, MetaData) : nullptr;
		if (!Artifacts)
		{
			if (auto Result = ResolveSourceMetaData(Path, FShaderPaths::SourcePath(Path), Options, Macros, MetaData, bFresh); !Result)
				return std::unexpected(std::move(Result.error()));
		}
		// Capture verifies the bytes against the metadata used for the fingerprint.
		// Fingerprint-only callers can still use the identity if capture is unavailable.
		FCachedSourceTree Cached;
		uint64 SnapshotBytes = 0;
		for (const auto& File : MetaData.Dependencies)
		{
			const auto PathBytes = File.NormalizedPath.size() + sizeof(FSharedByteBuffer) + sizeof(std::string);
			const auto Remaining = GMaximumSourceTreeSnapshotBytes - SnapshotBytes;
			if (PathBytes > Remaining || File.FileSize > Remaining - PathBytes)
			{
				SnapshotBytes = GMaximumSourceTreeSnapshotBytes + 1;
				break;
			}
			SnapshotBytes += PathBytes + File.FileSize;
		}
		if (SnapshotBytes <= GMaximumSourceTreeSnapshotBytes)
		{
			if (!Artifacts)
			{
				if (auto Captured = ShaderCompileUtilities::CaptureSourceArtifacts(MetaData)) Artifacts = std::move(*Captured);
			}
			if (Artifacts)
			{
				Cached.Artifacts = std::move(Artifacts);
				Cached.SnapshotBytes = SnapshotBytes;
			}
		}
		FShaderSourceTree Tree{.Fingerprint = {Path, MetaData.SourceTreeSignature}};
		Tree.DependencyPaths.reserve(MetaData.PortableDependencies.size());
		for (auto& Dependency : MetaData.PortableDependencies)
			Tree.DependencyPaths.push_back(std::move(Dependency.VirtualPath));
		Cached.Source = std::make_shared<const FShaderSourceTree>(std::move(Tree));
		return Cached;
	}

	auto FShaderBuilder::GetOrCompile(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options) -> FShaderCompilerResult
	{
		if (IsInRenderingThread())
			return FShaderCompilerResult::Failure("Synchronous shader compilation is forbidden on the rendering thread.");
		if (VirtualShaderPath.empty()) return FShaderCompilerResult::Failure(std::string("Shader type virtual shader path must not be empty"));
		if (!IsActiveCompilerTarget(Options.Target) || !HasValidUniqueEntryPoints(Options)) return FShaderCompilerResult::Failure(std::string("Shader entry-point request is invalid."));
		FShaderCompilerResult Output;
		auto Handle = CompileMounted(VirtualShaderPath, Options, {.bInlineExecution = true}, [&](auto Value) { Output = std::move(Value); });
		require(Handle.Wait() == EShaderBuildWaitResult::Completed);
		return Output;
	}

	auto FShaderBuilder::CompileMounted(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options,
		FShaderBuildRequestOptions RequestOptions, FShaderBuildCompletion Completion)
		-> FShaderBuildHandle
	{
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = VirtualShaderPath; Request.Target = Options.Target; Request.Frequencies = Options.Frequencies;
		Request.Macros = Options.Macros; Request.SourceArtifacts = Options.SourceArtifacts; Request.bForceRecompile = Options.bForceRecompile;
		Request.EntryPoints = Options.EntryPoints;
		Request.StaticUniforms = Options.StaticUniforms;
		Request.ParameterSignatures = Options.ParameterSignatures;
		return CompileRequest(std::move(Request), std::move(RequestOptions), std::move(Completion), ESourceKind::Mounted);
	}

	auto FShaderBuilder::PrepareBuild(const std::shared_ptr<const FGeneratedShaderCompileRequest>& Owned, ESourceKind Kind)
		-> std::expected<FPreparedShaderBuild, std::string>
	{
		const auto& Request = *Owned;
		if (!IsActiveCompilerTarget(Request.Target) || (Kind == ESourceKind::Mounted && Request.VirtualPath.empty()))
			return std::unexpected("Shader entry-point request is invalid.");
		if (Kind == ESourceKind::Generated && (!Request.VirtualPath.starts_with("/Generated/") || Request.Source.empty()
			|| Request.Source.size() > 1024 * 1024 || Request.EntryPoints.empty()
			|| Request.EntryPoints.size() != Request.Frequencies.size() || Request.EntryPoints.size() > 8))
			return std::unexpected("Generated shader request is invalid.");

		FShaderCompileOptions Options(Request.Target);
		Options.VirtualShaderPath = Request.VirtualPath;
		Options.CompilerEnvironment = CompilerEnvironmentIdentity;
		Options.EntryPoints = Request.EntryPoints;
		Options.Frequencies = Request.Frequencies;
		Options.Macros = Request.Macros;
		Options.StaticUniforms = Request.StaticUniforms;
		Options.ParameterSignatures = Request.ParameterSignatures;
		Options.SourceArtifacts = Request.SourceArtifacts;
		Options.bForceRecompile = Request.bForceRecompile;
		if (!HasValidUniqueEntryPoints(Options)) return std::unexpected("Shader entry-point request is invalid.");
		std::vector<FShaderMacroDefinition> Macros;
		if (auto Result = ShaderCompileUtilities::NormalizeMacros(Options, Macros); !Result) return std::unexpected(Result.error());

		auto Sources = Kind == ESourceKind::Mounted ? PrepareMounted(Request, Options, Macros) : PrepareGenerated(Owned, Options, Macros);
		if (!Sources) return std::unexpected(Sources.error());
		FShaderVariantKey Variant;
		Options.Macros = std::move(Macros);
		ShaderCompileUtilities::BuildVariantKey(Options, Sources->SourceTreeSignature, Variant);
		const auto OutputKey = BuildOutputKey(Variant, Options);
		auto Recipe = PrepareShaderSessionRecipe(std::move(Options), Variant, GetBuildVersion(), std::move(*Sources));
		if (!Recipe) return std::unexpected(Recipe.error());
		return FPreparedShaderBuild{std::move(*Recipe), OutputKey};
	}

	auto FShaderBuilder::PrepareMounted(const FGeneratedShaderCompileRequest& Input, FShaderCompileOptions& Options,
		const std::vector<FShaderMacroDefinition>& Macros) -> std::expected<FResolvedShaderSources, std::string>
	{
		FShaderMetaData Meta; FShaderArtifactResolver Resolve;
		if (Options.SourceArtifacts)
		{
			std::string MountedIdentity;
			if (FShaderPaths::TryMakeVirtualSourcePath(Input.VirtualPath, MountedIdentity)) Options.VirtualShaderPath = std::move(MountedIdentity);
			std::vector<std::string> Paths;
			const auto Root = Options.SourceArtifacts->GetFiles().contains(Input.VirtualPath) ? Input.VirtualPath : Input.VirtualPath + ".slang";
			if (auto Result = DependencyResolver.Resolve(Root, Options, Paths); !Result) return std::unexpected(Result.error());
			auto Captured = CapturedMetaData(std::move(Paths), *Options.SourceArtifacts); if (!Captured) return std::unexpected(Captured.error());
			Meta = std::move(*Captured); Resolve = [Artifacts = Options.SourceArtifacts]() -> FArtifactResult { return Artifacts; };
		}
		else
		{
			// Only source discovery is serialized per request identity, never compilation or cache I/O.
			std::shared_ptr<std::mutex> Gate;
			{
				std::lock_guard Lock(SourcePreparationMutex);
				std::erase_if(SourcePreparationLocks, [](const auto& Item) { return Item.second.expired(); });
				auto& Weak = SourcePreparationLocks[BuildRequestKey(Input.VirtualPath, Options, Macros)]; Gate = Weak.lock();
				if (!Gate) { Gate = std::make_shared<std::mutex>(); Weak = Gate; }
			}
			std::lock_guard Lock(*Gate);
			if (auto Result = ResolveSourceMetaData(Input.VirtualPath, FShaderPaths::SourcePath(Input.VirtualPath), Options, Macros, Meta); !Result) return std::unexpected(Result.error());
			Resolve = [Meta] { return ShaderCompileUtilities::CaptureSourceArtifacts(Meta); };
		}
		return FResolvedShaderSources{Meta.SourceTreeSignature, std::move(Meta.PortableDependencies), std::move(Resolve), {}};
	}

	auto FShaderBuilder::CaptureExpectedSourceTree(const FShaderSourceTreeDescription& Tree, const FShaderCompileOptions& Options,
		bool bUseSnapshot) -> FArtifactResult
	{
		FShaderCompileOptions EnvironmentOptions(Options.Target);
		EnvironmentOptions.VirtualShaderPath = Tree.VirtualPath;
		EnvironmentOptions.CompilerEnvironment = CompilerEnvironmentIdentity;
		EnvironmentOptions.EntryPoints = Tree.EntryPoints;
		EnvironmentOptions.Frequencies = Tree.Frequencies;
		EnvironmentOptions.Macros = Tree.Macros;
		if (EnvironmentOptions.EntryPoints.size() > 8 || !HasValidUniqueEntryPoints(EnvironmentOptions))
			return std::unexpected(std::string("Generated shader request is invalid."));

		FShaderMetaData Meta;
		if (Options.SourceArtifacts)
		{
			EnvironmentOptions.SourceArtifacts = Options.SourceArtifacts;
			std::vector<std::string> Paths;
			const auto Root = Options.SourceArtifacts->GetFiles().contains(Tree.VirtualPath) ? Tree.VirtualPath : Tree.VirtualPath + ".slang";
			if (auto Result = DependencyResolver.Resolve(Root, EnvironmentOptions, Paths); !Result)
				return std::unexpected(Result.error());
			auto Captured = CapturedMetaData(std::move(Paths), *Options.SourceArtifacts);
			if (!Captured) return std::unexpected(Captured.error());
			Meta = std::move(*Captured);
		}
		else
		{
			std::vector<FShaderMacroDefinition> NormalizedMacros;
			if (auto Result = ShaderCompileUtilities::NormalizeMacros(EnvironmentOptions, NormalizedMacros); !Result)
				return std::unexpected(Result.error());
			bool bFresh = false;
			if (Tree.bCompleteClosure)
			{
				FShaderDependencyKey Key;
				ShaderCompileUtilities::BuildDependencyKey(Tree.VirtualPath, NormalizedMacros,
					CompilerEnvironmentIdentity, Options.Target, Key);
				std::lock_guard Lock(SourceTreeFingerprintCacheMutex);
				const auto Found = SourceTreeFingerprintCache.find(Key.Value);
				const bool bCurrent = Found != SourceTreeFingerprintCache.end()
					&& Found->second.Validation == ESourceTreeValidation::Current;
				if (bUseSnapshot && bCurrent && Found->second.Source->Fingerprint.ContentHash == Tree.ContentHash && Found->second.Artifacts)
					return Found->second.Artifacts;
				bFresh = !bCurrent && LastSourceChanges != nullptr;
			}
			if (auto Result = ResolveSourceMetaData(Tree.VirtualPath, FShaderPaths::SourcePath(Tree.VirtualPath),
				EnvironmentOptions, NormalizedMacros, Meta, bFresh); !Result)
				return std::unexpected(Result.error());
		}
		if (Meta.SourceTreeSignature != Tree.ContentHash)
			return std::unexpected(std::format("Shader virtual dependency '{}' resolves to conflicting content.", Tree.VirtualPath));
		if (Options.SourceArtifacts) return Options.SourceArtifacts;
		return ShaderCompileUtilities::CaptureSourceArtifacts(Meta);
	}

	auto FShaderBuilder::PrepareGenerated(const std::shared_ptr<const FGeneratedShaderCompileRequest>& Owned, FShaderCompileOptions& Options,
		const std::vector<FShaderMacroDefinition>& Macros) -> std::expected<FResolvedShaderSources, std::string>
	{
		const auto& Request = *Owned;
		auto Prefixes = Request.AllowedImportVirtualPrefixes;
		std::ranges::sort(Prefixes);
		Prefixes.erase(std::ranges::unique(Prefixes).begin(), Prefixes.end());
		// Material identity is bound to this exact captured environment. The dependency
		// resolver and compiler below read the same immutable bytes, including hits.
		auto Trees = Request.AdditionalSourceTrees;
		if (Request.ExpectedSourceTree) Trees.insert(Trees.begin(), *Request.ExpectedSourceTree);
		if (Trees.size() > 64) return std::unexpected(std::string("Generated shader source-root limit exceeded."));
		if (!Trees.empty()) {
			const bool bUseSnapshot = Request.VirtualPath.starts_with("/Generated/MaterialStages/");
			std::map<std::string, FSharedByteBuffer> Files;
			std::vector<std::string> Roots;
			uint64 TotalSourceBytes = 0;
			for (const auto& Tree : Trees) {
				auto Artifacts = CaptureExpectedSourceTree(Tree, Options, bUseSnapshot);
				if (!Artifacts) return std::unexpected(Artifacts.error());
				for (const auto& [Path, Bytes] : (*Artifacts)->GetFiles()) {
					const auto [It, Added] = Files.emplace(Path, Bytes);
					if (Added) {
						const auto Size = FByteView(Bytes).size();
						if (Files.size() > ShaderCaptureLimits::MaximumFiles || Size > ShaderCaptureLimits::MaximumFileBytes
							|| Size > ShaderCaptureLimits::MaximumTotalBytes - TotalSourceBytes)
							return std::unexpected(std::string("Captured shader source-root union exceeds canonical input limits."));
						TotalSourceBytes += Size;
					}
					if (!Added && FXxHash128::HashBuffer(It->second) != FXxHash128::HashBuffer(Bytes))
						return std::unexpected(std::string("Shader source roots resolve to conflicting content."));
				}
				for (const auto& Root : (*Artifacts)->GetSearchRoots())
					if (!std::ranges::contains(Roots, Root)) Roots.push_back(Root);
			}
			Options.SourceArtifacts = std::make_shared<const FShaderSourceArtifacts>(std::move(Files), std::move(Roots));
		}

		FShaderMetaData Meta;
		FShaderArtifactResolver Resolve;
		if (Options.SourceArtifacts)
		{
			std::vector<std::string> Paths;
			if (Request.ExpectedSourceTree && Request.ExpectedSourceTree->bCompleteClosure)
			{
				// The verified material environment is the complete declared closure.
				// The compiler filesystem has no fallback outside these immutable bytes.
				// Use the whole closure without re-running Slang dependency discovery.
				for (const auto& [Path, Data] : Options.SourceArtifacts->GetFiles())
					if (Path != Request.ExpectedSourceTree->VirtualPath && Path != Request.ExpectedSourceTree->VirtualPath + ".slang") Paths.push_back(Path);
			}
			else if (auto Result = DependencyResolver.ResolveSource(Request.VirtualPath.substr(1), Request.VirtualPath, Request.Source, Options, Paths); !Result)
				return std::unexpected(Result.error());
			for (const auto& Path : Paths)
				if (!Options.SourceArtifacts->GetFiles().contains(Path) || !std::ranges::any_of(Prefixes, [&](const auto& Prefix) { return Path.starts_with(Prefix); }))
					return std::unexpected(std::format("Generated shader import '{}' is not declared.", (Path)));
			auto Captured = CapturedMetaData(std::move(Paths), *Options.SourceArtifacts);
			if (!Captured) return std::unexpected(Captured.error());
			Meta = std::move(*Captured);
			Resolve = [Artifacts = Options.SourceArtifacts]() -> FArtifactResult { return Artifacts; };
		}
		else
		{
			const auto& Mounts = FShaderPaths::GetRegisteredMountPoints();
			if (Mounts.empty()) return std::unexpected(std::string("Generated shader compilation requires a registered shader mount"));
			const auto Mount = std::ranges::find_if(Mounts, [&](const auto& Item) {
				return std::ranges::any_of(Prefixes, [&](const auto& Prefix) { return Prefix.starts_with(Item.VirtualRoot); }); });
			const auto Hint = (std::filesystem::path(Mount != Mounts.end() ? Mount->SourceDir : Mounts.front().SourceDir) / "GeneratedMaterial.slang").generic_string();
			const auto CachePath = std::format("{}__GeneratedMaterials/{}", Mounts.front().VirtualRoot, FXxHash128::HashBuffer(Request.Source).ToString());
			FXxHash128Builder ImportHash;
			UpdateCanonicalHashString(ImportHash, "DurinGeneratedImportContext_v1"); UpdateCanonicalHashString(ImportHash, Hint);
			UpdateCanonicalHash(ImportHash, uint64(Prefixes.size())); for (const auto& Prefix : Prefixes) UpdateCanonicalHashString(ImportHash, Prefix);
			FShaderDependencyKey Key;
			ShaderCompileUtilities::BuildDependencyKey(std::format("{}/Imports/{}", CachePath, ImportHash.Finalize().ToString()), Macros, CompilerEnvironmentIdentity, Options.Target, Key);
			const auto ManifestPath = FShaderDependencyManifestStore::MakePath(CachePath, Key);
			bool Current = ManifestStore.Load(ManifestPath, Meta)
				&& ShaderCompileUtilities::TryReuseMetaData(Meta, FileFingerprintCache).Status == ShaderCompileUtilities::EMetaDataReuseStatus::Current;
			std::vector<std::string> Paths;
			if (Current)
			{
				for (const auto& Dependency : Meta.Dependencies) Paths.push_back(Dependency.NormalizedPath);
			}
			else
			{
				if (auto Result = DependencyResolver.ResolveSource(Request.VirtualPath.substr(1), Hint, Request.Source, Options, Paths); !Result) return std::unexpected(Result.error());
				if (auto Result = ShaderCompileUtilities::BuildShaderMetaData(Paths, FileFingerprintCache, Meta); !Result) return std::unexpected(Result.error());
			}
			if (auto Result = ValidateGeneratedImports(Paths, Prefixes); !Result) return std::unexpected(Result.error());
			if (!Current && !ManifestStore.Save(ManifestPath, Meta)) DURIN_WARN("Generated shader manifest write failed for {}", Request.VirtualPath);
			Resolve = [CapturedMeta = Meta] { return ShaderCompileUtilities::CaptureSourceArtifacts(CapturedMeta); };
		}
		FXxHash128Builder Tree; Tree.Update("DurinGeneratedShaderSourceTree_v1");
		UpdateCanonicalHash(Tree, FXxHash128::HashBuffer(Request.Source)); UpdateCanonicalHash(Tree, Meta.SourceTreeSignature);
		return FResolvedShaderSources{Tree.Finalize(), std::move(Meta.PortableDependencies), std::move(Resolve),
			std::shared_ptr<const std::string>(Owned, &Request.Source)};
	}


	auto FShaderBuilder::ValidateGeneratedImports(
		std::span<const std::string> DependencyPaths,
		std::span<const std::string> AllowedImportVirtualPrefixes) -> FShaderOperationResult
	{
		for (const std::string& PhysicalPath : DependencyPaths)
		{
			std::string VirtualPath;
			if (!FShaderPaths::TryMakeVirtualSourcePath(
				PhysicalPath, VirtualPath))
			{
				return std::unexpected(std::format("Shader dependency '{}' has no registered virtual identity.", (PhysicalPath)));
			}
			if (!std::ranges::any_of(
				AllowedImportVirtualPrefixes,
				[&](const std::string& Prefix) {
					return VirtualPath.starts_with(Prefix);
				}))
			{
				return std::unexpected(std::format("Generated shader import '{}' is not allowlisted.", (VirtualPath)));
			}
		}
		return {};
	}

	auto FShaderBuilder::ResolveSourceMetaData(
		std::string_view VirtualShaderPath,
		std::string_view SourceFilePath,
		const FShaderCompileOptions& EffectiveOptions,
		const std::vector<FShaderMacroDefinition>& NormalizedMacros,
		FShaderMetaData& OutMetaData, bool Fresh) -> FShaderOperationResult
	{
		FShaderDependencyKey DependencyKey;
		ShaderCompileUtilities::BuildDependencyKey(
			VirtualShaderPath, NormalizedMacros,
			EffectiveOptions.CompilerEnvironment, EffectiveOptions.Target, DependencyKey);
		const auto ManifestPath = FShaderDependencyManifestStore::MakePath(VirtualShaderPath, DependencyKey);
		bool bManifestCurrent = false;
		if (!Fresh && ManifestStore.Load(ManifestPath, OutMetaData))
		{
			const ShaderCompileUtilities::FMetaDataReuseResult ReuseResult =
				ShaderCompileUtilities::TryReuseMetaData(
					OutMetaData, FileFingerprintCache);
			bManifestCurrent = ReuseResult.Status
				== ShaderCompileUtilities::EMetaDataReuseStatus::Current;
			if (ReuseResult.Status
				== ShaderCompileUtilities::EMetaDataReuseStatus::Failed)
			{
				DURIN_WARN(
					"Failed to validate shader dependency manifest for {}: {}",
					VirtualShaderPath, std::string(ReuseResult.Error));
			}
		}
		if (bManifestCurrent) return {};

		std::vector<std::string> DependencyPaths;
		if (auto Result = DependencyResolver.Resolve(SourceFilePath, EffectiveOptions, DependencyPaths); !Result)
		{
			return Result;
		}
		FFileFingerprintCache FreshFiles;
		if (auto Result = ShaderCompileUtilities::BuildShaderMetaData(DependencyPaths, Fresh ? FreshFiles : FileFingerprintCache, OutMetaData); !Result)
			return Result;
		if (!ManifestStore.Save(ManifestPath, OutMetaData))
		{
			DURIN_WARN("Shader dependency manifest write failed for {}",
				VirtualShaderPath);
		}
		return {};
	}

}
