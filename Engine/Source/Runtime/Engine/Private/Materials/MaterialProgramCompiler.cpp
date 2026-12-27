#include "MaterialInputFingerprint.h"
#include "MaterialIRBuilder.h"
#include "Shader/ShaderData.h"
#include "Shader/MaterialShader.h"
#include "VertexFactory.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialBindingSchema.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialBuildVersion.h"
#include "Hash/XxHash.h"
#include "Hash/CanonicalHash.h"
#include "Misc/StringHelper.h"
#include "Serialization/BinaryFormat.h"
#include <glm/detail/setup.hpp>

#include "Materials/MaterialRenderTypes.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/IShaderBuildModule.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#if DURIN_WITH_EDITOR
#include "TargetPlatform.h"
#endif

namespace Durin
{
	auto GetMaterialBuildVersion() -> uint64
	{
		static const uint64 Version = [] {
			FBinaryWriter Writer;
			Writer.WriteString("Durin.Engine.MaterialProgram");
			Writer.WriteU32(MaterialBuildPrivate::NormalizationAlgorithmRevision);
			Writer.WriteU32(MaterialBuildPrivate::GeneratorAlgorithmRevision);
			Writer.WriteU32(GLM_VERSION_MAJOR);
			Writer.WriteU32(GLM_VERSION_MINOR);
			Writer.WriteU32(GLM_VERSION_PATCH);
			const uint64 Hash = FXxHash64::HashBuffer(Writer.TakeBytes()).HashValue;
			return Hash ? Hash : uint64{1};
		}();
		return Version;
	}

	auto GetMaterialCompileAdapterVersion() -> uint32
	{
		return MaterialBuildPrivate::CompileAdapterVersion;
	}

	namespace
	{
		template <typename TValue, bool = std::is_enum_v<TValue>>
		struct TCanonicalIntegerType
		{
			using Type = TValue;
		};

		template <typename TValue>
		struct TCanonicalIntegerType<TValue, true>
		{
			using Type = std::underlying_type_t<TValue>;
		};

		template <typename TValue>
		auto AppendLittleEndian(FByteBuffer& Bytes, TValue Value)
			-> void
			requires std::is_integral_v<TValue> || std::is_enum_v<TValue>
		{
			using TRaw = typename TCanonicalIntegerType<TValue>::Type;
			using TUnsigned = std::make_unsigned_t<TRaw>;
			static_assert(sizeof(TUnsigned) <= sizeof(uint64));
			uint64 Raw = static_cast<TUnsigned>(Value);
			for (size_t Index = 0; Index < sizeof(TUnsigned); ++Index)
			{
				Bytes.push_back(static_cast<std::byte>(Raw & 0xffu));
				Raw >>= 8u;
			}
		}

		auto AppendString(
			FByteBuffer& Bytes,
			std::string_view Value) -> void
		{
			AppendLittleEndian(Bytes, static_cast<uint64>(Value.size()));
			Bytes.insert(Bytes.end(),
				reinterpret_cast<const std::byte*>(Value.data()),
				reinterpret_cast<const std::byte*>(Value.data() + Value.size()));
		}

		auto AppendGuid(FByteBuffer& Bytes, const FGuid& Guid) -> void
		{
			AppendLittleEndian(Bytes, Guid.A);
			AppendLittleEndian(Bytes, Guid.B);
			AppendLittleEndian(Bytes, Guid.C);
			AppendLittleEndian(Bytes, Guid.D);
		}

		auto CanonicalFloatBits(float Value) -> uint32
		{
			return Value == 0.0f ? 0u : std::bit_cast<uint32>(Value);
		}
	}

	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions
	{
		FShaderCompileOptions Options(Target);
		Options.Macros.emplace_back("DURIN_BLENDABLE_OUTPUT_ALPHA", Properties.bBlendableOutputAlpha ? "1" : "0");
		Options.Macros.emplace_back("DURIN_MATERIAL_TWO_SIDED", Properties.bTwoSided ? "1" : "0");
		Options.Macros.emplace_back("DURIN_MATERIAL_BLEND_MODE", std::to_string(static_cast<uint8>(Properties.BlendMode)));
		Options.Macros.emplace_back("DURIN_MATERIAL_SHADING_MODEL", std::to_string(static_cast<uint8>(Properties.ShadingModel)));
		Options.Macros.emplace_back("DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS", std::to_string(std::bit_cast<uint32>(Properties.OpacityMaskThreshold)));
		const auto Refraction = CanonicalizeMaterialShaderProperties(Properties);
		Options.Macros.emplace_back("DURIN_MATERIAL_REFRACTION_METHOD", std::to_string(uint8(Refraction.RefractionMethod)));
		Options.Macros.emplace_back("DURIN_MATERIAL_REFRACTION_DEPTH_BIAS_BITS", std::to_string(std::bit_cast<uint32>(Refraction.RefractionDepthBias)));
		return Options;
	}

