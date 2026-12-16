#include "Shader/Shader.h"
#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "Hash/CanonicalHash.h"
#include "DynamicRHI.h"
#include "RenderPipelineCreation.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin
{
	namespace
	{
		class FShaderMapResourceCache
		{
		public:
			auto FindOrAdd(const FXxHash128& Key, const FShaderCompilerOutput& Output) -> std::shared_ptr<FShaderMapResource>
			{
				std::lock_guard Lock(Mutex);
				auto& Slot = Entries[Key];
				if (auto Existing = Slot.lock()) return Existing;
				auto Resource = std::make_shared<FShaderMapResource>(Output);
				Slot = Resource;
				return Resource;
			}

			auto GetStats() -> FShaderMapResourceCacheStats
			{
				std::lock_guard Lock(Mutex);
				std::erase_if(Entries, [](const auto& Pair) { return Pair.second.expired(); });
				return {.EntryCount = Entries.size(), .LiveEntryCount = Entries.size()};
			}

			auto ReleaseRHI() -> void
			{
				decltype(Entries) Retired;
				{
					std::lock_guard Lock(Mutex);
					Retired.swap(Entries);
				}
				for (const auto& [Key, Entry] : Retired)
					if (auto Resource = Entry.lock()) Resource->ReleaseRHI();
			}

		private:
			std::mutex Mutex;
			std::unordered_map<FXxHash128, std::weak_ptr<FShaderMapResource>> Entries;
		};

		auto GetShaderMapResourceCache() -> FShaderMapResourceCache&
		{
			static FShaderMapResourceCache Cache;
			return Cache;
		}

		auto BuildShaderMapCacheKey(
			const FShaderCompileOptions& CompileOptions,
			const FShaderCompilerOutput& Output,
			FXxHash128& OutCacheKey) -> FShaderOperationResult
		{
			FShaderOperationResult Result;
			OutCacheKey = {};

			if (CompileOptions.VirtualShaderPath.empty())
			{
				return {};
			}

			std::vector<FShaderMacroDefinition> NormalizedMacros;
			if (!(Result = NormalizeShaderMacros(CompileOptions, NormalizedMacros)))
			{
				return Result;
			}

			FXxHash128Builder Builder;
			UpdateCanonicalHashString(Builder, "DurinShaderMapCacheKey_v3");
			UpdateCanonicalHashString(Builder, CompileOptions.VirtualShaderPath);
			UpdateCanonicalHash(Builder, CompileOptions.Target.Platform);
			UpdateCanonicalHash(Builder, CompileOptions.Target.Backend);
			UpdateCanonicalHash(Builder, CompileOptions.Target.IntermediateFormat);
			UpdateCanonicalHash(Builder, CompileOptions.Target.OutputFormat);
			UpdateCanonicalHash(Builder, CompileOptions.Target.SettingsDigest.HashLow);
			UpdateCanonicalHash(Builder, CompileOptions.Target.SettingsDigest.HashHigh);

			const uint64 EntryPointCount = static_cast<uint64>(CompileOptions.EntryPoints.size());
			UpdateCanonicalHash(Builder, EntryPointCount);
			for (const auto& EntryPoint : CompileOptions.EntryPoints)
			{
				UpdateCanonicalHashString(Builder, EntryPoint);
			}

			const uint64 FrequencyCount = static_cast<uint64>(CompileOptions.Frequencies.size());
			UpdateCanonicalHash(Builder, FrequencyCount);
			for (EShaderFrequency Frequency : CompileOptions.Frequencies)
			{
				UpdateCanonicalHash(Builder, Frequency);
			}

			const uint64 MacroCount = static_cast<uint64>(NormalizedMacros.size());
			UpdateCanonicalHash(Builder, MacroCount);
			for (const FShaderMacroDefinition& Macro : NormalizedMacros)
			{
				UpdateCanonicalHashString(Builder, Macro.Name);
				UpdateCanonicalHash(Builder, Macro.HasValue());
				if (Macro.Value)
				{
					UpdateCanonicalHashString(Builder, *Macro.Value);
				}
			}

			const uint64 ShaderCount = static_cast<uint64>(Output.CompiledShaders.size());
			UpdateCanonicalHash(Builder, ShaderCount);
			for (size_t ShaderIndex = 0; ShaderIndex < Output.CompiledShaders.size(); ++ShaderIndex)
			{
				const FShaderCode& CompiledShader = Output.CompiledShaders[ShaderIndex];
				if (CompiledShader.Target != CompileOptions.Target
					|| CompiledShader.CodeFormat != CompileOptions.Target.OutputFormat)
					return std::unexpected(std::string("Shader payload contains invalid compiled output."));
				UpdateCanonicalHash(Builder, CompiledShader.Target.Platform);
				UpdateCanonicalHash(Builder, CompiledShader.Target.Backend);
				UpdateCanonicalHash(Builder, CompiledShader.Target.IntermediateFormat);
				UpdateCanonicalHash(Builder, CompiledShader.Target.OutputFormat);
				UpdateCanonicalHash(Builder, CompiledShader.Target.SettingsDigest.HashLow);
				UpdateCanonicalHash(Builder, CompiledShader.Target.SettingsDigest.HashHigh);
				UpdateCanonicalHash(Builder, CompiledShader.CodeFormat);
				UpdateCanonicalHashString(Builder, CompiledShader.BinaryEntryPoint);
				UpdateCanonicalHash(Builder, CompiledShader.CodeHash);
				if (!ShaderFormat::ValidateShaderCode(CompiledShader)) return std::unexpected(std::string("Shader payload contains invalid compiled output."));
				UpdateCanonicalHash(Builder, ShaderFormat::ComputeShaderIdentity(CompiledShader));
			}

			OutCacheKey = Builder.Finalize();
			return {};
		}

	} // namespace

	auto FShaderMapResourceCode::AddCompiledShader(const FShaderCode& CompiledShader) -> uint32
	{
		auto Published = ShareShaderCode(CompiledShader);
		requiref(Published, "Cannot publish invalid shader code");
		CompiledShaders.push_back(std::move(Published));
		return static_cast<uint32>(CompiledShaders.size() - 1);
	}

	FShaderMapResource::FShaderMapResource(const FShaderCompilerOutput& Output)
		: Shaders(std::make_unique<std::atomic<FRHIShader*>[]>(Output.CompiledShaders.size()))
	{
		for (const auto& Stage : Output.CompiledShaders) Code.AddCompiledShader(Stage);
	}

	FShaderMapResource::~FShaderMapResource()
	{
		ReleaseRHI();
	}

	auto FShaderMapResource::CreateShader(uint32 Index, bool bRequired) const -> FRHIShader*
	{
		checkf(GDynamicRHI, "Cannot create an RHI shader without an active RHI");
		auto Candidate = CreateRHIShader(Index);
		FRHIShader* Published = nullptr;
		if (Candidate)
		{
			// The local reference keeps the winner alive while ownership passes to the slot.
			if (Shaders[Index].compare_exchange_strong(Published, Candidate.GetReference(), std::memory_order_acq_rel))
			{
				Candidate->AddRef();
				return Candidate.GetReference();
			}
		}
		else Published = Shaders[Index].load(std::memory_order_acquire);
		checkf(Published || !bRequired, "Failed to create required shader '{}'", Code.GetCompiledShader(Index).DebugName);
		return Published;
	}

	auto FShaderMapResource::ReleaseRHI() -> void
	{
		for (uint32 Index = 0; Index < Code.GetNumShaders(); ++Index)
			if (auto* Shader = Shaders[Index].exchange(nullptr, std::memory_order_acq_rel)) Shader->Release();
	}

	FShaderMapBase::FShaderMapBase()
	{
		Reset();
	}

	auto FShaderMapBase::Initialize(
		std::span<const FShaderType* const> ShaderTypes,
		const FShaderCompilerOutput& Output) -> FShaderOperationResult
	{
		if (Output.CompiledShaders.empty())
		{
			Reset();
			return std::unexpected("Shader map requires compiled stages.");
		}
		return Initialize(ShaderTypes, Output, FShaderCompileOptions(Output.CompiledShaders.front().Target));
	}

	auto FShaderMapBase::Initialize(
		std::span<const FShaderType* const> ShaderTypes,
		const FShaderCompilerOutput& Output,
		const FShaderCompileOptions& CompileOptions,
		bool bAllowMixedSources) -> FShaderOperationResult
	{
		std::vector<FShaderMapEntry> Entries;
		Entries.reserve(ShaderTypes.size());
		for (auto* Type : ShaderTypes) Entries.push_back({{Type}, static_cast<uint32>(Entries.size())});
		auto Result = InitializeContent(Entries, Output, CompileOptions, bAllowMixedSources);
		if (!Result) return Result;
		std::vector<FShaderReflectionData> Stages;
		Stages.reserve(ShaderTypes.size());
		for (auto* Type : ShaderTypes) Stages.push_back(GetShader(Type)->GetBindingLayout().GetReflection());
		Result = BuildPipelineLayoutFromReflection(Stages, MergedPipelineLayout);
		if (!Result) Reset();
		return Result;
	}

	auto FShaderMapBase::InitializeContent(std::span<const FShaderMapEntry> Entries,
		const FShaderCompilerOutput& Output, const FShaderCompileOptions& CompileOptions,
		bool bAllowMixedSources) -> FShaderOperationResult
	{
		FShaderOperationResult Result;
		Reset();
		std::vector<const FShaderType*> ShaderTypes(Output.CompiledShaders.size());
		for (const auto& Entry : Entries)
		{
			if (!Entry.Key.Type || Entry.ResourceIndex >= ShaderTypes.size())
				return std::unexpected("Invalid shader resource index or type.");
			auto& Type = ShaderTypes[Entry.ResourceIndex];
			if (Type && Type != Entry.Key.Type) return std::unexpected("Conflicting types for shared shader code.");
			Type = Entry.Key.Type;
		}
		if (std::ranges::contains(ShaderTypes, nullptr)) return std::unexpected("Unreferenced shader code.");

		auto EffectiveCompileOptions = CompileOptions;
		if (!(Result = BuildShaderMapCompileOptions(ShaderTypes, EffectiveCompileOptions, bAllowMixedSources)))
		{
			Reset();
			return Result;
		}

		if (!(Result = BuildShaderMapCacheKey(EffectiveCompileOptions, Output, CacheKey)))
		{
			Reset();
			return Result;
		}

		Resource = CacheKey.IsZero() ? std::make_shared<FShaderMapResource>(Output)
			: GetShaderMapResourceCache().FindOrAdd(CacheKey, Output);

		for (const auto& Entry : Entries)
		{
			const auto ShaderIndex = Entry.ResourceIndex;
			const auto* ShaderType = Entry.Key.Type;
			const FShaderCode& CompiledShader = Resource->GetCode().GetCompiledShader(ShaderIndex);
			if (CompiledShader.Frequency != ShaderType->GetFrequency())
			{
				Result = std::unexpected(std::format(
				"Compiled shader frequency does not match shader type '{}' at index {} (expected {}, actual {})",
				(std::string(ShaderType->GetName())), (ShaderIndex), (static_cast<uint64>(ShaderType->GetFrequency())), (static_cast<uint64>(CompiledShader.Frequency))));
				Reset();
				return Result;
			}

			if (!ShaderType->GetEntryPoint().empty() && CompiledShader.SourceEntryPoint != ShaderType->GetEntryPoint())
			{
				Result = std::unexpected(std::format(
				"Compiled shader entry point '{}' does not match shader type '{}' entry point '{}'",
				(CompiledShader.SourceEntryPoint), (std::string(ShaderType->GetName())), (std::string(ShaderType->GetEntryPoint()))));
				Reset();
				return Result;
			}

			auto& Domain = Entry.Key.Factory ? MeshShaderMaps[Entry.Key.Factory] : Content;
			auto [It, Added] = Domain.Shaders.try_emplace({ShaderType, Entry.Key.PermutationId});
			if (!Added)
			{
				Reset();
				return std::unexpected(std::format("Duplicate shader key for '{}'.", ShaderType->GetName()));
			}
			auto Shader = ShaderType->CreateShaderInstance(this, CompiledShader.Reflection, ShaderIndex,
				Entry.Key.PermutationId, Entry.Key.Factory, Entry.Parameters);
			if (!Shader)
			{
				Reset();
				return std::unexpected(std::format("Shader type '{}': {}", ShaderType->GetName(), Shader.error()));
			}
			It->second = std::move(*Shader);
		}
		return {};
	}

	auto FShaderMapBase::Reset() -> void
	{
		Content.Shaders.clear();
		MeshShaderMaps.clear();
		MergedPipelineLayout = {};
		CacheKey = {};
		Resource.reset();
	}

	auto ReleaseShaderMapDeviceResources() -> void
	{
		GetShaderMapResourceCache().ReleaseRHI();
	}

	auto GetShaderMapResourceCacheStats() -> FShaderMapResourceCacheStats
	{
		return GetShaderMapResourceCache().GetStats();
	}
	auto NormalizeShaderMacros(
		const FShaderCompileOptions& Options,
		std::vector<FShaderMacroDefinition>& OutMacros) -> FShaderOperationResult
	{
		OutMacros = Options.Macros;
		std::ranges::sort(OutMacros,
			[](const FShaderMacroDefinition& Left,
				const FShaderMacroDefinition& Right) {
				return std::tie(Left.Name, Left.Value)
					< std::tie(Right.Name, Right.Value);
			});
		for (size_t Index = 1; Index < OutMacros.size(); ++Index)
		{
			if (OutMacros[Index - 1].Name != OutMacros[Index].Name) continue;
			return std::unexpected(std::format("Duplicate shader macro definition is not allowed: {}", (OutMacros[Index].Name)));
		}
		return {};
	}
	auto BuildShaderMapCompileOptions(
		std::span<const FShaderType* const> ShaderTypes,
		FShaderCompileOptions& InCompileOptions,
		bool bAllowMixedSources) -> FShaderOperationResult
	{
		FShaderCompileOptions OutCompileOptions(InCompileOptions.Target);
		OutCompileOptions.Macros = InCompileOptions.Macros;

		if (ShaderTypes.empty())
		{
			if (!InCompileOptions.VirtualShaderPath.empty())
			{
				OutCompileOptions.VirtualShaderPath = InCompileOptions.VirtualShaderPath;
			}
			InCompileOptions = std::move(OutCompileOptions);
			return {};
		}

		const FShaderType* FirstShaderType = ShaderTypes.front();
		checkf(FirstShaderType, "Shader type must not be null");

		const std::string_view ShaderPath = FirstShaderType->GetVirtualShaderPath();
		if (ShaderPath.empty())
		{
			return std::unexpected(std::string("Shader type virtual shader path must not be empty"));
		}

		if (!InCompileOptions.VirtualShaderPath.empty() && InCompileOptions.VirtualShaderPath != ShaderPath)
		{
			return std::unexpected(std::format(
				"Shader compile options virtual path '{}' does not match shader type virtual path '{}'",
				(InCompileOptions.VirtualShaderPath), (std::string(ShaderPath))));
		}

		OutCompileOptions.VirtualShaderPath = std::string(ShaderPath);
		OutCompileOptions.EntryPoints.reserve(ShaderTypes.size());
		OutCompileOptions.Frequencies.reserve(ShaderTypes.size());

		for (size_t ShaderTypeIndex = 0; ShaderTypeIndex < ShaderTypes.size(); ++ShaderTypeIndex)
		{
			const FShaderType* ShaderType = ShaderTypes[ShaderTypeIndex];
			checkf(ShaderType, "Shader type must not be null");

			if (!bAllowMixedSources && ShaderType->GetVirtualShaderPath() != ShaderPath)
			{
				return std::unexpected(std::format(
				"Shader type '{}' uses path '{}' but shader map expects '{}'",
				(std::string(ShaderType->GetName())), (std::string(ShaderType->GetVirtualShaderPath())), (std::string(ShaderPath))));
			}

			OutCompileOptions.EntryPoints.emplace_back(ShaderType->GetEntryPoint());
			OutCompileOptions.Frequencies.push_back(ShaderType->GetFrequency());
			ShaderType->ApplyParameterCompilationEnvironment(OutCompileOptions);

			if (!InCompileOptions.EntryPoints.empty())
			{
				if (ShaderTypeIndex >= InCompileOptions.EntryPoints.size()
					|| std::string_view(InCompileOptions.EntryPoints[ShaderTypeIndex]) != ShaderType->GetEntryPoint())
				{
					return std::unexpected(std::format(
				"Shader compile options entry point at index {} does not match shader type '{}'",
				(ShaderTypeIndex), (std::string(ShaderType->GetName()))));
				}
			}

			if (!InCompileOptions.Frequencies.empty())
			{
				if (ShaderTypeIndex >= InCompileOptions.Frequencies.size()
					|| InCompileOptions.Frequencies[ShaderTypeIndex] != ShaderType->GetFrequency())
				{
					return std::unexpected(std::format(
				"Shader compile options frequency at index {} does not match shader type '{}'",
				(ShaderTypeIndex), (std::string(ShaderType->GetName()))));
				}
			}
		}

		if (!InCompileOptions.EntryPoints.empty() && InCompileOptions.EntryPoints.size() != ShaderTypes.size())
		{
			return std::unexpected(std::format(
				"Shader compile options entry point count ({}) does not match shader type count ({})",
				(InCompileOptions.EntryPoints.size()), (ShaderTypes.size())));
		}

		if (!InCompileOptions.Frequencies.empty() && InCompileOptions.Frequencies.size() != ShaderTypes.size())
		{
			return std::unexpected(std::format(
				"Shader compile options frequency count ({}) does not match shader type count ({})",
				(InCompileOptions.Frequencies.size()), (ShaderTypes.size())));
		}

		InCompileOptions = std::move(OutCompileOptions);
		return {};
	}
}
