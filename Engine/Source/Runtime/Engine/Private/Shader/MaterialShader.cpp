#include "Materials/MaterialShaderMap.h"
#include "ShaderCore.h"
#include "CoreGlobals.h"
#include "Materials/MaterialTranslatedProgram.h"
#include "Shader/ShaderMapPreparation.h"
#include "Shader/MaterialShader.h"
#include "Materials/MaterialRenderProxy.h"
#include "RenderingThread.h"
#include "RenderPipelineCreation.h"
#include "Shader/ShaderCompilingManager.h"
#include "Threading/RunnableThread.h"
#include "Shader/ShaderData.h"

namespace Durin
{
	auto FMaterialShader::InitializeParameterBindings() -> FShaderOperationResult
	{
		// Registered owner metadata is only the static projection. The complete
		// dynamic Material/VF schema is admitted before accepted bindings publish.
		auto Map = FShaderParameterMap::FromReflection(Reflection);
		if (!Map) { Bindings = {}; return std::unexpected(Map.error()); }
		return Bindings.Bind(Type ? Type->GetParametersMetadata() : nullptr, *Map);
	}
	namespace
	{
		class FMaterialShaderTypeRegistry
		{
		public:
			auto Register(const FMaterialShaderType* Type) -> void
			{
				check(Type);
				const auto Duplicate = std::ranges::find_if(
					Types, [Type](const FMaterialShaderType* Existing) {
						return Existing->GetFName() == Type->GetFName();
					});
				checkf(Duplicate == Types.end(),
					"Duplicate material shader implementation: {}", Type->GetName());
				Types.push_back(Type);
			}

			auto GetTypes() const
				-> const std::vector<const FMaterialShaderType*>&
			{
				return Types;
			}

		private:
			std::vector<const FMaterialShaderType*> Types;
		};

		auto GetMaterialShaderTypeRegistry() -> FMaterialShaderTypeRegistry&
		{
			static FMaterialShaderTypeRegistry Registry;
			return Registry;
		}

		class FMeshMaterialShaderTypeRegistry
		{
		public:
			auto Register(const FMeshMaterialShaderType* Type) -> void
			{
				check(Type);
				checkf(std::ranges::none_of(Types,
					[Type](const FMeshMaterialShaderType* Existing) {
						return Existing->GetFName() == Type->GetFName();
					}), "Duplicate mesh Material shader implementation: {}",
					Type->GetName());
				Types.push_back(Type);
			}
			auto GetTypes() const
				-> const std::vector<const FMeshMaterialShaderType*>&
			{
				return Types;
			}
		private:
			std::vector<const FMeshMaterialShaderType*> Types;
		};

		auto GetMeshMaterialShaderTypeRegistry()
			-> FMeshMaterialShaderTypeRegistry&
		{
			static FMeshMaterialShaderTypeRegistry Registry;
			return Registry;
		}

		auto IsMaterialShaderType(const FShaderType* Type) -> bool
		{
			const auto& Types = FMaterialShaderType::GetTypeList();
			return std::ranges::contains(Types, Type);
		}

		auto IsMeshMaterialShaderType(const FShaderType* Type) -> bool
		{
			const auto& Types = FMeshMaterialShaderType::GetTypeList();
			return std::ranges::contains(Types, Type);
		}
	}

