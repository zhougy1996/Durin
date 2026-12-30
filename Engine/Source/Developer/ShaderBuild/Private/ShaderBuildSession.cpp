#include "BuildServiceBackendPrivate.h"

#include "CacheDispatchPrivate.h"
#include "ShaderBuildSession.h"
#include "SlangModuleCache.h"
#include "DerivedDataBuildExecution.h"
#include "Shader/ShaderCompiledOutput.h"
#include "MetalLibraryBuild.h"
#include "ShaderBuildVersion.h"
#include "ShaderSharedOutput.h"
#include "ShaderCaptureLimits.h"
#include "ShaderCompileUtilities.h"
#include "SlangShaderCompiler.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Serialization/MemoryArchive.h"
#include "Hash/CanonicalHash.h"

namespace Durin
{
	namespace
	{
		struct FShaderCompilerState
		{
			FSlangShaderCompiler Compiler;
			FSlangModuleCache Modules;
			const std::string Environment = Compiler.GetEnvironmentIdentity();
			const uint64 BuildVersion = ShaderBuildPrivate::BuildVersion(Environment);
		};
	}

	auto GetShaderBuildDescriptor() -> DerivedData::FBuildFunctionDescriptor
	{
		return {"Durin.Shader.Compile", ShaderCompileBuildFunctionVersion, ShaderCompileConstantsSchemaVersion,
			"Shader.Output", ShaderCompileOutputSchemaVersion, DerivedData::FCacheBucket::FromString("Shader")};
	}
	using namespace DerivedData;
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
		auto Invalid() -> std::string { return "Captured shader paths or bytes exceed canonical input limits."; }
		auto Reference(FXxHash128 Tree, std::string_view Generated = {}) -> FBuildInputReference
		{
			if (!Generated.empty())
			{
				FXxHash128Builder Combined;
				Combined.Update("DurinGeneratedShaderSourceTree_v1");
				UpdateCanonicalHash(Combined, FXxHash128::HashBuffer(Generated));
				UpdateCanonicalHash(Combined, Tree);
				Tree = Combined.Finalize();
			}
			return {"Closure", Tree, "ShaderSourceTree", 1, "Shader.SourceClosure", 2};
		}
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
			FMemoryReader Reader(std::as_bytes(std::span(Bytes->data(), Bytes->size())), {.MaximumTotalBytes = 1024 * 1024});
			std::string Path, Environment;
			FShaderTargetIdentity Target;
			uint32 Version = 0, Generated = 0, Count = 0;
			if (!Reader.ReadInteger<uint32>(Version) || Version != ShaderCompileConstantsSchemaVersion
				|| !Reader.ReadString(Path, ShaderCaptureLimits::MaximumPathBytes) || Path.empty()
				|| !Reader.ReadString(Environment, 32768)) return {};
			if (!ShaderCompiledOutput::ReadTarget(Reader, Target)) return {};
			FOptions Result{FShaderCompileOptions(Target)};
			Result.Value.VirtualShaderPath = std::move(Path);
			Result.Value.CompilerEnvironment = std::move(Environment);
			if ((Result.Value.Target != VulkanShaderTarget && Result.Value.Target != MetalShaderTarget)
				|| !Reader.ReadInteger<uint32>(Generated) || Generated > 1
				|| !Reader.ReadInteger<uint32>(Count) || !Count || Count > 32) return {};
			Result.Generated = Generated != 0; Result.Value.EntryPoints.reserve(Count); Result.Value.Frequencies.reserve(Count);
			std::set<std::pair<std::string, uint32>> UniqueEntries;
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				std::string Name; uint32 Frequency = 0;
				if (!Reader.ReadString(Name, 32768) || Name.empty() || !Reader.ReadInteger<uint32>(Frequency)
					|| Frequency > uint32(EShaderFrequency::RayMiss) || !UniqueEntries.emplace(Name, Frequency).second) return {};
				FXxHash128 Signature;
				if (!Reader.ReadInteger<uint64>(Signature.HashLow) || !Reader.ReadInteger<uint64>(Signature.HashHigh)) return {};
				if (!Signature.IsZero())
					Result.Value.ParameterSignatures.emplace(std::pair{Name, EShaderFrequency(Frequency)}, Signature);
				Result.Value.EntryPoints.push_back(std::move(Name)); Result.Value.Frequencies.push_back(EShaderFrequency(Frequency));
			}
			if (!Reader.ReadInteger<uint32>(Count) || Count > 256) return {};
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				std::string Name;
				uint32 Slot, ResourceIndex;
				if (!Reader.ReadString(Name, 32768) || Name.empty() || !Reader.ReadInteger<uint32>(Slot)
					|| Slot >= uint32(ERHIUniformBufferStaticSlot::Count) || !Reader.ReadInteger<uint32>(ResourceIndex)
					|| !Result.Value.StaticUniforms.emplace(std::move(Name),
						FShaderStaticUniformMember{ERHIUniformBufferStaticSlot(Slot), ResourceIndex}).second) return {};
			}
			if (!Reader.ReadInteger<uint32>(Count) || Count > 512) return {};
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				FShaderMacroDefinition Macro; uint32 HasValue = 0; std::string Value;
				if (!Reader.ReadString(Macro.Name, 32768) || !Reader.ReadInteger<uint32>(HasValue) || HasValue > 1
					|| !Reader.ReadString(Value, 32768) || (!HasValue && !Value.empty())) return {};
				if (HasValue) Macro.Value = std::move(Value);
				Result.Value.Macros.push_back(std::move(Macro));
			}
			if (!Reader.ReadInteger<uint32>(Count) || Count > 256) return {};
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
		class FClosureResolver final : public IBuildInputResolver
		{
		public:
			FClosureResolver(FBuildInputReference InIdentity, FShaderMetaData InSources,
				std::shared_ptr<const FShaderSourceArtifacts> InArtifacts, std::shared_ptr<const std::string> InGenerated)
				: Identity(std::move(InIdentity)), Sources(std::move(InSources)),
				  Captured(std::move(InArtifacts)), Generated(std::move(InGenerated)) {}
		private:
			FBuildInputReference Identity;
			FShaderMetaData Sources;
			std::shared_ptr<const FShaderSourceArtifacts> Captured;
			std::shared_ptr<const std::string> Generated;
			auto ResolveInputMeta(const FBuildDefinition& Definition, IRequestOwner& Owner, FOnBuildInputMetaResolved&& OnResolved) const -> void override
			{
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
				const auto& Inputs = Definition.GetSources();
				if (Inputs.size() != 1 || Inputs[0] != FBuildSourceReference{"Closure", "CapturedShaderClosure"})
					return OnResolved({{}, EStatus::Error});
				return OnResolved({std::vector{Identity}, EStatus::Ok});
			}
			auto ResolveInputData(const FBuildAction& Action, IRequestOwner& Owner, FOnBuildInputDataResolved&& OnResolved) const -> void override
			{
				const auto& Dependencies = Sources.PortableDependencies;
				const auto& Inputs = Action.GetInputs();
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
				if (Inputs.size() != 1 || Inputs[0] != Identity || Dependencies.size() > ShaderCaptureLimits::MaximumFiles) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				auto Artifacts = Captured;
				if (!Artifacts)
				{
					auto Loaded = ShaderCompileUtilities::CaptureSourceArtifacts(Sources);
					if (!Loaded) return OnResolved({{}, EStatus::Error});
					Artifacts = std::move(*Loaded);
				}
				std::map<std::string, std::pair<std::string, const FSharedByteBuffer*>> Files;
				for (const auto& [Path, Bytes] : Artifacts->GetFiles())
				{
					const auto Name = Portable(Path);
					if (!Files.emplace(Name, std::pair{Name + (Path.ends_with(".slang") ? ".slang" : ""), &Bytes}).second)
						return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				}
				FBuildInput Input{.Identity = Identity};
				Input.Values.reserve(Dependencies.size() + 1 + bool(Generated));
				FByteBuffer MetadataStorage;
				FMemoryWriter Metadata(MetadataStorage, {.MaximumTotalBytes = ShaderCaptureLimits::MaximumFileTableBytes});
				Metadata.WriteInteger<uint32>(uint32(Dependencies.size())); uint64 Bytes = 0;
				for (size_t Index = 0; Index < Dependencies.size(); ++Index)
				{
					if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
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
				if (Metadata.IsError()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				Input.Values.push_back({"FileTable", FSharedByteBuffer::Take(std::move(MetadataStorage))});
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
			{ const auto D = GetShaderBuildDescriptor(); Context.SetConstantsSchema(D.ConstantsSchema); Context.SetOutput(D.OutputType, D.OutputSchema); Context.SetCacheBucket(D.Bucket); }
			auto Build(FBuildContext& Context) const -> void override
			{
				auto Fail = [&](std::string Text) { Context.AddError(std::move(Text)); };
				const auto* BuilderVersion = Context.FindConstant<uint64>("BuilderVersion");
				if (!BuilderVersion || !*BuilderVersion || *BuilderVersion != Compiler->BuildVersion)
					return Context.FailExecution("Shader builder identity does not match the build request.");
				auto Options = ReadOptions(Context); const auto* InputPtr = Context.FindInput("Closure");
				if (!Options || !InputPtr) return Fail(Invalid());
				const auto& Input = *InputPtr;
				const auto* Table = FindInputValue(Input, "FileTable");
				if (!Input.Metadata.IsEmpty() || !Table) return Fail(Invalid());
				FMemoryReader Reader(Table->Data.GetBytes(), {.MaximumTotalBytes = ShaderCaptureLimits::MaximumFileTableBytes}); uint32 Count = 0;
				if (!Reader.ReadInteger<uint32>(Count) || Count > ShaderCaptureLimits::MaximumFiles || Input.Values.size() != Count + 1 + size_t(Options->Generated)) return Fail(Invalid());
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
				Meta.SourceTreeSignature = ShaderCompileUtilities::SourceTreeSignature(Meta.PortableDependencies);
				std::string Generated;
				if (Options->Generated)
				{
					const auto* Found = FindInputValue(Input, "Generated");
					if (!Found || Found->Data.IsEmpty() || Found->Data.size() > 1024 * 1024) return Fail(Invalid());
					Generated.assign(reinterpret_cast<const char*>(Found->Data.data()), Found->Data.size());
				}
				if (Reference(Meta.SourceTreeSignature, Generated) != Input.Identity || Options->Value.CompilerEnvironment != Compiler->Environment)
					return ShaderSharedOutput::SaveErrors(Context, FShaderCompilerResult::Failure("Shader virtual dependency resolves to conflicting content.").Errors);
				Options->Value.SourceArtifacts = std::make_shared<const FShaderSourceArtifacts>(std::move(Files), std::move(Options->Roots));
				if (Context.IsCanceled()) return;
				auto Product = Options->Generated
					? Compiler->Compiler.CompileSource(Options->Value.VirtualShaderPath.substr(1), Options->Value.VirtualShaderPath, Generated, Options->Value,
						&Compiler->Modules)
					: Compiler->Compiler.Compile(Options->Value.VirtualShaderPath, Options->Value);
				ShaderSharedOutput::Write(Context, Options->Value, Product);
			}
		private: std::shared_ptr<FShaderCompilerState> Compiler;
		};
	}
	namespace
	{
		auto WriteSessionOptions(FMemoryWriter& Writer, const FShaderCompileOptions& Options,
			const std::vector<std::string>& Roots, bool Generated) -> void
		{
			Writer.WriteInteger<uint32>(ShaderCompileConstantsSchemaVersion);
			Writer.WriteString(Options.VirtualShaderPath); Writer.WriteString(Options.CompilerEnvironment);
			ShaderCompiledOutput::WriteTarget(Writer, Options.Target);
			Writer.WriteInteger<uint32>(Generated); Writer.WriteInteger<uint32>(uint32(Options.EntryPoints.size()));
			for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
			{
				const auto& Name = Options.EntryPoints[Index];
				const auto Frequency = Options.Frequencies[Index];
				Writer.WriteString(Name);
				Writer.WriteInteger(uint32(Frequency));
				const auto It = Options.ParameterSignatures.find({Name, Frequency});
				const auto Signature = It == Options.ParameterSignatures.end() ? FXxHash128{} : It->second;
				Writer.WriteInteger<uint64>(Signature.HashLow);
				Writer.WriteInteger<uint64>(Signature.HashHigh);
			}
			Writer.WriteInteger<uint32>(uint32(Options.StaticUniforms.size()));
			for (const auto& [Name, Member] : Options.StaticUniforms)
			{
				Writer.WriteString(Name);
				Writer.WriteInteger(uint32(Member.Slot));
				Writer.WriteInteger<uint32>(Member.ResourceIndex);
			}
			Writer.WriteInteger<uint32>(uint32(Options.Macros.size()));
			for (const auto& Macro : Options.Macros)
			{
				Writer.WriteString(Macro.Name); Writer.WriteInteger<uint32>(Macro.Value.has_value()); Writer.WriteString(Macro.Value.value_or(""));
			}
			Writer.WriteInteger<uint32>(uint32(Roots.size())); for (const auto& Root : Roots) Writer.WriteString(Root);
		}
	}
	auto MakeShaderSessionRequest(const FShaderCompileOptions& Options, uint64 BuilderVersion,
		FShaderMetaData Sources, std::shared_ptr<const std::string> GeneratedSource)
		-> std::expected<FShaderSessionRequest, std::string>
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
			|| Options.StaticUniforms.size() > 256 || Options.Macros.size() > 512 || Roots.size() > 256
			|| Options.CompilerEnvironment.size() > 32768 || Sources.SourceTreeSignature.IsZero()
			|| Sources.PortableDependencies.size() > ShaderCaptureLimits::MaximumFiles
			|| (GeneratedSource && (GeneratedSource->empty() || GeneratedSource->size() > 1024 * 1024)))
			return std::unexpected(std::string("Shader entry-point request is invalid."));
		std::set<std::pair<std::string_view, EShaderFrequency>> UniqueEntries;
		for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
		{
			const std::string_view Name = Options.EntryPoints[Index];
			if (Name.empty() || Name.size() > 32768 || uint32(Options.Frequencies[Index]) > uint32(EShaderFrequency::RayMiss)
				|| !UniqueEntries.emplace(Name, Options.Frequencies[Index]).second)
				return std::unexpected(std::string("Shader entry-point request is invalid."));
		}
		for (const auto& [Entry, Signature] : Options.ParameterSignatures)
			if (Signature.IsZero() || !UniqueEntries.contains({Entry.first, Entry.second}))
				return std::unexpected("Invalid or unmatched shader parameter signature for " + Entry.first);
		for (const auto& Root : Roots) if (Root.empty() || Root.size() > ShaderCaptureLimits::MaximumPathBytes)
			return std::unexpected(std::string("Shader entry-point request is invalid."));
		for (const auto& Macro : Options.Macros)
			if (Macro.Name.size() > 32768 || (Macro.Value && Macro.Value->size() > 32768))
				return std::unexpected(std::string("Shader entry-point request is invalid."));
		for (const auto& [Name, Member] : Options.StaticUniforms)
			if (Name.empty() || Name.size() > 32768 || uint32(Member.Slot) >= uint32(ERHIUniformBufferStaticSlot::Count))
				return std::unexpected("Invalid shader static uniform assignment.");
		FByteBuffer Encoded;
		FMemoryWriter Writer(Encoded, {.MaximumTotalBytes = 1024 * 1024});
		WriteSessionOptions(Writer, Options, Roots, bool(GeneratedSource));
		if (Writer.IsError()) return std::unexpected(std::string("Shader entry-point request is invalid."));
		auto Descriptor = GetShaderBuildDescriptor();
		FBuildDefinitionBuilder DefinitionBuilder(Descriptor.Name);
		DefinitionBuilder.AddConstant("BuilderVersion", BuilderVersion);
		DefinitionBuilder.AddConstant("Options", std::string(reinterpret_cast<const char*>(Encoded.data()), Encoded.size()))
			.AddInput("Closure", "CapturedShaderClosure");
		auto Definition = std::move(DefinitionBuilder).Build();
		if (!Definition) return std::unexpected(std::string("Shader entry-point request is invalid."));
		auto Identity = Reference(Sources.SourceTreeSignature, GeneratedSource ? std::string_view(*GeneratedSource) : std::string_view{});
		FBuildActionBuilder Builder(std::move(*Definition), std::move(Descriptor));
		Builder.AddInput(Identity);
		auto Action = std::move(Builder).Build();
		if (!Action) return std::unexpected("Invalid shader compile action.");
		return FShaderSessionRequest{std::move(*Action), std::make_shared<FClosureResolver>(
			std::move(Identity), std::move(Sources), Options.SourceArtifacts, std::move(GeneratedSource))};
	}

	struct FShaderBuildService::FState
	{
		const std::shared_ptr<FShaderCompilerState> Compiler = std::make_shared<FShaderCompilerState>();
		std::shared_ptr<IBuild> Build;
		explicit FState(std::shared_ptr<ICacheBackend> Backend)
		{
			FBuildRequestLimits Limits;
			Limits.Input.MaximumTotalBytes = ShaderCaptureLimits::MaximumSessionInputBytes;
			Limits.Input.MaximumValues = uint32(ShaderCaptureLimits::MaximumFiles + 2);
			Limits.Output.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes;
			Build = Durin::DerivedData::Private::CreateBuildForBackend({.BuildLimits = Limits, .Cache = std::move(Backend)});
			require(Build->Register(std::make_shared<FFunction>(Compiler)));
			require(Build->Register(CreateMetalLibraryBuildFunction()));
		}
	};
	FShaderBuildService::FShaderBuildService(std::shared_ptr<ICacheBackend> Cache)
		: State(std::make_unique<FState>(std::move(Cache))) {}
	FShaderBuildService::~FShaderBuildService() = default;
	auto FShaderBuildService::GetBuildVersion() const -> uint64 { return State->Compiler->BuildVersion; }
	auto FShaderBuildService::GetCompilerEnvironmentIdentity() const -> const std::string& { return State->Compiler->Environment; }
	auto FShaderBuildService::Submit(FShaderSessionRequest Request, IRequestOwner& Owner, FBuildCompletionCallback Completion, FBuildPolicy Policy)
		-> void
	{
		auto Session = State->Build->CreateSession("ShaderBuild", std::move(Request.Resolver), {},
			{.ValidateOutput = std::move(Request.ValidateOutput)});
		Session.Build(Request.Action, {}, Policy, Owner, std::move(Completion));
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
}
