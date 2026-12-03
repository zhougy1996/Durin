#include "BuildServiceBackendPrivate.h"

#include "CacheDispatchPrivate.h"
#include "ShaderBuildSession.h"
#include "SlangModuleCache.h"
#include "ShaderBuildTestSupport.h"
#include "Shader/ShaderCompiledOutput.h"
#include "MetalLibraryBuild.h"
#include "ShaderBuildVersion.h"
#include "ShaderSharedOutput.h"
#include "ShaderCaptureLimits.h"
#include "SlangShaderCompiler.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Serialization/BinaryFormat.h"
#include "Hash/CanonicalHash.h"

namespace Durin
{
	namespace ShaderBuildPrivate
	{
		struct FShaderCompilerState
		{
			FSlangShaderCompiler Compiler;
			std::unique_ptr<FSlangModuleCache> MaterialModules = std::make_unique<FSlangModuleCache>();
			const std::string Environment = Compiler.GetEnvironmentIdentity();
			const uint64 BuildVersion = ShaderBuildPrivate::BuildVersion(Environment);
			std::function<void(std::string_view)> BeforeGeneratedCompile;
			std::atomic_uint64_t ProducerMicroseconds = 0;
		};

		auto MakeShaderCompilerState(std::function<void(std::string_view)> BeforeGeneratedCompile)
			-> std::shared_ptr<FShaderCompilerState>
		{
			auto Compiler = std::make_shared<FShaderCompilerState>();
			Compiler->BeforeGeneratedCompile = std::move(BeforeGeneratedCompile);
			return Compiler;
		}

		auto ResetShaderCompilerForTests(FShaderCompilerState& Compiler, EModuleCacheReset Modules) -> void
		{
			if (Modules == EModuleCacheReset::Disable)
				Compiler.MaterialModules.reset();
			else if (Modules == EModuleCacheReset::Clear || !Compiler.MaterialModules)
				Compiler.MaterialModules = std::make_unique<FSlangModuleCache>();
			Compiler.ProducerMicroseconds = 0;
		}
	}