	static auto GetMaterialShaderSourceRoots(const FMaterialShaderEntryDescriptor* Entry = nullptr) -> std::vector<std::string>
	{
		std::set<std::string> ExtraRoots;
		const auto AddEntry = [&](const FMaterialShaderEntryDescriptor& D) {
			if (!D.PassSource.empty()) ExtraRoots.insert("/Engine/" + std::string(D.PassSource));
			if (!D.VertexFactory) return;
			const auto& VF = D.VertexFactory->GetShaderDescription();
			for (const auto ModuleName : VF.ShaderModules) {
				std::string Module(ModuleName); std::ranges::replace(Module, '.', '/');
				ExtraRoots.insert("/Engine/" + Module);
			}
			std::string Include(VF.MaterialEntryInclude);
			if (Include.ends_with(".slang")) Include.resize(Include.size() - 6);
			ExtraRoots.insert("/Engine/" + Include);
		};
		if (Entry) AddEntry(*Entry);
		else for (const auto& D : GetMaterialShaderEntries()) AddEntry(D);
		return {ExtraRoots.begin(), ExtraRoots.end()};
	}

	static auto ValidateMaterialCompilerEnvironment(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment) -> std::string;

	// Only permutation inputs belong here. File hashes are specific to a compilation.
	using FLayoutKey = std::tuple<FMaterialStaticProperties, FShaderTargetIdentity, ERHIFeatureLevel,
		EMaterialQualityLevel, EMaterialDomain, bool>;
	static std::mutex LayoutMutex;
	static std::vector<std::pair<FLayoutKey, FMaterialShaderMapLayoutPtr>> Layouts;

	auto ClearMaterialShaderMapLayouts() -> void
	{
		std::lock_guard Lock(LayoutMutex);
		Layouts.clear();
	}

	auto AcquireMaterialShaderMapLayout(const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment,
		EMaterialDomain Domain) -> FMaterialShaderMapLayoutPtr
	{
		const auto Canonical = CanonicalizeMaterialShaderProperties(Properties);
		const FLayoutKey Key{Canonical, Environment.Target, Environment.FeatureLevel, Environment.Quality, Domain, Environment.bIncludeEditorPasses};
		std::lock_guard Lock(LayoutMutex);
		for (const auto& [Existing, Layout] : Layouts)
			if (Existing == Key) return Layout;
		auto Layout = std::make_shared<FMaterialShaderMapLayout>(Canonical, Environment, Domain);
		// Animated mask thresholds and refraction bias can produce arbitrarily many keys.
		if (Layouts.size() == 256) Layouts.erase(Layouts.begin());
		Layouts.emplace_back(Key, Layout);
		return Layout;
	}

	// Detached inputs can supply the registry inventory plus explicit dependencies.
	auto FMaterialShaderMapLayout::SelectDependencies(FMaterialCompilerEnvironment& Environment) const -> void
	{
		const auto Inventory = GetMaterialShaderSourceRoots();
		std::erase_if(Environment.Dependencies, [&](const auto& Root) {
			return !SourceRoots.contains(Root.VirtualPath) && std::ranges::binary_search(Inventory, Root.VirtualPath);
		});
		std::ranges::sort(Environment.Dependencies, {}, &FMaterialCompilerDependency::VirtualPath);
	}

	auto StartMaterialCompilerEnvironmentWarmup() -> void
	{
		if (auto* ShaderBuild = IShaderBuildModule::Get())
			ShaderBuild->StartSourceTreeWarmup(MaterialEnvironmentPath,
				MakeMaterialShaderMacroOptions(GetRuntimeShaderTarget(), {.OpacityMaskThreshold = 0.5f}));
	}

