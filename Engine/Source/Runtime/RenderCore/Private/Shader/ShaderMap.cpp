#include "Shader/Shader.h"
#include "Shader/ShaderMapContent.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilerCore.h"
#endif
#include "ShaderFormat.h"
#include "VertexFactory.h"
#include "ShaderCore.h"
#include "DynamicRHI.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin
{
	FShaderMapResource::FShaderMapResource(std::vector<FShaderCode> InStages, FShaderCookedLibrary InLibrary)
		: Library(std::move(InLibrary))
		, Stages(std::move(InStages))
		, Shaders(std::make_unique<std::atomic<FRHIShader*>[]>(Stages.size()))
	{
	}

	auto FShaderMapResource::ResolveStage(const FShaderCode& Stage) const
		-> std::expected<FShaderCode, std::string>
	{
		if (!Library.IsOpen()) return Stage;
		std::string Error;
		auto Code = Library.LoadShaderCode(Stage.GetCodeHash(), &Error);
		if (Code.IsEmpty()) return std::unexpected(std::move(Error));
		auto Resolved = ShaderFormat::ResolveSharedShaderCode(Stage, std::move(Code));
		if (!Resolved) return std::unexpected(std::format("Invalid shared shader stage {}", Stage.GetCodeHash().ToString()));
		return Resolved;
	}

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
	// Global sets can have several registered owners of one entry point.
	auto FShaderMapBase::Initialize(std::span<const FShaderType* const> Types,
		const FShaderCompilerResult& Output, const FShaderTargetIdentity& Target) -> FShaderOperationResult
	{
		FBuilder Builder(*this, Target);
		if (!Output || Types.empty()) return std::unexpected("Missing shader types or successful compiler output");
		using FEntryPoint = std::pair<EShaderFrequency, std::string_view>;
		struct FProduct
		{
			const FShaderCompilerOutput& Output;
			uint32 Slot;
			bool Used = false;
		};
		std::map<FEntryPoint, FProduct> Products;
		for (const auto& Product : Output.CompiledShaders)
		{
			auto Slot = Builder.AddShaderCompilerOutput(Product);
			if (!Slot) return std::unexpected(std::move(Slot.error()));
			const auto& Code = Product.GetShaderCode();
			if (!Products.emplace(FEntryPoint{Code->Frequency, Code->SourceEntryPoint}, FProduct{Product, *Slot}).second)
				return std::unexpected("Ambiguous compiled shader entry");
		}

		std::set<std::string_view> Owners;
		for (const auto* Type : Types)
		{
			if (!Type || !Owners.insert(Type->GetName()).second)
				return std::unexpected("Invalid or duplicate registered shader type");
			const auto It = Products.find({Type->GetFrequency(), Type->GetEntryPoint()});
			if (It == Products.end()) return std::unexpected(std::format("Missing compiled entry for '{}'", Type->GetName()));
			auto& Product = It->second;
			auto Bound = Type->BindParameters(Product.Output);
			if (!Bound) return std::unexpected(std::format("{}: {}", Type->GetName(), Bound.error()));
			Product.Used = true;
			if (auto Added = Builder.AddShader(FShaderMapEntry{{Type}, Product.Slot, std::move(*Bound)}); !Added) return Added;
		}
		if (std::ranges::any_of(Products, [](const auto& Pair) { return !Pair.second.Used; }))
			return std::unexpected("Unclaimed compiled shader entry");
		return Builder.FinalizeContent();
	}
#endif

	auto FShaderParameterField::MatchesDescriptor(const FShaderDescriptor& Descriptor) const -> bool
	{
		return TryGetBindingType(Type) == Descriptor.Type && ArraySize == Descriptor.ArraySize
			&& StaticUniform == Descriptor.StaticUniform
			&& (ResourceShape == EShaderResourceShape::Unknown || ResourceShape == Descriptor.ResourceShape)
			&& (!ConstantBufferSize || (ConstantBufferSize == Descriptor.ConstantBufferSize
				&& Descriptor.LayoutHash == ConstantLayoutHash));
	}

#if DURIN_WITH_EDITOR
	auto BindShaderParameters(const FShaderCompilerOutput& Output,
		std::initializer_list<std::span<const FShaderParameterField>> Groups)
		-> std::expected<std::vector<uint32>, std::string>
	{
		const auto& Map = Output.GetParameterMap();
		const auto& Descriptors = Output.GetShaderCode()->Descriptors;
		std::vector<uint32> MemberIndices(Descriptors.size(), INDEX_NONE_U32);
		uint32 Next = 0;
		for (auto Fields : Groups)
		{
			for (const auto& Field : Fields)
			{
				const auto Rank = Next++;
				const auto* Allocation = Map.FindParameterAllocation(Field.ShaderName);
				if (!Allocation)
				{
					if (Field.bOptional) continue;
					return std::unexpected("Missing required shader parameter " + Field.ShaderName);
				}
				const auto Binding = TryGetBindingType(Field.Type);
				if (!Binding || Allocation->Type != GetShaderResourceClass(*Binding) || Allocation->Size != Field.ArraySize)
					return std::unexpected("Incompatible shader allocation " + Field.ShaderName);
				const auto& Descriptor = Output.GetDescriptor(*Allocation);
				if (!Field.MatchesDescriptor(Descriptor))
					return std::unexpected("Incompatible shader parameter " + Field.ShaderName);
				auto& Member = MemberIndices[&Descriptor - Descriptors.data()];
				if (Member != INDEX_NONE_U32) return std::unexpected("Duplicate shader parameter " + Field.ShaderName);
				Member = Rank;
			}
		}
		if (std::ranges::contains(MemberIndices, INDEX_NONE_U32)) return std::unexpected("Unclaimed shader parameter allocation");
		return MemberIndices;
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
		const FRegisteredShaderParameters* Factory = nullptr;
		if (Key.Factory)
		{
			const auto Registered = Key.Factory->GetShaderParameterLayout(Stage->Frequency);
			if (!Registered) return std::unexpected(Registered.error());
			Factory = *Registered;
		}

		const auto& Descriptors = Stage->Descriptors;
		if (Bindings.MemberIndices.size() != Descriptors.size())
			return std::unexpected("Incomplete shader interface");

		using FFields = std::span<const FShaderParameterField>;
		const FFields Generated = Context ? Context->Generated : FFields{};
		const FFields Common = *Layout ? FFields((*Layout)->Fields) : FFields{};
		const FFields FactoryFields = Factory ? FFields(Factory->Fields) : FFields{};
		const size_t FactoryBase = Generated.size() + Common.size();
		const auto FieldAt = [&](size_t Rank) -> const FShaderParameterField& {
			if (Rank < Generated.size()) return Generated[Rank];
			if (Rank < FactoryBase) return Common[Rank - Generated.size()];
			return FactoryFields[Rank - FactoryBase];
		};
		std::vector<bool> Claimed(FactoryBase + FactoryFields.size());
		FResolvedShaderBindings Result;
		Result.Generated.resize(Generated.size());

		for (size_t Slot = 0; Slot < Descriptors.size(); ++Slot)
		{
			const auto Rank = Bindings.MemberIndices[Slot];
			if (Rank >= Claimed.size() || Claimed[Rank])
				return std::unexpected("Invalid or duplicate shader member rank");
			Claimed[Rank] = true;

			const auto& D = Descriptors[Slot];
			const auto& Field = FieldAt(Rank);
			if (!Field.MatchesDescriptor(D))
				return std::unexpected("Incompatible shader binding " + Field.ShaderName);
			if (Rank < Generated.size())
			{
				Result.Generated[Rank] = &D;
				continue;
			}
			if (Field.StaticUniform.Slot != ERHIUniformBufferStaticSlot::Count) continue;
			auto& Output = Rank < FactoryBase ? Result.Common : Result.Factory;
			Output.Entries.push_back({Field.HostOffset, D.SetIndex, D.BindingIndex, Field.Type, D.ArraySize});
			Output.DescriptorCount += D.ArraySize;
		}

		if (Descriptors.size() != Claimed.size())
		{
			for (size_t Rank = 0; Rank < Claimed.size(); ++Rank)
			{
				if (Claimed[Rank]) continue;
				const auto& Field = FieldAt(Rank);
				if (!Field.bOptional) return std::unexpected("Missing shader binding " + Field.ShaderName);
			}
		}

		// RDG pruning and IsBound consume only the live, dynamically bound entries.
		for (auto* Output : {&Result.Common, &Result.Factory})
			std::ranges::sort(Output->Entries, {}, &FShaderParameterBinding::Offset);
		return Result;
	}

#if DURIN_WITH_EDITOR
	auto FShaderMapBase::FBuilder::AddShaderCompilerOutput(const FShaderCompilerOutput& Output)
		-> std::expected<uint32, std::string>
	{
		const auto& Code = Output.GetShaderCode();
		if (!Code || Code.GetTarget() != Target || Code.GetCode().IsEmpty())
			return std::unexpected("Invalid compiled shader stage or target");
		// Equal binaries can still have different reflected interfaces.
		auto [It, Added] = OutputIndices.try_emplace(
			std::pair{Output.GetOutputHash(), Code.GetShaderIdentity()}, uint32(Resources.size()));
		if (Added) Resources.push_back(Code);
		return It->second;
	}
#endif

	auto FShaderMapBase::FBuilder::AddShader(FShaderMapEntry Entry) -> FShaderOperationResult
	{
		const auto& Key = Entry.Key;
		const auto Stages = Shared ? Shared->GetStages() : std::span<const FShaderCode>(Resources);
		if (!Key.Type || Entry.ResourceIndex >= Stages.size())
			return std::unexpected("Invalid shader resource index or type");
		auto Bound = Entry.Resolve(Stages[Entry.ResourceIndex]);
		if (!Bound) return std::unexpected(std::format("{}: {}", Key.Type->GetName(), Bound.error()));
		auto Shader = Key.Type->CreateShaderInstance(Map, Entry, std::move(*Bound));
		if (!Shader) return std::unexpected(std::format("Shader type '{}': {}", Key.Type->GetName(), Shader.error()));
#if DURIN_WITH_EDITOR
		if (!Shared) (*Shader)->ArchiveBindings = std::move(Entry.Bindings);
#endif
		auto& Domain = Key.Factory ? Mesh[Key.Factory] : Content;
		if (!Domain.Shaders.try_emplace({Key.Type, Key.PermutationId}, std::move(*Shader)).second)
			return std::unexpected(std::format("Duplicate shader key for '{}'", Key.Type->GetName()));
		return {};
	}

	auto FShaderMapBase::FBuilder::FinalizeContent() -> FShaderOperationResult
	{
		if ((!Shared && Resources.empty()) || (!Content.GetNumShaders() && Mesh.empty()))
			return std::unexpected("Empty shader map");
		if (Shared) Map.Resource = std::move(Shared);
		else Map.Resource.reset(new FShaderMapResource(std::move(Resources), {}));
		Map.Content = std::move(Content);
		Map.MeshShaderMaps = std::move(Mesh);
		return {};
	}

	auto FShaderMapBase::Reset() -> void
	{
		Content.Shaders.clear();
		MeshShaderMaps.clear();
		Resource.reset();
	}

#if DURIN_WITH_EDITOR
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
		std::set<FEntryPoint> Entries;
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
			if (Entries.insert(Entry).second)
			{
				OutCompileOptions.EntryPoints.push_back(Entry.first);
				OutCompileOptions.Frequencies.push_back(Entry.second);
			}
			Type->ModifyCompilationEnvironment({Type, ShaderPath, Type->GetEntryPoint(), Type->GetFrequency(),
				OutCompileOptions.Target}, OutCompileOptions);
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
