#include "MaterialInstructionEncoding.h"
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

	static auto GetMaterialShaderSourceRoots(const FMaterialShaderEntryDescriptor* Entry = nullptr, const FVertexFactoryType* Factory = nullptr) -> std::vector<std::string>
	{
		std::set<std::string> ExtraRoots;
		const auto AddEntry = [&](const FMaterialShaderEntryDescriptor& D) {
			if (!D.PassSource.empty()) ExtraRoots.insert("/Engine/" + std::string(D.PassSource));
			if (!D.VertexFactory) return;
			const auto& VF = (Factory ? Factory : D.VertexFactory())->GetShaderDescription();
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
		const auto Selection = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
		return NormalizeSelectedGraph(Input, Selection->GraphRoots);
	}

	auto PrepareMaterialProgram(const MIR::FCompilerInput& Input) -> FMaterialProgramPreparationResult
	{
		if (auto Error = ValidateMaterialCompilerEnvironment(Input, Input.Environment); !Error.empty())
			return {.Diagnostics = {MakeNormalizationFailure(std::move(Error))}};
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
			return {.Diagnostics = {MakeNormalizationFailure(Valid.error())}};
		if (Input.Collections.size() > MaterialParameterCollectionMaxPerMaterial)
		{
			Result.Diagnostics.push_back(MakeNormalizationFailure(
				"IR parameter declaration count exceeds its bound."));
			return Result;
		}
		if (Input.Collections.size() + 5 > Environment.ResourceLimits.UniformBuffers)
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
					Environment.ResourceLimits))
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
		auto Layout = CompileMaterialLayout(Result.ActiveParameters, Environment.ResourceLimits);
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
		Result.ConfigurationIdentity = BuildMaterialConfigurationIdentity(Environment,
			Result.ActiveCollections, Result.Layout, Selection);
		Result.MaterialIdentity = HashMaterialIdentity(Result.CanonicalBytes, Result.ConfigurationIdentity);
		Result.IR = std::move(IR);
		Result.Sources = std::move(Graph.Sources);
		Result.bSucceeded = true;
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
			Entry.SourceRoots = GetMaterialShaderSourceRoots(&D, Entry.Factory);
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
			if (const auto* VF = Entry.Factory)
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

	auto HashMaterialIdentity(FByteView CanonicalIR, FXxHash128 Configuration) -> FXxHash128
	{
		FXxHash128Builder Hash;
		UpdateCanonicalHash(Hash, Configuration);
		Hash.Update(CanonicalIR);
		return Hash.Finalize();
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
		if (!Result.bSucceeded) Result.Diagnostics.push_back(MakeNormalizationFailure("Material IR identity unexpectedly resolved to zero."));
		return Result;
	}
}
