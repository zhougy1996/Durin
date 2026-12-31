#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialShaderSelection.h"
#include "ShaderCore.h"
#include "Shader/ShaderData.h"
#include "CoreGlobals.h"
#if DURIN_WITH_EDITOR
#include "Materials/MaterialShaderMapLayout.h"
#include "Shader/ShaderCompilingManager.h"
#endif
#include "Shader/MaterialShader.h"

namespace Durin
{
	namespace
	{
		constexpr uint32 MaxMaterialShaderBindings = 256;

		struct FMaterialBindingContext final : FShaderBindingContext
		{
			FMaterialBindingContext(const FMaterialShaderEntryDescriptor& InDescriptor, const FMaterialShaderMap& Map,
				std::span<const FShaderParameterField> Fields, FXxHash128 Signature, bool UsesTime = false)
				: Descriptor(InDescriptor), Output(Map.GetCompilationOutput()),
				  Layout(Map.GetUniformExpressionSet().Layout), bUsesMaterialTime(UsesTime)
			{
				Identity = Signature;
				Generated = Fields;
			}
			const FMaterialShaderEntryDescriptor& Descriptor;
			const FMaterialCompilationOutput& Output;
			const FMaterialRenderLayout& Layout;
			bool bUsesMaterialTime;
		};
	}

