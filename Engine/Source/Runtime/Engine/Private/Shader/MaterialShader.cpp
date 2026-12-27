#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialShaderSelection.h"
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
		struct FMaterialBindingContext final : FShaderBindingContext
		{
			FMaterialBindingContext(FMaterialShaderEntryDescriptor InDescriptor, const FMaterialShaderEntryRequest& InEntry,
				const FMaterialRenderLayout& InLayout, std::span<const FMaterialParameterCollectionLayout> InCollections,
				std::span<const FShaderParameterField> Fields)
				: Descriptor(std::move(InDescriptor)), Entry(InEntry), Layout(InLayout), Collections(InCollections)
			{
				Identity = MaterialBindingSignature(Descriptor, Layout, Collections);
				Generated = Fields;
			}
			FMaterialShaderEntryDescriptor Descriptor;
			const FMaterialShaderEntryRequest& Entry;
			const FMaterialRenderLayout& Layout;
			std::span<const FMaterialParameterCollectionLayout> Collections;
		};
	}

	FMaterialShader::FMaterialShader(CompiledShaderInitializerType&& Initializer)
		: FShader(std::move(Initializer))
		, PermutationId(Initializer.Entry.Key.PermutationId)
	{
		const auto* Context = dynamic_cast<const FMaterialBindingContext*>(Initializer.Entry.Context.get());
		if (!Context)
			Initializer.Status = std::unexpected("Missing material binding owners");
		else
			Initializer.Status = MaterialBindings.Initialize(Initializer.Bindings, Context->Descriptor,
				Context->Entry, Context->Layout, Context->Collections);
	}

	FMeshMaterialShader::FMeshMaterialShader(CompiledShaderInitializerType&& Initializer)
		: FMaterialShader(std::move(Initializer))
		, Factory(Initializer.Entry.Key.Factory)
		, FactoryParameters(std::move(Initializer.Bindings.Factory))
	{
	}

	auto FMeshMaterialShader::GetElementShaderBindings(
		const FVertexFactoryBinding& Binding, std::vector<FRHIShaderParameterResource>& Out) const -> bool
	{
		if (&Binding.GetType() != Factory) return false;
		return Factory->GetShaderParameterElementShaderBindings(GetType()->GetFrequency(), FactoryParameters, Binding, Out);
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
		FShaderTypeCallbacks InTypeCallbacks,
		const FShaderParametersMetadata* InParametersMetadata,
		std::optional<FMaterialShaderEntryDescriptor> InDescription,
		FMaterialShaderCallbacks InCallbacks)
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InTypeCallbacks,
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
		FShaderTypeCallbacks InTypeCallbacks,
		const FShaderParametersMetadata* InParametersMetadata,
		std::optional<FMaterialShaderEntryDescriptor> InDescription,
		FMaterialShaderCallbacks InCallbacks)
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InTypeCallbacks,
			InParametersMetadata, EShaderTypeCategory::MeshMaterial,
			InDescription ? InDescription->ResolveStaticUniform : nullptr)
		, Policy(*this, std::move(InDescription), InCallbacks)
	{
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
			checkf(Description->Domain != EMaterialDomain::PostProcess || InFrequency == EShaderFrequency::Fragment,
				"Post process requires a fragment shader.");
			checkf((Description->Domain == EMaterialDomain::Surface) == (Type.GetCategory() == EShaderTypeCategory::MeshMaterial),
				"Generated surface stages must be mesh material shaders.");
			Description->ShaderType = Type.GetName();
			Description->Name = Type.GetEntryPoint();
			Description->Frequency = InFrequency;
			const auto Parameters = Type.GetParameterLayout();
			if (Parameters)
			{
				Description->Parameters = *Parameters;
				FXxHash128Builder Hash;
				Hash.Update("MaterialOwners_v2");
				Hash.UpdateValue(*Parameters ? (*Parameters)->Identity : FXxHash128{});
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

	static auto MeshPasses() -> std::vector<const FMeshMaterialShaderPass*>&
	{
		static std::vector<const FMeshMaterialShaderPass*> Passes;
		return Passes;
	}

	FMeshMaterialShaderPass::FMeshMaterialShaderPass(const FVertexFactoryType& InFactory,
		const FMeshMaterialShaderType& InVertex, uint8 InPasses, uint32 InPermutation)
		: Factory(InFactory), Vertex(InVertex), Passes(InPasses), Permutation(InPermutation)
	{
		const auto* D = Vertex.GetMaterialEntryDescriptor();
		check(D && D->Frequency == EShaderFrequency::Vertex && Passes && !(Passes & ~D->PassUsage));
		check(Permutation == D->PermutationId || std::ranges::contains(D->AdditionalPermutationIds, Permutation));
		for (const auto* Pass : MeshPasses())
		{
			check(Pass->Factory.GetName() != Factory.GetName() || &Pass->Factory == &Factory);
			checkf(&Pass->Factory != &Factory || !(Pass->Passes & Passes), "Ambiguous vertex selection for mesh pass");
		}
		MeshPasses().push_back(this);
	}

	FMeshMaterialShaderPass::~FMeshMaterialShaderPass()
	{
		std::erase(MeshPasses(), this);
	}

	auto FMaterialShaderTypes::SelectMeshPass(const FVertexFactoryType& Factory, const FMeshMaterialShaderType& Fragment) -> bool
	{
		*this = {};
		const auto* D = Fragment.GetMaterialEntryDescriptor();
		if (!D || D->Frequency != EShaderFrequency::Fragment) return false;
		const FMeshMaterialShaderPass* Match = nullptr;
		for (const auto* Pass : MeshPasses())
		{
			if (&Pass->Factory != &Factory || !(Pass->Passes & D->PassUsage)) continue;
			if (Match) return false;
			Match = Pass;
		}
		if (!Match) return false;
		AddShaderType(&Match->Vertex, Match->Permutation);
		AddShaderType(&Fragment, D->PermutationId);
		return true;
	}

	static auto WithFactory(FMaterialShaderEntryDescriptor D, const FVertexFactoryType* Factory)
		-> FMaterialShaderEntryDescriptor
	{
		D.VertexFactory = Factory;
		if (!Factory) return D;
		const auto Layout = Factory->GetShaderParameterLayout(D.Frequency);
		if (!Layout) D.ParameterSignature = {};
		else if (*Layout && !D.ParameterSignature.IsZero())
		{
			D.FactoryParameters = *Layout;
			FXxHash128Builder Hash;
			Hash.UpdateValue(D.ParameterSignature);
			Hash.UpdateValue((*Layout)->Identity);
			D.ParameterSignature = Hash.Finalize();
		}
		return D;
	}

	auto GetMaterialShaderEntries() -> std::vector<FMaterialShaderEntryDescriptor>
	{
		std::vector<FMaterialShaderEntryDescriptor> Result;
		for (const auto& [Name, Type] : MaterialPolicies())
			if (const auto* D = Type->GetMaterialEntryDescriptor(); D && D->Frequency != EShaderFrequency::Vertex)
				Result.push_back(*D);
		for (const auto* Pass : MeshPasses())
			Result.push_back(WithFactory(*Pass->Vertex.GetMaterialEntryDescriptor(), &Pass->Factory));
		return Result;
	}

	auto ResolveMaterialShaderEntry(const FMaterialShaderVariant& Variant) -> std::optional<FMaterialShaderEntryDescriptor>
	{
		const auto It = MaterialPolicies().find(Variant.ShaderType);
		if (It == MaterialPolicies().end()) return {};
		const auto* D = It->second->GetMaterialEntryDescriptor();
		if (!D) return {};
		if (D->Domain == EMaterialDomain::PostProcess)
			return Variant.VertexFactoryType.empty() ? std::optional(*D) : std::nullopt;
		for (const auto* Pass : MeshPasses())
			if (Pass->Factory.GetName() == Variant.VertexFactoryType)
				return WithFactory(*D, &Pass->Factory);
		return {};
	}

	auto FMaterialShaderPolicy::ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& P) const -> bool
	{
		if (!Description || P.ShaderType != &Type || P.Frequency != Type.GetFrequency() || P.EntryPoint != Type.GetEntryPoint()
			|| (P.PermutationId != Description->PermutationId && !std::ranges::contains(Description->AdditionalPermutationIds, P.PermutationId)) || Description->Domain != P.Domain || (!P.bIncludeEditorPasses && Description->bEditorOnly)
			|| !(Description->BlendModes & (1u << uint8(P.Properties.BlendMode)))
			|| (P.Domain == EMaterialDomain::Surface && (!(Description->GeometryUsage & P.Properties.GeometryUsage)
				|| !(Description->PassUsage & P.Properties.PassUsage)))) return false;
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
		uint8 Passes = 0;
		for (const auto& [Name, Type] : MaterialPolicies())
		{
			const auto* D = Type->GetMaterialEntryDescriptor();
			if (D && D->Frequency == EShaderFrequency::Fragment && (!D->bEditorOnly || Context.bIncludeEditorPasses))
				Passes |= D->PassUsage;
		}
		FMaterialShaderPermutationParameters P;
		P.Domain = Domain;
		P.Properties = CanonicalizeMaterialShaderProperties(Properties);
		P.Properties.PassUsage &= Passes;
		P.bIncludeEditorPasses = Context.bIncludeEditorPasses;
		P.Target = Context.Target;
		P.Quality = Context.Quality;
		P.FeatureLevel = Context.FeatureLevel;
		const auto Parameters = [&](const FMaterialShaderPolicy& Type, const FVertexFactoryType* Factory, uint32 Id) {
			auto Result = P;
			Result.ShaderType = &Type.Type;
			Result.VirtualShaderPath = Type.Type.GetVirtualShaderPath();
			Result.EntryPoint = Type.Type.GetEntryPoint();
			Result.Frequency = Type.Type.GetFrequency();
			Result.VertexFactoryType = Factory;
			Result.PermutationId = Id;
			return Result;
		};
		// A pass is eligible only when both ends accept this factory and context.
		std::map<FMaterialShaderVariant, FMaterialShaderPermutationParameters> Selected;
		const auto Add = [&](const FMaterialShaderPolicy& Type, const FMaterialShaderPermutationParameters& Params) {
			const auto* Factory = Params.VertexFactoryType;
			const auto Insert = [&](const auto& Candidate) {
				Selected.emplace(FMaterialShaderVariant{std::string(Type.Type.GetName()), Candidate.PermutationId,
					Factory ? std::string(Factory->GetName()) : std::string{}}, Candidate);
			};
			Insert(Params);
			for (auto Id : Type.GetMaterialEntryDescriptor()->AdditionalPermutationIds)
			{
				if (Id == Params.PermutationId) continue;
				const auto Extra = Parameters(Type, Factory, Id);
				if (Type.ShouldCompileMaterialPermutation(Extra)) Insert(Extra);
			}
		};
		for (const auto& [Name, Type] : MaterialPolicies())
		{
			const auto* Descriptor = Type->GetMaterialEntryDescriptor();
			if (!Descriptor || Descriptor->Domain != Domain || Descriptor->Frequency != EShaderFrequency::Fragment) continue;
			const auto& D = *Descriptor;
			const auto SelectFragment = [&](const FVertexFactoryType* Factory) {
				const auto Fragment = Parameters(*Type, Factory, D.PermutationId);
				if (!Type->ShouldCompileMaterialPermutation(Fragment)) return false;
				Add(*Type, Fragment);
				return true;
			};
			if (Domain == EMaterialDomain::PostProcess)
			{
				SelectFragment(nullptr);
				continue;
			}
			for (const auto* Pass : MeshPasses())
			{
				if (!(D.PassUsage & Pass->Passes & P.Properties.PassUsage)) continue;
				const auto& Vertex = *MaterialPolicies().at(Pass->Vertex.GetName());
				const auto VS = Parameters(Vertex, &Pass->Factory, Pass->Permutation);
				if (Vertex.ShouldCompileMaterialPermutation(VS) && SelectFragment(&Pass->Factory))
					Add(Vertex, VS);
			}
		}
		for (const auto& [Variant, Params] : Selected)
		{
			const auto& Type = *MaterialPolicies().at(Variant.ShaderType);
			Visit(Variant, Type, *Type.GetMaterialEntryDescriptor(), Params);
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

#if DURIN_WITH_EDITOR
	// Source manifests use the stable default inventory, independent of the requested material.
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions
	{
		auto Options = MakeMaterialShaderMacroOptions(Target, Properties);
		VisitMaterialPermutations({}, EMaterialDomain::Surface, {Target, EMaterialQualityLevel::High, ERHIFeatureLevel::SM5, true},
			[&](const auto&, const auto&, const auto& Entry, const auto&) {
				if (std::ranges::contains(Options.EntryPoints, Entry.Name)) return;
				Options.EntryPoints.emplace_back(Entry.Name);
				Options.Frequencies.push_back(Entry.Frequency);
			});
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
				Entry.Descriptor = WithFactory(D, P.VertexFactoryType);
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
		auto Content = std::make_shared<FShaderMapBase>();
		FShaderMapBuildContent Input;
		Input.Resources = CompiledShaders;
		Input.Entries.reserve(Entries.size());
		const auto Fields = BuildMaterialResourceDeclarations(*UniformProgram, CompilationOutput.CollectionLayouts);
		for (const auto& Entry : Entries)
		{
			auto Descriptor = ResolveMaterialShaderEntry(Entry.GetVariant());
			if (!Descriptor || Entry.ResourceIndex >= Input.Resources.size())
				return std::unexpected("Missing registered material variant or invalid resource reference");
			const auto& Registered = MaterialPolicies().at(Entry.Shader.ShaderType)->Type;
			Input.Entries.push_back({{&Registered, Entry.Shader.PermutationId, Descriptor->VertexFactory},
				Entry.ResourceIndex, Entry.Content, std::make_shared<FMaterialBindingContext>(std::move(*Descriptor),
					Entry, UniformProgram->Layout, CompilationOutput.CollectionLayouts, Fields)});
		}
		if (auto Result = Content->InitializeContent(std::move(Input), Target, Library); !Result) return Result;
		if (Library)
		{
			std::vector<FShaderCode>{}.swap(CompiledShaders);
			for (auto& Entry : CompilationOutput.Entries) Entry.Content = {};
		}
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
			Selection.Shaders[Index] = static_cast<FMaterialShader*>(Shader);
			Selection.bUsesMaterialView |= Selection.Shaders[Index]->GetMaterialBindingLayout().UsesMaterialView();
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
