#include "Materials/MaterialShaderMap.h"
#include "ShaderCore.h"
#include "CoreGlobals.h"
#if DURIN_WITH_EDITOR
#include "Materials/MaterialTranslatedProgram.h"
#endif
#include "Shader/MaterialShader.h"

namespace Durin
{
	namespace
	{
		class FMaterialShaderContent final : public FShaderMapBase
		{
		public:
			std::vector<FMaterialShaderBindingLayout> Layouts;
		};
	}

	FMaterialShader::FMaterialShader(CompiledShaderInitializerType&& Initializer)
		: FShader(std::move(Initializer))
		, PermutationId(Initializer.PermutationId)
	{
		if (const auto* Content = dynamic_cast<const FMaterialShaderContent*>(&Initializer.ShaderMap))
			MaterialBindings = &Content->Layouts[Initializer.ResourceIndex];
	}

	FMeshMaterialShader::FMeshMaterialShader(CompiledShaderInitializerType&& Initializer)
		: FMaterialShader(std::move(Initializer))
		, Factory(Initializer.VertexFactoryType)
	{
	}

	auto FMeshMaterialShader::GetElementShaderBindings(
		const FVertexFactoryBinding& Binding, std::vector<FRHIShaderParameterResource>& Out) const -> bool
	{
		if (&Binding.GetType() != Factory) return false;
		return Factory->GetShaderParameterElementShaderBindings(GetType()->GetFrequency(), GetMaterialBindingLayout().FactoryParameters, Binding, Out);
	}

	static auto MaterialPolicies() -> std::map<std::string_view, const FMaterialShaderPolicy*>&
	{
		static std::map<std::string_view, const FMaterialShaderPolicy*> Policies;
		return Policies;
	}