	auto GetShaderBuildDescriptor() -> DerivedData::FBuildFunctionDescriptor
	{
		return {"Durin.Shader.Compile", ShaderCompileBuildFunctionVersion, ShaderCompileConstantsSchemaVersion,
			"Shader.Output", ShaderCompileOutputSchemaVersion, DerivedData::FCacheBucket::FromString("Shader")};
	}
	using namespace DerivedData;
	using ShaderBuildPrivate::FShaderCompilerState;
	namespace
	{
		auto Indexed(std::string_view Prefix, uint64 Index, std::string_view Suffix = {}) -> std::string
		{
			std::string Name(Prefix); Name += std::to_string(Index); Name += Suffix; return Name;
		}
		auto FindInputValue(const FBuildInput& Input, std::string_view Id) -> const FBuildInputValue*
		{
			const auto Found = std::ranges::lower_bound(Input.Values, Id, {}, &FBuildInputValue::Name);
			return Found != Input.Values.end() && Found->Name == Id ? &*Found : nullptr;
		}
		auto Boundary(std::string Error) -> std::string { return {std::string(Error)}; }
		auto Invalid() -> std::string { return Boundary(std::string("Captured shader paths or bytes exceed canonical input limits.")); }
		auto Descriptor() -> FBuildFunctionDescriptor { return GetShaderBuildDescriptor(); }
		auto Reference(const FShaderVariantKey& Variant) -> FBuildInputReference
			{ return {"Closure", Variant.Value, "ShaderVariant", 9, "Shader.SourceClosure", 2}; }
		struct FOptions
		{
			FShaderCompileOptions Value;
			std::vector<std::string> Roots;
			bool Generated = false;
		};
		// Options is a canonical, bounded byte constant, not a native struct image.
		// Its versioned fields preserve entry, macro and search-root order explicitly.
		auto ReadOptions(const FBuildContext& Context) -> std::optional<FOptions>
		{
			const auto* Bytes = Context.FindConstant<std::string>("Options");
			if (!Bytes) return {};
			FBinaryReader Reader(std::as_bytes(std::span(Bytes->data(), Bytes->size())), {.MaximumTotalBytes = 1024 * 1024});
			FOptions Result; uint32 Version = 0, Generated = 0, Count = 0;
			if (!Reader.ReadU32(Version) || Version != ShaderCompileConstantsSchemaVersion
				|| !Reader.ReadString(Result.Value.VirtualShaderPath, ShaderCaptureLimits::MaximumPathBytes) || Result.Value.VirtualShaderPath.empty()
				|| !Reader.ReadString(Result.Value.CompilerEnvironment, 32768)) return {};
			uint32 Platform = 0, Backend = 0, Intermediate = 0, Output = 0;
			if (!Reader.ReadU32(Platform) || !Reader.ReadU32(Backend)
				|| !Reader.ReadU32(Intermediate) || !Reader.ReadU32(Output)
				|| !Reader.ReadU64(Result.Value.Target.SettingsDigest.HashLow)
				|| !Reader.ReadU64(Result.Value.Target.SettingsDigest.HashHigh)) return {};
			Result.Value.Target.Platform = EShaderTargetPlatform(Platform);
			Result.Value.Target.Backend = EShaderRuntimeBackend(Backend);
			Result.Value.Target.IntermediateFormat = EShaderCodeFormat(Intermediate);
			Result.Value.Target.OutputFormat = EShaderCodeFormat(Output);
			if ((Result.Value.Target != VulkanShaderTarget && Result.Value.Target != MetalShaderTarget)
				|| !Reader.ReadU32(Generated) || Generated > 1
				|| !Reader.ReadU32(Count) || !Count || Count > 32) return {};
			Result.Generated = Generated != 0; Result.Value.EntryPoints.reserve(Count); Result.Value.Frequencies.reserve(Count);
			std::set<std::pair<std::string, uint32>> UniqueEntries;
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				std::string Name; uint32 Frequency = 0;
				if (!Reader.ReadString(Name, 32768) || Name.empty() || !Reader.ReadU32(Frequency)
					|| Frequency > uint32(EShaderFrequency::RayMiss) || !UniqueEntries.emplace(Name, Frequency).second) return {};
				Result.Value.EntryPoints.push_back(std::move(Name)); Result.Value.Frequencies.push_back(EShaderFrequency(Frequency));
			}
			if (!Reader.ReadU32(Count) || Count > 512) return {};
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				FShaderMacroDefinition Macro; uint32 HasValue = 0; std::string Value;
				if (!Reader.ReadString(Macro.Name, 32768) || !Reader.ReadU32(HasValue) || HasValue > 1
					|| !Reader.ReadString(Value, 32768) || (!HasValue && !Value.empty())) return {};
				if (HasValue) Macro.Value = std::move(Value);
				Result.Value.Macros.push_back(std::move(Macro));
			}
			if (!Reader.ReadU32(Count) || Count > 256) return {};
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				std::string Root;
				if (!Reader.ReadString(Root, ShaderCaptureLimits::MaximumPathBytes) || Root.empty()) return {};
				Result.Roots.push_back(std::move(Root));
			}
			if (!Reader.IsAtEnd()) return {};
			std::vector<FShaderMacroDefinition> Normalized;
			if (!ShaderCompileUtilities::NormalizeMacros(Result.Value, Normalized)
				|| !std::ranges::equal(Normalized, Result.Value.Macros, [](const auto& A, const auto& B) { return A.Name == B.Name && A.Value == B.Value; })) return {};
			return Result;
		}
		auto Portable(std::string Path) -> std::string
		{
			std::string Mounted;
			if (FShaderPaths::TryMakeVirtualSourcePath(Path, Mounted)) return Mounted;
			return Path.ends_with(".slang") ? Path.substr(0, Path.size() - 6) : Path;
		}
		class FResolver final : public IBuildInputResolver
		{
		public:
			FBuildInputReference Identity;
			std::vector<FShaderPortableDependency> Dependencies;
			std::optional<std::string> Generated;
			FShaderArtifactResolver Capture;
			auto ResolveInputMeta(const FBuildDefinition& Definition, IRequestOwner& Owner, FOnBuildInputMetaResolved&& OnResolved) const -> void override
			{
				const auto Sources = Definition.GetSources();
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
				if (Owner.IsCanceled()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok});
				if (Sources.size() != 1 || Sources[0] != FBuildSourceReference{"Closure", "CapturedShaderClosure"}) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				return OnResolved({std::vector{Identity}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok});
			}
			auto ResolveInputData(const FBuildAction& Action, IRequestOwner& Owner, FOnBuildInputDataResolved&& OnResolved) const -> void override
			{
				const auto Inputs = Action.GetInputs();
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
				if (Inputs.size() != 1 || Inputs[0] != Identity || Dependencies.size() > ShaderCaptureLimits::MaximumFiles) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				if (Owner.IsCanceled()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok});
				auto Artifacts = Capture();
				if (!Artifacts) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				if (!*Artifacts) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				std::map<std::string, std::pair<std::string, const FSharedByteBuffer*>> Files;
				for (const auto& [Path, Bytes] : (*Artifacts)->GetFiles())
				{
					const auto Name = Portable(Path);
					if (!Files.emplace(Name, std::pair{Name + (Path.ends_with(".slang") ? ".slang" : ""), &Bytes}).second)
						return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				}
				FBuildInput Input{.Identity = Identity};
				Input.Values.reserve(Dependencies.size() + 1 + Generated.has_value());
				FBinaryWriter Metadata({.MaximumTotalBytes = ShaderCaptureLimits::MaximumFileTableBytes});
				Metadata.WriteU32(uint32(Dependencies.size())); uint64 Bytes = 0;
				for (size_t Index = 0; Index < Dependencies.size(); ++Index)
				{
					if (Owner.IsCanceled()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok});
					const auto& Dependency = Dependencies[Index]; const auto Found = Files.find(Dependency.VirtualPath);
					if (Found == Files.end()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
					const auto& Data = *Found->second.second;
					if (Data.size() > ShaderCaptureLimits::MaximumFileBytes || Data.size() > ShaderCaptureLimits::MaximumTotalBytes - Bytes
						|| Found->second.first.size() > ShaderCaptureLimits::MaximumPathBytes) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
					Bytes += Data.size();
					if (FXxHash64::HashBuffer(Data) != Dependency.ContentHash) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
					Metadata.WriteString(Found->second.first);
					Input.Values.push_back({Indexed("File/", Index), Data});
				}
				if (Generated)
					Input.Values.push_back({"Generated", FSharedByteBuffer::Copy(std::as_bytes(std::span(Generated->data(), Generated->size())))});
				if (Metadata.HasError()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				Input.Values.push_back({"FileTable", FSharedByteBuffer::Take(Metadata.TakeBytes())});
				return OnResolved({std::vector{std::move(Input)}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok});
			}
		};
		class FFunction final : public IBuildFunction
		{
		public:
			explicit FFunction(std::shared_ptr<FShaderCompilerState> InCompiler) : Compiler(std::move(InCompiler)) {}
			auto GetName() const -> std::string_view override { return "Durin.Shader.Compile"; }
			auto GetVersion() const -> uint32 override { return ShaderCompileBuildFunctionVersion; }
			auto Configure(FBuildConfigContext& Context) const -> void override
			{ const auto D = Descriptor(); Context.SetConstantsSchema(D.ConstantsSchema); Context.SetOutput(D.OutputType, D.OutputSchema); Context.SetCacheBucket(D.Bucket); }
			auto Build(FBuildContext& Context) const -> void override
			{
				auto Fail = [&](std::string Text) { Context.AddError(std::move(Text)); };
				const auto* BuilderVersion = Context.FindConstant<uint64>("BuilderVersion");
				if (!BuilderVersion || !*BuilderVersion || *BuilderVersion != Compiler->BuildVersion)
					return Context.FailExecution("Shader builder identity does not match the build request.");
				auto Options = ReadOptions(Context); const auto* InputPtr = Context.FindInput("Closure");
				if (!Options || !InputPtr) return Fail(Invalid());
				const auto& Input = *InputPtr;
				if (Input.Identity != Reference({.Value = Input.Identity.Identity})) return Fail(Invalid());
				const auto* Table = FindInputValue(Input, "FileTable");
				if (!Input.Metadata.IsEmpty() || !Table) return Fail(Invalid());
				FBinaryReader Reader(Table->Data.GetBytes(), {.MaximumTotalBytes = ShaderCaptureLimits::MaximumFileTableBytes}); uint32 Count = 0;
				if (!Reader.ReadU32(Count) || Count > ShaderCaptureLimits::MaximumFiles || Input.Values.size() != Count + 1 + size_t(Options->Generated)) return Fail(Invalid());
				std::map<std::string, FSharedByteBuffer> Files; FShaderMetaData Meta;
				uint64 Bytes = 0;
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					if (Context.IsCanceled()) return;
					std::string Path;
					if (!Reader.ReadString(Path, ShaderCaptureLimits::MaximumPathBytes) || Path.empty() || !Path.starts_with('/')
						|| std::filesystem::path(Path).lexically_normal().generic_string() != Path) return Fail(Invalid());
					const auto* Found = FindInputValue(Input, Indexed("File/", Index));
					if (!Found || Found->Data.size() > ShaderCaptureLimits::MaximumFileBytes
						|| Found->Data.size() > ShaderCaptureLimits::MaximumTotalBytes - Bytes) return Fail(Invalid());
					Bytes += Found->Data.size();
					const auto Name = Path.ends_with(".slang") ? Path.substr(0, Path.size() - 6) : Path;
					if (!Meta.PortableDependencies.empty() && Meta.PortableDependencies.back().VirtualPath >= Name) return Fail(Invalid());
					Meta.PortableDependencies.push_back({Name, FXxHash64::HashBuffer(Found->Data.GetBytes())});
					if (!Files.emplace(Path, Found->Data).second) return Fail(Invalid());
				}
				if (!Reader.IsAtEnd()) return Fail(Invalid());
				FXxHash128Builder Tree; UpdateCanonicalHashString(Tree, "DurinShaderPortableSourceTree_v1");
				UpdateCanonicalHash(Tree, uint64(Meta.PortableDependencies.size()));
				for (const auto& Dependency : Meta.PortableDependencies) { UpdateCanonicalHashString(Tree, Dependency.VirtualPath); UpdateCanonicalHash(Tree, Dependency.ContentHash); }
				Meta.SourceTreeSignature = Tree.Finalize();
				std::string Generated;
				if (Options->Generated)
				{
					const auto* Found = FindInputValue(Input, "Generated");
					if (!Found || Found->Data.IsEmpty() || Found->Data.size() > 1024 * 1024) return Fail(Invalid());
					Generated.assign(reinterpret_cast<const char*>(Found->Data.data()), Found->Data.size());
					FXxHash128Builder Combined; Combined.Update("DurinGeneratedShaderSourceTree_v1");
					UpdateCanonicalHash(Combined, FXxHash128::HashBuffer(Generated)); UpdateCanonicalHash(Combined, Meta.SourceTreeSignature);
					Meta.SourceTreeSignature = Combined.Finalize();
				}
				FShaderVariantKey Variant; ShaderCompileUtilities::BuildVariantKey(Options->Value.VirtualShaderPath, Meta, Options->Value.Macros, Options->Value.CompilerEnvironment, Options->Value.Target, Variant);
				if (Variant.Value != Input.Identity.Identity || Options->Value.CompilerEnvironment != Compiler->Environment)
					return ShaderSharedOutput::SaveErrors(Context, FShaderCompilerOutput::Failure("Shader virtual dependency resolves to conflicting content.").Errors);
				Options->Value.SourceArtifacts = std::make_shared<const FShaderSourceArtifacts>(std::move(Files), std::move(Options->Roots));
				if (Context.IsCanceled()) return;
				const auto ProducerBegin = std::chrono::steady_clock::now();
				auto Product = Options->Generated
					? Compiler->Compiler.CompileSource(Options->Value.VirtualShaderPath.substr(1), Options->Value.VirtualShaderPath, Generated, Options->Value, Compiler->BeforeGeneratedCompile,
						Options->Value.VirtualShaderPath.starts_with("/Generated/MaterialStages/") ? Compiler->MaterialModules.get() : nullptr)
					: Compiler->Compiler.Compile(Options->Value.VirtualShaderPath, Options->Value);
				Compiler->ProducerMicroseconds.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
					std::chrono::steady_clock::now() - ProducerBegin).count(), std::memory_order_relaxed);
				ShaderSharedOutput::Write(Context, Options->Value, Product);
			}
		private: std::shared_ptr<FShaderCompilerState> Compiler;
		};
	}
	namespace
	{
		template<class TWriter>
		auto WriteSessionOptions(TWriter& Writer, const FShaderCompileOptions& Options,
			const std::vector<std::string>& Roots, bool Generated) -> void
		{
			Writer.WriteU32(ShaderCompileConstantsSchemaVersion);
			Writer.WriteString(Options.VirtualShaderPath); Writer.WriteString(Options.CompilerEnvironment);
			Writer.WriteU32(uint32(Options.Target.Platform)); Writer.WriteU32(uint32(Options.Target.Backend));
			Writer.WriteU32(uint32(Options.Target.IntermediateFormat)); Writer.WriteU32(uint32(Options.Target.OutputFormat));
			Writer.WriteU64(Options.Target.SettingsDigest.HashLow); Writer.WriteU64(Options.Target.SettingsDigest.HashHigh);
			Writer.WriteU32(Generated); Writer.WriteU32(uint32(Options.EntryPoints.size()));
			for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
			{ Writer.WriteString(Options.EntryPoints[Index]); Writer.WriteU32(uint32(Options.Frequencies[Index])); }
			Writer.WriteU32(uint32(Options.Macros.size()));
			for (const auto& Macro : Options.Macros)
			{
				Writer.WriteString(Macro.Name); Writer.WriteU32(Macro.Value.has_value()); Writer.WriteString(Macro.Value.value_or(""));
			}
			Writer.WriteU32(uint32(Roots.size())); for (const auto& Root : Roots) Writer.WriteString(Root);
		}
		struct FOptionsSizeWriter
		{
			uint64 Bytes = 0;
			auto WriteU32(uint32) -> void { Bytes += 4; }
			auto WriteU64(uint64) -> void { Bytes += 8; }
			auto WriteString(std::string_view Value) -> void { Bytes += 8 + Value.size(); }
		};
	}
	auto PrepareShaderSessionRecipe(const FShaderCompileOptions& Options, const FShaderVariantKey& Variant,
		uint64 BuilderVersion, std::vector<FShaderPortableDependency> Dependencies, bool Generated, FShaderArtifactResolver Resolve)
		-> std::expected<FShaderSessionRecipe, std::string>
	{
		std::vector<std::string> Roots;
		if (Options.SourceArtifacts) Roots = Options.SourceArtifacts->GetSearchRoots();
		else for (const auto& Mount : FShaderPaths::GetRegisteredMountPoints()) Roots.push_back(Mount.VirtualRoot);
		if (Options.SourceArtifacts) for (auto& Root : Roots)
		{
			std::string Virtual;
			if (FShaderPaths::TryMakeVirtualSourcePath(Root.ends_with('/') ? Root : Root + '/', Virtual)) Root = std::move(Virtual);
		}
		if (!BuilderVersion || Options.VirtualShaderPath.empty() || Options.VirtualShaderPath.size() > ShaderCaptureLimits::MaximumPathBytes
			|| Options.EntryPoints.empty() || Options.EntryPoints.size() > 32 || Options.EntryPoints.size() != Options.Frequencies.size()
			|| Options.Macros.size() > 512 || Roots.size() > 256 || Variant.Value.IsZero() || !Resolve)
			return std::unexpected(std::string("Shader entry-point request is invalid."));
		std::set<std::pair<std::string_view, EShaderFrequency>> UniqueEntries;
		for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
		{
			const std::string_view Name = Options.EntryPoints[Index];
			if (Name.empty() || Name.size() > 32768 || uint32(Options.Frequencies[Index]) > uint32(EShaderFrequency::RayMiss)
				|| !UniqueEntries.emplace(Name, Options.Frequencies[Index]).second)
				return std::unexpected(std::string("Shader entry-point request is invalid."));
		}
		for (const auto& Root : Roots) if (Root.empty() || Root.size() > ShaderCaptureLimits::MaximumPathBytes)
			return std::unexpected(std::string("Shader entry-point request is invalid."));
		for (const auto& Macro : Options.Macros)
			if (Macro.Name.size() > 32768 || (Macro.Value && Macro.Value->size() > 32768))
				return std::unexpected(std::string("Shader entry-point request is invalid."));
		FOptionsSizeWriter Size; WriteSessionOptions(Size, Options, Roots, Generated);
		if (Size.Bytes > 1024 * 1024 || Options.CompilerEnvironment.size() > 32768)
			return std::unexpected(std::string("Shader entry-point request is invalid."));
		return FShaderSessionRecipe{Variant, BuilderVersion, std::move(Roots), std::move(Dependencies), Generated, std::move(Resolve)};
	}
	auto MakeShaderSessionRequest(const FShaderCompileOptions& Options, FShaderSessionRecipe Recipe,
		std::optional<std::string> GeneratedSource) -> std::expected<FShaderSessionRequest, std::string>
	{
		FBinaryWriter Writer({.MaximumTotalBytes = 1024 * 1024}); Writer.Reserve(512);
		WriteSessionOptions(Writer, Options, Recipe.Roots, Recipe.Generated);
		if (Writer.HasError() || Recipe.Generated != GeneratedSource.has_value()) return std::unexpected(std::string("Shader entry-point request is invalid."));
		const auto Encoded = Writer.TakeBytes();
		FBuildDefinitionBuilder DefinitionBuilder("Durin.Shader.Compile");
		DefinitionBuilder.AddConstant("BuilderVersion", Recipe.BuilderVersion);
		DefinitionBuilder.AddConstant("Options", std::string(reinterpret_cast<const char*>(Encoded.data()), Encoded.size()))
			.AddInput("Closure", "CapturedShaderClosure");
		auto Definition = std::move(DefinitionBuilder).Build();
		if (!Definition) return std::unexpected(std::string("Shader entry-point request is invalid."));
		auto Resolver = std::make_shared<FResolver>(); Resolver->Identity = Reference(Recipe.Variant);
		Resolver->Dependencies = std::move(Recipe.Dependencies); Resolver->Generated = std::move(GeneratedSource); Resolver->Capture = std::move(Recipe.Resolve);
		return FShaderSessionRequest{std::move(*Definition), std::move(Resolver)};
	}
	auto MakeShaderSessionRequest(const FShaderCompileOptions& Options, const FShaderVariantKey& Variant, uint64 BuilderVersion,
		std::vector<FShaderPortableDependency> Dependencies, std::optional<std::string> GeneratedSource, FShaderArtifactResolver Resolve)
		-> std::expected<FShaderSessionRequest, std::string>
	{
		auto Normalized = Options;
		if (auto Result = ShaderCompileUtilities::NormalizeMacros(Options, Normalized.Macros); !Result) return std::unexpected(Result.error());
		auto Recipe = PrepareShaderSessionRecipe(Normalized, Variant, BuilderVersion, std::move(Dependencies), GeneratedSource.has_value(), std::move(Resolve));
		if (!Recipe) return std::unexpected(Recipe.error());
		return MakeShaderSessionRequest(Normalized, std::move(*Recipe), std::move(GeneratedSource));
	}

	struct FShaderBuildService::FState
	{
		struct FObservedCache final : ICacheBackend
		{
			std::shared_ptr<ICacheBackend> Backend;
			mutable std::atomic_uint64_t Microseconds = 0;
			auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
			{
				const auto Begin = std::chrono::steady_clock::now();
				auto Result = Backend->Get(Request);
				Microseconds.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
					std::chrono::steady_clock::now() - Begin).count(), std::memory_order_relaxed);
				return Result;
			}
			auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
			{
				const auto Begin = std::chrono::steady_clock::now();
				auto Result = Backend->Put(Request);
				Microseconds.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(
					std::chrono::steady_clock::now() - Begin).count(), std::memory_order_relaxed);
				return Result;
			}
		};
		const std::shared_ptr<FShaderCompilerState> Compiler;
		const std::shared_ptr<FObservedCache> Cache = std::make_shared<FObservedCache>();
		std::shared_ptr<IBuild> Build;
		std::mutex Mutex;
		FState(std::shared_ptr<FShaderCompilerState> InCompiler, DerivedData::Private::FBuildBackendOptions Options)
			: Compiler(std::move(InCompiler))
		{
			require(Compiler);
			Cache->Backend = Options.Cache ? std::move(Options.Cache) : std::shared_ptr<ICacheBackend>(&GetCacheBackend(), [](ICacheBackend*) {});
			Options.Cache = Cache;
			FBuildRequestLimits Limits;
			Limits.Input.MaximumTotalBytes = ShaderCaptureLimits::MaximumSessionInputBytes;
			Limits.Input.MaximumValues = uint32(ShaderCaptureLimits::MaximumFiles + 2);
			Limits.Output.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes;
			if (Options.BuildLimits) {
				Limits = *Options.BuildLimits;
				Limits.Input.MaximumTotalBytes = std::min(Limits.Input.MaximumTotalBytes, ShaderCaptureLimits::MaximumSessionInputBytes);
				Limits.Input.MaximumValues = std::min(Limits.Input.MaximumValues, uint32(ShaderCaptureLimits::MaximumFiles + 2));
				Limits.Output.MaximumTotalBytes = std::min(Limits.Output.MaximumTotalBytes, ShaderCompiledOutput::MaximumValueBytes);
			}
			Options.BuildLimits = Limits;
			Build = Durin::DerivedData::Private::CreateBuildForBackend(std::move(Options));
			require(Build->Register(std::make_shared<FFunction>(Compiler)));
			require(Build->Register(CreateMetalLibraryBuildFunction()));
		}
	};
	FShaderBuildService::FShaderBuildService(std::function<void(std::string_view)> Hook, DerivedData::Private::FBuildBackendOptions Options)
		: FShaderBuildService(ShaderBuildPrivate::MakeShaderCompilerState(std::move(Hook)), std::move(Options)) {}
	FShaderBuildService::FShaderBuildService(std::shared_ptr<FShaderCompilerState> Compiler, DerivedData::Private::FBuildBackendOptions Options)
		: State(std::make_unique<FState>(std::move(Compiler), std::move(Options))) {}
	FShaderBuildService::~FShaderBuildService() { Close(); }
	auto FShaderBuildService::GetBuildVersion() const -> uint64 { return State->Compiler->BuildVersion; }
	auto FShaderBuildService::GetCompilerEnvironmentIdentity() const -> const std::string& { return State->Compiler->Environment; }
	auto FShaderBuildService::GetProducerMicroseconds() const -> uint64 { return State->Compiler->ProducerMicroseconds.load(); }
	auto FShaderBuildService::GetCacheMicroseconds() const -> uint64 { return State->Cache->Microseconds.load(); }
	auto FShaderBuildService::Submit(FShaderSessionRequest Request, IRequestOwner& Owner, FBuildCompletionCallback Completion, FBuildPolicy Policy)
		-> void
	{
		std::shared_ptr<IBuild> Build;
		{
			std::lock_guard Lock(State->Mutex);
			Build = State->Build;
		}
		if (!Build) { Completion(FBuildCompleteParams::Canceled({}, EBuildExecutionFlags::None)); return; }
		auto Session = Build->CreateSession("ShaderBuild", std::move(Request.Resolver));
		Session.Build(std::move(Request.Definition), {}, Policy, Owner, std::move(Completion));
	}
	auto FShaderBuildService::Execute(FShaderSessionRequest Request, FBuildPolicy Policy)
		-> FBuildCompleteParams
	{
		FRequestOwner Owner;
		std::optional<FBuildCompleteParams> Completion;
		Submit(std::move(Request), Owner, [&](auto Result) {
			Completion = std::move(Result);
		}, Policy);
		Owner.Wait();
		require(Completion.has_value());
		return std::move(*Completion);
	}
	auto FShaderBuildService::Close() -> void
	{
		std::shared_ptr<IBuild> Retired;
		{
			std::lock_guard Lock(State->Mutex);
			Retired = std::move(State->Build);
		}
	}
}
