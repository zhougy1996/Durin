#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"

#include "RHIDefinitions.h"
#include "Shader/MaterialShaderIdentity.h"
#include "Shader/Shader.h"
#include "VertexFactory.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "RHIFeatureLevel.h"

namespace Durin
{
	class FMaterialShaderMap;
	class FShaderMapBase;
	struct FMaterialShaderEntryRequest;
	struct FMaterialRenderLayout;
	struct FMaterialParameterCollectionLayout;

	// Renderer registers the provider and target offset once. Neither stores a frame value.
	enum class EMaterialPassProvider : uint8
	{
		Invalid, Static, View, Uniform, PointSampler, LinearSampler,
		PostProcessInput0, PostProcessInput2, PostProcessInput3, MaterialSceneDepth,
		MaterialGBufferMaterial, MaterialGBufferNormals, MaterialGBufferSurface, MaterialAmbientOcclusion
	};

	struct FMaterialPassProvider
	{
		EMaterialPassProvider Role = EMaterialPassProvider::Invalid;
		uint32 Offset = 0;
	};

	// Classification only. Persisted requests use Shader type/entry identities.
	enum class EMaterialShaderEntry : uint8 { Forward, GBuffer, Shadow, HitProxy, LocalVertex, SplineVertex, PostProcess, SingleLayerWater, SingleLayerWaterDepth };
	struct FMaterialShaderEntryDescriptor
	{
		EMaterialShaderEntry Entry;
		// Required for generated entries. Evaluated with detached material properties during translation.
		std::vector<EMaterialProperty> (*GetRequiredProperties)(const FMaterialStaticProperties&) = nullptr;
		std::string_view ShaderType;
		std::string_view Name;
		EShaderFrequency Frequency;
		uint8 GeometryUsage;
		uint8 PassUsage;
		bool bEditorOnly = false;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		uint8 BlendModes = 7;
		uint32 PermutationId = 0;
		const FVertexFactoryType* VertexFactory = nullptr;
		// Optional Slang entry implementation, relative to the Engine shader root (without extension).
		std::string_view PassSource;
		std::vector<uint32> AdditionalPermutationIds;
		bool (*ResolveStaticUniform)(FShaderParameterField&) = nullptr;
		FMaterialPassProvider (*ResolvePassProvider)(const FShaderParameterField&) = nullptr;
		const FRegisteredShaderParameters* Parameters = nullptr;
		const FRegisteredShaderParameters* FactoryParameters = nullptr;
		std::vector<FMaterialPassProvider> Providers;
		FXxHash128 ParameterSignature{};
		auto Fields() const -> std::span<const FShaderParameterField>
		{ return Parameters ? std::span(Parameters->Fields) : std::span<const FShaderParameterField>{}; }
		auto FactoryFields() const -> std::span<const FShaderParameterField>
		{ return FactoryParameters ? std::span(FactoryParameters->Fields) : std::span<const FShaderParameterField>{}; }
	};
	// Detached policy input; workers never consult authored objects or UI state.
	struct FMaterialShaderPermutationParameters : FShaderPermutationParameters
	{
		EMaterialDomain Domain = EMaterialDomain::Surface;
		FMaterialStaticProperties Properties;
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		bool bIncludeEditorPasses = true;
	};

	ENGINE_API auto GetMaterialShaderOutputLayout(const FMaterialShaderEntryDescriptor& Descriptor,
		const FMaterialStaticProperties& Properties) -> FMaterialRenderLayoutIdentity;
	ENGINE_API auto GetMaterialShaderEntries() -> std::vector<FMaterialShaderEntryDescriptor>;
	ENGINE_API auto ResolveMaterialShaderEntry(const FMaterialShaderVariant& Variant)
		-> std::optional<FMaterialShaderEntryDescriptor>;

