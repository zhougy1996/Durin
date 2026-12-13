#include "MaterialInstructionEncoding.h"
#include "Templates/AtomicSharedPtr.h"
#include "VertexFactory.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialBindingSchema.h"
#include "MaterialTranslatedProgram.h"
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

		struct FCanonicalIRSize
		{
			size_t Bytes = 0;

			auto Add(size_t Count, size_t Width = 1) -> void
			{
				constexpr size_t Limit = MaterialProgramMaxCanonicalBytes;
				// Saturate before multiplication, including for malformed variable-length fields.
				if (Bytes > Limit || Count > (Limit - Bytes) / Width)
					Bytes = Limit + 1;
				else
					Bytes += Count * Width;
			}
		};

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

		template <typename TValue>
		auto AppendLittleEndian(FCanonicalIRSize& Size, TValue) -> void
			requires std::is_integral_v<TValue> || std::is_enum_v<TValue>
		{
			Size.Add(sizeof(typename TCanonicalIntegerType<TValue>::Type));
		}

		auto AppendIRText(FByteBuffer& Bytes, std::string_view Text) -> void
		{
			for (const char Ch : Text) Bytes.push_back(static_cast<std::byte>(Ch));
		}

		auto AppendIRText(FCanonicalIRSize& Size, std::string_view Text) -> void
		{
			Size.Add(Text.size());
		}

		auto AppendIRInputs(FByteBuffer& Bytes, std::span<const uint32> Inputs) -> void
		{
			for (const uint32 Input : Inputs) AppendLittleEndian(Bytes, Input);
		}

		auto AppendIRInputs(FCanonicalIRSize& Size, std::span<const uint32> Inputs) -> void
		{
			Size.Add(Inputs.size(), sizeof(uint32));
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

		template <typename TSink>
		auto AppendGuid(TSink& Bytes, const FGuid& Guid) -> void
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

		template <typename TSink>
		auto AppendLiteral(
			TSink& Bytes,
			const FMaterialProgramLiteral& Literal) -> void
		{
			AppendLittleEndian(Bytes, CanonicalFloatBits(Literal.X));
			AppendLittleEndian(Bytes, CanonicalFloatBits(Literal.Y));
			AppendLittleEndian(Bytes, CanonicalFloatBits(Literal.Z));
			AppendLittleEndian(Bytes, CanonicalFloatBits(Literal.W));
		}

		template <typename TSink>
		auto AppendIRNode(
			TSink& Bytes,
			const MIR::FNode& Node,
			std::span<const uint32> Inputs) -> void
		{
			AppendLittleEndian(Bytes, MaterialBuildPrivate::EncodeInstruction(Node.Instruction));
			AppendLittleEndian(Bytes, Node.ResultType);
			AppendLittleEndian(Bytes, Node.LegalStages);
			AppendLittleEndian(Bytes, Node.ScalarBroadcastMask);
			AppendLittleEndian(Bytes, static_cast<uint32>(Inputs.size()));
			AppendIRInputs(Bytes, Inputs);
			AppendLiteral(Bytes, Node.GetLiteral());
			const auto* Name = Node.GetParameterName();
			AppendLittleEndian(Bytes, static_cast<uint32>(Name ? Name->size() : 0));
			if (Name) AppendIRText(Bytes, *Name);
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
			if (const auto* Call = std::get_if<MIR::FShaderFunctionCall>(&Node.Instruction))
				AppendIRText(Bytes, Call->GetIdentity());
		}

		template <typename TSink>
		auto AppendIRNode(TSink& Bytes, const MIR::FNode& Node) -> void
		{
			AppendIRNode(Bytes, Node, Node.Inputs);
		}

		template <typename TSink>
		auto AppendIRHeader(TSink& Bytes, const MIR::FModule& IR) -> void
		{
			AppendIRText(Bytes, "DurinMaterialProgramIR");
			AppendLittleEndian(Bytes, uint8{0});
			AppendLittleEndian(Bytes, IR.Version);
			AppendLittleEndian(Bytes, static_cast<uint32>(IR.Nodes.size()));
		}

		template <typename TSink>
		auto AppendIRDomain(TSink& Bytes, const MIR::FModule& IR) -> void
		{
			AppendLittleEndian(Bytes, IR.Domain);
			AppendLittleEndian(Bytes, static_cast<uint8>(IR.bAggregateAttributes));
			AppendLittleEndian(Bytes, IR.AggregateAttributesIndex);
		}

		template <typename TSink>
		auto AppendIRRoot(TSink& Bytes, const MIR::FModule::FAttributeRoot& Root) -> void
		{
			AppendGuid(Bytes, Root.AttributeID);
			AppendLittleEndian(Bytes, static_cast<uint8>(Root.bExpression));
			AppendLittleEndian(Bytes, Root.ExpressionIndex);
			AppendLittleEndian(Bytes, Root.Type);
			AppendLittleEndian(Bytes, Root.LegalStages);
			AppendLiteral(Bytes, Root.Literal);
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
		Options.Macros.emplace_back("DURIN_MATERIAL_TWO_SIDED", Properties.bTwoSided ? "1" : "0");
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
			const auto& Entry = *FindMaterialShaderEntry(Name.ShaderType);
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

	static auto ResolveMaterialGraphRoots(FResolvedMaterialShaders& Selection, const FMaterialStaticProperties& Properties,
		const FMaterialCompilerEnvironment& Environment, EMaterialDomain Domain) -> void;
	static auto ValidateMaterialCompilerEnvironment(const MIR::FCompilerInput& Input) -> std::string;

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
						if (!std::ranges::contains(Selection.Names, Descriptor.ShaderType, &FMaterialShaderVariant::ShaderType))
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

	static constexpr std::string_view GMaterialCompilerEnvironmentPath = "/Engine/MaterialCompilerEnvironment";

	auto StartMaterialCompilerEnvironmentWarmup() -> void
	{
		if (auto* ShaderBuild = IShaderBuildModule::Get())
			ShaderBuild->StartSourceTreeWarmup(GMaterialCompilerEnvironmentPath,
				MakeMaterialShaderMacroOptions(FShaderCompileOptions{}.Target, {.OpacityMaskThreshold = 0.5f}));
	}

	static auto BuildCompilerEnvironment(FMaterialCompilerEnvironment& OutEnvironment, std::optional<FShaderTargetIdentity> Target,
		const FMaterialStaticProperties* Properties, EMaterialDomain Domain, const FMaterialCompilationConfiguration* Configuration,
		bool IncludeEditor, FMaterialShaderSelection* Selection = nullptr, const DMaterialInterface* Material = nullptr) -> std::expected<void, std::string>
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
		auto* ShaderBuild = IShaderBuildModule::Get();
		if (!ShaderBuild) return std::unexpected("ShaderBuild module is unavailable.");
		auto BaseTree = ShaderBuild->BuildSourceTree(GMaterialCompilerEnvironmentPath, Options);
		if (!BaseTree) return std::unexpected(std::move(BaseTree.error()));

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
			if (std::ranges::binary_search(Base.DependencyPaths, Root)) continue;
			FShaderSourceDependencyFingerprint Extra;
			if (auto R = ShaderBuild->BuildSourceTreeFingerprint(Root, Options, Extra); !R) return std::unexpected(R.error());
			Environment.Dependencies.push_back({Extra.VirtualPath, Extra.ContentHash});
		}
		// File-backed functions contribute to both the authored key and the Cook recipe.
		if (Material)
			if (auto Result = ResolveMaterialExpressionDependencies(*Material, Environment); !Result) return Result;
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
		const FMaterialCompilationConfiguration& Configuration, FMaterialShaderSelection& Selection, std::optional<FShaderTargetIdentity> CookTarget) -> std::expected<void, std::string>
	{
		FResolvedMaterialProperties Resolved;
		if (auto Result = ResolveMaterialProperties(Material, Resolved); !Result) return Result;
		const auto* Root = Cast<DMaterial>(ResolveObjectKey(Resolved.Root));
		if (!Root) return std::unexpected("Material compiler root is unavailable.");
		return BuildCompilerEnvironment(OutEnvironment, CookTarget, &Resolved.Properties, Root->GetDomain(),
			&Configuration, !CookTarget, &Selection, &Material);
	}

	auto ValidateMaterialCompileRequest(const MIR::FCompilerInput& Input) -> std::string
	{
		if (auto Error = ValidateMaterialCompilerEnvironment(Input); !Error.empty()) return Error;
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

	static auto ValidateMaterialCompilerEnvironment(const MIR::FCompilerInput& Input) -> std::string
	{
		const auto StaticPropertiesError = ValidateMaterialStaticProperties(
			Input.StaticProperties);
		if (!StaticPropertiesError)
		{
			return StaticPropertiesError.error();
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
			return "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.";
		}
		if (!IsSupportedMaterialQualityLevel(Input.Environment.Quality)
			|| !IsSupportedMaterialFeatureLevel(Input.Environment.FeatureLevel)
			|| Input.Environment.StaticBools.size() > MaterialMaxStaticBoolDeclarations
			|| !std::ranges::is_sorted(Input.Environment.StaticBools, {},
				&FMaterialCompilerEnvironment::FStaticBoolValue::DeclarationId))
		{
			return "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.";
		}
		for (size_t Index = 0; Index < Input.Environment.StaticBools.size(); ++Index)
			if (!Input.Environment.StaticBools[Index].DeclarationId.IsValid()
				|| (Index && Input.Environment.StaticBools[Index - 1].DeclarationId
					== Input.Environment.StaticBools[Index].DeclarationId))
			{
				return "Material compiler environment identity, target, pass contract, or dependency bounds are invalid.";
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
				return "Material compiler dependency manifest contains an invalid entry.";
			}
			for (size_t Other = 0; Other < Index; ++Other)
				if (Input.Environment.Dependencies[Other].VirtualPath
					== Dependency.VirtualPath)
				{
					return "Material compiler dependency manifest contains a duplicate virtual path.";
				}
		}

		return {};
	}

	namespace MIR { static auto NormalizeSelectedGraph(const FCompilerInput& Input, const FMaterialGraphRoots& Roots) -> FNormalizationResult; }

	auto MIR::NormalizeSelectedGraph(const FCompilerInput& Input, const FMaterialGraphRoots& Roots) -> FNormalizationResult
	{
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::Normalize);
		FNormalizationResult Result;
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
		const auto Count = Nodes.size();
		std::vector<FByteBuffer> KeyHeaders(Count);
		// Memoization is optional: cap entries linearly even for adversarial DAGs.
		std::unordered_map<uint64, int8> Comparisons;
		const size_t MaxComparisonEntries = Count * 8;
		std::function<int8(uint32, uint32)> Compare = [&](uint32 A, uint32 B) -> int8 {
			if (A == B) return 0;
			const uint64 Pair = (uint64(std::min(A, B)) << 32) | std::max(A, B);
			if (const auto Cached = Comparisons.find(Pair); Cached != Comparisons.end())
				return A < B ? Cached->second : -Cached->second;
			const auto HeaderOrder = KeyHeaders[A] <=> KeyHeaders[B];
			int8 Order = HeaderOrder < 0 ? -1 : HeaderOrder > 0 ? 1 : 0;
			const auto& LeftInputs = Nodes[A].Inputs;
			const auto& RightInputs = Nodes[B].Inputs;
			for (size_t Index = 0; Order == 0 && Index < std::min(LeftInputs.size(), RightInputs.size()); ++Index)
				Order = Compare(LeftInputs[Index], RightInputs[Index]);
			if (Order == 0) Order = LeftInputs.size() < RightInputs.size() ? -1 : LeftInputs.size() > RightInputs.size() ? 1 : 0;
			// Recursive calls can rehash; retain no map reference across them.
			if (Comparisons.size() < MaxComparisonEntries)
				Comparisons.emplace(Pair, A < B ? Order : -Order);
			return Order;
		};
		// Validation guarantees topological order, so all child keys already exist.
		for (size_t Index = 0; Index < Count; ++Index)
		{
			auto& Node = Nodes[Index];
			if (IsCommutative(Node.GetInstruction()) && Node.Inputs.size() == 2
				&& Compare(Node.Inputs[1], Node.Inputs[0]) < 0)
			{
				std::swap(Node.Inputs[0], Node.Inputs[1]);
				// Operand metadata must follow the canonical operand permutation.
				const auto Mask = Node.ScalarBroadcastMask;
				Node.ScalarBroadcastMask = ((Mask & 1u) << 1) | ((Mask & 2u) >> 1);
			}
			auto& Header = KeyHeaders[Index];
			// Child indices follow the header once their values have been canonicalized.
			FCanonicalIRSize HeaderSize;
			AppendIRNode(HeaderSize, Node, {});
			Header.reserve(HeaderSize.Bytes + Node.Inputs.size() * sizeof(uint32));
			AppendIRNode(Header, Node, {});
		}
		constexpr uint32 InvalidIndex = 0xffffffffu;
		std::vector<uint32> Indices(Count, InvalidIndex);
		MIR::FModule IR;
		IR.Domain = Input.IR.Domain;
		IR.AttributeRoots = Input.IR.AttributeRoots;
		for (const auto& Family : Roots.RequiredCustomOutputs)
			for (const auto& Slot : Family.Outputs)
			{
				const auto& Sources = Input.IR.CustomOutputRoots;
				const auto Source = std::ranges::find(Sources, Slot.Id, &MIR::FModule::FAttributeRoot::AttributeID);
				if (Source != Sources.end()) IR.CustomOutputRoots.push_back(*Source);
				else IR.CustomOutputRoots.push_back({.AttributeID = Slot.Id, .Type = Slot.Semantics.Type,
					.LegalStages = Slot.Semantics.Stages, .Literal = Slot.DefaultValue});
			}
		IR.bAggregateAttributes = Input.IR.bAggregateAttributes;
		IR.AggregateAttributesIndex = Input.IR.AggregateAttributesIndex;
		const auto HashKey = [](const FByteBuffer& Key) { return FXxHash64::HashBuffer(Key).HashValue; };
		std::unordered_map<FByteBuffer, uint32, decltype(HashKey)> PureValues;
		std::function<uint32(uint32)> Emit = [&](uint32 Index) -> uint32 {
			if (Indices[Index] != InvalidIndex) return Indices[Index];
			auto Node = Nodes[Index];
			Node.Inputs.clear();
			for (const auto Child : Nodes[Index].Inputs) Node.Inputs.push_back(Emit(Child));
			const auto NewIndex = static_cast<uint32>(IR.Nodes.size());
			if (MIR::MatchesAny(Node.Instruction, MIR::FConstant{}, MIR::EParameter::Parameter, MIR::FSwizzle{})
				|| std::holds_alternative<MIR::FShaderFunctionCall>(Node.Instruction)
				|| std::holds_alternative<MIR::FOperator>(Node.Instruction)
				|| std::holds_alternative<MIR::EComposite>(Node.Instruction))
			{
				// The header includes canonical immediates, result semantics and the
				// permuted broadcast mask. Operands now refer to canonical values.
				auto Key = std::move(KeyHeaders[Index]);
				AppendIRInputs(Key, Node.Inputs);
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
			for (auto& Root : IR.AttributeRoots)
				if (const auto* Definition = FMaterialAttributeDefinitionMap::Find(Root.AttributeID);
					Definition && !Roots.Attributes.contains(Root.AttributeID))
				{
					Root.bExpression = false;
					Root.Literal = Definition->DefaultValue;
				}

			IR.AggregateAttributesIndex = 0;
			for (auto* RootGroup : {&IR.AttributeRoots, &IR.CustomOutputRoots})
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
		}

		for (uint32 Ordinal = 0; Ordinal < Input.Sources.size(); ++Ordinal)
		{
			const auto& Source = Input.Sources[Ordinal];
			const auto Expression = Indices[Source.ExpressionIndex];
			if (Expression == InvalidIndex) continue;
			auto& Remapped = Result.Sources.emplace_back(Source);
			Remapped.SourceOrdinal = Ordinal;
			Remapped.ExpressionIndex = Expression;
		}
		std::ranges::stable_sort(Result.Sources, {}, &MIR::FSource::ExpressionIndex);
		if (const auto Domain = ValidateMaterialEvaluationDomain(IR); !Domain)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(Domain.error()));
			return Result;
		}
		Result.IR = std::move(IR);
		Result.bSucceeded = true;
		return Result;
	}

	auto MIR::Normalize(const FCompilerInput& Input) -> FNormalizationResult
	{
		if (const auto Valid = ValidateMaterialConfiguration(Input.IR.Domain, Input.StaticProperties); !Valid)
			return {.Diagnostics = {MakeNormalizationFailure(Valid.error())}};
		FResolvedMaterialShaders Selection;
		ResolveMaterialGraphRoots(Selection, Input.StaticProperties, Input.Environment, Input.IR.Domain);
		return NormalizeSelectedGraph(Input, Selection.GraphRoots);
	}

	auto PrepareMaterialProgram(const MIR::FCompilerInput& Input) -> FMaterialProgramPreparationResult
	{
		return PrepareMaterialProgram(Input, *ResolveMaterialShaders(Input.StaticProperties, Input.Environment, Input.IR.Domain), nullptr);
	}

	auto PrepareMaterialProgram(const MIR::FCompilerInput& Input, const FResolvedMaterialShaders& Selection,
		std::vector<FMaterialCompiledShader>* Stages) -> FMaterialProgramPreparationResult
	{
		FMaterialProgramPreparationResult Result;
		if (auto Error = ValidateMaterialCompilerEnvironment(Input); !Error.empty())
			return {.Diagnostics = {MakeNormalizationFailure(std::move(Error))}};
		if (const auto Valid = ValidateMaterialConfiguration(Input.IR.Domain, Input.StaticProperties); !Valid)
			return {.Diagnostics = {MakeNormalizationFailure(Valid.error())}};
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
		auto Graph = MIR::NormalizeSelectedGraph(Input, Selection.GraphRoots);
		if (!Graph) return {.Diagnostics = std::move(Graph.Diagnostics)};
		auto& IR = Graph.IR;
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
		const auto Error = MIR::EncodeCanonical(IR, Result.CanonicalBytes);
		if (!Error)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(Error.error()));
			return Result;
		}
		Result.Layout = std::move(Layout.Layout);
		Result.ConfigurationIdentity = BuildMaterialConfigurationIdentity(Input.StaticProperties, Input.Environment,
			Result.ActiveCollections, Result.Layout, Selection);
		Result.MaterialIdentity = HashMaterialIdentity(Result.CanonicalBytes, Result.ConfigurationIdentity);
		Result.Identity = ResolveMaterialShaderMapIdentity(Input.Environment, Input.StaticProperties, Result.MaterialIdentity, Selection, Stages);
		Result.IR = std::move(IR);
		Result.Sources = std::move(Graph.Sources);
		Result.bSucceeded = Result.Identity.IsValid();
		if (!Result.bSucceeded) Result.Diagnostics.push_back(MakeNormalizationFailure("Material IR identity unexpectedly resolved to zero."));
		return Result;
	}

	auto MaterialBuildPrivate::ValidateCanonicalIR(const MIR::FModule& IR) -> std::expected<size_t, std::string>
	{
		if (IR.Version != MaterialProgramFormatVersion || IR.Nodes.size() > MaterialFunctionMaxExpandedNodes)
			return std::unexpected("Material IR version, node count, or surface output count is invalid.");

		FCanonicalIRSize Size;
		AppendIRHeader(Size, IR);
		for (const auto& Node : IR.Nodes)
		{
			if (!Node.HasValidInstruction()
				|| EncodeInstruction(Node.Instruction) == InvalidInstructionNumber
				|| !IsValidMaterialValueSemantics(Node.GetSemantics()))
				return std::unexpected("Material IR contains an invalid instruction or value semantics.");
			AppendIRNode(Size, Node);
		}

		if (IR.Domain > EMaterialDomain::PostProcess)
			return std::unexpected("Unsupported material domain.");
		AppendIRDomain(Size, IR);
		if (IR.bAggregateAttributes
			&& (IR.AggregateAttributesIndex >= IR.Nodes.size()
				|| IR.Nodes[IR.AggregateAttributesIndex].ResultType != EMaterialProgramValueType::MaterialAttributes
				|| !MaterialStagesContain(IR.Nodes[IR.AggregateAttributesIndex].LegalStages, EMaterialEvaluationStage::Pixel)))
			return std::unexpected("Material IR aggregate Surface Root expression is invalid.");
		if (IR.AttributeRoots.size() != FMaterialAttributeDefinitionMap::GetDefinitions().size())
			return std::unexpected("Material IR attribute schema is incomplete.");

		for (const auto* Group : {&IR.AttributeRoots, &IR.CustomOutputRoots})
		{
			const auto& Roots = *Group;
			const bool bCustom = Group == &IR.CustomOutputRoots;
			std::unordered_set<FGuid> Seen;
			AppendLittleEndian(Size, uint32(Roots.size()));
			for (const auto& Root : Roots)
			{
				const auto* Field = bCustom ? nullptr : FMaterialAttributeDefinitionMap::Find(Root.AttributeID);
				const auto* Slot = bCustom ? FindMaterialCustomOutputSlot(Root.AttributeID) : nullptr;
				const auto* Semantics = Field ? &Field->Semantics : Slot ? &Slot->Semantics : nullptr;
				if (!Semantics || !Seen.insert(Root.AttributeID).second || Root.GetSemantics() != *Semantics
					|| !std::isfinite(Root.Literal.X) || !std::isfinite(Root.Literal.Y)
					|| !std::isfinite(Root.Literal.Z) || !std::isfinite(Root.Literal.W)
					|| (Root.bExpression && (Root.ExpressionIndex >= IR.Nodes.size() || IR.Nodes[Root.ExpressionIndex].ResultType != Root.Type)))
					return std::unexpected("Material IR attribute root is invalid.");
				AppendIRRoot(Size, Root);
			}
		}

		if (Size.Bytes > MaterialProgramMaxCanonicalBytes)
			return std::unexpected("Material IR canonical bytes exceed the supported byte bound.");
		return Size.Bytes;
	}

	auto MIR::EncodeCanonical(const MIR::FModule& IR, FByteBuffer& OutBytes) -> std::expected<void, std::string>
	{
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::EncodeCanonicalIR);
		OutBytes.clear();
		const auto Size = MaterialBuildPrivate::ValidateCanonicalIR(IR);
		if (!Size) return std::unexpected(Size.error());

		OutBytes.reserve(*Size);
		AppendIRHeader(OutBytes, IR);
		for (const auto& Node : IR.Nodes) AppendIRNode(OutBytes, Node);
		AppendIRDomain(OutBytes, IR);
		for (const auto* Group : {&IR.AttributeRoots, &IR.CustomOutputRoots})
		{
			auto Roots = *Group;
			std::ranges::sort(Roots, {}, &MIR::FModule::FAttributeRoot::AttributeID);
			AppendLittleEndian(OutBytes, uint32(Roots.size()));
			for (const auto& Root : Roots) AppendIRRoot(OutBytes, Root);
		}
		check(OutBytes.size() == *Size);
		return {};
	}

	static auto ResolveMaterialGraphRoots(FResolvedMaterialShaders& Selection, const FMaterialStaticProperties& Properties,
		const FMaterialCompilerEnvironment& Environment, EMaterialDomain Domain) -> void
	{
		Selection.Names = SelectMaterialShaderEntries(Properties, Environment.bIncludeEditorPasses, Domain, &Environment);
		for (const auto& Family : GetMaterialCustomOutputs())
			if (Family.ShadingModel == Properties.ShadingModel)
				Selection.GraphRoots.RequiredCustomOutputs.push_back(Family);
		for (const auto& Name : Selection.Names)
		{
			auto& Roots = Selection.Entries[Name].Roots;
			Roots = ResolveMaterialEntryRoots(*FindMaterialShaderEntry(Name.ShaderType), Properties);
			Selection.GraphRoots.Attributes.insert(Roots.Attributes.begin(), Roots.Attributes.end());
		}
	}

	// Both the pre-translation request and final map depend on the effective registered permutations.
	static auto CaptureShaderContracts(FResolvedMaterialShaders& Selection, const FMaterialStaticProperties& StaticProperties,
		const FMaterialCompilerEnvironment& Environment, EMaterialDomain Domain) -> void
	{
		const auto ShaderProperties = CanonicalizeMaterialShaderProperties(StaticProperties);
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::ResolveShaders);
		ResolveMaterialGraphRoots(Selection, StaticProperties, Environment, Domain);
		auto& Bytes = Selection.Contract;
		AppendLittleEndian(Bytes, static_cast<uint32>(Selection.Names.size()));
		for (const auto& Name : Selection.Names)
		{
			const auto& D = *FindMaterialShaderEntry(Name.ShaderType);
			AppendString(Bytes, D.ShaderType); AppendString(Bytes, D.Name); AppendString(Bytes, D.PassSource);
			auto& Entry = Selection.Entries.at(Name);
			Entry.SourceRoots = GetMaterialShaderSourceRoots(&D);
			const auto Parameters = BuildMaterialParameterSchema(Name.ShaderType, {}, {});
			const auto Schema = Parameters ? Parameters->Identity : FXxHash128{};
			AppendLittleEndian(Bytes, Schema.HashLow); AppendLittleEndian(Bytes, Schema.HashHigh);
			AppendLittleEndian(Bytes, static_cast<uint8>(D.Frequency)); AppendLittleEndian(Bytes, Name.PermutationId);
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
		AppendLittleEndian(Bytes, ShaderProperties.GeometryUsage);
		AppendLittleEndian(Bytes, ShaderProperties.PassUsage);
		AppendLittleEndian(Bytes, ShaderProperties.RefractionMethod);
		AppendLittleEndian(Bytes, std::bit_cast<uint32>(ShaderProperties.RefractionDepthBias));
		AppendLittleEndian(Bytes, uint8(Environment.bIncludeEditorPasses));
		AppendLittleEndian(Bytes, ShaderProperties.BlendMode);
		AppendLittleEndian(Bytes, ShaderProperties.ShadingModel);
		AppendLittleEndian(Bytes, uint8(ShaderProperties.bTwoSided));
		AppendLittleEndian(Bytes, CanonicalFloatBits(
			ShaderProperties.OpacityMaskThreshold));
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
		Key.WriteString("Durin.AuthoredMaterialShaderMap.v3");
		Key.WriteGuid(Environment.BaseMaterialId);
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

	template<class F>
	static auto VisitMaterialStageDependencies(FXxHash128 MaterialIdentity, const FResolvedMaterialShaders& Selection,
		const FMaterialShaderMap* Previous, F Visit) -> void
	{
		const auto& Entries = Selection.Names;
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
		for (const auto& Name : Entries)
		{
			const auto* Entry = FindMaterialShaderEntry(Name.ShaderType);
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
			Visit(Name, Fingerprint);
		}
	}

	auto ResolveMaterialShaderMapIdentity(const FMaterialCompilerEnvironment& Environment, const FMaterialStaticProperties& Properties,
		FXxHash128 MaterialIdentity, const FResolvedMaterialShaders& Selection, std::vector<FMaterialCompiledShader>* Stages,
		const FMaterialShaderMap* Previous) -> FMaterialShaderMapId
	{
		if (Stages) Stages->clear();
		const auto CollectStage = [&](const FMaterialShaderVariant& Name, FXxHash128 Fingerprint) {
			if (Stages) Stages->push_back({.Variant = Name, .DependencyHash = Fingerprint});
		};
		FMaterialShaderMapId Id;
		if (Environment.BaseMaterialId.IsValid())
		{
			Id = BuildAuthoredShaderMapId(Environment, Properties, Selection);
			if (Stages) VisitMaterialStageDependencies(MaterialIdentity, Selection, Previous, CollectStage);
		}
		else
		{
			FXxHash128Builder Map;
			UpdateCanonicalHashString(Map, "DurinMaterialShaderMap");
			UpdateCanonicalHash(Map, MaterialIdentity);
			UpdateCanonicalHash(Map, uint64(Selection.Names.size()));
			VisitMaterialStageDependencies(MaterialIdentity, Selection, Previous, [&](const auto& Name, FXxHash128 Fingerprint) {
				UpdateCanonicalHash(Map, Fingerprint);
				CollectStage(Name, Fingerprint);
			});
			// Explicit caller roots also participate when no entry declares them.
			for (const auto Index : Selection.ExplicitDependencies)
			{
				const auto& Root = Selection.Dependencies[Index];
				UpdateCanonicalHashString(Map, Root.VirtualPath);
				UpdateCanonicalHash(Map, Root.ContentHash);
			}
			Id.Digest = Map.Finalize();
		}
		if (Stages) std::ranges::sort(*Stages, {}, &FMaterialCompiledShader::Variant);
		return Id;
	}
}