	FMaterialShaderType::FMaterialShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		FShaderFactoryFunction InFactory,
		FShouldCompilePermutationFunction InShouldCompilePermutation,
		FModifyCompilationEnvironmentFunction InModifyCompilationEnvironment,
		const FShaderParametersMetadata* InParametersMetadata,
		std::optional<FMaterialShaderEntryDescriptor> InDescription,
		FMaterialShaderCallbacks InCallbacks)
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InShouldCompilePermutation, InModifyCompilationEnvironment,
			InParametersMetadata, EShaderTypeCategory::Material,
			InDescription ? InDescription->ResolveStaticUniform : nullptr)
		, Policy(*this, std::move(InDescription), InCallbacks)
	{
	}

	FMeshMaterialShaderType::FMeshMaterialShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		FShaderFactoryFunction InFactory,
		FShouldCompilePermutationFunction InShouldCompilePermutation,
		FModifyCompilationEnvironmentFunction InModifyCompilationEnvironment,
		const FShaderParametersMetadata* InParametersMetadata,
		std::optional<FMaterialShaderEntryDescriptor> InDescription,
		FMaterialShaderCallbacks InCallbacks)
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InShouldCompilePermutation, InModifyCompilationEnvironment,
			InParametersMetadata, EShaderTypeCategory::MeshMaterial,
			InDescription ? InDescription->ResolveStaticUniform : nullptr)
		, Policy(*this, std::move(InDescription), InCallbacks)
	{
		const auto* Entry = Policy.GetMaterialEntryDescriptor();
		if (InFrequency == EShaderFrequency::Vertex && Entry && Entry->VertexFactory && Entry->PermutationId == 0)
			BindVertexFactory(*Entry->VertexFactory);
	}

	FMaterialShaderPolicy::FMaterialShaderPolicy(const FShaderType& InType,
		std::optional<FMaterialShaderEntryDescriptor> InDescription,
		FMaterialShaderCallbacks InCallbacks)
		: Type(InType), Description(std::move(InDescription)), Callbacks(InCallbacks)
	{
		const auto InFrequency = Type.GetFrequency();
		if (Description) {
			auto& Additional = Description->AdditionalPermutationIds;
			std::ranges::sort(Additional);
			checkf(!std::ranges::contains(Additional, Description->PermutationId)
				&& std::ranges::adjacent_find(Additional) == Additional.end(),
				"Material shader permutation IDs must be unique within a registered type.");
			checkf(Description->GetRequiredProperties, "Generated Material Shader entries must declare their required properties.");
			checkf((InFrequency != EShaderFrequency::Vertex || Description->VertexFactory)
				&& (Description->Domain != EMaterialDomain::PostProcess || (!Description->VertexFactory && InFrequency == EShaderFrequency::Fragment)),
				"Generated Material Shader descriptions require an applicable VF and domain/stage combination.");
			checkf((Description->Domain == EMaterialDomain::Surface) == (Type.GetCategory() == EShaderTypeCategory::MeshMaterial),
				"Generated surface stages must be mesh material shaders.");
			Description->ShaderType = Type.GetName();
			Description->Name = Type.GetEntryPoint();
			Description->Frequency = InFrequency;
			const auto Parameters = Type.GetParameterLayout();
			const auto Factory = Description->VertexFactory
				? Description->VertexFactory->GetShaderParameterLayout(InFrequency) : nullptr;
			if (Parameters && Factory)
			{
				Description->Parameters = *Parameters;
				Description->FactoryParameters = *Factory;
				FXxHash128Builder Hash;
				Hash.Update("MaterialOwners_v1");
				for (auto* Layout : {*Parameters, *Factory})
					Hash.UpdateValue(Layout ? Layout->Identity : FXxHash128{});
				for (const auto& Field : Description->Fields())
				{
					FMaterialPassProvider Provider;
					if (Field.StaticUniform.Slot != ERHIUniformBufferStaticSlot::Count)
						Provider.Role = EMaterialPassProvider::Static;
					else if (Description->ResolvePassProvider) Provider = Description->ResolvePassProvider(Field);
					Description->Providers.push_back(Provider);
					Hash.UpdateValue(Provider.Role);
				}
				if (std::ranges::none_of(Description->Providers, [](const auto& P) {
					return P.Role == EMaterialPassProvider::Invalid;
				})) Description->ParameterSignature = Hash.Finalize();
			}
		}
		MaterialPolicies().emplace(Type.GetName(), this);
	}

	FMaterialShaderPolicy::~FMaterialShaderPolicy()
	{
		MaterialPolicies().erase(Type.GetName());
	}

	auto GetMaterialShaderEntries() -> std::vector<FMaterialShaderEntryDescriptor>
	{
		std::vector<FMaterialShaderEntryDescriptor> Result;
		for (const auto& [Name, Type] : MaterialPolicies())
			if (const auto* D = Type->GetMaterialEntryDescriptor()) Result.push_back(*D);
		std::ranges::sort(Result, [](const auto& A, const auto& B) {
			return std::tie(A.Entry, A.GeometryUsage, A.ShaderType) < std::tie(B.Entry, B.GeometryUsage, B.ShaderType);
		});
		return Result;
	}
	auto FindMaterialShaderEntry(std::string_view Name) -> const FMaterialShaderEntryDescriptor*
	{
		const auto It = MaterialPolicies().find(Name);
		return It == MaterialPolicies().end() ? nullptr : It->second->GetMaterialEntryDescriptor();
	}
	auto FMaterialShaderPolicy::ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& P) const -> bool
	{
		if (!Description || P.ShaderType != &Type || P.Frequency != Type.GetFrequency() || P.EntryPoint != Type.GetEntryPoint()
			|| (P.PermutationId != Description->PermutationId && !std::ranges::contains(Description->AdditionalPermutationIds, P.PermutationId)) || Description->Domain != P.Domain || (!P.bIncludeEditorPasses && Description->bEditorOnly)
			|| !(Description->BlendModes & (1u << uint8(P.Properties.BlendMode)))
			|| (P.Domain == EMaterialDomain::Surface && (!(Description->GeometryUsage & P.Properties.GeometryUsage)
				|| !(Description->PassUsage & P.Properties.PassUsage)))) return false;
		if (Description->VertexFactory && Description->VertexFactory != P.VertexFactoryType) return false;
		return Type.ShouldCompilePermutation(P) && (!Callbacks.ShouldCompile || Callbacks.ShouldCompile(P))
			&& (!P.VertexFactoryType || P.VertexFactoryType->ShouldCompilePermutation(P));
	}
#if DURIN_WITH_EDITOR
	auto FMaterialShaderPolicy::ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& P, FShaderCompileOptions& O) const -> void
	{
		Type.ModifyCompilationEnvironment(P, O);
		if (P.VertexFactoryType) P.VertexFactoryType->ModifyCompilationEnvironment(P, O);
		if (Callbacks.ModifyEnvironment) Callbacks.ModifyEnvironment(P, O);
	}
