#include "Shader/Shader.h"
#include "ShaderFormat.h"
#include "VertexFactory.h"
#include "ShaderCore.h"
#include "DynamicRHI.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin
{
	FShaderMapResource::FShaderMapResource(std::vector<FShaderCode> InStages, const FShaderCookedLibrary* InLibrary)
		: Library(InLibrary ? *InLibrary : FShaderCookedLibrary{})
		, Stages(std::move(InStages))
		, Shaders(std::make_unique<std::atomic<FRHIShader*>[]>(Stages.size()))
	{
	}

	auto FShaderMapResource::ResolveStage(const FShaderCode& Stage, FSharedByteBuffer Code) const
		-> std::expected<FShaderCode, std::string>
	{
		if (!Library.IsOpen()) return Stage;
		if (Code.IsEmpty())
		{
			std::string Error;
			Code = Library.LoadShaderCode(Stage.GetCodeHash(), &Error);
			if (Code.IsEmpty()) return std::unexpected(std::move(Error));
		}
		auto Resolved = ShaderFormat::ResolveSharedShaderCode(Stage, std::move(Code));
		if (!Resolved) return std::unexpected(std::format("Invalid shared shader stage {}", Stage.GetCodeHash().ToString()));
		return Resolved;
	}

#if DURIN_WITH_EDITOR
	auto FShaderMapResource::CollectShaderCode(FMaterialShaderCodeTable& Out) const -> FShaderOperationResult
	{
		for (const auto& Stage : Stages)
		{
			const auto Hash = Stage.GetCodeHash();
			const auto Found = Out.find(Hash);
			// Different stage metadata can refer to the same binary. Validate each use.
			auto Resolved = ResolveStage(Stage, Found == Out.end() ? FSharedByteBuffer{} : Found->second);
			if (!Resolved) return std::unexpected(std::move(Resolved.error()));
			Out.try_emplace(Hash, Resolved->GetCode());
		}
		return {};
	}
#endif

	FShaderMapResource::~FShaderMapResource()
	{
		ReleaseRHI();
	}

	auto FShaderMapResource::CreateShader(uint32 Index, bool bRequired) const -> FRHIShader*
	{
		checkf(GDynamicRHI, "Cannot create an RHI shader without an active RHI");
		// Keep the read alive only across native creation, including a lost publication race.
		auto Stage = ResolveStage(Stages[Index]);
		FShaderRHIRef Candidate;
		if (Stage) Candidate = GDynamicRHI->RHICreateShader(*Stage);
		else DURIN_ERROR("{}", Stage.error());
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

	FShaderMapBase::FShaderMapBase() = default;

#if DURIN_WITH_EDITOR
	// A compiler job produces one artifact per source entry and frequency. Multiple
	// logical owners may consume that same immutable output with different layouts.
	auto FShaderMapBuildContent::Build(std::span<const FShaderType* const> Types,
		const FShaderCompilerResult& Output, const FShaderTargetIdentity& Target)
		-> std::expected<FShaderMapBuildContent, std::string>
	{
		if (!Output || Types.empty()) return std::unexpected("Missing shader types or successful compiler output");
		using FEntryPoint = std::pair<EShaderFrequency, std::string_view>;
		FShaderMapBuildContent Result;
		std::map<FEntryPoint, uint32> Products;
		for (const auto& Product : Output.CompiledShaders)
		{
			const auto& Code = Product.GetShaderCode();
			if (!Code || Code.GetTarget() != Target || Code.GetCode().IsEmpty())
				return std::unexpected("Invalid compiled shader stage or target");
			const FEntryPoint Entry{Code->Frequency, Code->SourceEntryPoint};
			if (!Products.emplace(Entry, uint32(Result.Resources.size())).second)
				return std::unexpected("Ambiguous compiled shader entry");
			Result.Resources.push_back(Code);
		}

		std::vector<bool> Used(Result.Resources.size());
		std::set<std::string_view> Owners;
		for (const auto* Type : Types)
		{
			if (!Type || !Owners.insert(Type->GetName()).second)
				return std::unexpected("Invalid or duplicate registered shader type");
			const auto It = Products.find({Type->GetFrequency(), Type->GetEntryPoint()});
			if (It == Products.end()) return std::unexpected(std::format("Missing compiled entry for '{}'", Type->GetName()));
			const auto Index = It->second;
			auto Bound = Type->BindParameters(Output.CompiledShaders[Index]);
			if (!Bound) return std::unexpected(std::format("{}: {}", Type->GetName(), Bound.error()));
			Used[Index] = true;
			Result.Entries.push_back({{Type}, Index, std::move(*Bound)});
		}
		if (std::ranges::contains(Used, false)) return std::unexpected("Unclaimed compiled shader entry");
		return Result;
	}
#endif

	auto FShaderMapEntry::Resolve(const FShaderCode& Stage) const -> std::expected<FResolvedShaderBindings, std::string>
	{
		if (!Key.Type || !Stage || Stage->Frequency != Key.Type->GetFrequency()
			|| (!Key.Type->GetEntryPoint().empty() && Stage->SourceEntryPoint != Key.Type->GetEntryPoint()))
			return std::unexpected("Incompatible shader type, frequency or entry point");
		const auto Category = Key.Type->GetCategory();
		const bool Mesh = Category == EShaderTypeCategory::MeshMaterial;
		if (bool(Key.Factory) != Mesh || bool(Context) != (Mesh || Category == EShaderTypeCategory::Material))
			return std::unexpected("Binding owners do not match the registered shader category");

		auto Layout = Key.Type->GetParameterLayout();
		if (!Layout) return std::unexpected(Layout.error());
		const auto Identity = Context ? Context->Identity : (*Layout ? (*Layout)->Identity : FXxHash128{});
		if (Bindings.SchemaIdentity != Identity) return std::unexpected("Incompatible shader binding schema");
		FShaderBindingOwners Owners;
		if (Context) Owners.Generated = Context->Generated;
		if (*Layout) Owners.Shader = (*Layout)->Fields;
		const FRegisteredShaderParameters* Factory = nullptr;
		if (Key.Factory)
		{
			const auto Registered = Key.Factory->GetShaderParameterLayout(Stage->Frequency);
			if (!Registered) return std::unexpected(Registered.error());
			Factory = *Registered;
			if (Factory) Owners.Factory = Factory->Fields;
		}

		auto Slots = Bindings.ResolveOwners(Owners, Stage->Descriptors);
		if (!Slots) return std::unexpected(Slots.error());
		FResolvedShaderBindings Result;
		if (Context)
		{
			Result.Generated = std::move(Slots->Generated);
			Result.Pass = std::move(Slots->Shader);
		}
		else if (*Layout)
		{
			auto Status = Result.Common.Relocate(**Layout, Slots->Shader);
			if (!Status) return std::unexpected(Status.error());
		}
		if (Factory)
		{
			auto Status = Result.Factory.Relocate(*Factory, Slots->Factory);
			if (!Status) return std::unexpected(Status.error());
		}
		return Result;
	}

#if DURIN_WITH_EDITOR
	auto FShaderMapBase::Initialize(std::span<const FShaderType* const> ShaderTypes,
		const FShaderCompilerResult& Output, const FShaderTargetIdentity& Target) -> FShaderOperationResult
	{
		auto Candidate = FShaderMapBuildContent::Build(ShaderTypes, Output, Target);
		if (!Candidate) return std::unexpected(Candidate.error());
		return InitializeContent(std::move(*Candidate), Target);
	}
#endif

	auto FShaderMapBase::InitializeContent(FShaderMapBuildContent Input, const FShaderTargetIdentity& Target,
		const FShaderCookedLibrary* Library) -> FShaderOperationResult
	{
		if (Input.Entries.empty() || Input.Resources.empty() || (Library && Library->GetTarget() != Target))
			return std::unexpected("Empty shader map or incompatible library target");
		for (const auto& Stage : Input.Resources)
		{
			if (!Stage || Stage.GetTarget() != Target || Stage.GetCode().IsEmpty() != bool(Library))
				return std::unexpected("Invalid shader resource storage or target");
			if (Library && !Library->ContainsShaderCode(Stage.GetCodeHash()))
				return std::unexpected("Missing shared shader code");
		}
		FShaderMapContent Candidate;
		std::map<const FVertexFactoryType*, FShaderMapContent> Mesh;
		for (const auto& Entry : Input.Entries)
		{
			const auto& Key = Entry.Key;
			if (!Key.Type || Entry.ResourceIndex >= Input.Resources.size())
				return std::unexpected("Invalid shader resource index or type");
			auto& Domain = Key.Factory ? Mesh[Key.Factory] : Candidate;
			auto [It, Added] = Domain.Shaders.try_emplace({Key.Type, Key.PermutationId});
			if (!Added) return std::unexpected(std::format("Duplicate shader key for '{}'", Key.Type->GetName()));
			auto Bound = Entry.Resolve(Input.Resources[Entry.ResourceIndex]);
			if (!Bound) return std::unexpected(std::format("{}: {}", Key.Type->GetName(), Bound.error()));
			auto Shader = Key.Type->CreateShaderInstance(*this, Entry, std::move(*Bound));
			if (!Shader) return std::unexpected(std::format("Shader type '{}': {}", Key.Type->GetName(), Shader.error()));
			It->second = std::move(*Shader);
		}
		Resource.reset(new FShaderMapResource(std::move(Input.Resources), Library));
		Content = std::move(Candidate);
		MeshShaderMaps = std::move(Mesh);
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
		if (!FirstShaderType) return std::unexpected("Missing shader type");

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

		using FEntryPoint = std::pair<std::string, EShaderFrequency>;
		std::map<FEntryPoint, std::vector<FXxHash128>> Signatures;
		std::set<std::string_view> Names;
		for (const auto* Type : ShaderTypes)
		{
			if (!Type || !Names.insert(Type->GetName()).second)
				return std::unexpected("Invalid or duplicate shader type");
			if (Type->GetVirtualShaderPath() != ShaderPath)
				return std::unexpected(std::format("Shader '{}' does not belong to '{}'", Type->GetName(), ShaderPath));
			auto Layout = Type->GetParameterLayout();
			if (!Layout) return std::unexpected(Layout.error());
			FEntryPoint Entry{Type->GetEntryPoint(), Type->GetFrequency()};
			auto& Owners = Signatures[Entry];
			if (Owners.empty())
			{
				OutCompileOptions.EntryPoints.push_back(Entry.first);
				OutCompileOptions.Frequencies.push_back(Entry.second);
			}
			Owners.push_back(*Layout ? (*Layout)->Identity : FXxHash128{});
			Type->ModifyCompilationEnvironment({Type, ShaderPath, Type->GetEntryPoint(), Type->GetFrequency(),
				OutCompileOptions.Target}, OutCompileOptions);
		}
		// All owners of a shared entry contribute to its cache key, independent of registration order.
		for (auto& [Entry, Owners] : Signatures)
		{
			if (Owners.size() == 1) continue;
			std::ranges::sort(Owners, std::less<FXxHash128>{});
			FXxHash128Builder Hash;
			Hash.Update("SharedShaderOwners_v1");
			for (const auto& Owner : Owners) Hash.UpdateValue(Owner);
			OutCompileOptions.ParameterSignatures[Entry] = Hash.Finalize();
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

		if ((!InCompileOptions.EntryPoints.empty() && InCompileOptions.EntryPoints != OutCompileOptions.EntryPoints)
			|| (!InCompileOptions.Frequencies.empty() && InCompileOptions.Frequencies != OutCompileOptions.Frequencies))
			return std::unexpected("Shader compile options do not match selected compiler entries");

		InCompileOptions = std::move(OutCompileOptions);
		return {};
	}
#endif
}
