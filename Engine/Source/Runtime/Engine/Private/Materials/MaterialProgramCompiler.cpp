#if DURIN_WITH_EDITOR
#include "MaterialShaderReload.h"
#include "Shader/ShaderData.h"
#include "Shader/MaterialShader.h"
#include "VertexFactory.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialBuildVersion.h"
#include "MaterialPreshaderValidation.h"
#include "Hash/XxHash.h"
#include "Misc/StringHelper.h"
#include "Serialization/BinaryFormat.h"
#include <glm/detail/setup.hpp>

#include "Materials/MaterialRenderTypes.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/IShaderBuildModule.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "TargetPlatform.h"

namespace Durin
{
	static auto GetMaterialBuildVersion() -> uint64
	{
		static const uint64 Version = [] {
			FBinaryWriter Writer;
			Writer.WriteString("Durin.Engine.MaterialProgram");
			Writer.WriteU32(MaterialBuildPrivate::MaterialCompilerRevision);
			Writer.WriteU32(MaterialBuildPrivate::GeneratorAlgorithmRevision);
			Writer.WriteU32(GLM_VERSION_MAJOR);
			Writer.WriteU32(GLM_VERSION_MINOR);
			Writer.WriteU32(GLM_VERSION_PATCH);
			const uint64 Hash = FXxHash64::HashBuffer(Writer.TakeBytes()).HashValue;
			return Hash ? Hash : uint64{1};
		}();
		return Version;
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

	static auto GetMaterialShaderSourceRoots(const FMaterialShaderEntryDescriptor& Entry) -> std::vector<std::string>
	{
		std::set<std::string> Roots;
		if (!Entry.PassSource.empty()) Roots.insert("/Engine/" + std::string(Entry.PassSource));
		if (Entry.Frequency == EShaderFrequency::Vertex && Entry.VertexFactory)
		{
			const auto& VF = Entry.VertexFactory->GetShaderDescription();
			for (const auto ModuleName : VF.ShaderModules)
			{
				std::string Module(ModuleName);
				std::ranges::replace(Module, '.', '/');
				Roots.insert("/Engine/" + Module);
			}
			std::string Include(VF.MaterialEntryInclude);
			if (Include.ends_with(".slang")) Include.resize(Include.size() - 6);
			Roots.insert("/Engine/" + Include);
		}
		return {Roots.begin(), Roots.end()};
	}

	// Only permutation inputs belong here. File hashes are specific to a compilation.
	using FLayoutKey = std::tuple<FMaterialStaticProperties, FMaterialShaderSelectionContext, EMaterialDomain>;
	static std::mutex LayoutMutex;
	static std::vector<std::pair<FLayoutKey, FMaterialShaderMapLayoutPtr>> Layouts;

	auto ClearMaterialShaderMapLayouts() -> void
	{
		std::lock_guard Lock(LayoutMutex);
		Layouts.clear();
	}

	static auto AcquireMaterialShaderMapLayout(const FMaterialStaticProperties& Properties, const FMaterialShaderSelectionContext& Context,
		EMaterialDomain Domain) -> FMaterialShaderMapLayoutPtr
	{
		const auto Canonical = CanonicalizeMaterialShaderProperties(Properties);
		const FLayoutKey Key{Canonical, Context, Domain};
		std::lock_guard Lock(LayoutMutex);
		for (const auto& [Existing, Layout] : Layouts)
			if (Existing == Key) return Layout;
		auto Layout = std::make_shared<FMaterialShaderMapLayout>(Canonical, Context, Domain);
		// Animated mask thresholds and refraction bias can produce arbitrarily many keys.
		if (Layouts.size() == 256) Layouts.erase(Layouts.begin());
		Layouts.emplace_back(Key, Layout);
		return Layout;
	}

	auto StartMaterialCompilerEnvironmentWarmup() -> void
	{
		if (auto* ShaderBuild = IShaderBuildModule::Get())
			ShaderBuild->StartSourceTreeWarmup(MaterialEnvironmentPath,
				MakeMaterialShaderMacroOptions(GetRuntimeShaderTarget(), {.OpacityMaskThreshold = 0.5f}));
	}

	static auto BuildAuthoredShaderMapId(const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection) -> FMaterialShaderMapId
	{
		const auto Target = GetMaterialTargetLabel(Environment.Target);
		if (!Environment.BaseMaterialId.IsValid() || Target.empty() || Environment.CompilerIdentity.empty()
			|| !IsSupportedMaterialQualityLevel(Environment.Quality) || !IsSupportedMaterialFeatureLevel(Environment.FeatureLevel))
			return {};
		FBinaryWriter Key;
		Key.WriteString("Durin.AuthoredMaterialShaderMap.v7");
		Key.WriteGuid(Environment.BaseMaterialId);
		Key.WriteHash128(Selection.ContractHash);
		Key.WriteU64(GetMaterialBuildVersion());
		Key.WriteU32(MaterialBuildPrivate::CompileAdapterVersion);
		Key.WriteString(Environment.CompilerIdentity);
		Key.WriteString(Target);
		Key.WriteU32(Environment.ResourceLimits.SampledImages);
		Key.WriteU32(Environment.ResourceLimits.Samplers);
		Key.WriteU32(Environment.ResourceLimits.UniformBuffers);
		Key.WriteU32(Environment.ResourceLimits.StageResources);
		Key.WriteU32(Environment.ResourceLimits.UniformBufferBytes);
		Key.WriteU32(MaterialPassContractVersion);
		Key.WriteHash128(Environment.ExpressionDependencies);
		Key.WriteU8(uint8(Environment.Quality));
		Key.WriteU8(uint8(Environment.FeatureLevel));
		Key.WriteU32(static_cast<uint32>(Environment.StaticBools.size()));
		for (const auto& Value : Environment.StaticBools)
		{
			Key.WriteGuid(Value.DeclarationId);
			Key.WriteU8(Value.Value);
		}
		Key.WriteU32(static_cast<uint32>(Environment.Dependencies.size()));
		for (const auto& Dependency : Environment.Dependencies)
		{
			Key.WriteString(Dependency.VirtualPath);
			Key.WriteHash128(Dependency.ContentHash);
		}
		return {.Digest = FXxHash128::HashBuffer(Key.GetBytes())};
	}

	auto ResolveMaterialShaderMapInputs(const DMaterialInterface& Material, const FMaterialCompilationConfiguration& Configuration,
		std::optional<FShaderTargetIdentity> CookTarget) -> std::expected<FMaterialShaderMapInputs, std::string>
	{
		MaterialReload::Discover();
		FResolvedMaterialProperties MaterialProperties;
		if (auto Result = ResolveMaterialProperties(Material, MaterialProperties); !Result) return std::unexpected(Result.error());
		const auto* BaseMaterial = Cast<DMaterial>(MaterialProperties.Root.ResolveObjectPtr());
		if (!BaseMaterial) return std::unexpected("Material compiler root is unavailable.");
		if (auto Valid = ValidateMaterialConfiguration(BaseMaterial->GetDomain(), MaterialProperties.Properties); !Valid)
			return std::unexpected(Valid.error());
		FMaterialShaderMapInputs Inputs;
		auto& Environment = Inputs.Environment;
		auto* ShaderBuild = IShaderBuildModule::Get();
		if (!ShaderBuild) return std::unexpected("ShaderBuild module is unavailable.");
		const auto SelectedTarget = CookTarget ? *CookTarget : GetRuntimeShaderTarget();
		const auto Platform = ToCookTargetPlatform(SelectedTarget.Platform);
		const auto Resolved = Platform ? ResolveTargetPlatform(*Platform)
			: nullptr;
		if (!Resolved || (Resolved->GetShaderTarget() != SelectedTarget && Resolved->GetCookedShaderTarget() != SelectedTarget)) return std::unexpected("Material shader target is unsupported.");
		if (GetMaterialTargetLabel(SelectedTarget).empty()) return std::unexpected("Unsupported material target profile.");
		Environment.Target = SelectedTarget;
		if (const auto* Capabilities = !CookTarget && GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr)
			Environment.ResourceLimits = GetMaterialResourceLimits(Capabilities);
		const uint64 ShaderBuildVersion = ShaderBuild->GetBuildVersion();
		if (!ShaderBuildVersion)
			return std::unexpected("Shader build identity is unavailable.");
		const auto Adapter = ShaderBuild->GetCompileAdapterVersion();
		Environment.CompilerIdentity = std::format("ShaderBuild:{:016x};adapter={}:{}:{}",
			ShaderBuildVersion, Adapter.FunctionVersion, Adapter.ConstantsSchema, Adapter.OutputSchema);
		const auto Producer = ShaderBuild->GetTargetProducerIdentity(SelectedTarget);
		if (!Producer) return std::unexpected(Producer.error());
		Environment.CompilerIdentity += ";producer=" + *Producer;
		Environment.Quality = Configuration.Quality;
		Environment.FeatureLevel = Configuration.FeatureLevel;
		Environment.bIncludeEditorPasses = !CookTarget;
		Inputs.Layout = AcquireMaterialShaderMapLayout(MaterialProperties.Properties, Environment.GetShaderSelection(), BaseMaterial->GetDomain());
		const auto& Options = Inputs.Layout->ManifestOptions;
		auto BaseTree = ShaderBuild->BuildSourceTree(MaterialEnvironmentPath, Options);
		if (!BaseTree) return std::unexpected(std::move(BaseTree.error()));
		const auto& Base = **BaseTree;
		Environment.Dependencies.push_back({Base.Fingerprint.VirtualPath, Base.Fingerprint.ContentHash});
		for (const auto& Root : Inputs.Layout->SourceRoots)
		{
			if (std::ranges::binary_search(Base.DependencyPaths, Root)) continue;
			FShaderSourceDependencyFingerprint Extra;
			if (auto R = ShaderBuild->BuildSourceTreeFingerprint(Root, Options, Extra); !R) return std::unexpected(R.error());
			Environment.Dependencies.push_back({Extra.VirtualPath, Extra.ContentHash});
		}
		// File-backed functions contribute to both the authored key and the Cook recipe.
		if (auto Result = ResolveMaterialExpressionDependencies(Material, Environment); !Result) return std::unexpected(Result.error());
		std::ranges::sort(Environment.Dependencies, {}, &FMaterialCompilerDependency::VirtualPath);
		Inputs.Id = BuildAuthoredShaderMapId(Inputs.Environment, *Inputs.Layout);
		if (!Inputs.Id.IsValid()) return std::unexpected("Material compilation requires a valid shader map ID.");
		return Inputs;
	}

	auto PrepareMaterialProgram(const MIR::FBuildResult& Input, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Selection) -> std::expected<FPreparedMaterialProgram, std::string>
	{
		FPreparedMaterialProgram Result;
		if (Selection.Entries.size() > MaterialProgramMaxShaderEntries ||
			std::ranges::any_of(Selection.Entries | std::views::keys, [](const auto& Variant) {
				return Variant.ShaderType.size() > 128 || Variant.VertexFactoryType.size() > 128;
			}))
			return std::unexpected("Material shader selection exceeds the supported bounds.");
		if (Input.Collections.size() > MaterialParameterCollectionMaxPerMaterial)
			return std::unexpected("Too many material parameter collections.");
		std::unordered_set<FGuid> CollectionIds;
		for (const auto& Collection : Input.Collections)
			if (!Collection.CollectionId.IsValid()
				|| Collection.SchemaVersion != CurrentMaterialParameterCollectionSchemaVersion
				|| !CollectionIds.insert(Collection.CollectionId).second
				|| !ValidateCollectionLayout(Collection.UniformLayout,
					Environment.ResourceLimits))
				return std::unexpected("Invalid or duplicate material parameter collection.");
		std::set<std::pair<EMaterialParameterType, FMaterialFieldKey>> ParameterIds;
		if (Input.Parameters.size() > MaterialMaxParameterDefinitionCount)
			return std::unexpected("IR parameter declaration count exceeds its bound.");
		for (const auto& Parameter : Input.Parameters)
			if (!Parameter.Id.GetName() || !Parameter.Id.IsValid() || !ParameterIds.emplace(Parameter.Type, Parameter.Id).second
				|| Parameter.TextureDimension > EMaterialTextureDimension::TextureCube
				|| (Parameter.Type != EMaterialParameterType::Texture && Parameter.TextureDimension != EMaterialTextureDimension::Texture2D)
				|| !IsMaterialParameterType(Parameter.Type))
				return std::unexpected("IR parameter declaration is invalid or duplicated.");
		std::vector<FMaterialCompilerParameterDeclaration> Inputs;
		auto Evaluation = AnalyzeMaterialEvaluation(Input.IR, Selection);
		if (!Evaluation) return std::unexpected(Evaluation.error());
		for (const auto Index : Evaluation->LiveNodes)
		{
			const auto& Node = Input.IR.GetValues()[Index];
			if (const auto* Binding = Node.As<MIR::FParameter>())
			{
				const FMaterialCompilerParameterDeclaration Expected{Binding->GetId(), Binding->GetParameterType(),
					Node.ResultType == EMaterialProgramValueType::TextureCube ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D};
				if (!std::ranges::contains(Input.Parameters, Expected))
					return std::unexpected("Material parameter is missing or has an incompatible binding type.");
				if (!std::ranges::contains(Inputs, Expected)) Inputs.push_back(Expected);
			}
			else if (const auto* Reference = Node.As<MIR::FCollectionParameter>())
			{
				const auto Collection = std::ranges::find(Input.Collections,
					Reference->CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
				if (!Reference->CollectionId.IsValid() || !Reference->ParameterId.IsValid()
					|| Collection == Input.Collections.end())
				{
					return std::unexpected("Material IR parameter is missing or has an incompatible binding type.");
				}
				const auto Field = std::ranges::find(Collection->UniformLayout.Fields,
					Reference->ParameterId, &FMaterialCollectionField::ParameterId);
				const auto Expected = static_cast<EMaterialParameterType>(
					Node.ResultType == EMaterialProgramValueType::Float ? EMaterialParameterType::Scalar
					: Node.ResultType == EMaterialProgramValueType::Float2 ? EMaterialParameterType::Vector2
					: Node.ResultType == EMaterialProgramValueType::Float3 ? EMaterialParameterType::Vector
					: EMaterialParameterType::Vector4);
				if (Node.ResultType > EMaterialProgramValueType::Float4
					|| Field == Collection->UniformLayout.Fields.end()
					|| Field->Type != Expected)
				{
					return std::unexpected("Material IR parameter is missing or has an incompatible binding type.");
				}
				if (!std::ranges::contains(Result.ActiveCollections,
					Reference->CollectionId, &FMaterialParameterCollectionLayout::CollectionId))
					Result.ActiveCollections.push_back(*Collection);
			}
		}
		if (Result.ActiveCollections.size() + 5 > Environment.ResourceLimits.UniformBuffers)
			return std::unexpected("Active material collections exceed the uniform buffer bound.");
		std::ranges::sort(Inputs, {}, &FMaterialCompilerParameterDeclaration::Id);
		std::ranges::sort(Result.ActiveCollections, {}, &FMaterialParameterCollectionLayout::CollectionId);
		auto Layout = CompileMaterialPreshader(Input.IR, *Evaluation, Inputs, Environment.ResourceLimits);
		if (!Layout)
		{
			return std::unexpected(std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Layout.error().Error), Layout.error().ParameterId.IsValid() ? std::format(" [parameter {}]", Layout.error().ParameterId.ToString()) : "", Layout.error().FieldIndex));
		}
		Result.Uniforms = std::move(*Layout);
		Result.Evaluation = std::move(*Evaluation);
		return Result;
	}


