#include "Materials/MaterialShaderMap.h"
#include "ShaderCore.h"
#include "CoreGlobals.h"
#include "Materials/MaterialTranslatedProgram.h"
#include "Shader/MaterialShader.h"

namespace Durin
{
	auto FMaterialShaderParameters::Validate(const FShaderParameterMap& Map, std::span<const FShaderParameterBinding> Fields,
			EShaderTypeCategory Category) const
		-> FShaderOperationResult
	{
		if (Bindings.size() != Map.GetParameterAllocations().size())
			return std::unexpected("Incomplete material parameter map");
		std::set<std::string_view> Names;
		for (const auto& Binding : Bindings)
		{
			const auto* Slot = Map.FindParameterAllocation(Binding.Name);
			if (!Slot || !Names.insert(Binding.Name).second || Slot->SetIndex != Binding.SetIndex
				|| Slot->BaseIndex != Binding.BindingIndex || Slot->Size != Binding.ArraySize || Slot->Type != Binding.Type)
				return std::unexpected(std::format("Invalid material allocation '{}'", Binding.Name));
			const auto Field = std::ranges::find(Fields, Binding.Name, &FShaderParameterBinding::Name);
			if (Field == Fields.end())
			{
				if (Category != EShaderTypeCategory::MeshMaterial && Binding.OwnerName == "VertexFactory")
					return std::unexpected("Vertex factory field on a non-mesh shader");
				continue;
			}
			if (Field->OwnerName != Binding.OwnerName || Field->Scope != Binding.Scope || Field->Type != Binding.RuntimeType)
				return std::unexpected(std::format("Invalid material parameter ownership for '{}'", Binding.Name));
		}
		return {};
	}

	FMaterialShaderBindingLayout::FMaterialShaderBindingLayout(std::span<const FMaterialShaderBinding> Bindings, FResolve Resolve)
	{
		std::set<std::pair<uint32, uint32>> Seen;
		std::set<std::string> Names;
		for (const auto& B : Bindings)
		{
			if (B.Name.empty() || B.OwnerName.empty() || !B.ArraySize || B.ArraySize > 1024
				|| !IsValidBindingType(B.Type) || !IsValidBindingType(B.RuntimeType)
				|| (B.Type != B.RuntimeType && !(B.Type == ERHIBindingType::UniformBuffer && B.RuntimeType == ERHIBindingType::UniformBufferDynamic))
				|| !Seen.emplace(B.SetIndex, B.BindingIndex).second || !Names.insert(B.Name).second) return;
			// Scene texture inputs are supplied by the render graph.
			if (B.OwnerName == "SceneTextures" || (B.OwnerName == "VertexFactory" && B.Scope == EShaderParameterBindingScope::Draw)) continue;
			FEntry E; static_cast<FMaterialShaderBinding&>(E) = B;
			if (B.QualifiedName.starts_with("Material.Texture.")) E.Storage = EStorage::Texture;
			else if (B.QualifiedName.starts_with("Material.Sampler.")) E.Storage = EStorage::Sampler;
			else if (B.QualifiedName.starts_with("Material.Collection.")) E.Storage = EStorage::Collection;
			if (Resolve && !Resolve(E)) return;
			Entries.push_back(std::move(E));
		}
		bValid = true;
	}

	FMaterialShader::FMaterialShader(CompiledShaderInitializerType&& Initializer, FMaterialShaderBindingLayout::FResolve Resolve,
		std::span<const FShaderParameterBinding> ElementBindings)
		: FShader(std::move(Initializer), ElementBindings)
		, PermutationId(Initializer.PermutationId)
		, MaterialBindings(static_cast<const FMaterialShaderParameters&>(*Initializer.Parameters).Bindings, Resolve)
	{
	}

	FMeshMaterialShader::FMeshMaterialShader(CompiledShaderInitializerType&& Initializer, FMaterialShaderBindingLayout::FResolve Resolve)
		: FMeshMaterialShader(std::move(Initializer), Resolve, Initializer.VertexFactoryType->CreateShaderParameters(
			Initializer.Type->GetFrequency(), Initializer.ParameterMap))
	{
	}

	FMeshMaterialShader::FMeshMaterialShader(CompiledShaderInitializerType&& Initializer, FMaterialShaderBindingLayout::FResolve Resolve,
		std::optional<FVertexFactoryShaderParameters> InParameters)
		: FMaterialShader(std::move(Initializer), Resolve, InParameters
			? std::span<const FShaderParameterBinding>(InParameters->Fields) : std::span<const FShaderParameterBinding>{})
		, Factory(Initializer.VertexFactoryType)
		, FactoryParameters(std::move(InParameters))
	{
		if (!FactoryParameters) return;
		const auto& Fields = FactoryParameters->Fields;
		const auto& Parameters = static_cast<const FMaterialShaderParameters&>(*Initializer.Parameters);
		size_t Count = 0;
		for (const auto& B : Parameters.Bindings)
		{
			if (B.OwnerName != "VertexFactory" || B.Scope != EShaderParameterBindingScope::Draw) continue;
			const auto Field = std::ranges::find(Fields, B.Name, &FShaderParameterBinding::Name);
			if (Field == Fields.end() || Field->Type != B.RuntimeType)
			{
				FactoryParameters.reset();
				return;
			}
			++Count;
		}
		if (Count != Fields.size()) FactoryParameters.reset();
	}