	struct FMaterialShaderSelection
	{
		static constexpr size_t NumFrequencies = static_cast<size_t>(EShaderFrequency::Count);
		std::array<std::shared_ptr<const FShaderMapBase>, NumFrequencies> Owners;
		std::array<FShader*, NumFrequencies> Shaders{};
		FMaterialShaderTypes Types;
		FMeshMaterialShaderMapIdentity Identity;
		FPipelineLayoutDesc Layout;
		bool bUsesMaterialView = false;
	};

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
		bool (*InMaterialPolicy)(const FMaterialShaderPermutationParameters&),
		void (*InMaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&))
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InShouldCompilePermutation, InModifyCompilationEnvironment,
			InParametersMetadata), Description(std::move(InDescription)),
		MaterialPolicy(InMaterialPolicy), MaterialEnvironment(InMaterialEnvironment)
	{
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
			Description->ShaderType = GetName(); Description->Name = GetEntryPoint(); Description->Frequency = GetFrequency();
		}
		GetMaterialShaderTypeRegistry().Register(this);
	}

	auto FMaterialShaderType::GetTypeList()
		-> const std::vector<const FMaterialShaderType*>&
	{
		return GetMaterialShaderTypeRegistry().GetTypes();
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
		bool (*InMaterialPolicy)(const FMaterialShaderPermutationParameters&),
		void (*InMaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&))
		: FMaterialShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, InFactory,
			InShouldCompilePermutation, InModifyCompilationEnvironment,
			InParametersMetadata, std::move(InDescription), InMaterialPolicy, InMaterialEnvironment)
	{
		GetMeshMaterialShaderTypeRegistry().Register(this);
	}

	auto FMeshMaterialShaderType::GetTypeList()
		-> const std::vector<const FMeshMaterialShaderType*>&
	{
		return GetMeshMaterialShaderTypeRegistry().GetTypes();
	}

	auto GetMaterialShaderEntries() -> std::vector<FMaterialShaderEntryDescriptor>
	{
		std::vector<FMaterialShaderEntryDescriptor> Result;
		for (const auto* Type : FMaterialShaderType::GetTypeList())
			if (const auto* D = Type->GetMaterialEntryDescriptor()) Result.push_back(*D);
		std::ranges::sort(Result, [](const auto& A, const auto& B) {
			return std::tie(A.Entry, A.GeometryUsage, A.ShaderType) < std::tie(B.Entry, B.GeometryUsage, B.ShaderType);
		});
		return Result;
	}
	auto FindMaterialShaderEntry(std::string_view Name) -> const FMaterialShaderEntryDescriptor*
	{
		for (const auto* Type : FMaterialShaderType::GetTypeList())
			if (Type->GetName() == Name) return Type->GetMaterialEntryDescriptor();
		return nullptr;
	}
	auto GetMaterialCompiledEntryPoints() -> std::vector<std::string_view>
	{
		std::vector<std::string_view> Result;
		for (const auto& D : GetMaterialShaderEntries())
			if (!std::ranges::contains(Result, D.Name)) Result.push_back(D.Name);
		return Result;
	}
	auto FMaterialShaderType::ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& P) const -> bool
	{
		if (!Description || P.ShaderType != this || P.Frequency != GetFrequency() || P.EntryPoint != GetEntryPoint()
			|| (P.PermutationId != Description->PermutationId && !std::ranges::contains(Description->AdditionalPermutationIds, P.PermutationId)) || Description->Domain != P.Domain || (!P.bIncludeEditorPasses && Description->bEditorOnly)
			|| !(Description->BlendModes & (1u << uint8(P.Properties.BlendMode)))
			|| (P.Domain == EMaterialDomain::Surface && (!(Description->GeometryUsage & P.Properties.GeometryUsage)
				|| !(Description->PassUsage & P.Properties.PassUsage)))) return false;
		if (Description->VertexFactory && Description->VertexFactory() != P.VertexFactoryType) return false;
		return ShouldCompilePermutation(P) && (!MaterialPolicy || MaterialPolicy(P))
			&& (!P.VertexFactoryType || P.VertexFactoryType->ShouldCompilePermutation(P));
	}
	auto FMaterialShaderType::ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& P, FShaderCompileOptions& O) const -> void
	{
		ModifyCompilationEnvironment(P, O);
		if (P.VertexFactoryType) P.VertexFactoryType->ModifyCompilationEnvironment(P, O);
		if (MaterialEnvironment) MaterialEnvironment(P, O);
	}
	template<class F>
	static auto VisitMaterialPermutations(const FMaterialStaticProperties& Properties, bool Editor, EMaterialDomain Domain,
		const FMaterialCompilerEnvironment* Environment, F Visit) -> void
	{
		std::vector<const FMaterialShaderType*> Types;
		uint8 Passes = 0;
		for (const auto* Type : FMaterialShaderType::GetTypeList())
		{
			const auto* D = Type->GetMaterialEntryDescriptor();
			if (!D || (D->bEditorOnly && !Editor)) continue;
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
		P.bIncludeEditorPasses = Editor;
		if (Environment)
		{
			P.Target = Environment->Target;
			P.Quality = Environment->Quality;
			P.FeatureLevel = Environment->FeatureLevel;
		}
		for (const auto* Type : Types)
		{
			const auto& D = *Type->GetMaterialEntryDescriptor();
			P.ShaderType = Type;
			P.VirtualShaderPath = Type->GetVirtualShaderPath();
			P.EntryPoint = D.Name;
			P.Frequency = D.Frequency;
			P.VertexFactoryType = D.VertexFactory ? D.VertexFactory() : nullptr;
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

	auto SelectMaterialShaderEntries(const FMaterialStaticProperties& Properties, bool Editor, EMaterialDomain Domain,
		const FMaterialCompilerEnvironment* Environment) -> FMaterialShaderEntrySet
	{
		FMaterialShaderEntrySet Result;
		VisitMaterialPermutations(Properties, Editor, Domain, Environment,
			[&](auto Variant, const auto&, const auto&, const auto&) { Result.push_back(std::move(Variant)); });
		return Result;
	}

	// Source manifests use the stable default inventory, independent of the requested material.
	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions
	{
		auto Options = MakeMaterialShaderMacroOptions(Target, Properties);
		std::map<FMaterialShaderVariant, const FMaterialShaderEntryDescriptor*> Inventory;
		VisitMaterialPermutations({}, true, EMaterialDomain::Surface, nullptr,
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
		const FMaterialCompilerEnvironment& Environment, EMaterialDomain Domain) -> void
	{
		const auto Canonical = CanonicalizeMaterialShaderProperties(Properties);
		for (const auto& Family : GetMaterialCustomOutputs())
			if (Family.ShadingModel == Properties.ShadingModel)
				GraphRoots.RequiredCustomOutputs.push_back(Family);
		VisitMaterialPermutations(Properties, Environment.bIncludeEditorPasses, Domain, &Environment,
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
				Entry.Factory = P.VertexFactoryType;
				Entry.Macros = std::move(Options.Macros);
				Entry.Roots = ResolveMaterialEntryRoots(D, Properties);
				GraphRoots.Attributes.insert(Entry.Roots.Attributes.begin(), Entry.Roots.Attributes.end());
				Variants.push_back(std::move(Variant));
			});
	}

	auto FMaterialShaderMap::FinalizeContent() -> FShaderOperationResult
	{
		// A copied candidate must not publish the source map's content on failure.
		ShaderContent.reset();
		const auto& Entries = CompilationOutput.Entries;
		if (Entries.size() != CompiledShaders.size())
			return std::unexpected("Material shader entry and code counts differ.");
		const auto& Types = FMaterialShaderType::GetTypeList();
		std::vector<FShaderMapKey> Keys;
		FShaderCompilerOutput Output{.Status = EShaderBuildStatus::Ok};
		Keys.reserve(Entries.size());
		Output.CompiledShaders.reserve(Entries.size());
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = Entries[Index];
			const auto& Code = CompiledShaders[Index];
			const auto Type = std::ranges::find(Types, Entry.Shader.ShaderType, &FShaderType::GetName);
			if (Type == Types.end() || !Entry.MatchesVariant(Code.Variant) || Entry.Shader.Target != Target
				|| Entry.Shader.Frequency != Code.Frequency || Entry.Shader.EntryPoint != Code.SourceEntryPoint)
				return std::unexpected(std::format("Invalid material shader entry '{}'.", Entry.Shader.ShaderType));
			const auto* Descriptor = (*Type)->GetMaterialEntryDescriptor();
			const auto* Factory = Descriptor && Descriptor->VertexFactory ? Descriptor->VertexFactory() : nullptr;
			if (bool(Entry.Mesh) != bool(Factory) || (Factory && Factory->GetName() != Entry.Mesh->VertexFactoryType))
				return std::unexpected(std::format("Invalid vertex factory for '{}'.", Entry.Shader.ShaderType));
			Keys.push_back({*Type, Entry.Shader.PermutationId, Factory});
			Output.CompiledShaders.push_back(Code);
		}
		auto Content = std::make_shared<FShaderMapBase>();
		FShaderCompileOptions Options;
		Options.Target = Target;
		if (auto Result = Content->InitializeContent(Keys, Output, Options, true); !Result) return Result;
		for (uint32 Index = 0; Index < Entries.size(); ++Index)
		{
			auto* Shader = dynamic_cast<FMaterialShader*>(Content->GetShaderByIndex(Index));
			if (!Shader) return std::unexpected("Material shader factory returned an incompatible shader.");
			Shader->SetAcceptedParameterBindings(Entries[Index].Bindings);
		}
		ShaderContent = std::move(Content);
		return {};
	}

	// A fixed stage is independent of the material programs and passes selecting it.
	struct FFixedMaterialShader final : FRenderPreparationDependency
	{
		FShaderMapKey Key;
		FShaderCompileOptions Options;
		std::string Request;
		FShaderBuildHandle Job;
		mutable std::mutex Mutex;
		FShaderMapQueryResult Result{ERenderResourceAvailability::Pending};
		std::shared_ptr<const FShaderMapBase> Content;
		std::vector<FMaterialRenderProxyRef> Dependents;

		auto IsPending() const -> bool override
		{
			std::lock_guard Lock(Mutex);
			return Result.Status == ERenderResourceAvailability::Pending;
		}

		auto Publish(const FShaderCompilerOutput& Output) -> FShaderMapQueryResult
		{
			if (Output.Status == EShaderBuildStatus::Canceled) return {ERenderResourceAvailability::Canceled};
			if (!Output) return std::unexpected(FormatShaderCompilerErrors(Output.Errors));
			auto Map = std::make_shared<FShaderMapBase>();
			if (auto Init = Map->InitializeContent(std::span(&Key, 1), Output, Options, false); !Init) return Init;
			if (const auto* D = FindMaterialShaderEntry(Key.Type->GetName()))
			{
				auto* Shader = static_cast<FMaterialShader*>(Map->GetShaderByIndex(0));
				const auto Bindings = ValidateMaterialShaderBindings(Shader->GetReflection(), D->ShaderType, D->Frequency, {}, {});
				if (!Bindings) return std::unexpected(Bindings.error());
				Shader->SetAcceptedParameterBindings(*Bindings);
			}
			Content = std::move(Map);
			return {};
		}

		void Complete(const FShaderCompilerOutput& Output, std::weak_ptr<FFixedMaterialShader> Weak)
		{
			std::lock_guard Lock(Mutex);
			if (Result.Status != ERenderResourceAvailability::Pending) return;
			Result = Publish(Output);
			if (Result.Status == ERenderResourceAvailability::Failed)
				DURIN_ERROR("Fixed material shader '{}' failed: {}", Key.Type->GetName(), Result.Error);
			if (!Dependents.empty())
			{
				EnqueueRenderCommandDeferred("PublishFixedMaterialShader",
					[Weak, Materials = std::move(Dependents)](FRHICommandListImmediate&) {
						auto Owner = Weak.lock();
						if (!Owner) return;
						{
							std::lock_guard Guard(Owner->Mutex);
							if (!Owner->Result) return;
						}
						for (const auto& Material : Materials) Material->InvalidateStaticDrawLists_RenderThread();
					});
			}
		}
	};

	namespace
	{
		std::mutex FixedMutex;
		std::vector<std::shared_ptr<FFixedMaterialShader>> FixedStages;

		auto GetFixedShader(const FMaterialShaderQuery& Input, const FShaderType* Type,
			const FShaderCompileOptions* Overrides, const FMaterialShaderMap* Program, FMaterialRenderProxy* Dependent, std::shared_ptr<const FShaderMapBase>& Out) -> FShaderMapQueryResult
		{
			const auto Frequency = Type->GetFrequency();
			const FShaderMapKey Key{Type, Input.Types.GetPermutationId(Frequency),
				IsMeshMaterialShaderType(Type) ? Input.VertexFactoryType : nullptr};
			const bool bCooked = GetShaderDataDomain() == EShaderDataDomain::Cooked;
			const std::string_view Request = bCooked
				? (Frequency == EShaderFrequency::Vertex ? Input.FixedVertexRuntimeRequest : Input.FixedFragmentRuntimeRequest) : std::string_view{};
			if (bCooked && (Key.PermutationId || Request.empty()))
				return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Cooked fixed shaders require a registered request and permutation zero."};

			FShaderCompileOptions Options;
			const std::span Types(&Type, 1);
			if (auto Build = BuildShaderMapCompileOptions(Types, Overrides, Options); !Build) return Build;
			if (Program) Options.Target = Program->Target;
			Type->ModifyCompilationEnvironment({Type, Type->GetVirtualShaderPath(), Type->GetEntryPoint(),
				Frequency, Options.Target, Key.PermutationId, Key.Factory}, Options);
			std::vector<FShaderMacroDefinition> Macros;
			if (auto Normalize = NormalizeShaderMacros(Options, Macros); !Normalize) return Normalize;
			Options.Macros = std::move(Macros);

			std::shared_ptr<FFixedMaterialShader> Stage;
			bool bStart = false;
			{
				std::lock_guard Lock(FixedMutex);
				for (const auto& Existing : FixedStages)
					if (Existing->Key == Key && Existing->Request == Request && Existing->Options.Target == Options.Target
						&& std::ranges::equal(Existing->Options.Macros, Options.Macros, [](const auto& A, const auto& B) {
							return A.Name == B.Name && A.Value == B.Value;
						}))
					{
						Stage = Existing;
						break;
					}
				if (!Stage)
				{
					Stage = std::make_shared<FFixedMaterialShader>();
					Stage->Key = Key;
					Stage->Request = Request;
					Stage->Options = std::move(Options);
					if (!bCooked)
						Stage->Job = FShaderCompilingManager::Get().PrepareJobs(Stage->Options.VirtualShaderPath,
							Stage->Options, {}, [Weak = std::weak_ptr(Stage)](FShaderCompilerOutput Output) {
								if (auto Owner = Weak.lock()) Owner->Complete(Output, Weak);
							});
					FixedStages.push_back(Stage);
					bStart = true;
				}
			}
			if (bStart && bCooked)
			{
				FShaderCompilerOutput Output;
				if (auto Loaded = LoadCookedShaderRuntimeRequest(Request, Types, Output); !Loaded)
					Output = FShaderCompilerOutput::Failure(std::move(Loaded.error()));
				Stage->Complete(Output, Stage);
			}
			else if (bStart) FShaderCompilingManager::Get().SubmitJobs(Stage->Job);
			FRenderPipelinePreparationScope::RetainPreparation(Stage);
			std::lock_guard Lock(Stage->Mutex);
			if (Stage->Result.Status == ERenderResourceAvailability::Pending)
			{
				FRenderPipelinePreparationScope::MarkResourcePending();
				if (Dependent && std::ranges::none_of(Stage->Dependents, [Dependent](const auto& Proxy) { return Proxy.GetReference() == Dependent; }))
					Stage->Dependents.emplace_back(Dependent);
			}
			Out = Stage->Content;
			return Stage->Result;
		}
	}

	void FMaterialShaderMap::ReleaseFixedShaders()
	{
		std::vector<std::shared_ptr<FFixedMaterialShader>> Retired;
		{
			std::lock_guard Lock(FixedMutex);
			Retired.swap(FixedStages);
		}
		for (const auto& Stage : Retired)
		{
			{
				std::lock_guard Lock(Stage->Mutex);
				Stage->Result = {ERenderResourceAvailability::Canceled};
				Stage->Content.reset();
				Stage->Dependents.clear();
			}
			Stage->Job.RequestCancel();
		}
	}

	auto FMaterialShaderMap::TryGetShaders(const std::shared_ptr<const FMaterialShaderMap>& Program,
		const FMaterialShaderQuery& Query, FMaterialShaders& Out, FMaterialRenderProxy* Dependent,
		const FShaderCompileOptions* Options) -> FShaderMapQueryResult
	{
		Out = {};
		using EError = ERenderResourceCreateErrorCategory;
		const auto* Factory = Query.VertexFactoryType;
		if (!Program && !Factory)
			return {EError::InvalidConfiguration, "Standalone material stages require an accepted program."};
		if (!std::isfinite(Query.Identity.OpacityMaskThreshold))
			return {EError::InvalidConfiguration, "Invalid material opacity mask threshold."};
		if (Program && (!Program->ShaderContent || Program->ShaderMapId != Query.Identity.ProgramIdentity
			|| Program->GetUniformExpressionSet().Layout.Identity != Query.Identity.RenderLayout
			|| Program->PassContractVersion != MaterialProgramFormatVersion || GetMaterialTargetLabel(Program->Target).empty()))
			return {EError::InvalidConfiguration, "Accepted material shader map does not match the requested program, layout, pass contract or target."};

		auto Material = Query.Identity;
		if (Material.BlendMode != EMaterialBlendMode::Masked)
			Material.OpacityMaskThreshold = FMaterialStaticProperties{}.OpacityMaskThreshold;

		auto Selection = std::make_shared<FMaterialShaderSelection>();
		Selection->Identity = Query.Identity;
		Selection->Types = Query.Types;
		std::array<FShader*, FMaterialShaderTypes::NumFrequencies> Stages{};
		size_t Count = 0;
		bool Pending = false;
		for (const auto* Type : Query.Types.ShaderType)
		{
			if (!Type) continue;
			if (!IsMaterialShaderType(Type) || (!Factory && IsMeshMaterialShaderType(Type)))
				return {EError::InvalidConfiguration, "Invalid material stage or missing vertex factory."};
			const auto Frequency = Type->GetFrequency();
			const auto Index = static_cast<size_t>(Frequency);
			auto& Owner = Selection->Owners[Index];
			if (!Program || (Frequency == EShaderFrequency::Vertex && !Query.FixedVertexRuntimeRequest.empty()))
			{
				auto Result = GetFixedShader(Query, Type, Options, Program.get(), Dependent, Owner);
				if (Result.Status == ERenderResourceAvailability::Pending) { Pending = true; continue; }
				if (!Result) return Result;
				Selection->Shaders[Index] = Owner->GetShaderByIndex(0);
			}
			else
			{
				const auto Permutation = Query.Types.GetPermutationId(Frequency);
				const auto Slot = Program->FindShaderIndex(*Type, Factory, Permutation);
				if (!Slot) return std::unexpected(std::format("Accepted material program has no compatible stage for type '{}' permutation {}.",
					Type->GetName(), Permutation));
				const auto& Entry = Program->GetCompilationOutput().Entries[*Slot];
				if (Entry.Shader.Material != Material)
					return {EError::InvalidConfiguration, "Accepted material entry does not match the requested material properties."};
				Selection->bUsesMaterialView |= Entry.Requirements.Context.bMaterialView;
				Owner = Program->ShaderContent;
				Selection->Shaders[Index] = Owner->GetShaderByIndex(static_cast<uint32>(*Slot));
			}
			Stages[Count++] = Selection->Shaders[Index];
		}
		if (Pending) return {ERenderResourceAvailability::Pending};
		if (!Count) return {EError::InvalidConfiguration, "Material shader map requires at least one shader type."};
		if (auto Result = BuildPipelineLayoutFromShaders(std::span(Stages).first(Count), Selection->Layout); !Result) return Result;
		Out.Owner = std::move(Selection);
		return {};
	}

	auto FMaterialShaders::GetIdentity() const -> const FMeshMaterialShaderMapIdentity&
	{
		check(Owner);
		return Owner->Identity;
	}

	auto FMaterialShaders::GetPipelineLayout() const -> const FPipelineLayoutDesc&
	{
		check(Owner);
		return Owner->Layout;
	}

	auto FMaterialShaders::GetShader(EShaderFrequency Frequency) const -> FShader*
	{
		const auto Index = static_cast<size_t>(Frequency);
		return Owner && Index < Owner->Shaders.size() ? Owner->Shaders[Index] : nullptr;
	}

	auto FMaterialShaders::MatchesShaderTypes(const FMaterialShaderTypes& Types) const -> bool
	{
		return Owner && Owner->Types == Types;
	}

	auto FMaterialShaders::UsesMaterialView() const -> bool
	{
		return Owner && Owner->bUsesMaterialView;
	}
}