	static auto BuildCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment, std::optional<FShaderTargetIdentity> Target,
		const FMaterialStaticProperties* Properties, EMaterialDomain Domain, const FMaterialCompilationConfiguration* Configuration,
		bool IncludeEditor, FMaterialShaderMapLayoutPtr* Selection = nullptr, const DMaterialInterface* Material = nullptr) -> std::expected<void, std::string>
	{
		auto* ShaderBuild = IShaderBuildModule::Get();
		if (!ShaderBuild) return std::unexpected("ShaderBuild module is unavailable.");
		const auto SelectedTarget = Target ? *Target : GetRuntimeShaderTarget();
#if DURIN_WITH_EDITOR
		const auto Platform = ToCookTargetPlatform(SelectedTarget.Platform);
		const auto Resolved = Platform ? ResolveTargetPlatform(*Platform)
			: nullptr;
		if (!Resolved || (Resolved->GetShaderTarget() != SelectedTarget && Resolved->GetCookedShaderTarget() != SelectedTarget)) return std::unexpected("Material shader target is unsupported.");
#endif
		if (GetMaterialTargetLabel(SelectedTarget).empty()) return std::unexpected("Unsupported material target profile.");
		auto Options = MakeMaterialShaderCompileOptions(SelectedTarget, {.OpacityMaskThreshold = 0.5f});
		auto BaseTree = ShaderBuild->BuildSourceTree(MaterialEnvironmentPath, Options);
		if (!BaseTree) return std::unexpected(std::move(BaseTree.error()));

		FMaterialCompilerEnvironment Environment;
		Environment.Target = SelectedTarget;
		if (const auto* Capabilities = !Target && GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr)
		{
			Environment.FeatureLevel = Capabilities->FeatureLevel;
			auto& Limits = Environment.ResourceLimits;
			Limits.SampledImages = std::min(Limits.SampledImages, Capabilities->MaxFragmentSampledImages);
			Limits.Samplers = std::min(Limits.Samplers, Capabilities->MaxFragmentSamplers);
			Limits.UniformBuffers = std::min(Limits.UniformBuffers, Capabilities->MaxFragmentUniformBuffers);
			Limits.StageResources = std::min(Limits.StageResources, Capabilities->MaxFragmentResources);
			Limits.UniformBufferBytes = std::min(Limits.UniformBufferBytes, Capabilities->MaxUniformBufferRange);
		}
		const uint64 ShaderBuildVersion = ShaderBuild->GetBuildVersion();
		if (!ShaderBuildVersion)
			return std::unexpected("Shader build identity is unavailable.");
		const auto Adapter = ShaderBuild->GetCompileAdapterVersion();
		Environment.CompilerIdentity = std::format("ShaderBuild:{:016x};adapter={}:{}:{}",
			ShaderBuildVersion, Adapter.FunctionVersion, Adapter.ConstantsSchema, Adapter.OutputSchema);
		const auto Producer = ShaderBuild->GetTargetProducerIdentity(SelectedTarget);
		if (!Producer) return std::unexpected(Producer.error());
		Environment.CompilerIdentity += ";producer=" + *Producer;
		if (Configuration)
		{
			Environment.Quality = Configuration->Quality;
			Environment.FeatureLevel = Configuration->FeatureLevel;
		}
		Environment.bIncludeEditorPasses = IncludeEditor;
		const auto& Base = **BaseTree;
		Environment.Dependencies.push_back({Base.Fingerprint.VirtualPath, Base.Fingerprint.ContentHash});
		if (Selection) *Selection = AcquireMaterialShaderMapLayout(*Properties, Environment, Domain);
		std::set<std::string> Inventory;
		if (!Selection)
		{
			const auto Roots = GetMaterialShaderSourceRoots();
			Inventory.insert(Roots.begin(), Roots.end());
		}
		for (const auto& Root : Selection ? (*Selection)->SourceRoots : Inventory) {
			if (std::ranges::binary_search(Base.DependencyPaths, Root)) continue;
			FShaderSourceDependencyFingerprint Extra;
			if (auto R = ShaderBuild->BuildSourceTreeFingerprint(Root, Options, Extra); !R) return std::unexpected(R.error());
			Environment.Dependencies.push_back({Extra.VirtualPath, Extra.ContentHash});
		}
		// File-backed functions contribute to both the authored key and the Cook recipe.
		if (Material)
			if (auto Result = ResolveMaterialExpressionDependencies(*Material, Environment); !Result) return Result;
		std::ranges::sort(Environment.Dependencies, {}, &FMaterialCompilerDependency::VirtualPath);
		OutEnvironment = std::move(Environment);
		return {};
	}

	auto BuildDefaultMaterialCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment,
		std::optional<FShaderTargetIdentity> Target) -> std::expected<void, std::string>
	{
		// Detached callers can reuse this inventory across materials and configurations.
		return BuildCompilerEnvironment(OutEnvironment, Target, nullptr, EMaterialDomain::Surface, {}, true);
	}

	auto BuildMaterialShaderMapId(FMaterialCompilerEnvironment& OutEnvironment, const DMaterialInterface& Material,
		const FMaterialCompilationConfiguration& Configuration, FMaterialShaderMapLayoutPtr& Selection, std::optional<FShaderTargetIdentity> CookTarget,
		FXxHash128* GraphKey) -> std::expected<FMaterialShaderMapId, std::string>
	{
		FResolvedMaterialProperties Resolved;
		if (auto Result = ResolveMaterialProperties(Material, Resolved); !Result) return std::unexpected(Result.error());
		const auto* Root = Cast<DMaterial>(Resolved.Root.ResolveObjectPtr());
		if (!Root) return std::unexpected("Material compiler root is unavailable.");
		if (auto Result = BuildCompilerEnvironment(OutEnvironment, CookTarget, &Resolved.Properties, Root->GetDomain(),
			&Configuration, !CookTarget, &Selection, &Material); !Result) return std::unexpected(Result.error());
		const auto Id = BuildAuthoredShaderMapId(OutEnvironment, *Selection, GraphKey);
		if (!Id.IsValid()) return std::unexpected("Material compilation requires a valid shader map ID.");
		return Id;
	}

	auto ValidateMaterialCompileRequest(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment) -> std::string
	{
		if (auto Error = ValidateMaterialCompilerEnvironment(Input, Environment); !Error.empty()) return Error;
		if (Environment.BuilderVersion != GetMaterialBuildVersion() || Environment.AdapterVersion != GetMaterialCompileAdapterVersion())
			return "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.";
		return {};
	}

	static auto ValidateMaterialCompilerEnvironment(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment) -> std::string
	{
		const auto StaticPropertiesError = ValidateMaterialStaticProperties(
			Input.StaticProperties);
		if (!StaticPropertiesError)
		{
			return StaticPropertiesError.error();
		}
		if (Environment.CompilerIdentity.empty()
			|| Environment.BuilderVersion == 0
			|| Environment.AdapterVersion == 0
			|| GetMaterialTargetLabel(Environment.Target).empty()
			|| Environment.CompilerIdentity.size()
				> MaterialProgramMaxStringBytes
			|| Environment.PassContractVersion == 0
			|| Environment.Dependencies.size() > 64)
		{
			return "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.";
		}
		if (!IsSupportedMaterialQualityLevel(Environment.Quality)
			|| !IsSupportedMaterialFeatureLevel(Environment.FeatureLevel)
			|| Environment.StaticBools.size() > MaterialMaxStaticBoolDeclarations
			|| !std::ranges::is_sorted(Environment.StaticBools, {},
				&FMaterialStaticBoolValue::DeclarationId))
		{
			return "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.";
		}
		for (size_t Index = 0; Index < Environment.StaticBools.size(); ++Index)
			if (!Environment.StaticBools[Index].DeclarationId.IsValid()
				|| (Index && Environment.StaticBools[Index - 1].DeclarationId
					== Environment.StaticBools[Index].DeclarationId))
			{
				return "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.";
			}
		for (size_t Index = 0;
			Index < Environment.Dependencies.size(); ++Index)
		{
			const auto& Dependency = Environment.Dependencies[Index];
			if (Dependency.VirtualPath.empty()
				|| Dependency.VirtualPath.size() > MaterialProgramMaxStringBytes
				|| !Dependency.VirtualPath.starts_with('/')
				|| Dependency.VirtualPath.find('\\') != std::string::npos
				|| Dependency.VirtualPath.find(':') != std::string::npos
				|| Dependency.VirtualPath.find("//") != std::string::npos
				|| Dependency.VirtualPath.find("/../") != std::string::npos
				|| Dependency.VirtualPath.ends_with("/..")
				|| Dependency.VirtualPath.find("/./") != std::string::npos
				|| Dependency.VirtualPath.ends_with("/.")
				|| Dependency.ContentHash.IsZero())
			{
				return "Material compiler dependency manifest contains an invalid entry.";
			}
			for (size_t Other = 0; Other < Index; ++Other)
				if (Environment.Dependencies[Other].VirtualPath
					== Dependency.VirtualPath)
				{
					return "Material compiler dependency manifest contains a duplicate virtual path.";
				}
		}

		return {};
	}

	namespace MIR { static auto NormalizeSelectedGraph(const FGraphSnapshot& Input, const FMaterialGraphRoots& Roots) -> FNormalizationResult; }

	auto MIR::NormalizeSelectedGraph(const FGraphSnapshot& Input, const FMaterialGraphRoots& Roots) -> FNormalizationResult
	{
		FNormalizationResult Result;
		auto Validation = MIR::Validate(Input.IR, Input.Parameters);
		if (!Validation) { Result.Diagnostics = std::move(Validation.Diagnostics); return Result; }
		const auto& Nodes = Input.IR.GetValues();
		const auto Count = Nodes.size();
		constexpr uint32 InvalidIndex = 0xffffffffu;
		std::vector<uint32> Indices(Count, InvalidIndex);
		MIR::FModule IR;
		IR.Domain = Input.IR.Domain;
		FModuleBuilder::Attributes(IR) = Input.IR.GetAttributeRoots();
		for (const auto& Family : Roots.RequiredCustomOutputs)
			for (const auto& Slot : Family.Outputs)
			{
				const auto& Sources = Input.IR.GetCustomOutputRoots();
				const auto Source = std::ranges::find(Sources, Slot.Id, &MIR::FModule::FAttributeRoot::AttributeID);
				if (Source != Sources.end()) FModuleBuilder::CustomOutputs(IR).push_back(*Source);
				else FModuleBuilder::CustomOutputs(IR).push_back({.AttributeID = Slot.Id, .Type = Slot.Semantics.Type,
					.LegalStages = Slot.Semantics.Stages, .Literal = Slot.DefaultValue});
			}
		std::unordered_multimap<uint64, uint32> PureValues;
		std::function<uint32(uint32)> Emit = [&](uint32 Index) -> uint32 {
			if (Indices[Index] != InvalidIndex) return Indices[Index];
			const auto& Original = Nodes[Index];
			std::array<uint32, MaterialProgramMaxNodeInputCount> Remapped;
			std::ranges::transform(Original.GetUses(), Remapped.begin(), Emit);
			const auto Uses = std::span(Remapped).first(Original.GetUses().size());
			auto Pending = MIR::MakeValue(Original.GetOperation(), Original.ResultType, Uses, Original.LegalStages);
			const auto& Node = *Pending;
			const auto NewIndex = static_cast<uint32>(IR.GetValues().size());
			if (MIR::MatchesAny(Node.GetOperation(), MIR::FConstant{}, MIR::EParameter::Parameter, MIR::FSwizzle{})
				|| (Node.As<MIR::FShaderFunctionCall>() != nullptr)
				|| (Node.As<MIR::FOperator>() != nullptr)
				|| (Node.As<MIR::EComposite>() != nullptr))
			{
				const auto Key = MaterialBuildPrivate::HashMaterialNode(Node);
				const auto [Begin, End] = PureValues.equal_range(Key);
				for (auto It = Begin; It != End; ++It)
					if (IR.GetValues()[It->second] == Node) return Indices[Index] = It->second;
				PureValues.emplace(Key, NewIndex);
			}
			FModuleBuilder::Append(IR, std::move(Pending));
			Indices[Index] = NewIndex;
			return NewIndex;
		};
		for (auto& Root : FModuleBuilder::Attributes(IR))
			if (const auto* Definition = FMaterialAttributeDefinitionMap::Find(Root.AttributeID);
				Definition && !Roots.Attributes.contains(Root.AttributeID))
			{
				Root.bExpression = false;
				Root.Literal = Definition->DefaultValue;
			}

		for (auto* RootGroup : {&FModuleBuilder::Attributes(IR), &FModuleBuilder::CustomOutputs(IR)})
		{
			std::ranges::sort(*RootGroup, {}, &MIR::FModule::FAttributeRoot::AttributeID);
			for (auto& Root : *RootGroup)
			{
				if (Root.bExpression) { Root.ExpressionIndex = Emit(Root.ExpressionIndex); Root.Literal = {}; }
				else
				{
					Root.ExpressionIndex = 0;
					const std::array Components{&Root.Literal.X, &Root.Literal.Y, &Root.Literal.Z, &Root.Literal.W};
					for (uint32 Index = static_cast<uint32>(Root.Type) + 1; Index < 4; ++Index) *Components[Index] = 0.f;
				}
			}
		}

		if (const auto Domain = ValidateMaterialEvaluationDomain(IR); !Domain)
		{
			Result.Diagnostics.push_back({.Message = Domain.error()});
			return Result;
		}
		Result.IR = std::move(IR);
		Result.bSucceeded = true;
		return Result;
	}

	auto MIR::Normalize(const FCompilerInput& Input) -> FNormalizationResult
	{
		if (const auto Valid = ValidateMaterialConfiguration(Input.IR.Domain, Input.StaticProperties); !Valid)
			return {.Diagnostics = {{.Message = Valid.error()}}};
		const auto Selection = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
		return NormalizeSelectedGraph(Input, Selection->GraphRoots);
	}

	auto PrepareMaterialProgram(const MIR::FCompilerInput& Input) -> FMaterialProgramPreparationResult
	{
		if (auto Error = ValidateMaterialCompilerEnvironment(Input, Input.Environment); !Error.empty())
			return {.Diagnostics = {{.Message = std::move(Error)}}};
		const auto Layout = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
		auto Environment = Input.Environment;
		Layout->SelectDependencies(Environment);
		return PrepareMaterialProgram(Input, Environment, *Layout, nullptr);
	}

	static auto NormalizeMaterialProgram(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection) -> FMaterialProgramPreparationResult
	{
		FMaterialProgramPreparationResult Result;
		if (const auto Valid = ValidateMaterialConfiguration(Input.IR.Domain, Input.StaticProperties); !Valid)
			return {.Diagnostics = {{.Message = Valid.error()}}};
		if (Input.Collections.size() > MaterialParameterCollectionMaxPerMaterial)
		{
			Result.Diagnostics.push_back({.Message = "IR parameter declaration count exceeds its bound."});
			return Result;
		}
		if (Input.Collections.size() + 5 > Environment.ResourceLimits.UniformBuffers)
		{
			Result.Diagnostics.push_back({.Message = "IR parameter declaration count exceeds its bound."});
			return Result;
		}
		std::unordered_set<FGuid> CollectionIds;
		for (const auto& Collection : Input.Collections)
			if (!Collection.CollectionId.IsValid()
				|| Collection.SchemaVersion != CurrentMaterialParameterCollectionSchemaVersion
				|| !CollectionIds.insert(Collection.CollectionId).second
				|| !ValidateCompiledMaterialLayout(Collection.UniformLayout,
					Environment.ResourceLimits))
			{
				Result.Diagnostics.push_back({.Message = "IR parameter declaration is invalid or duplicated."});
				return Result;
			}
		auto Graph = MIR::NormalizeSelectedGraph(Input, Selection.GraphRoots);
		if (!Graph) return {.Diagnostics = std::move(Graph.Diagnostics)};
		auto& IR = Graph.IR;
		for (const auto& Node : IR.GetValues().View())
			if (MIR::Matches(Node.GetOperation(), MIR::EParameter::Parameter) || MIR::Matches(Node.GetOperation(), MIR::EParameter::TextureParameter))
			{
				const auto Parameter = std::ranges::find(Input.Parameters, FMaterialFieldKey(Node.Get<MIR::FParameter>().Name), &FMaterialCompilerParameterDeclaration::Id);
				if (!std::ranges::contains(Result.ActiveParameters, Parameter->Id, &FMaterialCompilerParameterDeclaration::Id))
					Result.ActiveParameters.push_back(*Parameter);
			}
		for (const auto& Node : IR.GetValues().View())
			if (MIR::Matches(Node.GetOperation(), MIR::FCollectionParameter{}))
			{
				const auto Reference = Node.Get<Durin::MIR::FCollectionParameter>();
				const auto Collection = std::ranges::find(Input.Collections,
					Reference.CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
				if (!Reference.CollectionId.IsValid() || !Reference.ParameterId.IsValid()
					|| Collection == Input.Collections.end())
				{
					Result.Diagnostics.push_back({.Message = "Material IR parameter is missing or has an incompatible binding type."});
					return Result;
				}
				const auto Field = std::ranges::find(Collection->UniformLayout.Fields,
					Reference.ParameterId, &FMaterialRenderField::ParameterId);
				const auto Expected = static_cast<EMaterialRenderValueType>(
					Node.ResultType == EMaterialProgramValueType::Float ? EMaterialRenderValueType::Scalar
					: Node.ResultType == EMaterialProgramValueType::Float2 ? EMaterialRenderValueType::Vector2
					: Node.ResultType == EMaterialProgramValueType::Float3 ? EMaterialRenderValueType::Vector3
					: EMaterialRenderValueType::Vector4);
				if (Node.ResultType > EMaterialProgramValueType::Float4
					|| Field == Collection->UniformLayout.Fields.end()
					|| Field->Type != Expected)
				{
					Result.Diagnostics.push_back({.Message = "Material IR parameter is missing or has an incompatible binding type."});
					return Result;
				}
				if (!std::ranges::contains(Result.ActiveCollections,
					Reference.CollectionId, &FMaterialParameterCollectionLayout::CollectionId))
					Result.ActiveCollections.push_back(*Collection);
			}
		std::ranges::sort(Result.ActiveParameters, {}, &FMaterialCompilerParameterDeclaration::Id);
		std::ranges::sort(Result.ActiveCollections, {}, &FMaterialParameterCollectionLayout::CollectionId);
		auto Layout = CompileMaterialLayout(Result.ActiveParameters, Environment.ResourceLimits);
		if (!Layout)
		{
			Result.Diagnostics.push_back({.Message = std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Layout.Validation.Error), Layout.Validation.ParameterId.IsValid() ? std::format(" [parameter {}]", Layout.Validation.ParameterId.ToString()) : "", Layout.Validation.FieldIndex)});
			return Result;
		}
		Result.Layout = std::move(Layout.Layout);
		Result.ConfigurationIdentity = BuildMaterialConfigurationIdentity(Environment,
			Result.ActiveCollections, Result.Layout, Selection);
		Result.MaterialIdentity = MaterialBuildPrivate::HashSelectedMaterial(IR, Result.ConfigurationIdentity);
		Result.IR = std::move(IR);
		Result.bSucceeded = true;
		return Result;
	}

	// Hash the immutable selection once for all maps sharing this layout.
	FMaterialShaderMapLayout::FMaterialShaderMapLayout(const FMaterialStaticProperties& Properties,
		const FMaterialCompilerEnvironment& Environment, EMaterialDomain Domain)
		: ManifestOptions(MakeMaterialShaderCompileOptions(Environment.Target, {.OpacityMaskThreshold = 0.5f}))
	{
		ShaderProperties = Properties;
		Select(Properties, Environment, Domain);
		FByteBuffer Contract;
		AppendLittleEndian(Contract, Domain);
		AppendLittleEndian(Contract, ShaderProperties.GeometryUsage);
		AppendLittleEndian(Contract, ShaderProperties.PassUsage);
		AppendLittleEndian(Contract, ShaderProperties.RefractionMethod);
		AppendLittleEndian(Contract, std::bit_cast<uint32>(ShaderProperties.RefractionDepthBias));
		AppendLittleEndian(Contract, uint8(Environment.bIncludeEditorPasses));
		AppendLittleEndian(Contract, ShaderProperties.BlendMode);
		AppendLittleEndian(Contract, ShaderProperties.ShadingModel);
		AppendLittleEndian(Contract, uint8(ShaderProperties.bTwoSided));
		AppendLittleEndian(Contract, uint8(ShaderProperties.bBlendableOutputAlpha));
		AppendLittleEndian(Contract, CanonicalFloatBits(
			ShaderProperties.OpacityMaskThreshold));
		AppendLittleEndian(Contract, static_cast<uint32>(GraphRoots.RequiredCustomOutputs.size()));
		for (const auto& Family : GraphRoots.RequiredCustomOutputs)
		{
			AppendLittleEndian(Contract, static_cast<uint32>(Family.Outputs.size()));
			for (const auto& Slot : Family.Outputs) AppendGuid(Contract, Slot.Id);
		}
		AppendLittleEndian(Contract, static_cast<uint32>(Variants.size()));
		for (const auto& Variant : Variants)
		{
			auto& Entry = Entries.at(Variant);
			const auto& D = *Entry.Descriptor;
			Entry.SourceRoots = GetMaterialShaderSourceRoots(&D);
			SourceRoots.insert(Entry.SourceRoots.begin(), Entry.SourceRoots.end());
			const auto Parameters = BuildMaterialParameterSchema(Variant.ShaderType, {}, {});
			const auto Schema = Parameters ? Parameters->Identity : FXxHash128{};
			AppendString(Contract, D.ShaderType);
			AppendString(Contract, D.Name);
			AppendString(Contract, D.PassSource);
			AppendLittleEndian(Contract, Schema.HashLow);
			AppendLittleEndian(Contract, Schema.HashHigh);
			AppendLittleEndian(Contract, static_cast<uint8>(D.Frequency));
			AppendLittleEndian(Contract, Variant.PermutationId);
			const auto Required = Entry.Roots.GetRequiredIDs();
			AppendLittleEndian(Contract, static_cast<uint32>(Required.size()));
			for (const auto& Id : Required) AppendGuid(Contract, Id);
			AppendLittleEndian(Contract, uint32(Entry.Macros.size()));
			for (const auto& Macro : Entry.Macros)
			{
				AppendString(Contract, Macro.Name);
				AppendLittleEndian(Contract, uint8(Macro.Value.has_value()));
				if (Macro.Value) AppendString(Contract, *Macro.Value);
			}
			if (const auto* VF = D.VertexFactory)
			{
				AppendString(Contract, Variant.VertexFactoryType);
				for (const auto Module : VF->GetShaderDescription().ShaderModules) AppendString(Contract, Module);
				AppendString(Contract, VF->GetShaderDescription().MaterialEntryInclude);
			}
		}
		ContractHash = FXxHash128::HashBuffer(Contract);
	}

	auto BuildMaterialConfigurationIdentity(const FMaterialCompilerEnvironment& Environment, std::span<const FMaterialParameterCollectionLayout> ActiveCollections,
		const FMaterialRenderLayout& Layout, const FMaterialShaderMapLayout& Selection) -> FXxHash128
	{
		FByteBuffer Bytes;
		AppendLittleEndian(Bytes, Selection.ContractHash.HashLow);
		AppendLittleEndian(Bytes, Selection.ContractHash.HashHigh);
		AppendLittleEndian(Bytes, Environment.BuilderVersion);
		AppendLittleEndian(Bytes, Environment.AdapterVersion);
		AppendString(Bytes, Environment.CompilerIdentity);
		AppendString(Bytes, GetMaterialTargetLabel(Environment.Target));
		AppendLittleEndian(Bytes, Layout.Identity.Version);
		AppendGuid(Bytes, Layout.Identity.Id);
		std::vector<const FMaterialParameterCollectionLayout*> Collections;
		for (const auto& Collection : ActiveCollections) Collections.push_back(&Collection);
		std::ranges::sort(Collections, {}, [](const auto* Collection) { return Collection->CollectionId; });
		AppendLittleEndian(Bytes, static_cast<uint32>(Collections.size()));
		for (const auto* Collection : Collections)
		{
			AppendGuid(Bytes, Collection->CollectionId);
			AppendLittleEndian(Bytes, Collection->SchemaVersion);
			AppendLittleEndian(Bytes, Collection->UniformLayout.Identity.Version);
			AppendGuid(Bytes, Collection->UniformLayout.Identity.Id);
		}
		AppendLittleEndian(Bytes, Environment.ResourceLimits.SampledImages);
		AppendLittleEndian(Bytes, Environment.ResourceLimits.Samplers);
		AppendLittleEndian(Bytes, Environment.ResourceLimits.UniformBuffers);
		AppendLittleEndian(Bytes, Environment.ResourceLimits.StageResources);
		AppendLittleEndian(Bytes, Environment.ResourceLimits.UniformBufferBytes);
		AppendLittleEndian(Bytes, Environment.PassContractVersion);
		return FXxHash128::HashBuffer(Bytes);
	}

	auto BuildAuthoredShaderMapId(const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection, FXxHash128* GraphKey) -> FMaterialShaderMapId
	{
		if (GetMaterialTargetLabel(Environment.Target).empty()) return {};
		FBinaryWriter Key;
		Key.WriteString("Durin.AuthoredMaterialShaderMap.v4");
		Key.WriteGuid(Environment.BaseMaterialId);
		Key.WriteHash128(BuildMaterialConfigurationIdentity(Environment, {}, {}, Selection));
		Key.WriteHash128(Environment.ExpressionDependencies);
		Key.WriteU8(uint8(Environment.Quality));
		Key.WriteU8(uint8(Environment.FeatureLevel));
		Key.WriteU32(static_cast<uint32>(Environment.StaticBools.size()));
		for (const auto& Value : Environment.StaticBools)
		{
			Key.WriteGuid(Value.DeclarationId);
			Key.WriteU8(Value.Value);
		}
		// A source-only revision changes the map ID while the selected graph remains reusable.
		if (GraphKey) *GraphKey = FXxHash128::HashBuffer(Key.GetBytes());
		for (const auto& Dependency : Environment.Dependencies)
		{
			Key.WriteString(Dependency.VirtualPath);
			Key.WriteHash128(Dependency.ContentHash);
		}
		return {.Digest = FXxHash128::HashBuffer(Key.GetBytes())};
	}

	template<class F>
	static auto VisitMaterialStageDependencies(const FMaterialShaderMapLayout& Selection, const FMaterialCompilerEnvironment& Environment, F Visit) -> void
	{
		for (const auto& Name : Selection.GetVariants())
		{
			FXxHash128Builder Hash;
			const auto& Entry = Selection.Entries.at(Name);
			for (const auto& Root : Environment.Dependencies)
			{
				if (!Entry.UsesSource(Root.VirtualPath)) continue;
				UpdateCanonicalHashString(Hash, Root.VirtualPath);
				UpdateCanonicalHash(Hash, Root.ContentHash);
			}
			Visit(Name, Hash.Finalize());
		}
	}

	static auto ResolveMaterialShaderMapIdentity(const FMaterialCompilerEnvironment& Environment,
		FXxHash128 MaterialIdentity, const FMaterialShaderMapLayout& Selection, std::vector<FMaterialCompiledShader>* Stages,
		FMaterialShaderMapId Id) -> FMaterialShaderMapId
	{
		if (Stages) Stages->clear();
		const auto CollectStage = [&](const FMaterialShaderVariant& Name, FXxHash128 Fingerprint) {
			if (Stages) Stages->push_back({.Variant = Name, .DependencyHash = Fingerprint});
		};
		if (Id.IsValid() || Environment.BaseMaterialId.IsValid())
		{
			if (!Id.IsValid()) Id = BuildAuthoredShaderMapId(Environment, Selection);
			if (Stages) VisitMaterialStageDependencies(Selection, Environment, CollectStage);
		}
		else
		{
			FXxHash128Builder Map;
			UpdateCanonicalHashString(Map, "DurinMaterialShaderMap");
			UpdateCanonicalHash(Map, MaterialIdentity);
			UpdateCanonicalHash(Map, uint64(Selection.GetVariants().size()));
			VisitMaterialStageDependencies(Selection, Environment, [&](const auto& Name, FXxHash128 Fingerprint) {
				UpdateCanonicalHash(Map, Fingerprint);
				CollectStage(Name, Fingerprint);
			});
			// Explicit caller roots also participate when no entry declares them.
			for (const auto& Root : Environment.Dependencies)
			{
				if (Root.VirtualPath == MaterialEnvironmentPath || Selection.SourceRoots.contains(Root.VirtualPath)) continue;
				UpdateCanonicalHashString(Map, Root.VirtualPath);
				UpdateCanonicalHash(Map, Root.ContentHash);
			}
			Id.Digest = Map.Finalize();
		}
		if (Stages) std::ranges::sort(*Stages, {}, &FMaterialCompiledShader::Variant);
		return Id;
	}

	auto PrepareMaterialProgram(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection, std::vector<FMaterialCompiledShader>* Stages,
		const FMaterialShaderMap* Reusable, FMaterialShaderMapId AdmittedId) -> FMaterialProgramPreparationResult
	{
		FMaterialProgramPreparationResult Result;
		if (Reusable)
		{
			const auto& Uniforms = Reusable->GetUniformExpressionSet();
			Result.MaterialIdentity = Reusable->MaterialIdentity;
			Result.Layout = Uniforms.Layout;
			Result.ActiveParameters = Uniforms.ActiveParameters;
			Result.ActiveCollections = Uniforms.CollectionLayouts;
		}
		else
		{
			Result = NormalizeMaterialProgram(Input, Environment, Selection);
			if (!Result) return Result;
		}
		Result.Identity = ResolveMaterialShaderMapIdentity(Environment, Result.MaterialIdentity, Selection, Stages, AdmittedId);
		Result.bSucceeded = Result.Identity.IsValid();
		if (!Result.bSucceeded) Result.Diagnostics.push_back({.Message = "Material IR identity unexpectedly resolved to zero."});
		return Result;
	}
}
