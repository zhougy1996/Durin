#include "MaterialInstructionEncoding.h"
#include "VertexFactory.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialBindingSchema.h"
#include "MaterialPreparedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialCompileTestSupport.h"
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

		inline constexpr uint32 MaterialProgramIdentitySchemaVersion = 10;

		auto IsCommutative(const MIR::FInstruction& Opcode) -> bool
		{
			return MIR::Matches(Opcode, MIR::EOperator::Add)
				|| MIR::Matches(Opcode, MIR::EOperator::Multiply)
				|| MIR::Matches(Opcode, MIR::EOperator::Minimum)
				|| MIR::Matches(Opcode, MIR::EOperator::Maximum)
				|| MIR::Matches(Opcode, MIR::EOperator::Dot)
				|| MIR::Matches(Opcode, MIR::EOperator::Distance);
		}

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

		auto AppendLiteral(
			FByteBuffer& Bytes,
			const FMaterialProgramLiteral& Literal) -> void
		{
			AppendLittleEndian(Bytes, CanonicalFloatBits(Literal.X));
			AppendLittleEndian(Bytes, CanonicalFloatBits(Literal.Y));
			AppendLittleEndian(Bytes, CanonicalFloatBits(Literal.Z));
			AppendLittleEndian(Bytes, CanonicalFloatBits(Literal.W));
		}

		auto AppendIRNode(
			FByteBuffer& Bytes,
			const MIR::FNode& Node) -> void
		{
			AppendLittleEndian(Bytes, MaterialBuildPrivate::EncodeInstruction(Node.Instruction));
			AppendLittleEndian(Bytes, Node.ResultType);
			AppendLittleEndian(Bytes, Node.LegalStages);
			AppendLittleEndian(Bytes, Node.SpatialKind);
			AppendLittleEndian(Bytes, Node.CoordinateSpace);
			AppendLittleEndian(Bytes, Node.ScalarBroadcastMask);
			AppendLittleEndian(Bytes, static_cast<uint32>(Node.Inputs.size()));
			for (uint32 Input : Node.Inputs) AppendLittleEndian(Bytes, Input);
			AppendLiteral(Bytes, Node.GetLiteral());
			const auto* Name = Node.GetParameterName();
			AppendLittleEndian(Bytes, static_cast<uint32>(Name ? Name->size() : 0));
			if (Name) for (const char Ch : *Name) Bytes.push_back(static_cast<std::byte>(Ch));
			AppendLittleEndian(Bytes, Node.GetSwizzle().Length);
			AppendLittleEndian(Bytes, Node.GetSwizzle().Components[0]);
			AppendLittleEndian(Bytes, Node.GetSwizzle().Components[1]);
			AppendLittleEndian(Bytes, Node.GetSwizzle().Components[2]);
			AppendLittleEndian(Bytes, Node.GetSwizzle().Components[3]);
			AppendGuid(Bytes, Node.GetCollectionParameter().CollectionId);
			AppendGuid(Bytes, Node.GetCollectionParameter().ParameterId);
			AppendLittleEndian(Bytes, Node.GetTransform().Source);
			AppendLittleEndian(Bytes, Node.GetTransform().Destination);
			AppendLittleEndian(Bytes, Node.GetTextureReadMode());
			if (const auto* Read = std::get_if<MIR::FSceneTextureRead>(&Node.Instruction))
			{ AppendLittleEndian(Bytes, Read->SceneTextureId); AppendLittleEndian(Bytes, Read->Filter); }
			if (const auto* Read = std::get_if<MIR::FCustomDataRead>(&Node.Instruction))
				AppendLittleEndian(Bytes, Read->Index);
		}

		auto MakeNormalizationFailure(std::string Message)
			-> FMaterialProgramDiagnostic
		{
			return {
				.LocationKind =
					EMaterialProgramDiagnosticLocationKind::Program,
				.Message = std::move(Message)};
		}
	}

	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions
	{
		FShaderCompileOptions Options; Options.Target = Target;
		Options.Macros.emplace_back("DURIN_MATERIAL_BLEND_MODE", std::to_string(static_cast<uint8>(Properties.BlendMode)));
		Options.Macros.emplace_back("DURIN_MATERIAL_SHADING_MODEL", std::to_string(static_cast<uint8>(Properties.ShadingModel)));
		Options.Macros.emplace_back("DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS", std::to_string(std::bit_cast<uint32>(Properties.OpacityMaskThreshold)));
		const auto Refraction = CanonicalizeMaterialShaderProperties(Properties);
		Options.Macros.emplace_back("DURIN_MATERIAL_REFRACTION_METHOD", std::to_string(uint8(Refraction.RefractionMethod)));
		Options.Macros.emplace_back("DURIN_MATERIAL_REFRACTION_DEPTH_BIAS_BITS", std::to_string(std::bit_cast<uint32>(Refraction.RefractionDepthBias)));
		return Options;
	}

	auto MakeMaterialShaderCompileOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions
	{
		auto Options = MakeMaterialShaderMacroOptions(Target, Properties);
		auto OrderedEntries = GetDefaultMaterialShaderEntries();
		std::ranges::sort(OrderedEntries);
		for (const auto& Name : OrderedEntries)
		{
			const auto& Entry = *FindMaterialShaderEntry(Name);
			if (!std::ranges::contains(Options.EntryPoints, std::string(Entry.Name))) {
				Options.EntryPoints.emplace_back(Entry.Name.data()); Options.Frequencies.push_back(Entry.Frequency);
			}
		}
		return Options;
	}

	static auto GetMaterialShaderSourceRoots(const FMaterialShaderEntryDescriptor* Entry = nullptr) -> std::vector<std::string>
	{
		std::set<std::string> ExtraRoots;
		const auto AddEntry = [&](const FMaterialShaderEntryDescriptor& D) {
			if (!D.PassSource.empty()) ExtraRoots.insert("/Engine/" + std::string(D.PassSource));
			if (!D.VertexFactory) return;
			const auto& VF = D.VertexFactory()->GetShaderDescription();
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

	static auto CaptureShaderContracts(FResolvedMaterialShaders& Selection, const FMaterialStaticProperties& Properties,
		const FMaterialCompilerEnvironment& Environment, EMaterialDomain Domain) -> void;

	static auto BindShaderDependencies(FResolvedMaterialShaders& Selection, const FMaterialCompilerEnvironment& Environment) -> void
	{
		// A material-specific environment already contains only its selected roots.
		// Detached callers may supply the entire registry inventory plus explicit roots.
		std::optional<std::set<std::string>> UnselectedRoots;
		auto Dependencies = Environment.Dependencies;
		std::ranges::sort(Dependencies, {}, &FMaterialCompilerDependency::VirtualPath);
		for (const auto& Root : Dependencies)
		{
			const bool Common = Root.VirtualPath == MaterialEnvironmentPath;
			bool Used = false;
			for (auto& [Name, Entry] : Selection.Entries)
			{
				if (!Common && !std::ranges::binary_search(Entry.SourceRoots, Root.VirtualPath)) continue;
				Entry.SourceTrees.push_back(Selection.Dependencies.size());
				Used = true;
			}
			if (Used || Common) Selection.SourceTrees.push_back(Selection.Dependencies.size());
			else
			{
				if (!UnselectedRoots)
				{
					UnselectedRoots.emplace();
					for (const auto& Descriptor : GetMaterialShaderEntries())
						if (!Selection.Entries.contains(Descriptor.ShaderType))
							for (auto& Path : GetMaterialShaderSourceRoots(&Descriptor)) UnselectedRoots->insert(std::move(Path));
				}
				if (UnselectedRoots->contains(Root.VirtualPath)) continue;
			}
			if (!Used) Selection.ExplicitDependencies.push_back(Selection.Dependencies.size());
			Selection.Dependencies.push_back(Root);
		}
	}

	auto ResolveMaterialShaders(const FMaterialStaticProperties& Properties, const FMaterialCompilerEnvironment& Environment,
		EMaterialDomain Domain) -> FMaterialShaderSelection
	{
		auto Result = std::make_shared<FResolvedMaterialShaders>();
		CaptureShaderContracts(*Result, Properties, Environment, Domain);
		const auto Target = Environment.Target == "metal-library-1" ? MetalLibraryShaderTarget
			: Environment.Target.starts_with("metal") ? MetalShaderTarget : VulkanShaderTarget;
		Result->ManifestOptions = MakeMaterialShaderCompileOptions(Target, {.OpacityMaskThreshold = 0.5f});
		BindShaderDependencies(*Result, Environment);
		return Result;
	}

	static auto BuildCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment, std::optional<FShaderTargetIdentity> Target,
		const FMaterialStaticProperties* Properties, EMaterialDomain Domain, std::optional<FMaterialCookConfiguration> Configuration,
		bool IncludeEditor, FMaterialShaderSelection* Selection = nullptr) -> std::expected<void, std::string>
	{
		FShaderCompileOptions Options;
		const auto SelectedTarget = Target.value_or(Options.Target);
#if DURIN_WITH_EDITOR
		const auto Platform = ToCookTargetPlatform(SelectedTarget.Platform);
		const auto Resolved = Platform ? ResolveTargetPlatform(*Platform)
			: nullptr;
		if (!Resolved || (Resolved->GetShaderTarget() != SelectedTarget && Resolved->GetCookedShaderTarget() != SelectedTarget)) return std::unexpected("Material shader target is unsupported.");
#endif
		const bool bMetal = IsMetalShaderTarget(SelectedTarget);
		Options = MakeMaterialShaderCompileOptions(SelectedTarget, {.OpacityMaskThreshold = 0.5f});
		FShaderSourceDependencyFingerprint SourceTree;
		FShaderOperationResult ProviderError;
		if (!(ProviderError = BuildShaderSourceTreeFingerprint("/Engine/MaterialCompilerEnvironment", Options, SourceTree)))
		{
			return std::unexpected(std::string(ProviderError.error()));
		}

		FMaterialCompilerEnvironment Environment;
		Environment.Target = SelectedTarget == MetalLibraryShaderTarget ? "metal-library-1"
			: bMetal ? "metal-msl-2.0" : "vulkan-spirv-1.5";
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
		auto* ShaderBuild = IShaderBuildModule::Get();
		const uint64 ShaderBuildVersion = ShaderBuild ? ShaderBuild->GetBuildVersion() : 0;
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
		Environment.Dependencies.push_back({
			.VirtualPath = std::move(SourceTree.VirtualPath),
			.ContentHash = SourceTree.ContentHash});
		std::vector<FShaderSourceDependencyFingerprint> BaseClosure;
		if (auto R = BuildShaderSourceDependencyManifest("/Engine/MaterialCompilerEnvironment", Options, BaseClosure); !R)
			return std::unexpected(R.error());
		std::set<std::string> ExtraRoots;
		auto ResolvedShaders = Selection ? std::make_shared<FResolvedMaterialShaders>() : nullptr;
		if (ResolvedShaders)
		{
			CaptureShaderContracts(*ResolvedShaders, *Properties, Environment, Domain);
			for (const auto& [Name, Entry] : ResolvedShaders->Entries)
				ExtraRoots.insert(Entry.SourceRoots.begin(), Entry.SourceRoots.end());
		}
		else
		{
			const auto Roots = GetMaterialShaderSourceRoots();
			ExtraRoots.insert(Roots.begin(), Roots.end());
		}
		for (const auto& Root : ExtraRoots) {
			if (std::ranges::any_of(BaseClosure, [&](const auto& D) { return D.VirtualPath == Root || D.VirtualPath == Root + ".slang"; })) continue;
			FShaderSourceDependencyFingerprint Extra;
			if (auto R = BuildShaderSourceTreeFingerprint(Root, Options, Extra); !R) return std::unexpected(R.error());
			Environment.Dependencies.push_back({Extra.VirtualPath, Extra.ContentHash});
		}
		std::ranges::sort(Environment.Dependencies, {}, &FMaterialCompilerDependency::VirtualPath);
		if (ResolvedShaders)
		{
			ResolvedShaders->ManifestOptions = std::move(Options);
			BindShaderDependencies(*ResolvedShaders, Environment);
			*Selection = std::move(ResolvedShaders);
		}
		OutEnvironment = std::move(Environment);
		return {};
	}

	auto BuildDefaultMaterialCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment,
		std::optional<FShaderTargetIdentity> Target) -> std::expected<void, std::string>
	{
		// Detached callers can reuse this inventory across materials and configurations.
		return BuildCompilerEnvironment(OutEnvironment, Target, nullptr, EMaterialDomain::Surface, {}, true);
	}

	auto BuildMaterialCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment, const DMaterialInterface& Material,
		FMaterialCookConfiguration Configuration, std::optional<FShaderTargetIdentity> Target, FMaterialShaderSelection& Selection) -> std::expected<void, std::string>
	{
		FResolvedMaterialProperties Resolved;
		if (auto Result = ResolveMaterialProperties(Material, Resolved); !Result) return Result;
		const auto* Root = Cast<DMaterial>(ResolveObjectKey(Resolved.Root));
		if (!Root) return std::unexpected("Material compiler root is unavailable.");
		auto Result = BuildCompilerEnvironment(OutEnvironment, Target, &Resolved.Properties, Root->GetDomain(), Configuration, !Target.has_value(), &Selection);
		if (Result) OutEnvironment.BaseMaterialId = Root->GetStateId();
		return Result;
	}

	auto ValidateMaterialCompileRequest(const MIR::FCompilerInput& Input) -> std::string
	{
		if (auto Validation = ValidateMaterialNormalizationEnvironment(Input); !Validation) return FormatMaterialProgramDiagnostics(Validation.Diagnostics);
		if (Input.Environment.BuilderVersion != GetMaterialBuildVersion() || Input.Environment.AdapterVersion != GetMaterialCompileAdapterVersion())
			return "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.";
		if (Input.Sources.size() > MaterialFunctionMaxExpandedNodes) return "IR source metadata count exceeds its bound.";
		uint64 Bytes = 0;
		for (const auto& Source : Input.Sources)
		{
			Bytes += sizeof(Source) + Source.FunctionAssetPath.capacity() + Source.CallPath.capacity() * sizeof(FGuid);
			if (Source.ExpressionIndex >= Input.IR.Nodes.size() || Source.CallPath.size() > MaterialFunctionMaxCallDepth || Source.FunctionAssetPath.size() > MaterialProgramMaxStringBytes
				|| Bytes > MaterialFunctionMaxClosureBytes || (Source.InputIndex && *Source.InputIndex >= MaterialProgramMaxNodeInputCount) || (Source.UVFieldIndex && *Source.UVFieldIndex >= 4))
				return "IR source metadata is invalid or exceeds its bound.";
		}
		return {};
	}

	auto ValidateMaterialNormalizationEnvironment(const MIR::FCompilerInput& Input) -> MIR::FNormalizationResult
	{
		MIR::FNormalizationResult Result;
		const auto StaticPropertiesError = ValidateMaterialStaticProperties(
			Input.StaticProperties);
		if (!StaticPropertiesError)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(
				StaticPropertiesError.error()));
			return Result;
		}
		if (Input.Environment.CompilerIdentity.empty()
			|| Input.Environment.BuilderVersion == 0
			|| Input.Environment.AdapterVersion == 0
			|| Input.Environment.Target.empty()
			|| Input.Environment.CompilerIdentity.size()
				> MaterialProgramMaxStringBytes
			|| Input.Environment.Target.size()
				> MaterialProgramMaxStringBytes
			|| Input.Environment.PassContractVersion == 0
			|| Input.Environment.Dependencies.size() > 64)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(
				"Material compiler environment identity, target, pass contract, or dependency bounds are invalid."));
			return Result;
		}
		if (!IsSupportedMaterialQualityLevel(Input.Environment.Quality)
			|| !IsSupportedMaterialFeatureLevel(Input.Environment.FeatureLevel)
			|| Input.Environment.StaticBools.size() > MaterialMaxStaticBoolDeclarations
			|| !std::ranges::is_sorted(Input.Environment.StaticBools, {},
				&FMaterialCompilerEnvironment::FStaticBoolValue::DeclarationId))
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(
				"Material compiler environment identity, target, pass contract, or dependency bounds are invalid."));
			return Result;
		}
		for (size_t Index = 0; Index < Input.Environment.StaticBools.size(); ++Index)
			if (!Input.Environment.StaticBools[Index].DeclarationId.IsValid()
				|| (Index && Input.Environment.StaticBools[Index - 1].DeclarationId
					== Input.Environment.StaticBools[Index].DeclarationId))
			{
				Result.Diagnostics.push_back(MakeNormalizationFailure(
					"Material compiler environment identity, target, pass contract, or dependency bounds are invalid."));
				return Result;
			}
		for (size_t Index = 0;
			Index < Input.Environment.Dependencies.size(); ++Index)
		{
			const auto& Dependency = Input.Environment.Dependencies[Index];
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
				Result.Diagnostics.push_back(MakeNormalizationFailure(
					"Material compiler dependency manifest contains an invalid entry."));
				return Result;
			}
			for (size_t Other = 0; Other < Index; ++Other)
				if (Input.Environment.Dependencies[Other].VirtualPath
					== Dependency.VirtualPath)
				{
					Result.Diagnostics.push_back(MakeNormalizationFailure(
						"Material compiler dependency manifest contains a duplicate virtual path."));
					return Result;
				}
		}

		Result.bSucceeded = true;
		return Result;
	}

	auto MIR::Normalize(const MIR::FCompilerInput& Input) -> MIR::FNormalizationResult
	{
		return Normalize(Input, *ResolveMaterialShaders(Input.StaticProperties, Input.Environment, Input.IR.Domain));
	}

	auto MIR::Normalize(const MIR::FCompilerInput& Input, const FResolvedMaterialShaders& Selection) -> MIR::FNormalizationResult
	{
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::Normalize);
		MIR::FNormalizationResult Result;
		const auto EnvironmentValidation = ValidateMaterialNormalizationEnvironment(Input);
		if (!EnvironmentValidation) return EnvironmentValidation;
		if (const auto Valid = ValidateMaterialConfiguration(Input.IR.Domain, Input.StaticProperties); !Valid)
		{ Result.Diagnostics.push_back(MakeNormalizationFailure(Valid.error())); return Result; }
		if (Input.Collections.size() > MaterialParameterCollectionMaxPerMaterial)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(
				"IR parameter declaration count exceeds its bound."));
			return Result;
		}
		if (Input.Collections.size() + 5 > Input.Environment.ResourceLimits.UniformBuffers)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(
				"IR parameter declaration count exceeds its bound."));
			return Result;
		}
		std::unordered_set<FGuid> CollectionIds;
		for (const auto& Collection : Input.Collections)
			if (!Collection.CollectionId.IsValid()
				|| Collection.SchemaVersion != CurrentMaterialParameterCollectionSchemaVersion
				|| !CollectionIds.insert(Collection.CollectionId).second
				|| !ValidateCompiledMaterialLayout(Collection.UniformLayout,
					Input.Environment.ResourceLimits))
			{
				Result.Diagnostics.push_back(MakeNormalizationFailure(
					"IR parameter declaration is invalid or duplicated."));
				return Result;
			}
		auto Validation = MIR::Validate(Input.IR, Input.Parameters);
		if (!Validation) { Result.Diagnostics = std::move(Validation.Diagnostics); return Result; }
		if (Input.Sources.size() > MaterialFunctionMaxExpandedNodes)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure("IR source metadata count exceeds its bound."));
			return Result;
		}
		uint64 SourceBytes = 0;
		for (const auto& Source : Input.Sources)
		{
			SourceBytes += sizeof(Source) + Source.FunctionAssetPath.size() + Source.CallPath.size() * sizeof(FGuid);
			if (Source.ExpressionIndex >= Input.IR.Nodes.size() || Source.CallPath.size() > MaterialFunctionMaxCallDepth
				|| Source.FunctionAssetPath.size() > MaterialProgramMaxStringBytes || SourceBytes > MaterialFunctionMaxClosureBytes
				|| (Source.InputIndex && *Source.InputIndex >= MaterialProgramMaxNodeInputCount)
				|| (Source.UVFieldIndex && *Source.UVFieldIndex >= 4))
			{
				Result.Diagnostics.push_back(MakeNormalizationFailure("IR source metadata is invalid or exceeds its bound."));
				return Result;
			}
		}
		auto Nodes = Input.IR.Nodes;
		// Immediates outside the selected width cannot affect code identity.
		for (auto& Node : Nodes)
		{
			// Detached inputs can spell the same case-insensitive binding differently.
			if (auto* Parameter = std::get_if<MIR::FParameter>(&Node.Instruction);
				Parameter && Parameter->Op == MIR::EParameter::Parameter)
				Parameter->Name = StringUtils::FoldAscii(Parameter->Name);
			if (MIR::Matches(Node.GetInstruction(), MIR::FConstant{}))
			{
				auto Literal = Node.GetLiteral();
				const std::array Components{&Literal.X, &Literal.Y, &Literal.Z, &Literal.W};
				for (uint32 Index = static_cast<uint32>(Node.ResultType) + 1; Index < 4; ++Index) *Components[Index] = 0.f;
				std::get<MIR::FConstant>(Node.Instruction).Literal = Literal;
			}
			if (MIR::Matches(Node.GetInstruction(), MIR::FSwizzle{}))
			{
				auto Swizzle = Node.GetSwizzle();
				for (uint32 Index = Swizzle.Length; Index < 4; ++Index) Swizzle.Components[Index] = 0;
				Node.Instruction = Swizzle;
			}
		}
		struct FStructuralKey
		{
			FByteBuffer Header;
			std::vector<uint32> Inputs;
		};
		const auto Count = Nodes.size();
		std::vector<FStructuralKey> Keys(Count);
		// Memoization is optional: cap entries linearly even for adversarial DAGs.
		std::unordered_map<uint64, int8> Comparisons;
		const size_t MaxComparisonEntries = Count * 8;
		std::function<int8(uint32, uint32)> Compare = [&](uint32 A, uint32 B) -> int8 {
			if (A == B) return 0;
			const uint64 Pair = (uint64(std::min(A, B)) << 32) | std::max(A, B);
			if (const auto Cached = Comparisons.find(Pair); Cached != Comparisons.end())
				return A < B ? Cached->second : -Cached->second;
			const auto& Left = Keys[A];
			const auto& Right = Keys[B];
			int8 Order = Left.Header < Right.Header ? -1 : Left.Header > Right.Header ? 1 : 0;
			for (size_t Index = 0; Order == 0 && Index < std::min(Left.Inputs.size(), Right.Inputs.size()); ++Index)
				Order = Compare(Left.Inputs[Index], Right.Inputs[Index]);
			if (Order == 0) Order = Left.Inputs.size() < Right.Inputs.size() ? -1 : Left.Inputs.size() > Right.Inputs.size() ? 1 : 0;
			// Recursive calls can rehash; retain no map reference across them.
			if (Comparisons.size() < MaxComparisonEntries)
				Comparisons.emplace(Pair, A < B ? Order : -Order);
			return Order;
		};
		// Validation guarantees topological order, so all child keys already exist.
		for (size_t Index = 0; Index < Count; ++Index)
		{
			Keys[Index].Inputs = Nodes[Index].Inputs;
			if (IsCommutative(Nodes[Index].GetInstruction()) && Keys[Index].Inputs.size() == 2
				&& Compare(Keys[Index].Inputs[1], Keys[Index].Inputs[0]) < 0)
			{
				std::swap(Keys[Index].Inputs[0], Keys[Index].Inputs[1]);
				// Operand metadata must follow the canonical operand permutation.
				const auto Mask = Nodes[Index].ScalarBroadcastMask;
				Nodes[Index].ScalarBroadcastMask = ((Mask & 1u) << 1) | ((Mask & 2u) >> 1);
			}
			auto Header = Nodes[Index];
			Header.Inputs.clear();
			AppendIRNode(Keys[Index].Header, Header);
		}
		constexpr uint32 InvalidIndex = 0xffffffffu;
		std::vector<uint32> Indices(Count, InvalidIndex);
		MIR::FModule IR;
		IR.Domain = Input.IR.Domain;
		IR.AttributeRoots = Input.IR.AttributeRoots;
		for (const auto& Family : GetMaterialCustomOutputs())
			if (Family.ShadingModel == Input.StaticProperties.ShadingModel)
				for (const auto& Slot : Family.Outputs)
				{
					auto& Root = IR.GetCustomOutput(Slot.Id);
					const auto& Sources = Input.IR.CustomOutputRoots;
					const auto Source = std::ranges::find(Sources, Slot.Id, &MIR::FModule::FAttributeRoot::AttributeID);
					if (Source != Sources.end()) Root = *Source;
				}
		IR.bAggregateAttributes = Input.IR.bAggregateAttributes;
		IR.AggregateAttributesIndex = Input.IR.AggregateAttributesIndex;
		const auto HashKey = [](const FByteBuffer& Key) { return FXxHash64::HashBuffer(Key).HashValue; };
		std::unordered_map<FByteBuffer, uint32, decltype(HashKey)> PureValues;
		std::function<uint32(uint32)> Emit = [&](uint32 Index) -> uint32 {
			if (Indices[Index] != InvalidIndex) return Indices[Index];
			auto Node = Nodes[Index];
			Node.Inputs.clear();
			for (const auto Child : Keys[Index].Inputs) Node.Inputs.push_back(Emit(Child));
			const auto NewIndex = static_cast<uint32>(IR.Nodes.size());
			if (MIR::MatchesAny(Node.Instruction, MIR::FConstant{}, MIR::EParameter::Parameter, MIR::FSwizzle{})
				|| std::holds_alternative<MIR::FOperator>(Node.Instruction)
				|| std::holds_alternative<MIR::EComposite>(Node.Instruction))
			{
				// The header includes canonical immediates, result semantics and the
				// permuted broadcast mask. Operands now refer to canonical values.
				auto Key = std::move(Keys[Index].Header);
				for (const uint32 Child : Node.Inputs) AppendLittleEndian(Key, Child);
				const auto [Existing, Inserted] = PureValues.emplace(std::move(Key), NewIndex);
				if (!Inserted) return Indices[Index] = Existing->second;
			}
			IR.Nodes.push_back(std::move(Node));
			Indices[Index] = NewIndex;
			return NewIndex;
		};
		if (IR.bAggregateAttributes)
		{
			// Surface construction is lowered before normalization. Both authoring
			// modes share final-property filtering and reachability from this point.
			const auto& Surface = Nodes[IR.AggregateAttributesIndex];
			for (size_t Index = 0; Index < FMaterialAttributeDefinitionMap::GetDefinitions().size(); ++Index)
			{
				auto& Root = IR.GetAttribute(FMaterialAttributeDefinitionMap::GetDefinitions()[Index].Property);
				Root.bExpression = true;
				Root.ExpressionIndex = Index < Surface.Inputs.size() ? Surface.Inputs[Index] : 0;
				Root.bExpression = Index < Surface.Inputs.size();
			}
			IR.bAggregateAttributes = false;
		}
		{
			const auto Demanded = GetMaterialCompilationProperties(Input.StaticProperties, Selection.Names);
			for (auto& Root : IR.AttributeRoots)
				if (const auto* Definition = FMaterialAttributeDefinitionMap::Find(Root.AttributeID);
					Definition && !Demanded.contains(Definition->Property))
				{
					Root.bExpression = false;
					Root.Literal = Definition->DefaultValue;
				}

			IR.AggregateAttributesIndex = 0;
			for (auto* Roots : {&IR.AttributeRoots, &IR.CustomOutputRoots})
			{
				std::ranges::sort(*Roots, {}, &MIR::FModule::FAttributeRoot::AttributeID);
				for (auto& Root : *Roots)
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
		}

		for (const auto& Source : Input.Sources)
			if (Indices[Source.ExpressionIndex] != InvalidIndex)
			{
				auto Remapped = Source;
				Remapped.ExpressionIndex = Indices[Source.ExpressionIndex];
				Result.Sources.push_back(std::move(Remapped));
			}
		std::ranges::stable_sort(Result.Sources, {}, &MIR::FSource::ExpressionIndex);
		for (const auto& Node : IR.Nodes)
			if (MIR::Matches(Node.GetInstruction(), MIR::EParameter::Parameter) || MIR::Matches(Node.GetInstruction(), MIR::EParameter::TextureParameter))
			{
				const auto Parameter = std::ranges::find(Input.Parameters, Node.GetParameterId(), &FMaterialCompilerParameterDeclaration::Id);
				if (!std::ranges::contains(Result.ActiveParameters, Parameter->Id, &FMaterialCompilerParameterDeclaration::Id))
					Result.ActiveParameters.push_back(*Parameter);
			}
		for (const auto& Node : IR.Nodes)
			if (MIR::Matches(Node.GetInstruction(), MIR::FCollectionParameter{}))
			{
				const auto Reference = Node.GetCollectionParameter();
				const auto Collection = std::ranges::find(Input.Collections,
					Reference.CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
				if (!Reference.CollectionId.IsValid() || !Reference.ParameterId.IsValid()
					|| Collection == Input.Collections.end())
				{
					Result.Diagnostics.push_back(MakeNormalizationFailure(
						"Material IR parameter is missing or has an incompatible binding type."));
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
					Result.Diagnostics.push_back(MakeNormalizationFailure(
						"Material IR parameter is missing or has an incompatible binding type."));
					return Result;
				}
				if (!std::ranges::contains(Result.ActiveCollections,
					Reference.CollectionId, &FMaterialParameterCollectionLayout::CollectionId))
					Result.ActiveCollections.push_back(*Collection);
			}
		std::ranges::sort(Result.ActiveParameters, {}, &FMaterialCompilerParameterDeclaration::Id);
		std::ranges::sort(Result.ActiveCollections, {}, &FMaterialParameterCollectionLayout::CollectionId);
		auto Layout = CompileMaterialLayout(Result.ActiveParameters, Input.Environment.ResourceLimits);
		if (!Layout)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Layout.Validation.Error), Layout.Validation.ParameterId.IsValid() ? std::format(" [parameter {}]", Layout.Validation.ParameterId.ToString()) : "", Layout.Validation.FieldIndex)));
			return Result;
		}
		if (const auto Domain = ValidateMaterialEvaluationDomain(IR); !Domain)
		{ Result.Diagnostics.push_back(MakeNormalizationFailure(Domain.error())); return Result; }
		const auto Error = MIR::EncodeCanonical(IR, Result.CanonicalBytes);
		if (!Error)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(Error.error()));
			return Result;
		}
		Result.Layout = std::move(Layout.Layout);
		if (Input.Environment.BaseMaterialId.IsValid())
		{
			Result.Identity = BuildAuthoredShaderMapId(Input.Environment, Input.StaticProperties, Selection);
		}
		else
		{
			const auto Configuration = BuildMaterialConfigurationIdentity(Input.StaticProperties, Input.Environment,
				Result.ActiveCollections, Result.Layout, Selection);
			Result.Identity = BuildMaterialShaderMapIdentity(HashMaterialIdentity(Result.CanonicalBytes, Configuration), Selection, nullptr);
		}
		Result.IR = std::move(IR);
		Result.bSucceeded = Result.Identity.IsValid();
		if (!Result.bSucceeded) Result.Diagnostics.push_back(MakeNormalizationFailure("Material IR identity unexpectedly resolved to zero."));
		return Result;
	}

	auto MIR::EncodeCanonical(
		const MIR::FModule& IR,
		FByteBuffer& OutBytes) -> std::expected<void, std::string>
	{
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::EncodeCanonicalIR);
		OutBytes.clear();
		if (IR.Version != MIR::CurrentVersion
			|| IR.Nodes.size() > MaterialFunctionMaxExpandedNodes)
		{
			return std::unexpected("Material IR version, node count, or surface output count is invalid.");
		}
		constexpr std::string_view Domain = "DurinMaterialProgramIR";
		OutBytes.insert(OutBytes.end(),
			reinterpret_cast<const std::byte*>(Domain.data()),
			reinterpret_cast<const std::byte*>(Domain.data() + Domain.size()));
		OutBytes.push_back(std::byte{0});
		AppendLittleEndian(OutBytes, IR.Version);
		AppendLittleEndian(OutBytes, static_cast<uint32>(IR.Nodes.size()));
		for (const MIR::FNode& Node : IR.Nodes)
		{
			if (!Node.HasValidInstruction()
				|| MaterialBuildPrivate::EncodeInstruction(Node.Instruction) == MaterialBuildPrivate::InvalidInstructionNumber
				|| !IsValidMaterialValueSemantics(Node.GetSemantics()))
			{
				OutBytes.clear();
				return std::unexpected("Material IR contains an invalid instruction or value semantics.");
			}
			AppendIRNode(OutBytes, Node);
		}
		if (IR.Domain > EMaterialDomain::PostProcess)
		{ OutBytes.clear(); return std::unexpected("Unsupported material domain."); }
		AppendLittleEndian(OutBytes, IR.Domain);
		AppendLittleEndian(OutBytes, static_cast<uint8>(IR.bAggregateAttributes));
		AppendLittleEndian(OutBytes, IR.AggregateAttributesIndex);
		if (IR.bAggregateAttributes
			&& (IR.AggregateAttributesIndex >= IR.Nodes.size()
				|| IR.Nodes[IR.AggregateAttributesIndex].ResultType
					!= EMaterialProgramValueType::MaterialAttributes
				|| IR.Nodes[IR.AggregateAttributesIndex].SpatialKind
					!= EMaterialSpatialKind::None
				|| !MaterialStagesContain(
					IR.Nodes[IR.AggregateAttributesIndex].LegalStages,
					EMaterialEvaluationStage::Pixel)))
		{
			OutBytes.clear();
			return std::unexpected("Material IR aggregate Surface Root expression is invalid.");
		}
		if (IR.AttributeRoots.size() != FMaterialAttributeDefinitionMap::GetDefinitions().size())
		{
			OutBytes.clear();
			return std::unexpected("Material IR attribute schema is incomplete.");
		}
		for (const auto* Group : {&IR.AttributeRoots, &IR.CustomOutputRoots})
		{
			auto Roots = *Group;
			const bool Custom = Group == &IR.CustomOutputRoots;
			std::ranges::sort(Roots, {}, &MIR::FModule::FAttributeRoot::AttributeID);
			std::unordered_set<FGuid> Seen;
			AppendLittleEndian(OutBytes, uint32(Roots.size()));
			for (const auto& Input : Roots)
			{
				const auto* Field = FMaterialAttributeDefinitionMap::Find(Input.AttributeID);
				const auto* Slot = FindMaterialCustomOutputSlot(Input.AttributeID);
				const auto* Semantics = Custom ? (Slot ? &Slot->Semantics : nullptr) : (Field ? &Field->Semantics : nullptr);
				if (!Semantics || !Seen.insert(Input.AttributeID).second || Input.GetSemantics() != *Semantics
					|| !std::isfinite(Input.Literal.X) || !std::isfinite(Input.Literal.Y)
					|| !std::isfinite(Input.Literal.Z) || !std::isfinite(Input.Literal.W)
					|| (Input.bExpression && (Input.ExpressionIndex >= IR.Nodes.size() || IR.Nodes[Input.ExpressionIndex].ResultType != Input.Type)))
				{ OutBytes.clear(); return std::unexpected("Material IR attribute root is invalid."); }
				AppendGuid(OutBytes, Input.AttributeID);
				AppendLittleEndian(OutBytes, static_cast<uint8>(Input.bExpression));
				AppendLittleEndian(OutBytes, Input.ExpressionIndex);
				AppendLittleEndian(OutBytes, Input.Type);
				AppendLittleEndian(OutBytes, Input.LegalStages);
				AppendLittleEndian(OutBytes, Input.SpatialKind);
				AppendLittleEndian(OutBytes, Input.CoordinateSpace);
				AppendLiteral(OutBytes, Input.Literal);
			}
		}

		if (OutBytes.size() > MaterialProgramMaxCanonicalBytes)
		{
			OutBytes.clear();
			return std::unexpected("Material IR canonical bytes exceed the supported byte bound.");
		}
		return {};
	}

	// Both the pre-translation request and final map depend on the effective registered permutations.
	static auto CaptureShaderContracts(FResolvedMaterialShaders& Selection, const FMaterialStaticProperties& StaticProperties,
		const FMaterialCompilerEnvironment& Environment, EMaterialDomain Domain) -> void
	{
		const auto ShaderProperties = CanonicalizeMaterialShaderProperties(StaticProperties);
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::ResolveShaders);
		auto& Selected = Selection.Names;
		auto& Bytes = Selection.Contract;
		Selected = SelectMaterialShaderEntries(StaticProperties, Environment.bIncludeEditorPasses, Domain, &Environment);
		AppendLittleEndian(Bytes, static_cast<uint32>(Selected.size()));
		for (const auto& Name : Selected)
		{
			const auto& D = *FindMaterialShaderEntry(Name);
			AppendString(Bytes, D.ShaderType); AppendString(Bytes, D.Name); AppendString(Bytes, D.PassSource);
			auto& Entry = Selection.Entries[Name];
			Entry.SourceRoots = GetMaterialShaderSourceRoots(&D);
			const auto Parameters = BuildMaterialParameterSchema(Name, {}, {});
			const auto Schema = Parameters ? Parameters->Identity : FXxHash128{};
			AppendLittleEndian(Bytes, Schema.HashLow); AppendLittleEndian(Bytes, Schema.HashHigh);
			AppendLittleEndian(Bytes, static_cast<uint8>(D.Frequency)); AppendLittleEndian(Bytes, D.PermutationId);
			Entry.Macros = GetMaterialShaderCompilationOptions(Name, ShaderProperties, Domain, Environment).Macros;
			AppendLittleEndian(Bytes, uint32(Entry.Macros.size()));
			for (const auto& M : Entry.Macros) { AppendString(Bytes, M.Name); AppendLittleEndian(Bytes, uint8(M.Value.has_value())); if (M.Value) AppendString(Bytes, *M.Value); }
			if (D.VertexFactory) {
				const auto* VF = D.VertexFactory(); AppendString(Bytes, VF->GetName());
				for (const auto Module : VF->GetShaderDescription().ShaderModules) AppendString(Bytes, Module); AppendString(Bytes, VF->GetShaderDescription().MaterialEntryInclude);
			}
		}
	}

	auto BuildMaterialConfigurationIdentity(const FMaterialStaticProperties& StaticProperties,
		const FMaterialCompilerEnvironment& Environment, std::span<const FMaterialParameterCollectionLayout> ActiveCollections,
		const FMaterialRenderLayout& Layout, const FResolvedMaterialShaders& Selection) -> FXxHash128
	{
		FByteBuffer Bytes;
		const auto ShaderProperties = CanonicalizeMaterialShaderProperties(StaticProperties);
		if (Environment.BaseMaterialId.IsValid()) AppendGuid(Bytes, Environment.BaseMaterialId);
		AppendLittleEndian(Bytes, ShaderProperties.GeometryUsage);
		AppendLittleEndian(Bytes, ShaderProperties.PassUsage);
		AppendLittleEndian(Bytes, ShaderProperties.RefractionMethod);
		AppendLittleEndian(Bytes, std::bit_cast<uint32>(ShaderProperties.RefractionDepthBias));
		AppendLittleEndian(Bytes, uint8(Environment.bIncludeEditorPasses));
		AppendLittleEndian(Bytes, ShaderProperties.BlendMode);
		AppendLittleEndian(Bytes, ShaderProperties.ShadingModel);
		AppendLittleEndian(Bytes, CanonicalFloatBits(
			ShaderProperties.OpacityMaskThreshold));
		AppendLittleEndian(Bytes, MaterialProgramIdentitySchemaVersion);
		AppendLittleEndian(Bytes, MIR::CurrentVersion);
		AppendLittleEndian(Bytes, Environment.BuilderVersion);
		AppendLittleEndian(Bytes, Environment.AdapterVersion);
		AppendString(Bytes, Environment.CompilerIdentity);
		AppendString(Bytes, Environment.Target);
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
		// Static selection is already represented by the selected normalized MIR.
		// Do not salt the program identity with the request configuration itself:
		// distinct configurations that select identical code share one retained program.
		Bytes.insert(Bytes.end(), Selection.Contract.begin(), Selection.Contract.end());
		return FXxHash128::HashBuffer(Bytes);
	}

	auto HashMaterialIdentity(FByteView CanonicalIR, FXxHash128 Configuration) -> FXxHash128
	{
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::HashMaterialIdentity);
		FXxHash128Builder Hash;
		UpdateCanonicalHash(Hash, Configuration);
		Hash.Update(CanonicalIR);
		return Hash.Finalize();
	}

	static TAtomicSharedPtr<const std::function<void(std::string_view)>> EntryDependencyHashHook;
	auto MaterialBuildPrivate::SetEntryDependencyHashHookForTests(std::function<void(std::string_view)> Hook) -> void
	{
		EntryDependencyHashHook.Store(Hook ? std::make_shared<const std::function<void(std::string_view)>>(std::move(Hook)) : nullptr);
	}

	auto BuildAuthoredShaderMapId(const FMaterialCompilerEnvironment& Environment, const FMaterialStaticProperties& Properties,
		const FResolvedMaterialShaders& Selection) -> FMaterialShaderMapId
	{
		FBinaryWriter Key;
		Key.WriteString("Durin.AuthoredMaterialShaderMap.v2");
		Key.WriteHash128(BuildMaterialConfigurationIdentity(Properties, Environment, {}, {}, Selection));
		Key.WriteHash128(Environment.ExpressionDependencies);
		Key.WriteU8(uint8(Environment.Quality));
		Key.WriteU8(uint8(Environment.FeatureLevel));
		Key.WriteU32(static_cast<uint32>(Environment.StaticBools.size()));
		for (const auto& Value : Environment.StaticBools)
		{
			Key.WriteGuid(Value.DeclarationId);
			Key.WriteU8(Value.Value);
		}
		for (const auto& Dependency : Selection.Dependencies)
		{
			Key.WriteString(Dependency.VirtualPath);
			Key.WriteHash128(Dependency.ContentHash);
		}
		return {.Digest = FXxHash128::HashBuffer(Key.GetBytes())};
	}

	auto BuildMaterialShaderMapIdentity(FXxHash128 MaterialIdentity, const FResolvedMaterialShaders& Selection, std::vector<FMaterialCompiledShader>* Stages,
		const FMaterialShaderMap* Previous) -> FMaterialShaderMapId
	{
		const auto& Entries = Selection.Names;
		FXxHash128Builder Map;
		UpdateCanonicalHashString(Map, "DurinMaterialShaderMap");
		UpdateCanonicalHash(Map, MaterialIdentity);
		UpdateCanonicalHash(Map, uint64(Entries.size()));
		const bool CanReuse = Previous && Previous->MaterialIdentity == MaterialIdentity
			&& Previous->RequiredEntries == Entries;
		std::set<std::string_view> Changed;
		if (CanReuse)
		{
			const auto MarkDifferences = [&](const auto& From, const auto& To) {
				for (const auto& Root : From)
				{
					const auto It = std::ranges::lower_bound(To, Root.VirtualPath, {}, &FMaterialCompilerDependency::VirtualPath);
					if (It == To.end() || *It != Root) Changed.insert(Root.VirtualPath);
				}
			};
			MarkDifferences(Selection.Dependencies, Previous->Dependencies);
			MarkDifferences(Previous->Dependencies, Selection.Dependencies);
		}
		if (Stages) Stages->clear();
		for (const auto& Name : Entries)
		{
			const auto* Entry = FindMaterialShaderEntry(Name);
			const auto& Resolved = Selection.Entries.at(Name);
			const auto* Prior = CanReuse ? Previous->FindCompiledShader(Name) : nullptr;
			FXxHash128 Fingerprint;
			if (Prior && !Prior->DependencyHash.IsZero() && !Changed.contains(MaterialEnvironmentPath)
				&& std::ranges::none_of(Resolved.SourceRoots, [&](const auto& Path) { return Changed.contains(Path); }))
				Fingerprint = Prior->DependencyHash;
			else
			{
				if (const auto Hook = EntryDependencyHashHook.Load()) (*Hook)(Entry->Name);
				FXxHash128Builder Hash;
				for (const auto Index : Resolved.SourceTrees)
				{
					const auto& Root = Selection.Dependencies[Index];
					UpdateCanonicalHashString(Hash, Root.VirtualPath);
					UpdateCanonicalHash(Hash, Root.ContentHash);
				}
				Fingerprint = Hash.Finalize();
			}
			UpdateCanonicalHash(Map, Fingerprint);
			if (Stages) Stages->push_back({.ShaderType = Name, .DependencyHash = Fingerprint});
		}
		if (Stages) std::ranges::sort(*Stages, {}, &FMaterialCompiledShader::ShaderType);
		// Explicit caller roots also participate when no entry declares them.
		for (const auto Index : Selection.ExplicitDependencies)
		{
			const auto& Root = Selection.Dependencies[Index];
			UpdateCanonicalHashString(Map, Root.VirtualPath);
			UpdateCanonicalHash(Map, Root.ContentHash);
		}
		return {.Digest = Map.Finalize()};
	}

	auto BuildMaterialProgramIdentity(const FMaterialStaticProperties& StaticProperties,
		const FMaterialCompilerEnvironment& Environment, std::span<const FMaterialParameterCollectionLayout> Collections,
		FByteView CanonicalIR, const FMaterialRenderLayout& Layout, EMaterialDomain Domain) -> FMaterialShaderMapId
	{
		const auto Selection = ResolveMaterialShaders(StaticProperties, Environment, Domain);
		const auto Configuration = BuildMaterialConfigurationIdentity(StaticProperties, Environment, Collections, Layout, *Selection);
		return BuildMaterialShaderMapIdentity(HashMaterialIdentity(CanonicalIR, Configuration), *Selection, nullptr);
	}

	auto BuildMaterialProgramIdentity(const MIR::FCompilerInput& Input,
		FByteView CanonicalIR, const FMaterialRenderLayout& Layout) -> FMaterialShaderMapId
	{
		if (Input.Environment.BaseMaterialId.IsValid())
		{
			const auto Selection = ResolveMaterialShaders(Input.StaticProperties, Input.Environment, Input.IR.Domain);
			return BuildAuthoredShaderMapId(Input.Environment, Input.StaticProperties, *Selection);
		}
		return BuildMaterialProgramIdentity(Input.StaticProperties, Input.Environment, Input.Collections, CanonicalIR, Layout, Input.IR.Domain);
	}

}