#endif
	template<class F>
	static auto VisitMaterialPermutations(const FMaterialStaticProperties& Properties, EMaterialDomain Domain,
		const FMaterialShaderSelectionContext& Context, F Visit) -> void
	{
		std::vector<const FMaterialShaderPolicy*> Types;
		uint8 Passes = 0;
		for (const auto& [Name, Type] : MaterialPolicies())
		{
			const auto* D = Type->GetMaterialEntryDescriptor();
			if (!D || (D->bEditorOnly && !Context.bIncludeEditorPasses)) continue;
			Types.push_back(Type);
			if (D->Frequency == EShaderFrequency::Fragment) Passes |= D->PassUsage;
		}
		std::ranges::sort(Types, {}, [](const auto* Type) {
			const auto& D = *Type->GetMaterialEntryDescriptor();
			return std::tie(D.Entry, D.GeometryUsage, D.ShaderType);
		});
		FMaterialShaderPermutationParameters P;
		P.Domain = Domain;
		P.Properties = CanonicalizeMaterialShaderProperties(Properties);
		P.Properties.PassUsage &= Passes;
		P.bIncludeEditorPasses = Context.bIncludeEditorPasses;
		P.Target = Context.Target;
		P.Quality = Context.Quality;
		P.FeatureLevel = Context.FeatureLevel;
		for (const auto* Type : Types)
		{
			const auto& D = *Type->GetMaterialEntryDescriptor();
			P.ShaderType = &Type->Type;
			P.VirtualShaderPath = Type->Type.GetVirtualShaderPath();
			P.EntryPoint = D.Name;
			P.Frequency = D.Frequency;
			P.VertexFactoryType = D.VertexFactory;
			const auto Select = [&](uint32 Id) {
				P.PermutationId = Id;
				if (Type->ShouldCompileMaterialPermutation(P))
					Visit(FMaterialShaderVariant{std::string(D.ShaderType), Id,
						P.VertexFactoryType ? std::string(P.VertexFactoryType->GetName()) : std::string{}}, *Type, D, P);
			};
			Select(D.PermutationId);
			for (const uint32 Id : D.AdditionalPermutationIds) Select(Id);
		}
	}

	auto SelectMaterialShaderEntries(const FMaterialStaticProperties& Properties, EMaterialDomain Domain,
		const FMaterialShaderSelectionContext& Context) -> FMaterialShaderEntrySet
	{
		FMaterialShaderEntrySet Result;
		VisitMaterialPermutations(Properties, Domain, Context,
			[&](auto Variant, const auto&, const auto&, const auto&) { Result.push_back(std::move(Variant)); });
		return Result;
	}

	// Each shared fragment refers to one canonical vertex slot per eligible factory.
	// Authored maps record those references. Cooked maps must match the current policy exactly.
	static auto CheckFactorySlots(const FMaterialCompilationOutput& Output, const FShaderTargetIdentity& Target,
		std::span<FMaterialCompiledShader> Stages, bool Loading) -> FShaderOperationResult
	{
		struct FFactory
		{
			const FVertexFactoryType* Type;
			uint32 Slot;
			uint8 Passes = 0;
		};
		std::map<std::string_view, FFactory> Factories;
		for (uint32 I = 0; I < Stages.size(); ++I)
		{
			const auto& Key = Output.Entries[I].Shader;
			const auto* D = FindMaterialShaderEntry(Key.ShaderType);
			if (!D) return std::unexpected("Unknown material shader type");
			if (D->Frequency != EShaderFrequency::Vertex || !D->VertexFactory) continue;
			auto& Factory = Factories.try_emplace(D->VertexFactory->GetName(), FFactory{D->VertexFactory, I}).first->second;
			if (Factory.Type != D->VertexFactory) return std::unexpected("Ambiguous vertex factory identity");
			Factory.Passes |= D->PassUsage & Output.StaticProperties.PassUsage;
		}

		for (size_t I = 0; I < Stages.size(); ++I)
		{
			auto& Slots = Stages[I].FactorySlots;
			const auto& Key = Output.Entries[I].Shader;
			const auto& Policy = *MaterialPolicies().at(Key.ShaderType);
			const auto& Type = Policy.Type;
			const auto& D = *Policy.GetMaterialEntryDescriptor();
			if (Type.GetCategory() != EShaderTypeCategory::MeshMaterial || D.VertexFactory)
			{
				if (!Slots.empty()) return std::unexpected("Unexpected material factory references");
				continue;
			}
			if (D.Frequency != EShaderFrequency::Fragment) return std::unexpected("Missing vertex factory");
			FMaterialShaderPermutationParameters P;
			P.ShaderType = &Type;
			P.VirtualShaderPath = Type.GetVirtualShaderPath();
			P.EntryPoint = Type.GetEntryPoint();
			P.Frequency = D.Frequency;
			P.Target = Target;
			P.Quality = Output.Quality;
			P.FeatureLevel = Output.FeatureLevel;
			P.bIncludeEditorPasses = Output.bIncludeEditorPasses;
			P.Properties = Output.StaticProperties;
			P.PermutationId = Key.PermutationId;
			size_t Count = 0;
			for (const auto& [Name, Factory] : Factories)
			{
				P.VertexFactoryType = Factory.Type;
				if (!(D.PassUsage & Factory.Passes) || !Policy.ShouldCompileMaterialPermutation(P)) continue;
				if (!Loading) Slots.push_back(Factory.Slot);
				else if (Count >= Slots.size() || Slots[Count] != Factory.Slot)
					return std::unexpected("Incompatible shared material factory slot");
				++Count;
			}
			if (!Count || Count != Slots.size()) return std::unexpected("Invalid material factory count");
		}
		return {};
	}

