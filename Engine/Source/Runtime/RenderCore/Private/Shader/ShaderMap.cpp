#include "Shader/Shader.h"
#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "DynamicRHI.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin
{
	FShaderMapResource::FShaderMapResource(std::vector<FShaderCode> InStages)
		: Stages(std::move(InStages)), Shaders(std::make_unique<std::atomic<FRHIShader*>[]>(Stages.size()))
	{
	}

	class FShaderMapResource_InlineCode final : public FShaderMapResource
	{
	public:
		explicit FShaderMapResource_InlineCode(std::vector<FShaderCode> InStages)
			: FShaderMapResource(std::move(InStages)) {}
	private:
		auto ResolveStage(uint32 Index) const -> FShaderCode override { return Stages[Index]; }
	};

	class FShaderMapResource_SharedCode final : public FShaderMapResource
	{
	public:
		FShaderMapResource_SharedCode(std::vector<FShaderCode> Metadata, const FShaderCookedLibrary& InLibrary)
			: FShaderMapResource(std::move(Metadata)), Library(InLibrary)
			{
			}

	private:
		auto ResolveStage(uint32 Index) const -> FShaderCode override
		{
			std::string Error;
			auto Code = Library.LoadShaderCode(Stages[Index].GetCodeHash(), &Error);
			if (Code.IsEmpty())
			{
				DURIN_ERROR("{}", Error);
				return {};
			}
			auto Stage = ShaderFormat::ResolveSharedShaderCode(Stages[Index], std::move(Code));
			if (!Stage) DURIN_ERROR("Invalid shared shader stage {}", Stages[Index].GetCodeHash().ToString());
			return Stage;
		}

		FShaderCookedLibrary Library;
	};

	FShaderMapResource::~FShaderMapResource()
	{
		ReleaseRHI();
	}

	auto FShaderMapResource::CreateShader(uint32 Index, bool bRequired) const -> FRHIShader*
	{
		checkf(GDynamicRHI, "Cannot create an RHI shader without an active RHI");
		// Keep the read alive only across native creation, including a lost publication race.
		auto Stage = ResolveStage(Index);
		FShaderRHIRef Candidate;
		if (Stage) Candidate = GDynamicRHI->RHICreateShader(Stage);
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
		checkf(Published || !bRequired, "Failed to create required shader '{}'", Stages[Index]->DebugName);
		return Published;
	}

	auto FShaderMapResource::ReleaseRHI() -> void
	{
		for (uint32 Index = 0; Index < GetNumShaders(); ++Index)
			if (auto* Shader = Shaders[Index].exchange(nullptr, std::memory_order_acq_rel)) Shader->Release();
	}

	FShaderMapBase::FShaderMapBase()
	{
		Reset();
	}

#if DURIN_WITH_EDITOR
	auto FShaderMapBase::Initialize(
		std::span<const FShaderType* const> ShaderTypes,
		const FShaderCompilerResult& Output,
		const FShaderTargetIdentity& Target) -> FShaderOperationResult
	{
		if (!Output || ShaderTypes.empty() || ShaderTypes.size() != Output.CompiledShaders.size())
		{
			Reset();
			return std::unexpected("Shader type and stage counts differ.");
		}
		Reset();
		std::vector<FShaderMapEntry> Entries;
		Entries.reserve(ShaderTypes.size());
		std::vector<FShaderCode> Stages;
		Stages.reserve(ShaderTypes.size());
		std::vector<FShaderBindingContent> Bindings;
		for (const auto& Stage : Output.CompiledShaders)
		{
			if (Stage.GetShaderCode().GetTarget() != Target) return std::unexpected("Incorrect shader target");
			const auto* Type = ShaderTypes[Stages.size()];
			if (!Type) return std::unexpected("Missing shader type");
			auto Bound = Type->BindParameters(Stage);
			if (!Bound) return std::unexpected(std::format("{}: {}", Type->GetName(), Bound.error()));
			Bindings.push_back(std::move(*Bound));
			Entries.push_back({{Type}, static_cast<uint32>(Stages.size())});
			Stages.push_back(Stage.GetShaderCode());
		}
		Resource = std::make_shared<FShaderMapResource_InlineCode>(std::move(Stages));
		return CreateShaders(Entries, Bindings);
	}
#endif

	auto FShaderMapBase::InitializeContent(std::span<const FShaderMapEntry> Entries,
		std::vector<FShaderCode> Stages, const FShaderTargetIdentity& Target) -> FShaderOperationResult
	{
		Reset();
		if (Stages.empty()) return std::unexpected("Shader map requires compiled stages.");
		for (const auto& Stage : Stages)
			if (!Stage || Stage.GetTarget() != Target || Stage.GetCode().IsEmpty())
				return std::unexpected("Invalid compiled shader stage or target.");
		Resource = std::make_shared<FShaderMapResource_InlineCode>(std::move(Stages));
		return CreateShaders(Entries);
	}

	auto FShaderMapBase::InitializeSharedContent(std::span<const FShaderMapEntry> Entries,
		std::vector<FShaderCode> Stages, const FShaderCookedLibrary& Library,
		std::span<const FShaderBindingContent> Bindings) -> FShaderOperationResult
	{
		Reset();
		for (const auto& Stage : Stages)
		{
			if (!Stage || !Stage.GetCode().IsEmpty())
				return std::unexpected("Invalid shared shader metadata.");
			if (!Library.ContainsShaderCode(Stage.GetCodeHash()))
				return std::unexpected(std::format("Missing cooked shader stage {}.", Stage.GetCodeHash().ToString()));
		}
		Resource = std::make_shared<FShaderMapResource_SharedCode>(std::move(Stages), Library);
		return CreateShaders(Entries, Bindings);
	}

	auto FShaderMapBase::CreateShaders(std::span<const FShaderMapEntry> Entries,
		std::span<const FShaderBindingContent> Bindings) -> FShaderOperationResult
	{
		if (!Bindings.empty() && Bindings.size() != Entries.size())
		{
			Reset();
			return std::unexpected("Incomplete shader map bindings");
		}
		size_t BindingIndex = 0;
		FShaderOperationResult Result;
		for (const auto& Entry : Entries)
		{
			const auto ShaderIndex = Entry.ResourceIndex;
			const auto* ShaderType = Entry.Key.Type;
			if (!ShaderType || ShaderIndex >= Resource->GetNumShaders())
			{
				Reset();
				return std::unexpected("Invalid shader resource index or type.");
			}
			const auto& CompiledShader = Resource->GetStage(ShaderIndex).GetMetadata();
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
			FShaderParameterBindings Resolved;
			if (ShaderType->GetCategory() == EShaderTypeCategory::Ordinary || ShaderType->GetCategory() == EShaderTypeCategory::Global)
			{
				const FShaderBindingContent Empty{};
				auto Bound = ShaderType->ResolveParameters(Bindings.empty() ? Empty : Bindings[BindingIndex]);
				if (!Bound)
				{
					Reset();
					return std::unexpected(std::format("{}: {}", ShaderType->GetName(), Bound.error()));
				}
				Resolved = std::move(*Bound);
			}
			++BindingIndex;
			auto Shader = ShaderType->CreateShaderInstance(*this, ShaderIndex,
				Entry.Key.PermutationId, Entry.Key.Factory, std::move(Resolved));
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
		Resource.reset();
	}

#if DURIN_WITH_EDITOR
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
		FShaderCompileOptions& InCompileOptions) -> FShaderOperationResult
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

			if (ShaderType->GetVirtualShaderPath() != ShaderPath)
			{
				return std::unexpected(std::format(
				"Shader type '{}' uses path '{}' but shader map expects '{}'",
				(std::string(ShaderType->GetName())), (std::string(ShaderType->GetVirtualShaderPath())), (std::string(ShaderPath))));
			}

			OutCompileOptions.EntryPoints.emplace_back(ShaderType->GetEntryPoint());
			OutCompileOptions.Frequencies.push_back(ShaderType->GetFrequency());
			if (auto Layout = ShaderType->GetParameterLayout(); !Layout) return std::unexpected(Layout.error());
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

		// Slang annotates every stage from one name table. A shared name must
		// agree on static membership, including absence, in every declaration.
		if (ShaderTypes.size() > 1 && !OutCompileOptions.StaticUniforms.empty())
		{
			for (const auto* Type : ShaderTypes)
			{
				const auto* Layout = *Type->GetParameterLayout();
				if (!Layout) continue;
				for (const auto& Field : Layout->Fields)
				{
					const auto It = OutCompileOptions.StaticUniforms.find(Field.ShaderName);
					if (It != OutCompileOptions.StaticUniforms.end() && It->second != Field.StaticUniform)
						return std::unexpected(std::format("Conflicting static uniform assignment for '{}' in '{}'",
							Field.ShaderName, Type->GetName()));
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
#endif
}