	class FMaterialShaderBindingLayout final : public FShaderBindingLayout
	{
	public:
		enum class EStorage : uint8 { Material, View, Texture, Sampler, Collection };
		struct FEntry
		{
			uint32 SetIndex;
			uint32 BindingIndex;
			uint32 ResourceIndex;
			uint32 ConstantBufferSize;
			ERHIBindingType Type;
			EStorage Storage = EStorage::Material;
		};
		struct FSceneEntry
		{
			FMaterialPassProvider Provider;
			uint32 SetIndex;
			uint32 BindingIndex;
			ERHIBindingType Type;
		};
		auto UsesSceneProvider(EMaterialPassProvider Role) const -> bool
		{ return (SceneMask & (1u << uint8(Role))) != 0; }
		auto GetSceneEntries() const -> std::span<const FSceneEntry> { return SceneEntries; }
		auto IsValid() const -> bool { return bValid; }
		auto UsesMaterialView() const -> bool { return bUsesMaterialView; }
		auto GetEntries() const -> std::span<const FEntry> { return Entries; }
	private:
		friend class FMaterialShaderMap;
		friend class FMeshMaterialShader;
		FShaderParameterBindings FactoryParameters;
		bool bValid = false;
		bool bUsesMaterialView = false;
		std::vector<FEntry> Entries;
		uint32 SceneMask = 0;
		std::vector<FSceneEntry> SceneEntries;
		auto Initialize(const FMaterialShaderEntryDescriptor& Descriptor, const FMaterialShaderEntryRequest& Entry,
			const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections,
			const FShaderCode& Stage) -> FShaderOperationResult;
	};

	class FMaterialShader : public FShader
	{
	public:
		ENGINE_API FMaterialShader(CompiledShaderInitializerType&& Initializer);
		auto GetMaterialBindingLayout() const -> const FMaterialShaderBindingLayout& { return *MaterialBindings; }
		auto GetPermutationId() const -> uint32 { return PermutationId; }
		auto HasCompleteBindings() const -> bool { return MaterialBindings && MaterialBindings->IsValid(); }
	private:
		uint32 PermutationId;
		std::shared_ptr<const FMaterialShaderBindingLayout> MaterialBindings;
	};

	struct FMaterialShaderCallbacks
	{
		bool (*ShouldCompile)(const FMaterialShaderPermutationParameters&) = nullptr;
#if DURIN_WITH_EDITOR
		void (*ModifyEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&) = nullptr;
#endif
	};

	class FMaterialShaderPolicy
	{
	public:
		FMaterialShaderPolicy(const FShaderType& InType, std::optional<FMaterialShaderEntryDescriptor> InDescription,
			FMaterialShaderCallbacks InCallbacks);
		ENGINE_API ~FMaterialShaderPolicy();
		const FShaderType& Type;
		auto GetMaterialEntryDescriptor() const -> const FMaterialShaderEntryDescriptor* { return Description ? &*Description : nullptr; }
		auto ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& Parameters) const -> bool;
#if DURIN_WITH_EDITOR
		auto ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) const -> void;