#if DURIN_WITH_EDITOR
	// Source manifests use the stable default inventory, independent of the requested material.
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions
	{
		auto Options = MakeMaterialShaderMacroOptions(Target, Properties);
		std::map<FMaterialShaderVariant, const FMaterialShaderEntryDescriptor*> Inventory;
		VisitMaterialPermutations({}, EMaterialDomain::Surface, {Target, EMaterialQualityLevel::High, ERHIFeatureLevel::SM5, true},
			[&](auto Variant, const auto&, const auto& Descriptor, const auto&) {
				Inventory.emplace(std::move(Variant), &Descriptor);
			});
		for (const auto& [Variant, Entry] : Inventory)
		{
			if (std::ranges::contains(Options.EntryPoints, Entry->Name)) continue;
			Options.EntryPoints.emplace_back(Entry->Name);
			Options.Frequencies.push_back(Entry->Frequency);
		}
		return Options;
	}

	auto FMaterialShaderMapLayout::Select(const FMaterialStaticProperties& Properties,
		const FMaterialShaderSelectionContext& Context, EMaterialDomain Domain) -> void
	{
		const auto Canonical = CanonicalizeMaterialShaderProperties(Properties);
		for (const auto& Family : GetMaterialCustomOutputs())
			if (Family.ShadingModel == Properties.ShadingModel)
				GraphRoots.RequiredCustomOutputs.push_back(Family);
		VisitMaterialPermutations(Properties, Domain, Context,
			[&](FMaterialShaderVariant Variant, const auto& Type, const auto& D, const auto& P) {
				auto Options = MakeMaterialShaderMacroOptions(P.Target, D.Frequency == EShaderFrequency::Vertex
					? FMaterialStaticProperties{} : Canonical);
				Options.EntryPoints = {std::string(D.Name)};
				Options.Frequencies = {D.Frequency};
				Type.ModifyMaterialCompilationEnvironment(P, Options);
				checkf(Options.Target == P.Target && Options.EntryPoints.size() == 1 && Options.EntryPoints[0] == D.Name
					&& Options.Frequencies.size() == 1 && Options.Frequencies[0] == D.Frequency,
					"Material compilation callbacks must preserve registered target and entry identity.");
				auto [It, Added] = Entries.try_emplace(Variant);
				require(Added);
				auto& Entry = It->second;
				Entry.Descriptor = &D;
				Entry.Macros = std::move(Options.Macros);
				Entry.Roots = ResolveMaterialEntryRoots(D, Properties);
				GraphRoots.Attributes.insert(Entry.Roots.Attributes.begin(), Entry.Roots.Attributes.end());
				Variants.push_back(std::move(Variant));
			});
	}