	FMaterialShader::FMaterialShader(CompiledShaderInitializerType&& Initializer)
		: FShader(std::move(Initializer))
		, PermutationId(Initializer.Entry.Key.PermutationId)
	{
		const auto* Context = dynamic_cast<const FMaterialBindingContext*>(Initializer.Entry.Context);
		if (!Context)
		{
			Initializer.Status = std::unexpected("Missing material binding owners");
			return;
		}
#if DURIN_WITH_EDITOR
		bUsesMaterialTime = Context->bUsesMaterialTime;
#endif
		Initializer.Status = MaterialBindings.Initialize(Initializer.Bindings, Context->Descriptor,
			Context->Output, Context->Layout);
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

	auto FMaterialShaderMap::IsCompleteDefaultSurface() const -> bool
	{
		const auto& P = CompilationOutput.StaticProperties;
		if (Target != GetRuntimeShaderTarget() || CompilationOutput.Domain != EMaterialDomain::Surface
			|| P.BlendMode != EMaterialBlendMode::Opaque || P.ShadingModel != EMaterialShadingModel::DefaultLit
			|| P.bIsSky || MaterialModifiesMeshPosition()) return false;
		bool Any = false, Complete = true;
		VisitMaterialPermutations({}, CompilationOutput.Domain, CompilationOutput.GetShaderSelection(Target),
			[&](const auto&, const auto& Policy, const auto&, const auto& Params) {
				const auto* Domain = GetContent(Params.VertexFactoryType);
				Complete &= Domain && Domain->GetShader(&Policy.Type, Params.PermutationId);
				Any = true;
			});
		return Any && Complete;
	}

#if DURIN_WITH_EDITOR
	// Source manifests use the stable default inventory, independent of the requested material.
	auto MakeMaterialManifestOptions(FShaderTargetIdentity Target) -> FShaderCompileOptions
	{
		auto Options = MakeMaterialShaderMacroOptions(Target, {.OpacityMaskThreshold = 0.5f});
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
		for (const auto& Family : GetMaterialCustomOutputs())
			if (Family.ShadingModel == Properties.ShadingModel)
				RequiredCustomOutputs.push_back(Family);
		VisitMaterialPermutations(Properties, Domain, Context,
			[&](FMaterialShaderVariant Variant, const auto& Type, const auto& D, const auto& P) {
				auto Options = MakeMaterialShaderMacroOptions(P.Target, D.Frequency == EShaderFrequency::Vertex
					? FMaterialStaticProperties{} : Properties);
				Options.EntryPoints = {std::string(D.Name)};
				Options.Frequencies = {D.Frequency};
				Type.ModifyMaterialCompilationEnvironment(P, Options);
				checkf(Options.Target == P.Target && Options.EntryPoints.size() == 1 && Options.EntryPoints[0] == D.Name
					&& Options.Frequencies.size() == 1 && Options.Frequencies[0] == D.Frequency,
					"Material compilation callbacks must preserve registered target and entry identity.");
				auto [It, Added] = Entries.try_emplace(Variant);
				require(Added);
				auto& Entry = It->second;
				Entry.Key = {&Type.Type, P.PermutationId, P.VertexFactoryType};
				Entry.Descriptor = WithFactory(D, P.VertexFactoryType);
				Entry.Macros = std::move(Options.Macros);
				Entry.Roots = ResolveMaterialEntryRoots(D, Properties);
				RequiredAttributes.insert(Entry.Roots.Attributes.begin(), Entry.Roots.Attributes.end());
			});
	}
#endif

	FMaterialShaderMap::FMaterialShaderMap() = default;
	FMaterialShaderMap::~FMaterialShaderMap() = default;

#if DURIN_WITH_EDITOR
	auto FShaderCompilingManager::FinalizeMaterial(FMaterialJobs& Material,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics)
		-> EShaderBuildStatus
	{
		if (Material.Jobs.empty()) return EShaderBuildStatus::Error;
		auto& Map = *Material.Map;
		FShaderMapBase::FBuilder Builder(Map, Map.Target);
		bool Failed = false;
		const auto Report = [&](std::string Message) {
			if (Diagnostics.size() < MaterialProgramMaxDiagnosticCount)
				Diagnostics.push_back({.Message = std::move(Message)});
		};
		const auto FinishShader = [&](const FMaterialJobs::FJob& Job) -> FShaderOperationResult {
			if (Job.Output.CompiledShaders.size() != 1)
				return std::unexpected("Expected one compiled shader per material job.");
			const auto& Product = Job.Output.CompiledShaders.front();
			const auto& D = *Job.Descriptor;
			auto Members = Product.BindParameters({Material.Fields, D.Fields(), D.FactoryFields()});
			if (!Members || Members->size() > MaxMaterialShaderBindings)
				return std::unexpected(std::format("{}: {}", D.ShaderType,
					Members ? "Too many material bindings" : Members.error()));
			auto Slot = Builder.AddShaderCompilerOutput(Product);
			if (!Slot) return std::unexpected(std::move(Slot.error()));
			FMaterialBindingContext Context(D, Map, Material.Fields, Job.Signature, Job.bUsesMaterialTime);
			return Builder.AddShader({Job.Key, *Slot, {Job.Signature, std::move(*Members)}, &Context});
		};
		for (const auto& Job : Material.Jobs)
		{
			if (Job.Output.Status == EShaderBuildStatus::Canceled) return EShaderBuildStatus::Canceled;
			for (const auto& Error : Job.Output.Errors) Report(Error.GetErrorString());
			if (!Job.Output) Failed = true;
			else if (auto Added = FinishShader(Job); !Added)
			{
				Report(std::move(Added.error()));
				Failed = true;
			}
		}
		if (Failed) return EShaderBuildStatus::Error;
		if (auto Built = Builder.FinalizeContent(); !Built)
		{
			Report(std::move(Built.error()));
			return EShaderBuildStatus::Error;
		}
		return EShaderBuildStatus::Ok;
	}
#endif

	auto FMaterialShaderMap::LoadCookedShaders(FMemoryReader& Reader,
		const FShaderCookedLibrary& Library) -> FShaderOperationResult
	{
		if (!UniformProgram || !ShaderMapId.IsValid()) return std::unexpected("Incomplete material shader map inputs.");
		std::vector<FShaderMapKey> Keys;
		// VisitMaterialPermutations enumerates the canonical type, permutation and factory order.
		VisitMaterialPermutations(CompilationOutput.StaticProperties, CompilationOutput.Domain,
			CompilationOutput.GetShaderSelection(Target), [&](const auto&, const auto& Policy, const auto&, const auto& Params) {
				Keys.push_back({&Policy.Type, Params.PermutationId, Params.VertexFactoryType});
			});
		const auto Fields = BuildMaterialResourceDeclarations(*UniformProgram, CompilationOutput.CollectionLayouts);
		std::optional<FMaterialShaderEntryDescriptor> Descriptor;
		std::optional<FMaterialBindingContext> Context;
		return LoadArchive(Reader, Library, Keys, [&](const FShaderMapKey& Key) -> const FShaderBindingContext* {
			const auto* Policy = MaterialPolicies().at(Key.Type->GetName());
			Descriptor = WithFactory(*Policy->GetMaterialEntryDescriptor(), Key.Factory);
			if (Descriptor->ParameterSignature.IsZero()) return nullptr;
			const auto Signature = MaterialBindingSignature(*Descriptor, UniformProgram->Layout, CompilationOutput.CollectionLayouts);
			return &Context.emplace(*Descriptor, *this, Fields, Signature);
		}, MaxMaterialShaderBindings);
	}

	auto FMaterialShaderMap::TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
		FMaterialShaders& Out) const -> bool
	{
		Out = {};
		const auto* Domain = GetContent(Factory);
		if (!Domain) return false;
		FMaterialShaders Selection;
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
		}
		Out = Selection;
		return bool(Out);
	}

	auto FMaterialShaders::GetShader(EShaderFrequency Frequency) const -> FMaterialShader*
	{
		const auto Index = static_cast<size_t>(Frequency);
		return Index < Shaders.size() ? Shaders[Index] : nullptr;
	}

#if DURIN_WITH_EDITOR
	auto FMaterialShaders::UsesMaterialTime() const -> bool
	{
		return std::ranges::any_of(Shaders, [](const auto* Shader) {
			return Shader && Shader->UsesMaterialTime();
		});
	}
#endif
}