#endif
	private:
		std::optional<FMaterialShaderEntryDescriptor> Description;
		FMaterialShaderCallbacks Callbacks;

	};

	class FMaterialShaderType final : public FShaderType
	{
	public:
		ENGINE_API FMaterialShaderType(
			std::string_view InName,
			std::string_view InVirtualShaderPath,
			EShaderFrequency InFrequency,
			std::string_view InEntryPoint,
			FShaderFactoryFunction InFactory,
			FShaderTypeCallbacks InTypeCallbacks,
			const FShaderParametersMetadata* InParametersMetadata = nullptr,
			std::optional<FMaterialShaderEntryDescriptor> InDescription = {},
			FMaterialShaderCallbacks InCallbacks = {});

	private:
		FMaterialShaderPolicy Policy;
	};

	class FMeshMaterialShader : public FMaterialShader
	{
	public:
		ENGINE_API FMeshMaterialShader(CompiledShaderInitializerType&& Initializer);
		auto GetVertexFactoryType() const -> const FVertexFactoryType* { return Factory; }
		ENGINE_API auto GetElementShaderBindings(const FVertexFactoryBinding& Binding,
			std::vector<FRHIShaderParameterResource>& Out) const -> bool;
	private:
		const FVertexFactoryType* Factory;
	};

	class FMeshMaterialShaderType final : public FShaderType
	{
	public:
		ENGINE_API FMeshMaterialShaderType(
			std::string_view InName,
			std::string_view InVirtualShaderPath,
			EShaderFrequency InFrequency,
			std::string_view InEntryPoint,
			FShaderFactoryFunction InFactory,
			FShaderTypeCallbacks InTypeCallbacks,
			const FShaderParametersMetadata* InParametersMetadata = nullptr,
			std::optional<FMaterialShaderEntryDescriptor> InDescription = {},
			FMaterialShaderCallbacks InCallbacks = {});

		auto GetMaterialEntryDescriptor() const -> const FMaterialShaderEntryDescriptor*
		{ return Policy.GetMaterialEntryDescriptor(); }

	private:
		FMaterialShaderPolicy Policy;
	};

	// Renderer declares the vertex selection for a set of passes. Multiple selections
	// may use the same factory, and multiple factories may select the same shader.
	struct FMeshMaterialShaderPass
	{
		ENGINE_API FMeshMaterialShaderPass(const FVertexFactoryType& InFactory,
			const FMeshMaterialShaderType& InVertex, uint8 InPasses, uint32 InPermutation = 0);
		ENGINE_API ~FMeshMaterialShaderPass();
		FMeshMaterialShaderPass(const FMeshMaterialShaderPass&) = delete;
		const FVertexFactoryType& Factory;
		const FMeshMaterialShaderType& Vertex;
		const uint8 Passes;
		const uint32 Permutation;
	};

	template<typename ShaderType>
	auto ShouldCompileMaterialShaderPermutation(
		const FShaderPermutationParameters& Parameters) -> bool
	{
		if constexpr (requires { ShaderType::ShouldCompilePermutation(Parameters); })
			return ShaderType::ShouldCompilePermutation(Parameters);
		return true;
	}

#if DURIN_WITH_EDITOR
	template<typename ShaderType>
	auto ModifyMaterialShaderCompilationEnvironment(
		const FShaderPermutationParameters& Parameters,
		FShaderCompileOptions& Options) -> void
	{
		if constexpr (requires {
			ShaderType::ModifyCompilationEnvironment(Parameters, Options);
		})
			ShaderType::ModifyCompilationEnvironment(Parameters, Options);
	}
#endif

	template<typename ShaderType>
	auto GetMaterialCompilationDescription() -> std::optional<FMaterialShaderEntryDescriptor>
	{
		if constexpr (requires { ShaderType::GetMaterialCompilationDescription(); })
		{
			auto Description = ShaderType::GetMaterialCompilationDescription();
			Description.ResolveStaticUniform = ShaderType::ResolveStaticUniform;
			return Description;
		}
		return {};
	}
	template<typename ShaderType>
	auto ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& P) -> bool
	{
		if constexpr (requires { ShaderType::ShouldCompileMaterialPermutation(P); })
			return ShaderType::ShouldCompileMaterialPermutation(P);
		return true;
	}
#if DURIN_WITH_EDITOR
	template<typename ShaderType>
	auto ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& P, FShaderCompileOptions& O) -> void
	{
		if constexpr (requires { ShaderType::ModifyMaterialCompilationEnvironment(P, O); })
			ShaderType::ModifyMaterialCompilationEnvironment(P, O);
	}
