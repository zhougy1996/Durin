#include "ShaderBuilder.h"
#include "Threading/RunnableThread.h"
#include "ShaderSourceResolver.h"
#include "ShaderCaptureLimits.h"

#include "ShaderCompileUtilities.h"
#include "Shader/ShaderCompiledOutput.h"
#include "ShaderDependencyManifestStore.h"
#include "SlangShaderDependencyResolver.h"

#include "Misc/Guid.h"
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
			Result.SourceTreeSignature = ShaderCompileUtilities::SourceTreeSignature(Result.PortableDependencies);
			return Result;
		}

		auto ResolveCaptured(const FSlangShaderDependencyResolver& Resolver, const std::string& Path,
			const FShaderCompileOptions& Options) -> std::expected<FShaderMetaData, std::string>
		{
			const auto Root = Options.SourceArtifacts->GetFiles().contains(Path) ? Path : Path + ".slang";
			std::vector<std::string> Paths;
			if (auto Result = Resolver.Resolve(Root, Options, Paths); !Result) return std::unexpected(Result.error());
			return CapturedMetaData(std::move(Paths), *Options.SourceArtifacts);
		}

		auto MakeSourceTree(const std::string& Path, FShaderMetaData&& Meta) -> std::shared_ptr<const FShaderSourceTree>
		{
			FShaderSourceTree Tree{.Fingerprint = {Path, Meta.SourceTreeSignature}};
			Tree.DependencyPaths.reserve(Meta.PortableDependencies.size());
			for (auto& Dependency : Meta.PortableDependencies)
				Tree.DependencyPaths.push_back(std::move(Dependency.VirtualPath));
			return std::make_shared<const FShaderSourceTree>(std::move(Tree));
		}
	}

	auto FShaderSourceResolver::ApplySourceChanges(const FShaderSourceChangeBatch& Changes) -> void
	{
		const bool bCanRecheckFiles = Changes.bComplete && Changes.bContentOnly;
		if (bCanRecheckFiles && Changes.Paths.empty()) return;

		std::lock_guard Lock(SourceTreeFingerprintCacheMutex);
		ManifestStore = std::make_shared<FShaderDependencyManifestStore>(FGuid::NewGuid().ToString());
		std::erase_if(SourceTreeFingerprintCache, [&](const auto& Entry) {
			const auto& Tree = Entry.second;
			if (bCanRecheckFiles && std::ranges::none_of(Changes.Paths, [&](const auto& Path) {
				return std::ranges::binary_search(Tree.Source->DependencyPaths, Path);
			})) return false;
			SourceTreeSnapshotBytes -= Tree.SnapshotBytes;
			return true;
		});
	}

	auto FShaderSourceResolver::BuildSourceTreeFingerprint(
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

	auto FShaderSourceResolver::BuildSourceTree(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options)
		-> std::expected<std::shared_ptr<const FShaderSourceTree>, std::string>
	{
		if (VirtualShaderPath.empty())
		{
			return std::unexpected(std::string("Shader type virtual shader path must not be empty"));
		}
		FShaderCompileOptions EffectiveOptions = Options;
		EffectiveOptions.VirtualShaderPath = VirtualShaderPath;
		EffectiveOptions.CompilerEnvironment = CompilerEnvironmentIdentity;
		if (Options.SourceArtifacts)
		{
			auto Meta = ResolveCaptured(DependencyResolver, EffectiveOptions.VirtualShaderPath, EffectiveOptions);
			if (!Meta) return std::unexpected(Meta.error());
			return MakeSourceTree(EffectiveOptions.VirtualShaderPath, std::move(*Meta));
		}
		if (auto Result = ShaderCompileUtilities::NormalizeMacros(Options, EffectiveOptions.Macros); !Result)
			return std::unexpected(Result.error());
		const auto DependencyKey = ShaderCompileUtilities::BuildDependencyKey(EffectiveOptions);
		for (;;)
		{
			std::shared_ptr<FShaderDependencyManifestStore> Observed;
			{
				std::lock_guard Lock(SourceTreeFingerprintCacheMutex);
				Observed = ManifestStore;
				if (const auto Found = SourceTreeFingerprintCache.find(DependencyKey.Value); Found != SourceTreeFingerprintCache.end())
					return Found->second.Source;
			}

			auto Cached = ResolveSourceTree(EffectiveOptions);
			std::lock_guard Lock(SourceTreeFingerprintCacheMutex);
			// Dependency resolution runs outside the cache lock. Retry if a batch arrived meanwhile.
			if (Observed != ManifestStore) continue;
			if (const auto Found = SourceTreeFingerprintCache.find(DependencyKey.Value); Found != SourceTreeFingerprintCache.end())
				return Found->second.Source;
			if (!Cached) return std::unexpected(std::move(Cached.error()));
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

	auto FShaderSourceResolver::ResolveSourceTree(const FShaderCompileOptions& Options)
		-> std::expected<FCachedSourceTree, std::string>
	{
		const auto& Path = Options.VirtualShaderPath;
		auto Resolved = ResolveRoot(Options);
		if (!Resolved) return std::unexpected(Resolved.error());
		auto& MetaData = *Resolved;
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
			if (auto Captured = ShaderCompileUtilities::CaptureSourceArtifacts(MetaData))
			{
				Cached.Artifacts = std::move(*Captured);
				Cached.SnapshotBytes = SnapshotBytes;
			}
		}
		Cached.Source = MakeSourceTree(Path, std::move(MetaData));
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
		Options.CompilerEnvironment = GetCompilerEnvironmentIdentity();
		Options.EntryPoints = Request.EntryPoints;
		Options.Frequencies = Request.Frequencies;
		Options.Macros = Request.Macros;
		Options.StaticUniforms = Request.StaticUniforms;
		Options.ParameterSignatures = Request.ParameterSignatures;
		Options.SourceArtifacts = Request.SourceArtifacts;
		if (!HasValidUniqueEntryPoints(Options)) return std::unexpected("Shader entry-point request is invalid.");
		const bool Generated = Kind == ESourceKind::Generated;
		auto Sources = SourceResolver.Resolve(Options, Generated ? &Request : nullptr);
		if (!Sources) return std::unexpected(Sources.error());
		auto Session = MakeShaderSessionRequest(Options, GetBuildVersion(), std::move(*Sources),
			Generated ? std::shared_ptr<const std::string>(Owned, &Request.Source) : nullptr);
		if (!Session) return std::unexpected(Session.error());
		Options.SourceArtifacts.reset();
		return FPreparedShaderBuild{std::move(Options), std::move(*Session)};
	}

	auto FShaderSourceResolver::CaptureExpectedSourceTree(const FShaderSourceTreeDescription& Tree, const FShaderCompileOptions& Options) -> FArtifactResult
	{
		FShaderCompileOptions EnvironmentOptions(Options.Target);
		EnvironmentOptions.VirtualShaderPath = Tree.VirtualPath;
		EnvironmentOptions.CompilerEnvironment = CompilerEnvironmentIdentity;
		EnvironmentOptions.EntryPoints = Tree.EntryPoints;
		EnvironmentOptions.Frequencies = Tree.Frequencies;
		EnvironmentOptions.Macros = Tree.Macros;
		if (EnvironmentOptions.EntryPoints.size() > 8 || !HasValidUniqueEntryPoints(EnvironmentOptions))
			return std::unexpected(std::string("Generated shader request is invalid."));

		EnvironmentOptions.SourceArtifacts = Options.SourceArtifacts;
		if (auto Result = ShaderCompileUtilities::NormalizeMacros(EnvironmentOptions, EnvironmentOptions.Macros); !Result)
			return std::unexpected(Result.error());
		if (!Options.SourceArtifacts && Tree.bCompleteClosure)
		{
			const auto Key = ShaderCompileUtilities::BuildDependencyKey(EnvironmentOptions);
			std::lock_guard Lock(SourceTreeFingerprintCacheMutex);
			const auto Found = SourceTreeFingerprintCache.find(Key.Value);
			if (Found != SourceTreeFingerprintCache.end() && Found->second.Artifacts
				&& Found->second.Source->Fingerprint.ContentHash == Tree.ContentHash)
				return Found->second.Artifacts;
		}
		auto Resolved = ResolveRoot(EnvironmentOptions);
		if (!Resolved) return std::unexpected(Resolved.error());
		const auto& Meta = *Resolved;
		if (Meta.SourceTreeSignature != Tree.ContentHash)
			return std::unexpected(std::format("Shader virtual dependency '{}' resolves to conflicting content.", Tree.VirtualPath));
		if (Options.SourceArtifacts) return Options.SourceArtifacts;
		return ShaderCompileUtilities::CaptureSourceArtifacts(Meta);
	}

	auto FShaderSourceResolver::ResolveGenerated(const FGeneratedShaderCompileRequest& Request, FShaderCompileOptions& Options)
		-> std::expected<FShaderMetaData, std::string>
	{
		const auto& Prefixes = Request.AllowedImportVirtualPrefixes;
		auto Trees = Request.AdditionalSourceTrees;
		if (Request.ExpectedSourceTree) Trees.insert(Trees.begin(), *Request.ExpectedSourceTree);
		if (Trees.size() > 64) return std::unexpected(std::string("Generated shader source-root limit exceeded."));
		if (!Trees.empty()) {
			std::map<std::string, FSharedByteBuffer> Files;
			std::vector<std::string> Roots;
			uint64 TotalSourceBytes = 0;
			for (const auto& Tree : Trees) {
				auto Artifacts = CaptureExpectedSourceTree(Tree, Options);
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

		if (Options.SourceArtifacts)
		{
			std::vector<std::string> Paths;
			if (Request.ExpectedSourceTree && Request.ExpectedSourceTree->bCompleteClosure)
			{
				// The environment root declares imports and is replaced by the generated source.
				for (const auto& [Path, Data] : Options.SourceArtifacts->GetFiles())
					if (Path != Request.ExpectedSourceTree->VirtualPath && Path != Request.ExpectedSourceTree->VirtualPath + ".slang") Paths.push_back(Path);
			}
			else if (auto Result = DependencyResolver.ResolveSource(Request.VirtualPath.substr(1), Request.VirtualPath, Request.Source, Options, Paths); !Result)
				return std::unexpected(Result.error());
			return CapturedMetaData(std::move(Paths), *Options.SourceArtifacts);
		}
		const auto& Mounts = FShaderPaths::GetRegisteredMountPoints();
		if (Mounts.empty()) return std::unexpected("Generated shader compilation requires a registered shader mount");
		const auto Mount = std::ranges::find_if(Mounts, [&](const auto& Item) {
			return std::ranges::any_of(Prefixes, [&](const auto& Prefix) { return Prefix.starts_with(Item.VirtualRoot); });
		});
		const auto& Base = Mount == Mounts.end() ? Mounts.front() : *Mount;
		const auto Hint = (std::filesystem::path(Base.SourceDir) / "Generated.slang").generic_string();
		return Discover(Options, Request.Source, Hint);
	}

	auto FShaderSourceResolver::Resolve(FShaderCompileOptions& Options, const FGeneratedShaderCompileRequest* Generated)
		-> std::expected<FShaderMetaData, std::string>
	{
		if (auto Result = ShaderCompileUtilities::NormalizeMacros(Options, Options.Macros); !Result)
			return std::unexpected(Result.error());
		if (!Generated)
		{
			auto Meta = ResolveRoot(Options);
			std::string Mounted;
			if (Options.SourceArtifacts && FShaderPaths::TryMakeVirtualSourcePath(Options.VirtualShaderPath, Mounted))
				Options.VirtualShaderPath = std::move(Mounted);
			return Meta;
		}
		auto Meta = ResolveGenerated(*Generated, Options);
		if (!Meta) return std::unexpected(Meta.error());
		// Authorization belongs to the caller, even when discovery or compilation is shared.
		for (const auto& Dependency : Meta->PortableDependencies)
		{
			if (!std::ranges::any_of(Generated->AllowedImportVirtualPrefixes, [&](const auto& Prefix) {
				return !Prefix.empty() && Dependency.VirtualPath.starts_with(Prefix);
			})) return std::unexpected(std::format("Generated shader import '{}' is not declared.", Dependency.VirtualPath));
		}
		return Meta;
	}

	auto FShaderSourceResolver::ResolveRoot(const FShaderCompileOptions& Options) -> std::expected<FShaderMetaData, std::string>
	{
		if (Options.SourceArtifacts) return ResolveCaptured(DependencyResolver, Options.VirtualShaderPath, Options);
		return Discover(Options);
	}

	auto FShaderSourceResolver::Discover(const FShaderCompileOptions& Options, std::string_view Source, std::string_view Hint)
		-> std::expected<FShaderMetaData, std::string>
	{
		const auto Key = ShaderCompileUtilities::BuildDependencyKey(Options, Hint, Source);
		const auto& Path = Options.VirtualShaderPath;
		const auto Manifest = FShaderDependencyManifestStore::MakePath(Source.empty() ? Path :
			FShaderPaths::GetRegisteredMountPoints().front().VirtualRoot + "__Generated/" + Key.Value.ToString(), Key);
		std::shared_ptr<std::mutex> Gate;
		{
			std::lock_guard Lock(SourcePreparationMutex);
			std::erase_if(SourcePreparationLocks, [](const auto& Item) { return Item.second.expired(); });
			auto& Weak = SourcePreparationLocks[Key.Value];
			Gate = Weak.lock();
			if (!Gate) { Gate = std::make_shared<std::mutex>(); Weak = Gate; }
		}
		std::lock_guard Lock(*Gate);
		for (;;)
		{
			std::shared_ptr<FShaderDependencyManifestStore> Store;
			{ std::lock_guard Guard(SourceTreeFingerprintCacheMutex); Store = ManifestStore; }
			FShaderMetaData Meta;
			if (!Store->Load(Manifest, Meta))
			{
				std::vector<std::string> Paths;
				auto Result = Source.empty()
					? DependencyResolver.Resolve(FShaderPaths::SourcePath(Path), Options, Paths)
					: DependencyResolver.ResolveSource(Path.substr(1), Hint, Source, Options, Paths);
				if (!Result) return std::unexpected(Result.error());
				if (auto Built = ShaderCompileUtilities::BuildShaderMetaData(Paths, Store->Files, Meta); !Built)
					return std::unexpected(Built.error());
				if (!Store->Save(Manifest, Meta)) DURIN_WARN("Shader dependency manifest write failed for {}", Path);
			}
			std::lock_guard Guard(SourceTreeFingerprintCacheMutex);
			if (Store == ManifestStore) return Meta;
		}
	}
}