#endif

	auto FMaterialShaderMap::BuildShaderContent(const FShaderCookedLibrary* Library) -> FShaderOperationResult
	{
		// A copied candidate must not publish the source map's content on failure.
		ShaderContent.reset();
		if (!UniformProgram) return std::unexpected("Missing admitted material uniform program.");
		const auto& Entries = CompilationOutput.Entries;
		if (Entries.size() != CompiledShaders.size()) return std::unexpected("Missing material shader stage");
		if (auto Result = CheckFactorySlots(CompilationOutput, Target, CompiledShaders, Library != nullptr); !Result)
			return Result;
		const auto& Types = MaterialPolicies();
		auto Content = std::make_shared<FMaterialShaderContent>();
		Content->Layouts.reserve(Entries.size());
		std::vector<FShaderCode> Stages;
		Stages.reserve(Entries.size());
		std::vector<FShaderMapEntry> Keys;
		Keys.reserve(Entries.size());
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = Entries[Index];
			const auto& Code = CompiledShaders[Index];
			const auto Type = Types.find(Entry.Shader.ShaderType);
			if (Type == Types.end()) return std::unexpected("Missing registered material shader type");
			const auto* Descriptor = Type->second->GetMaterialEntryDescriptor();
			const auto& Registered = Type->second->Type;
			Stages.push_back(Code.Stage);
			if (!Descriptor) return std::unexpected("Missing material parameter registration");
			auto& Draw = Content->Layouts.emplace_back();
			if (auto Result = Draw.Initialize(*Descriptor, Entry, UniformProgram->Layout,
				CompilationOutput.CollectionLayouts, Code.Stage); !Result)
				return std::unexpected(std::format("{}: {}", Registered.GetName(), Result.error()));
			const auto* Owner = Descriptor->VertexFactory;
			const auto Add = [&](const FVertexFactoryType* Factory) {
				Keys.push_back({{&Registered, Entry.Shader.PermutationId, Factory}, static_cast<uint32>(Index)});
			};
			if (Registered.GetCategory() == EShaderTypeCategory::MeshMaterial)
			{
				if (Owner) Add(Owner);
				for (const auto Slot : Code.FactorySlots)
				{
					const auto* Factory = FindMaterialShaderEntry(Entries[Slot].Shader.ShaderType)->VertexFactory;
					const auto Parameters = Factory->GetShaderParameterLayout(Registered.GetFrequency());
					if (!Parameters) return std::unexpected(Parameters.error());
					if (*Parameters && std::ranges::any_of((*Parameters)->Fields, [](const auto& Field) { return !Field.bOptional; }))
						return std::unexpected("Required factory draw fields need a factory-qualified stage");
					Add(Factory);
				}
			}
			else Add(nullptr);
		}
		if (Library)
		{
			if (auto Result = Content->InitializeSharedContent(Keys, std::move(Stages), *Library); !Result) return Result;
			std::vector<FMaterialCompiledShader>{}.swap(CompiledShaders);
			for (auto& Entry : CompilationOutput.Entries) Entry.Content = {};
		}
		else if (auto Result = Content->InitializeContent(Keys, std::move(Stages), Target); !Result) return Result;
		bModifiesMeshPosition = std::ranges::any_of(Entries, [](const auto& Entry) { return Entry.Requirements.bUsesWPO; });
		ShaderContent = std::move(Content);
		return {};
	}

	auto FMaterialShaderMap::FindShaderIndex(const FShaderType& Type, const FVertexFactoryType* Factory,
		uint32 PermutationId) const -> std::optional<size_t>
	{
		if (!ShaderContent) return {};
		const auto* Domain = ShaderContent->GetContent(Factory);
		const auto* Shader = Domain ? Domain->GetShader(&Type, PermutationId) : nullptr;
		if (!Shader) return {};
		return Shader->GetResourceIndex();
	}

	auto FMaterialShaderMap::TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
		FMaterialShaders& Out) const -> bool
	{
		Out = {};
		const auto* Domain = ShaderContent ? ShaderContent->GetContent(Factory) : nullptr;
		if (!Domain) return false;
		FMaterialShaders Selection;
		bool Selected = false;
		for (const auto* Type : Types.ShaderType)
		{
			if (!Type) continue;
			if (Type->GetCategory() != (Factory ? EShaderTypeCategory::MeshMaterial : EShaderTypeCategory::Material))
				return false;
			const auto Frequency = Type->GetFrequency();
			const auto Permutation = Types.GetPermutationId(Frequency);
			const auto Index = static_cast<size_t>(Frequency);
			auto* Shader = Domain->GetShader(Type, Permutation);
			if (!Shader) return false;
			const auto& Entry = CompilationOutput.Entries[Shader->GetResourceIndex()];
			Selection.bUsesMaterialView |= Entry.Requirements.Context.bMaterialView;
			Selection.Shaders[Index] = static_cast<FMaterialShader*>(Shader);
			Selected = true;
		}
		if (!Selected) return false;
		Selection.Owner = ShaderContent;
		Out = std::move(Selection);
		return true;
	}

	auto FMaterialShaders::GetShader(EShaderFrequency Frequency) const -> FMaterialShader*
	{
		const auto Index = static_cast<size_t>(Frequency);
		return Owner && Index < Shaders.size() ? Shaders[Index] : nullptr;
	}

	auto FMaterialShaders::UsesMaterialView() const -> bool
	{
		return Owner && bUsesMaterialView;
	}
}