#endif

	template<typename ShaderType>
	auto MakeMaterialShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		const FShaderParametersMetadata* InParametersMetadata = nullptr)
		-> FMaterialShaderType
	{
		static_assert(std::derived_from<ShaderType, FMaterialShader> && !std::derived_from<ShaderType, FMeshMaterialShader>);
		return FMaterialShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint,
			&CreateDefaultShaderInstance<ShaderType>,
			{&ShouldCompileMaterialShaderPermutation<ShaderType>,
#if DURIN_WITH_EDITOR
				&ModifyMaterialShaderCompilationEnvironment<ShaderType>,
#endif
			},
			InParametersMetadata, GetMaterialCompilationDescription<ShaderType>(),
			{&ShouldCompileMaterialPermutation<ShaderType>,
#if DURIN_WITH_EDITOR
				&ModifyMaterialCompilationEnvironment<ShaderType>
#endif
			});
	}

	#define DURIN_DECLARE_MATERIAL_SHADER(ShaderClass, Resolve, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		explicit ShaderClass(FShaderCompiledShaderInitializerType&& Initializer) \
			: Durin::FMaterialShader(std::move(Initializer)) {} \
		static constexpr auto ResolveStaticUniform = Resolve; \
		static auto GetParametersMetadata() -> const FShaderParametersMetadata* \
		{ return GetShaderParametersMetadataOrNull<ShaderClass>(); } \
		static auto StaticType() -> FMaterialShaderType&; \
		static constexpr auto MaterialShaderVirtualPath() -> std::string_view { return VirtualPathLiteral; } \
		static constexpr auto MaterialShaderFrequency() -> EShaderFrequency { return FrequencyValue; } \
		static constexpr auto MaterialShaderEntryPoint() -> std::string_view { return EntryPointLiteral; }

	#define DURIN_IMPLEMENT_MATERIAL_SHADER(ShaderClass) \
		auto ShaderClass::StaticType() -> FMaterialShaderType& \
		{ \
			static FMaterialShaderType ShaderType = MakeMaterialShaderType<ShaderClass>( \
				#ShaderClass, ShaderClass::MaterialShaderVirtualPath(), \
				ShaderClass::MaterialShaderFrequency(), ShaderClass::MaterialShaderEntryPoint(), \
				ShaderClass::GetParametersMetadata()); \
			return ShaderType; \
		} \
		namespace { const FMaterialShaderType* const ShaderClass##_MaterialShaderRegistration = &ShaderClass::StaticType(); }

	template<typename ShaderType>
	auto MakeMeshMaterialShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		const FShaderParametersMetadata* InParametersMetadata = nullptr)
		-> FMeshMaterialShaderType
	{
		static_assert(std::derived_from<ShaderType, FMeshMaterialShader>);
		return FMeshMaterialShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint,
			&CreateDefaultShaderInstance<ShaderType>,
			{&ShouldCompileMaterialShaderPermutation<ShaderType>,
#if DURIN_WITH_EDITOR
				&ModifyMaterialShaderCompilationEnvironment<ShaderType>,
#endif
			},
			InParametersMetadata, GetMaterialCompilationDescription<ShaderType>(),
			{&ShouldCompileMaterialPermutation<ShaderType>,
#if DURIN_WITH_EDITOR
				&ModifyMaterialCompilationEnvironment<ShaderType>
#endif
			});
	}

	#define DURIN_DECLARE_MESH_MATERIAL_SHADER(ShaderClass, Resolve, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		explicit ShaderClass(FShaderCompiledShaderInitializerType&& Initializer) \
			: Durin::FMeshMaterialShader(std::move(Initializer)) {} \
		static constexpr auto ResolveStaticUniform = Resolve; \
		static auto GetParametersMetadata() -> const FShaderParametersMetadata* \
		{ return GetShaderParametersMetadataOrNull<ShaderClass>(); } \
		static auto StaticType() -> FMeshMaterialShaderType&; \
		static constexpr auto MeshMaterialShaderVirtualPath() -> std::string_view { return VirtualPathLiteral; } \
		static constexpr auto MeshMaterialShaderFrequency() -> EShaderFrequency { return FrequencyValue; } \
		static constexpr auto MeshMaterialShaderEntryPoint() -> std::string_view { return EntryPointLiteral; }

	#define DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(ShaderClass) \
		auto ShaderClass::StaticType() -> FMeshMaterialShaderType& \
		{ \
			static FMeshMaterialShaderType ShaderType = MakeMeshMaterialShaderType<ShaderClass>( \
				#ShaderClass, ShaderClass::MeshMaterialShaderVirtualPath(), \
				ShaderClass::MeshMaterialShaderFrequency(), ShaderClass::MeshMaterialShaderEntryPoint(), \
				ShaderClass::GetParametersMetadata()); \
			return ShaderType; \
		} \
		namespace { const FMeshMaterialShaderType* const ShaderClass##_MeshMaterialShaderRegistration = &ShaderClass::StaticType(); }

	struct FMaterialShaderTypes
	{
		ENGINE_API auto SelectMeshPass(const FVertexFactoryType& Factory, const FMeshMaterialShaderType& Fragment) -> bool;
		auto AddShaderType(const FShaderType* Type, uint32 InPermutationId = 0) -> const FShaderType*
		{
			check(Type);
			const auto Index = static_cast<size_t>(Type->GetFrequency());
			check(Index < ShaderType.size() && !ShaderType[Index]);
			ShaderType[Index] = Type;
			PermutationId[Index] = InPermutationId;
			return Type;
		}

		template<typename TShader>
		auto AddShaderType(uint32 InPermutationId = 0) -> const FShaderType*
		{
			return AddShaderType(&TShader::StaticType(), InPermutationId);
		}

		auto GetShaderType(EShaderFrequency Frequency) const -> const FShaderType*
		{
			const auto Index = static_cast<size_t>(Frequency);
			return Index < ShaderType.size() ? ShaderType[Index] : nullptr;
		}
		auto GetPermutationId(EShaderFrequency Frequency) const -> uint32
		{
			const auto Index = static_cast<size_t>(Frequency);
			check(Index < PermutationId.size());
			return PermutationId[Index];
		}
		auto operator==(const FMaterialShaderTypes&) const -> bool = default;

	private:
		friend class FMaterialShaderMap;
		static constexpr size_t NumFrequencies = static_cast<size_t>(EShaderFrequency::Count);
		std::array<const FShaderType*, NumFrequencies> ShaderType{};
		std::array<uint32, NumFrequencies> PermutationId{};
	};

	template<typename ShaderType> class TMaterialShaderRef;

	// All selected stages share one immutable shader map.
	struct FMaterialShaders
	{
		explicit operator bool() const { return bool(Owner); }
		ENGINE_API auto GetShader(EShaderFrequency Frequency) const -> FMaterialShader*;
		auto GetMeshShader(EShaderFrequency Frequency) const -> FMeshMaterialShader*
		{
			auto* Shader = GetShader(Frequency);
			return Shader && Shader->GetType()->GetCategory() == EShaderTypeCategory::MeshMaterial
				? static_cast<FMeshMaterialShader*>(Shader) : nullptr;
		}
		ENGINE_API auto UsesMaterialView() const -> bool;

		template<typename ShaderType>
		auto TryGetShader(EShaderFrequency Frequency, TMaterialShaderRef<ShaderType>& OutShader) const -> bool
		{
			if (Frequency != ShaderType::StaticType().GetFrequency()) return false;
			OutShader = TMaterialShaderRef<ShaderType>(*this);
			return bool(OutShader);
		}

	private:
		friend class FMaterialShaderMap;
		template<typename> friend class TMaterialShaderRef;
		std::shared_ptr<const FShaderMapBase> Owner;
		std::array<FMaterialShader*, static_cast<size_t>(EShaderFrequency::Count)> Shaders{};
		bool bUsesMaterialView = false;
	};

	template<typename ShaderType>
	class TMaterialShaderRef
	{
	public:
		TMaterialShaderRef() = default;
		explicit TMaterialShaderRef(const FMaterialShaders& Map)
			: Owner(Map.Owner)
		{
			static_assert(std::derived_from<ShaderType, FMaterialShader>);
			const auto& Type = ShaderType::StaticType();
			auto* Base = Map.GetShader(Type.GetFrequency());
			if (Base && Base->GetType() == &Type) Shader = dynamic_cast<ShaderType*>(Base);
		}

		auto GetShader() const -> ShaderType* { return Shader; }
		auto GetRHIShader(bool bRequired = true) const -> FRHIShader*
		{
			return Shader ? Shader->GetOrCreateRHIShader(bRequired) : nullptr;
		}
		explicit operator bool() const { return Shader != nullptr; }

	private:
		std::shared_ptr<const FShaderMapBase> Owner;
		ShaderType* Shader = nullptr;
	};
}