	auto FMeshMaterialShader::GetElementShaderBindings(
		const FVertexFactoryBinding& Binding, std::vector<FRHIShaderParameterResource>& Out) const -> bool
	{
		if (Binding.GetFactoryKey() != Factory->GetStableKey()) return false;
		const auto& Parameters = *FactoryParameters;
		return Factory->GetShaderParameterElementShaderBindings(GetType()->GetFrequency(), Parameters, Binding, Out);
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
		bool (*InMaterialPolicy)(const FMaterialShaderPermutationParameters&),
		void (*InMaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&))
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InShouldCompilePermutation, InModifyCompilationEnvironment,
			InParametersMetadata, EShaderTypeCategory::Material)
		, Policy(*this, std::move(InDescription), InMaterialPolicy, InMaterialEnvironment)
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
		bool (*InMaterialPolicy)(const FMaterialShaderPermutationParameters&),
		void (*InMaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&))
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InShouldCompilePermutation, InModifyCompilationEnvironment,
			InParametersMetadata, EShaderTypeCategory::MeshMaterial)
		, Policy(*this, std::move(InDescription), InMaterialPolicy, InMaterialEnvironment)
	{
	}

	FMaterialShaderPolicy::FMaterialShaderPolicy(const FShaderType& InType,
		std::optional<FMaterialShaderEntryDescriptor> InDescription,
		bool (*InMaterialPolicy)(const FMaterialShaderPermutationParameters&),
		void (*InMaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&))
		: Type(InType), Description(std::move(InDescription)), MaterialPolicy(InMaterialPolicy), MaterialEnvironment(InMaterialEnvironment)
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
	auto GetMaterialCompiledEntryPoints() -> std::vector<std::string_view>
	{
		std::vector<std::string_view> Result;
		for (const auto& D : GetMaterialShaderEntries())
			if (!std::ranges::contains(Result, D.Name)) Result.push_back(D.Name);
		return Result;
	}
	auto FMaterialShaderPolicy::ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& P) const -> bool
	{
		if (!Description || P.ShaderType != &Type || P.Frequency != Type.GetFrequency() || P.EntryPoint != Type.GetEntryPoint()
			|| (P.PermutationId != Description->PermutationId && !std::ranges::contains(Description->AdditionalPermutationIds, P.PermutationId)) || Description->Domain != P.Domain || (!P.bIncludeEditorPasses && Description->bEditorOnly)
			|| !(Description->BlendModes & (1u << uint8(P.Properties.BlendMode)))
			|| (P.Domain == EMaterialDomain::Surface && (!(Description->GeometryUsage & P.Properties.GeometryUsage)
				|| !(Description->PassUsage & P.Properties.PassUsage)))) return false;
		if (Description->VertexFactory && Description->VertexFactory() != P.VertexFactoryType) return false;
		return Type.ShouldCompilePermutation(P) && (!MaterialPolicy || MaterialPolicy(P))
			&& (!P.VertexFactoryType || P.VertexFactoryType->ShouldCompilePermutation(P));
	}
	auto FMaterialShaderPolicy::ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& P, FShaderCompileOptions& O) const -> void
	{
		Type.ModifyCompilationEnvironment(P, O);
		if (P.VertexFactoryType) P.VertexFactoryType->ModifyCompilationEnvironment(P, O);
		if (MaterialEnvironment) MaterialEnvironment(P, O);
	}
	template<class F>
	static auto VisitMaterialPermutations(const FMaterialStaticProperties& Properties, bool Editor, EMaterialDomain Domain,
		const FMaterialCompilerEnvironment* Environment, F Visit) -> void
	{
		std::vector<const FMaterialShaderPolicy*> Types;
		uint8 Passes = 0;
		for (const auto& [Name, Type] : MaterialPolicies())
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
			P.ShaderType = &Type->Type;
			P.VirtualShaderPath = Type->Type.GetVirtualShaderPath();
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
		if (Domain == EMaterialDomain::Surface) MeshPartitions = BuildMeshPartitions(Variants, ShaderProperties, Environment);
	}

	auto FMaterialShaderMapLayout::BuildMeshPartitions(const FMaterialShaderEntrySet& Variants,
		const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment) -> FMeshPartitions
	{
		FMeshPartitions Partitions;
		std::map<const FVertexFactoryType*, uint8> Passes;
		for (const auto& Variant : Variants)
		{
			const auto* D = FindMaterialShaderEntry(Variant.ShaderType);
			if (!D || !D->VertexFactory) continue;
			const auto* Factory = D->VertexFactory();
			if (!Factory || Factory->GetName() != Variant.VertexFactoryType) continue;
			Partitions[Variant].push_back(Factory);
			if (D->Frequency == EShaderFrequency::Vertex)
				Passes[Factory] |= D->PassUsage & Properties.PassUsage;
		}

		for (const auto& Variant : Variants)
		{
			const auto It = MaterialPolicies().find(Variant.ShaderType);
			if (It == MaterialPolicies().end()) continue;
			const auto& Policy = *It->second;
			const auto& Type = Policy.Type;
			const auto* D = Policy.GetMaterialEntryDescriptor();
			if (Type.GetCategory() != EShaderTypeCategory::MeshMaterial || Type.GetFrequency() != EShaderFrequency::Fragment
				|| !D || D->VertexFactory) continue;
			FMaterialShaderPermutationParameters P;
			P.ShaderType = &Type;
			P.VirtualShaderPath = Type.GetVirtualShaderPath();
			P.EntryPoint = Type.GetEntryPoint();
			P.Frequency = Type.GetFrequency();
			P.Target = Environment.Target;
			P.Quality = Environment.Quality;
			P.FeatureLevel = Environment.FeatureLevel;
			P.bIncludeEditorPasses = Environment.bIncludeEditorPasses;
			P.Properties = Properties;
			P.PermutationId = Variant.PermutationId;
			auto& Factories = Partitions[Variant];
			for (const auto& [Factory, Mask] : Passes)
			{
				P.VertexFactoryType = Factory;
				if ((D->PassUsage & Mask) && Policy.ShouldCompileMaterialPermutation(P))
					Factories.push_back(Factory);
			}
			std::ranges::sort(Factories, {}, &FVertexFactoryType::GetName);
		}
		return Partitions;
	}

	auto FMaterialShaderMap::FinalizeContent(const FMaterialShaderMapLayout* Layout) -> FShaderOperationResult
	{
		// A copied candidate must not publish the source map's content on failure.
		ShaderContent.reset();
		const auto& Entries = CompilationOutput.Entries;
		if (Entries.size() != CompiledShaders.size())
			return std::unexpected("Material shader entry and code counts differ.");
		FMaterialShaderMapLayout::FMeshPartitions Reconstructed;
		if (!Layout)
		{
			FMaterialShaderEntrySet Variants;
			for (const auto& Entry : Entries) Variants.push_back(Entry.GetVariant());
			FMaterialCompilerEnvironment Environment;
			Environment.Target = Target;
			Environment.Quality = CompilationOutput.Quality;
			Environment.FeatureLevel = CompilationOutput.FeatureLevel;
			Environment.bIncludeEditorPasses = CompilationOutput.bIncludeEditorPasses;
			Reconstructed = FMaterialShaderMapLayout::BuildMeshPartitions(Variants, CompilationOutput.StaticProperties, Environment);
		}
		const auto& Partitions = Layout ? Layout->MeshPartitions : Reconstructed;
		const auto& Types = MaterialPolicies();
		std::vector<FMaterialShaderParameters> Parameters;
		Parameters.reserve(Entries.size());
		std::vector<FShaderMapEntry> Keys;
		FShaderCompilerOutput Output{.Status = EShaderBuildStatus::Ok};
		Keys.reserve(Entries.size());
		Output.CompiledShaders.reserve(Entries.size());
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = Entries[Index];
			const auto& Code = CompiledShaders[Index];
			const auto Type = Types.find(Entry.Shader.ShaderType);
			if (Type == Types.end() || !Entry.MatchesVariant(Code.Variant) || Entry.Shader.Target != Target
				|| Entry.Shader.Frequency != Code.Frequency || Entry.Shader.EntryPoint != Code.SourceEntryPoint)
				return std::unexpected(std::format("Invalid material shader entry '{}'.", Entry.Shader.ShaderType));
			const auto* Descriptor = Type->second->GetMaterialEntryDescriptor();
			if (bool(Entry.Mesh) != bool(Descriptor && Descriptor->VertexFactory))
				return std::unexpected(std::format("Unexpected factory qualification for '{}'.", Entry.Shader.ShaderType));
			const auto& Registered = Type->second->Type;
			const auto* Params = &Parameters.emplace_back(Entry.Bindings);
			const auto Add = [&](const FVertexFactoryType* Factory) {
				Keys.push_back({{&Registered, Entry.Shader.PermutationId, Factory}, static_cast<uint32>(Index), Params});
			};
			if (Registered.GetCategory() == EShaderTypeCategory::MeshMaterial)
			{
				const auto It = Partitions.find(Code.Variant);
				if (It == Partitions.end() || It->second.empty())
					return std::unexpected(std::format("No eligible vertex factory for '{}'.", Registered.GetName()));
				for (const auto* Factory : It->second) Add(Factory);
			}
			else Add(nullptr);
			Output.CompiledShaders.push_back(Code);
		}
		auto Content = std::make_shared<FShaderMapBase>();
		FShaderCompileOptions Options(Target);
		if (auto Result = Content->InitializeContent(Keys, Output, Options, true); !Result) return Result;
		bModifiesMeshPosition = std::ranges::any_of(Entries, [](const auto& Entry) { return Entry.Requirements.bUsesWPO; });
		ShaderContent = std::move(Content);
		return {};
	}

	static auto ValidatedShaderIndex(const FMaterialShaderMap& Map, const FShaderType& Type, const FShader* Shader)
		-> std::optional<size_t>
	{
		if (!Shader) return {};
		const size_t Index = Shader->GetResourceIndex();
		if (Index >= Map.CompilationOutput.Entries.size() || Index >= Map.CompiledShaders.size()) return {};
		const auto& Entry = Map.CompilationOutput.Entries[Index];
		if (!Entry.MatchesVariant(Map.CompiledShaders[Index].Variant) || Map.CompiledShaders[Index].Frequency != Type.GetFrequency()
			|| Map.CompiledShaders[Index].SourceEntryPoint != Type.GetEntryPoint()) return {};
		return Index;
	}

	auto FMaterialShaderMap::FindShaderIndex(const FShaderType& Type, const FVertexFactoryType* Factory,
		uint32 PermutationId) const -> std::optional<size_t>
	{
		if (!ShaderContent) return {};
		const auto* Domain = ShaderContent->GetContent(Factory);
		const auto* Shader = Domain ? Domain->GetShader(&Type, PermutationId) : nullptr;
		return ValidatedShaderIndex(*this, Type, Shader);
	}

	auto FMaterialShaderMap::TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
		FMaterialShaders& Out) const -> FShaderOperationResult
	{
		Out = {};
		const auto* Domain = ShaderContent ? ShaderContent->GetContent(Factory) : nullptr;
		if (!Domain) return std::unexpected("Material shader map has no content for the requested vertex factory.");
		FMaterialShaders Selection;
		bool Selected = false;
		for (const auto* Type : Types.ShaderType)
		{
			if (!Type) continue;
			if (Type->GetCategory() != (Factory ? EShaderTypeCategory::MeshMaterial : EShaderTypeCategory::Material))
				return std::unexpected("Invalid material stage or missing vertex factory.");
			const auto Frequency = Type->GetFrequency();
			const auto Permutation = Types.GetPermutationId(Frequency);
			const auto Index = static_cast<size_t>(Frequency);
			auto* Shader = Domain->GetShader(Type, Permutation);
			const auto Slot = ValidatedShaderIndex(*this, *Type, Shader);
			if (!Slot) return std::unexpected(std::format("Accepted material program has no compatible stage for type '{}' permutation {}.",
				Type->GetName(), Permutation));
			const auto& Entry = CompilationOutput.Entries[*Slot];
			Selection.bUsesMaterialView |= Entry.Requirements.Context.bMaterialView;
			Selection.Shaders[Index] = static_cast<FMaterialShader*>(Shader);
			Selected = true;
		}
		if (!Selected) return std::unexpected("Material shader map requires at least one shader type.");
		Selection.Owner = ShaderContent;
		Out = std::move(Selection);
		return {};
	}

	auto FMaterialShaderMap::OwnsShaders(const FMaterialShaders& Shaders) const -> bool
	{
		return ShaderContent && ShaderContent == Shaders.Owner;
	}

	auto FMaterialShaders::GetShader(EShaderFrequency Frequency) const -> FMaterialShader*
	{
		const auto Index = static_cast<size_t>(Frequency);
		return Owner && Index < Shaders.size() ? Shaders[Index] : nullptr;
	}

	auto FMaterialShaders::MatchesShaderTypes(const FMaterialShaderTypes& Types) const -> bool
	{
		if (!Owner) return false;
		for (size_t Index = 0; Index < Shaders.size(); ++Index)
		{
			const auto Frequency = static_cast<EShaderFrequency>(Index);
			const auto* Shader = Shaders[Index];
			if ((Shader ? Shader->GetType() : nullptr) != Types.GetShaderType(Frequency)
				|| (Shader && Shader->GetPermutationId() != Types.GetPermutationId(Frequency))) return false;
		}
		return true;
	}

	auto FMaterialShaders::UsesMaterialView() const -> bool
	{
		return Owner && bUsesMaterialView;
	}
}