	// Hash the immutable selection once for all maps sharing this layout.
	FMaterialShaderMapLayout::FMaterialShaderMapLayout(const FMaterialStaticProperties& Properties,
		const FMaterialShaderSelectionContext& Context, EMaterialDomain Domain)
		: ManifestOptions(MakeMaterialManifestOptions(Context.Target))
	{
		ShaderProperties = Properties;
		Select(Properties, Context, Domain);
		FBinaryWriter Contract;
		Contract.WriteU32(uint32(Domain));
		Contract.WriteU8(ShaderProperties.GeometryUsage);
		Contract.WriteU8(ShaderProperties.PassUsage);
		Contract.WriteU32(uint32(ShaderProperties.RefractionMethod));
		Contract.WriteU32(std::bit_cast<uint32>(ShaderProperties.RefractionDepthBias));
		Contract.WriteU8(Context.bIncludeEditorPasses);
		Contract.WriteU32(uint32(ShaderProperties.BlendMode));
		Contract.WriteU32(uint32(ShaderProperties.ShadingModel));
		Contract.WriteU8(ShaderProperties.bTwoSided);
		Contract.WriteU8(ShaderProperties.bBlendableOutputAlpha);
		Contract.WriteU32(std::bit_cast<uint32>(ShaderProperties.OpacityMaskThreshold));
		Contract.WriteU32(static_cast<uint32>(GraphRoots.RequiredCustomOutputs.size()));
		for (const auto& Family : GraphRoots.RequiredCustomOutputs)
		{
			Contract.WriteU32(static_cast<uint32>(Family.Outputs.size()));
			for (const auto& Slot : Family.Outputs) Contract.WriteGuid(Slot.Id);
		}
		Contract.WriteU32(static_cast<uint32>(Entries.size()));
		for (auto& [Variant, Entry] : Entries)
		{
			const auto& D = Entry.Descriptor;
			Entry.SourceRoots = GetMaterialShaderSourceRoots(D);
			SourceRoots.insert(Entry.SourceRoots.begin(), Entry.SourceRoots.end());
			const auto Schema = D.ParameterSignature;
			Contract.WriteString(D.ShaderType);
			Contract.WriteString(D.Name);
			Contract.WriteString(D.PassSource);
			Contract.WriteHash128(Schema);
			Contract.WriteU8(static_cast<uint8>(D.Frequency));
			Contract.WriteU32(Variant.PermutationId);
			const auto Required = Entry.Roots.GetRequiredIDs();
			Contract.WriteU32(static_cast<uint32>(Required.size()));
			for (const auto& Id : Required) Contract.WriteGuid(Id);
			Contract.WriteU32(uint32(Entry.Macros.size()));
			for (const auto& Macro : Entry.Macros)
			{
				Contract.WriteString(Macro.Name);
				Contract.WriteU8(Macro.Value.has_value());
				if (Macro.Value) Contract.WriteString(*Macro.Value);
			}
			Contract.WriteU8(D.VertexFactory != nullptr);
			if (const auto* VF = D.VertexFactory)
			{
				Contract.WriteString(Variant.VertexFactoryType);
				const auto& Modules = VF->GetShaderDescription().ShaderModules;
				Contract.WriteU32(uint32(Modules.size()));
				for (const auto Module : Modules) Contract.WriteString(Module);
				Contract.WriteString(VF->GetShaderDescription().MaterialEntryInclude);
			}
		}
		ContractHash = FXxHash128::HashBuffer(Contract.GetBytes());
	}
}
#endif
