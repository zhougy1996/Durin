#include "Materials/MaterialShaderMap.h"
#include "ShaderCore.h"
#include "CoreGlobals.h"
#include "Materials/MaterialTranslatedProgram.h"
#include "Shader/ShaderMapPreparation.h"
#include "Shader/MaterialShader.h"
#include "RenderResourcePreparation.h"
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

	class FMeshMaterialShaderMapPayload
	{
	public:
		FShaderMapBase ShaderMap;
		// Per-frequency pointers borrow from ShaderMap for the lifetime of this payload.
		static constexpr size_t NumFrequencies = static_cast<size_t>(EShaderFrequency::Count);
		std::array<FShader*, NumFrequencies> Shaders{};
		std::array<FRHIShader*, NumFrequencies> RHIShaders{};
		std::array<uint32, NumFrequencies> PermutationIds{};
		bool bUsesMaterialView = false;
		FMeshMaterialShaderMapIdentity Identity;
		FXxHash128 CompatibilityHash;
		std::string CompatibilityText;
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

	auto FMeshMaterialShaderMap::Assemble(const FMeshMaterialShaderMapCompileInput& Input,
		std::span<const FShaderType* const> Stages, const FShaderCompilerOutput& CompilerOutput, std::span<const FMaterialShaderEntryRequest* const> Entries,
		FMeshMaterialShaderMap& OutMap) -> FShaderMapQueryResult
	{
		FShaderOperationResult Result;

		std::vector<std::pair<FXxHash128, std::string>> ExactTypes;
		size_t MaterialTypeCount = 0;
		for (size_t Index = 0; Index < Stages.size(); ++Index)
		{
			const auto* Type = Stages[Index];
			if (IsMaterialShaderType(Type))
				++MaterialTypeCount;
			FMaterialShaderPermutationIdentity Permutation{
				.Material = Input.Identity,
				.ShaderType = std::string(Type->GetName()),
				.EntryPoint = std::string(Type->GetEntryPoint()),
				.Target = Input.Target,
				.PermutationId = Input.ShaderTypes.GetPermutationId(Type->GetFrequency()),
				.Frequency = Type->GetFrequency()};
			if (const auto* Entry = Entries[Index])
			{
				Permutation.PassContractVersion = Entry->Shader.PassContractVersion;
				Permutation.OutputLayout = Entry->Shader.OutputLayout;
			}
			if (IsMeshMaterialShaderType(Type))
			{
				if (Input.VertexFactoryType == nullptr)
				{
					return {ERenderResourceCreateErrorCategory::InvalidConfiguration,
						std::format("Mesh Material shader type '{}' requires a Vertex Factory type.", Type->GetName())};
				}
				FMeshMaterialShaderPermutationIdentity MeshIdentity{
					.Material = std::move(Permutation),
					.VertexFactoryType = std::string(
						Input.VertexFactoryType->GetName()),
					.MeshPassKey = Input.MeshPassKey,
					.MeshPermutationId = Input.MeshPermutationId};
				ExactTypes.emplace_back(
					GetMaterialShaderIdentityHash(MeshIdentity),
					GetMaterialShaderIdentityText(MeshIdentity));
			}
			else
			{
				ExactTypes.emplace_back(
					GetMaterialShaderIdentityHash(Permutation),
					GetMaterialShaderIdentityText(Permutation));
			}
		}
		if (MaterialTypeCount == 0)
		{
			return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Material shader map contains no registered Material shader type."};
		}
		std::ranges::sort(ExactTypes, {}, &std::pair<FXxHash128, std::string>::second);
		FXxHash128Builder SetHash;
		std::string CompatibilityText;
		for (const auto& [Hash, Text] : ExactTypes)
		{
			SetHash.UpdateValue(Hash.HashLow);
			SetHash.UpdateValue(Hash.HashHigh);
			if (!CompatibilityText.empty()) CompatibilityText.append("|");
			CompatibilityText.append(Text);
		}

		auto Candidate = std::make_shared<FMeshMaterialShaderMapPayload>();
		if (!(Result = Candidate->ShaderMap.Initialize(Stages, CompilerOutput, Input.CompileOptions, true)))
		{
			return Result;
		}
		for (size_t Index = 0; Index < Stages.size(); ++Index)
		{
			const auto* Type = Stages[Index];
			FShader* Shader = Candidate->ShaderMap.GetShader(Type);
			if (Shader == nullptr)
			{
				return std::unexpected(std::format("Material shader map is missing type '{}'.", (std::string(Type->GetName()))));
			}
			const auto Frequency = Type->GetFrequency();
			const auto Stage = static_cast<size_t>(Frequency);
			Candidate->Shaders[Stage] = Shader;
			Candidate->PermutationIds[Stage] = Input.ShaderTypes.GetPermutationId(Frequency);
			if (IsMaterialShaderType(Type))
			{
				auto* MaterialShader = static_cast<FMaterialShader*>(Shader);
				if (const auto* Entry = Entries[Index])
				{
					Candidate->bUsesMaterialView |= Entry->Requirements.Context.bMaterialView;
					MaterialShader->SetAcceptedParameterBindings(Entry->Bindings);
				}
				else if (const auto* D = FindMaterialShaderEntry(Type->GetName()))
				{
					const auto Bindings = ValidateMaterialShaderBindings(Shader->GetReflection(), D->ShaderType, D->Frequency, {}, {});
					if (!Bindings) return std::unexpected(Bindings.error());
					MaterialShader->SetAcceptedParameterBindings(*Bindings);
				}
			}

			if (Input.bCreateRHIShaders
				&& !(Candidate->RHIShaders[Stage] = Shader->GetOrCreateRHIShader(false)))
			{
				return {ERenderResourceCreateErrorCategory::RHIResource,
					std::format("RHI shader creation returned null for Material type '{}'.", Type->GetName())};
			}
		}
		Candidate->Identity = Input.Identity;
		Candidate->CompatibilityHash = SetHash.Finalize();
		Candidate->CompatibilityText = std::move(CompatibilityText);
		OutMap = FMeshMaterialShaderMap(std::move(Candidate));
		return {};
	}

	auto FMeshMaterialShaderMap::Compile(
		FMeshMaterialShaderMapCompileInput Input,
		FMeshMaterialShaderMap& OutMap,
		bool bSynchronous) -> FShaderMapQueryResult
	{
		FShaderOperationResult Result;
		OutMap = {};

		auto Active = Input.ShaderTypes.ShaderType;
		const auto End = std::remove(Active.begin(), Active.end(), nullptr);
		const std::span<const FShaderType* const> Stages(Active.begin(), End);
		if (Stages.empty())
		{
			return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Material shader map requires at least one shader type."};
		}

		if (GetMaterialTargetLabel(Input.Target).empty())
			return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Unsupported material shader target."};
		if (!std::isfinite(Input.Identity.OpacityMaskThreshold))
			return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Invalid material opacity mask threshold."};
		const auto* Accepted = Input.AcceptedMap.get();
		if (Accepted && (Accepted->ShaderMapId != Input.Identity.ProgramIdentity || Accepted->GetUniformExpressionSet().Layout.Identity != Input.Identity.RenderLayout
			|| Accepted->PassContractVersion != MaterialProgramFormatVersion || Accepted->Target != Input.Target))
			return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Accepted material shader map does not match the requested program, layout, pass contract or target."};

		auto Material = Input.Identity;
		if (Material.BlendMode != EMaterialBlendMode::Masked)
			Material.OpacityMaskThreshold = FMaterialStaticProperties{}.OpacityMaskThreshold;

		std::vector<const FShaderType*> FixedTypes;
		std::vector<const FShaderCode*> SelectedGenerated(Stages.size());
		std::vector<const FMaterialShaderEntryRequest*> Entries(Stages.size());
		for (size_t Index = 0; Index < Stages.size(); ++Index)
		{
			const auto* Type = Stages[Index];
			if (!Accepted || (Input.bUseFixedVertexStage && Type->GetFrequency() == EShaderFrequency::Vertex))
			{
				FixedTypes.push_back(Type);
				continue;
			}
			const auto PermutationId = Input.ShaderTypes.GetPermutationId(Type->GetFrequency());
			const auto Slot = Accepted->FindShaderIndex(*Type, Input.VertexFactoryType, PermutationId);
			if (!Slot)
				return std::unexpected(std::format("Accepted material program has no compatible stage for type '{}' permutation {}.",
					Type->GetName(), PermutationId));
			const auto& Entry = Accepted->GetCompilationOutput().Entries[*Slot];
			if (Entry.Shader.Material != Material)
				return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Accepted material entry does not match the requested material properties."};
			Entries[Index] = &Entry;
			SelectedGenerated[Index] = &Accepted->CompiledShaders[*Slot];
		}

		// Compile each source independently before linking validated stage interfaces.
		std::vector<std::vector<const FShaderType*>> Groups;
		for (const FShaderType* Type : FixedTypes)
		{
			auto Group = std::ranges::find_if(Groups, [Type, &Input](const auto& Existing) {
				return GetShaderDataDomain() != EShaderDataDomain::Cooked
					&& Input.ShaderTypes.GetPermutationId(Type->GetFrequency()) == 0
					&& Input.ShaderTypes.GetPermutationId(Existing.front()->GetFrequency()) == 0
					&& Existing.front()->GetVirtualShaderPath() == Type->GetVirtualShaderPath();
			});
			if (Group == Groups.end()) Groups.push_back({Type});
			else Group->push_back(Type);
		}
		std::vector<std::unique_ptr<FShaderMapBase>> FixedMaps;
		for (const auto& Group : Groups)
		{
			auto Map = std::make_unique<FShaderMapBase>();
			auto Options = Input.CompileOptions;
			Options.VirtualShaderPath = Group.front()->GetVirtualShaderPath();
			Options.EntryPoints.clear(); Options.Frequencies.clear();
			const auto Frequency = Group.front()->GetFrequency();
			const auto PermutationId = Input.ShaderTypes.GetPermutationId(Frequency);
			for (const auto* Type : Group)
				Type->ModifyCompilationEnvironment({Type, Type->GetVirtualShaderPath(), Type->GetEntryPoint(),
					Type->GetFrequency(), Options.Target, PermutationId, Input.VertexFactoryType}, Options);
			if (GetShaderDataDomain() == EShaderDataDomain::Cooked && PermutationId != 0)
				return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Cooked fixed shaders require permutation zero."};
			std::string_view RuntimeRequest;
			if (Frequency == EShaderFrequency::Vertex) RuntimeRequest = Input.FixedShaderRuntimeRequest;
			if (Frequency == EShaderFrequency::Fragment) RuntimeRequest = Input.FixedFragmentRuntimeRequest;
			if (!RuntimeRequest.empty() && GetShaderDataDomain() == EShaderDataDomain::Cooked)
			{
				FShaderCompilerOutput Output;
				FShaderOperationResult CookedError;
				if (!(CookedError = LoadCookedShaderRuntimeRequest(RuntimeRequest, Group, Output)))
					return CookedError;
				if (!(Result = Map->Initialize(Group, Output, Options))) return Result;
			}
			else if (bSynchronous)
			{
				auto Completion = InitializeShaderMapFromTypesSync(*Map, Group, Options);
				if (Completion.Status == EShaderBuildStatus::Canceled) return {ERenderResourceAvailability::Canceled};
				if (!Completion) return {ERenderResourceAvailability::Failed, std::move(Completion.Error)};
			}
			else if (auto Query = InitializeShaderMapFromTypes(*Map, Group, Options); !Query) return Query;
			FixedMaps.push_back(std::move(Map));
		}

		FShaderCompilerOutput Combined;
		Combined.Status = EShaderBuildStatus::Ok;
		Combined.CompiledShaders.reserve(Stages.size());
		for (size_t Index = 0; Index < Stages.size(); ++Index)
		{
			if (SelectedGenerated[Index] != nullptr)
			{
				Combined.CompiledShaders.push_back(*SelectedGenerated[Index]);
				continue;
			}
			const FShaderType* Type = Stages[Index];
			const auto FoundMap = std::ranges::find_if(FixedMaps, [Type](const auto& Map) { return Map->FindShaderIndex(Type) != nullptr; });
			if (FoundMap == FixedMaps.end() || !(*FoundMap)->GetCode())
			{
				return std::unexpected(std::format("Fixed Material shader type '{}' produced no resource code.", (std::string(Type->GetName()))));
			}
			Combined.CompiledShaders.push_back(
				(*FoundMap)->GetCode()->GetCompiledShader(*(*FoundMap)->FindShaderIndex(Type)));
		}

		return Assemble(Input, Stages, Combined, Entries, OutMap);
	}

	namespace
	{
		struct FRuntimeShaderEntry
		{
			FMaterialShaderQuery Query;
			TRenderResourceCreationSlot<FMaterialShaders> Slot{ERenderResourceGenerationDependency::Shader};
		};

		// Only the render thread owns slots. Releasing a program on a worker must not
		// destroy its RHI shaders there. Sweep expired programs as new maps arrive.
		using FProgramOwner = std::weak_ptr<const FMaterialShaderMap>;
		using FRuntimeShaderEntries = std::vector<std::unique_ptr<FRuntimeShaderEntry>>;
		std::map<FProgramOwner, FRuntimeShaderEntries, std::owner_less<>> RuntimeShaderMaps;
		FRuntimeShaderEntries FixedMeshShaders;
		size_t NextShaderSweep = 64;
	}

	auto FMaterialShaderMap::ReleaseRHIForAllResources() -> void
	{
		check(IsInRenderingThread());
		RuntimeShaderMaps.clear();
		FixedMeshShaders.clear();
		NextShaderSweep = 64;
	}

	auto FMaterialShaderMap::GetPublishedShaders(const std::shared_ptr<const FMaterialShaderMap>& Program,
		const FRenderResourceGeneration& Generation) -> std::vector<std::pair<FMaterialShaderQuery, FMaterialShaders>>
	{
		CheckRenderingThread();
		std::vector<std::pair<FMaterialShaderQuery, FMaterialShaders>> Result;
		const auto Found = RuntimeShaderMaps.find(Program);
		if (Program && Found == RuntimeShaderMaps.end()) return Result;
		for (const auto& Entry : Program ? Found->second : FixedMeshShaders)
		{
			const auto& Slot = Entry->Slot;
			if (const auto* Ready = Slot.GetPayload(); Ready && Slot.GetPayloadGeneration().Shader == Generation.Shader)
				Result.emplace_back(Entry->Query, *Ready);
		}
		return Result;
	}

	auto FMaterialShaderMap::RequestShaders(const std::shared_ptr<const FMaterialShaderMap>& Program,
		const FMaterialShaderQuery& Query, const FRenderResourceGeneration& Generation, FMaterialShaders& Out) -> FShaderMapQueryResult
	{
		check(IsInRenderingThread());
		const auto& Types = Query.Types;
		if (RuntimeShaderMaps.size() >= NextShaderSweep)
		{
			std::erase_if(RuntimeShaderMaps, [](const auto& Pair) { return Pair.first.expired(); });
			NextShaderSweep = RuntimeShaderMaps.size() * 2 + 64;
		}
		auto& Entries = Program ? RuntimeShaderMaps[Program] : FixedMeshShaders;
		const auto Found = std::ranges::find_if(Entries, [&](const auto& Entry) {
			return Entry->Query == Query;
		});
		auto& Entry = Found == Entries.end()
			? Entries.emplace_back(std::make_unique<FRuntimeShaderEntry>(Query)) : *Found;
		auto& Slot = Entry->Slot;
		using FResult = TRenderResourceCreateResult<FMaterialShaders>;
		const auto* Shaders = Slot.Resolve(Generation, [&]() -> FResult {
			FMaterialShaders Candidate;
			const auto Result = FMeshMaterialShaderMap::TryCompile(Program, Query, {}, Candidate);
			if (Result.Status == ERenderResourceAvailability::Pending) return FResult::Pending();
			if (Result.Status == ERenderResourceAvailability::Canceled) return FResult::Canceled();
			if (!Result)
			{
				using EDependency = ERenderResourceGenerationDependency;
				auto Retry = EDependency::Shader | EDependency::Manual;
				if (Result.FailureCategory == ERenderResourceCreateErrorCategory::RHIResource)
					Retry = Retry | EDependency::Device;
				std::string Identity;
				for (const auto* Type : Types.ShaderType)
				{
					if (!Type) continue;
					if (!Identity.empty()) Identity += " / ";
					Identity += std::format("{}[{}]", Type->GetName(), Types.GetPermutationId(Type->GetFrequency()));
				}
				return FResult::Failure({.Category = Result.FailureCategory,
					.Reason = ERenderResourceCreateErrorReason::ShaderFailure, .Context = "MaterialShaderMap",
					.Identity = std::move(Identity),
					.Cause = Result.Error, .RetryDependencies = Retry});
			}
			return FResult::Success(std::move(Candidate));
		}, [](const FRenderResourceCreateDiagnostic& Diagnostic) {
			if (Diagnostic.Kind == ERenderResourceCreateDiagnosticKind::Failure && Diagnostic.Error)
				DURIN_ERROR("{}", FormatRenderResourceCreateError(*Diagnostic.Error));
		});
		if (!Shaders)
		{
			if (const auto* Error = Slot.GetFailure()) return {Error->Category, Error->Cause};
			return {Slot.GetAvailability()};
		}
		Out = *Shaders;
		return {};
	}

	auto FMeshMaterialShaderMap::TryCompile(const std::shared_ptr<const FMaterialShaderMap>& Program,
		const FMaterialShaderQuery& Query, const FShaderCompileOptions& Options, FMaterialShaders& OutShaders) -> FShaderMapQueryResult
	{
		const auto& Types = Query.Types;
		const auto* Factory = Query.VertexFactoryType;
		if (!Program && !Factory)
			return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Standalone material stages require an accepted program."};
		for (const auto* Type : Types.ShaderType)
		{
			if (Type && (!IsMaterialShaderType(Type) || (!Factory && IsMeshMaterialShaderType(Type))))
				return {ERenderResourceCreateErrorCategory::InvalidConfiguration, "Invalid material stage or missing vertex factory."};
		}

		FMaterialShaders Selected;
		auto Result = Compile({
			.Identity = Query.Identity,
			.Target = Program ? Program->Target : Options.Target,
			.VertexFactoryType = Factory,
			.MeshPassKey = Query.MeshPassKey,
			.ShaderTypes = Types,
			.CompileOptions = Options,
			.FixedShaderRuntimeRequest = Query.FixedVertexRuntimeRequest,
			.FixedFragmentRuntimeRequest = Query.FixedFragmentRuntimeRequest,
			.AcceptedMap = Program,
			.bUseFixedVertexStage = !Query.FixedVertexRuntimeRequest.empty()}, Selected.Owner, false);
		if (!Result) return Result;
		OutShaders = std::move(Selected);
		return {};
	}

	auto FMeshMaterialShaderMap::TryCompileSync(FMeshMaterialShaderMapCompileInput Input, FMeshMaterialShaderMap& OutMap) -> FShaderCompletion
	{
		if (IsInRenderingThread())
			return FShaderCompletion::Failure("Synchronous shader compilation is forbidden on the rendering thread.");
		auto Result = Compile(std::move(Input), OutMap, true);
		if (Result.Status == ERenderResourceAvailability::Canceled) return FShaderCompletion::Canceled();
		return Result ? FShaderCompletion{} : FShaderCompletion::Failure(std::move(Result.Error));
	}

	auto FMeshMaterialShaderMap::GetIdentity() const
		-> const FMeshMaterialShaderMapIdentity&
	{
		check(Payload);
		return Payload->Identity;
	}

	auto FMeshMaterialShaderMap::GetCompatibilityHash() const -> FXxHash128
	{
		return Payload ? Payload->CompatibilityHash : FXxHash128{};
	}

	auto FMeshMaterialShaderMap::GetCompatibilityText() const -> std::string_view
	{
		return Payload ? std::string_view(Payload->CompatibilityText)
			: std::string_view{};
	}

	auto FMeshMaterialShaderMap::GetPipelineLayout() const
		-> const FPipelineLayoutDesc&
	{
		check(Payload);
		return Payload->ShaderMap.GetMergedPipelineLayout();
	}

	auto FMeshMaterialShaderMap::GetShader(EShaderFrequency Frequency) const -> FShader*
	{
		const auto Index = static_cast<size_t>(Frequency);
		return Payload && Index < Payload->Shaders.size() ? Payload->Shaders[Index] : nullptr;
	}

	auto FMeshMaterialShaderMap::GetRHIShader(EShaderFrequency Frequency) const -> FRHIShader*
	{
		const auto Index = static_cast<size_t>(Frequency);
		return Payload && Index < Payload->RHIShaders.size() ? Payload->RHIShaders[Index] : nullptr;
	}

	auto FMaterialShaders::MatchesShaderTypes(const FMaterialShaderTypes& Types) const -> bool
	{
		if (!Owner) return false;
		const auto& Payload = *Owner.Payload;
		for (size_t Index = 0; Index < Payload.Shaders.size(); ++Index)
		{
			const auto Frequency = static_cast<EShaderFrequency>(Index);
			const auto* Shader = Payload.Shaders[Index];
			if ((Shader ? Shader->GetType() : nullptr) != Types.GetShaderType(Frequency)
				|| Payload.PermutationIds[Index] != Types.GetPermutationId(Frequency)) return false;
		}
		return true;
	}

	auto FMaterialShaders::UsesMaterialView() const -> bool
	{
		return Owner && Owner.Payload->bUsesMaterialView;
	}
}
