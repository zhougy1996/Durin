#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"

#include "RHIDefinitions.h"
#include "Shader/MaterialShaderIdentity.h"
#include "Shader/Shader.h"
#include "VertexFactory.h"
#include "Materials/MaterialBindingSchema.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "RHIFeatureLevel.h"

namespace Durin
{
	class FMaterialShaderMap;
	class FShaderMapBase;
	struct FMaterialShaderEntryRequest;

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
	ENGINE_API auto FindMaterialShaderEntry(std::string_view ShaderType) -> const FMaterialShaderEntryDescriptor*;

	struct FMaterialShaderParameters final : FShaderType::FParameters
	{
		explicit FMaterialShaderParameters(std::span<const FMaterialShaderBinding> InBindings) : Bindings(InBindings) {}
		std::span<const FMaterialShaderBinding> Bindings;
		ENGINE_API auto Validate(const FShaderParameterMap& Map, std::span<const FShaderParameterBinding> Fields,
			EShaderTypeCategory Category) const
			-> FShaderOperationResult override;
	};

	class FMaterialShaderBindingLayout
	{
	public:
		enum class EStorage : uint8 { Structure, Texture, Sampler, Collection, StaticStorage, StaticOffset };
		struct FEntry : FMaterialShaderBinding
		{
			EStorage Storage = EStorage::Structure;
			std::optional<FShaderParameterBinding> StructureBinding;
			ERHIUniformBufferStaticSlot StaticSlot = ERHIUniformBufferStaticSlot::Count;
			uint32 StaticResourceIndex = INDEX_NONE_U32;
		};
		using FResolve = bool (*)(FEntry&);
		ENGINE_API FMaterialShaderBindingLayout(std::span<const FMaterialShaderBinding> Bindings, FResolve Resolve);
		auto IsValid() const -> bool { return bValid; }
		auto GetEntries() const -> std::span<const FEntry> { return Entries; }
	private:
		bool bValid = false;
		std::vector<FEntry> Entries;
	};

	class FMaterialShader : public FShader
	{
	public:
		ENGINE_API FMaterialShader(CompiledShaderInitializerType&& Initializer, FMaterialShaderBindingLayout::FResolve Resolve,
			std::span<const FShaderParameterBinding> ElementBindings = {});
		auto GetMaterialBindingLayout() const -> const FMaterialShaderBindingLayout& { return MaterialBindings; }
		auto GetPermutationId() const -> uint32 { return PermutationId; }
		auto HasCompleteBindings() const -> bool { return MaterialBindings.IsValid(); }
	private:
		uint32 PermutationId;
		FMaterialShaderBindingLayout MaterialBindings;
	};

	class FMaterialShaderPolicy
	{
	public:
		FMaterialShaderPolicy(const FShaderType& InType, std::optional<FMaterialShaderEntryDescriptor> InDescription,
			bool (*InMaterialPolicy)(const FMaterialShaderPermutationParameters&),
			void (*InMaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&));
		ENGINE_API ~FMaterialShaderPolicy();
		const FShaderType& Type;
		auto GetMaterialEntryDescriptor() const -> const FMaterialShaderEntryDescriptor* { return Description ? &*Description : nullptr; }
		auto ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& Parameters) const -> bool;
		auto ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) const -> void;
	private:
		std::optional<FMaterialShaderEntryDescriptor> Description;
		bool (*MaterialPolicy)(const FMaterialShaderPermutationParameters&) = nullptr;
		void (*MaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&) = nullptr;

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
			FShouldCompilePermutationFunction InShouldCompilePermutation,
			FModifyCompilationEnvironmentFunction InModifyCompilationEnvironment,
			const FShaderParametersMetadata* InParametersMetadata = nullptr,
			std::optional<FMaterialShaderEntryDescriptor> InDescription = {},
			bool (*InMaterialPolicy)(const FMaterialShaderPermutationParameters&) = nullptr,
			void (*InMaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&) = nullptr);

	private:
		FMaterialShaderPolicy Policy;
	};

	class FMeshMaterialShader : public FMaterialShader
	{
	public:
		ENGINE_API FMeshMaterialShader(CompiledShaderInitializerType&& Initializer, FMaterialShaderBindingLayout::FResolve Resolve);
		auto HasCompleteBindings() const -> bool { return FMaterialShader::HasCompleteBindings() && FactoryParameters.has_value(); }
		auto GetVertexFactoryType() const -> const FVertexFactoryType* { return Factory; }
		auto GetVertexFactoryParameters() const -> std::span<const FShaderParameterBinding> { return FactoryParameters->Fields; }
		ENGINE_API auto GetElementShaderBindings(const FVertexFactoryBinding& Binding,
			std::vector<FRHIShaderParameterResource>& Out) const -> bool;
	private:
		FMeshMaterialShader(CompiledShaderInitializerType&& Initializer, FMaterialShaderBindingLayout::FResolve Resolve,
			std::optional<FVertexFactoryShaderParameters> Parameters);
		const FVertexFactoryType* Factory;
		std::optional<FVertexFactoryShaderParameters> FactoryParameters;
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
			FShouldCompilePermutationFunction InShouldCompilePermutation,
			FModifyCompilationEnvironmentFunction InModifyCompilationEnvironment,
			const FShaderParametersMetadata* InParametersMetadata = nullptr,
			std::optional<FMaterialShaderEntryDescriptor> InDescription = {},
			bool (*InMaterialPolicy)(const FMaterialShaderPermutationParameters&) = nullptr,
			void (*InMaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&) = nullptr);

		auto GetMaterialEntryDescriptor() const -> const FMaterialShaderEntryDescriptor*
		{ return Policy.GetMaterialEntryDescriptor(); }

		auto SupportsVertexFactory(const FVertexFactoryType& Factory) const -> bool
		{
			// Only a mesh material vertex shader with a default permutation binds a factory.
			const auto* Vertex = static_cast<const FMeshMaterialShaderType*>(Factory.GetVertexShader());
			const auto* Fragment = GetMaterialEntryDescriptor();
			return Vertex && Fragment && (Vertex->GetMaterialEntryDescriptor()->PassUsage & Fragment->PassUsage);
		}

	private:
		FMaterialShaderPolicy Policy;
	};

	template<typename ShaderType>
	auto ShouldCompileMaterialShaderPermutation(
		const FShaderPermutationParameters& Parameters) -> bool
	{
		if constexpr (requires { ShaderType::ShouldCompilePermutation(Parameters); })
			return ShaderType::ShouldCompilePermutation(Parameters);
		return true;
	}

	template<typename ShaderType>
	auto ModifyMaterialShaderCompilationEnvironment(
		const FShaderPermutationParameters& Parameters,
		FShaderCompileOptions& Options) -> void
	{
        if (!std::ranges::any_of(Options.Macros, [](const auto& M) { return M.Name == "DURIN_STAGE_PARAMETER_SPACES"; }))
            Options.Macros.emplace_back("DURIN_STAGE_PARAMETER_SPACES", "1");
		if constexpr (requires {
			ShaderType::ModifyCompilationEnvironment(Parameters, Options);
		})
			ShaderType::ModifyCompilationEnvironment(Parameters, Options);
	}

	template<typename ShaderType>
	auto GetMaterialCompilationDescription() -> std::optional<FMaterialShaderEntryDescriptor>
	{
		if constexpr (requires { ShaderType::GetMaterialCompilationDescription(); })
			return ShaderType::GetMaterialCompilationDescription();
		return {};
	}
	template<typename ShaderType>
	auto ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& P) -> bool
	{
		if constexpr (requires { ShaderType::ShouldCompileMaterialPermutation(P); })
			return ShaderType::ShouldCompileMaterialPermutation(P);
		return true;
	}
	template<typename ShaderType>
	auto ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& P, FShaderCompileOptions& O) -> void
	{
		if constexpr (requires { ShaderType::ModifyMaterialCompilationEnvironment(P, O); })
			ShaderType::ModifyMaterialCompilationEnvironment(P, O);
	}

	template<typename ShaderType>
	auto CreateMaterialShaderInstance(FShaderCompiledShaderInitializerType&& Initializer) -> std::unique_ptr<FShader>
	{
		if (!dynamic_cast<const FMaterialShaderParameters*>(Initializer.Parameters)) return {};
		return CreateDefaultShaderInstance<ShaderType>(std::move(Initializer));
	}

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
			&CreateMaterialShaderInstance<ShaderType>,
			&ShouldCompileMaterialShaderPermutation<ShaderType>,
			&ModifyMaterialShaderCompilationEnvironment<ShaderType>,
			InParametersMetadata, GetMaterialCompilationDescription<ShaderType>(),
			&ShouldCompileMaterialPermutation<ShaderType>, &ModifyMaterialCompilationEnvironment<ShaderType>);
	}

	#define DURIN_DECLARE_MATERIAL_SHADER(ShaderClass, Resolve, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		explicit ShaderClass(FShaderCompiledShaderInitializerType&& Initializer) \
			: Durin::FMaterialShader(std::move(Initializer), Resolve) {} \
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
			&CreateMaterialShaderInstance<ShaderType>,
			&ShouldCompileMaterialShaderPermutation<ShaderType>,
			&ModifyMaterialShaderCompilationEnvironment<ShaderType>,
			InParametersMetadata, GetMaterialCompilationDescription<ShaderType>(),
			&ShouldCompileMaterialPermutation<ShaderType>, &ModifyMaterialCompilationEnvironment<ShaderType>);
	}

	#define DURIN_DECLARE_MESH_MATERIAL_SHADER(ShaderClass, Resolve, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		explicit ShaderClass(FShaderCompiledShaderInitializerType&& Initializer) \
			: Durin::FMeshMaterialShader(std::move(Initializer), Resolve) {} \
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
		auto GetReflection() const -> const FShaderReflectionData&
		{
			check(Shader);
			return Shader->GetReflection();
		}
		explicit operator bool() const { return Shader != nullptr; }

	private:
		std::shared_ptr<const FShaderMapBase> Owner;
		ShaderType* Shader = nullptr;
	};

	template<typename ShaderType>
	auto PrepareShaderParameters(const TMaterialShaderRef<ShaderType>& Shader,
		const typename ShaderType::FParameters& Parameters)
		-> std::shared_ptr<const FRHIShaderParameterBatch>
	{
		const auto* Content = Shader.GetShader();
		if (!Content || !Shader.GetRHIShader(false)) return {};
		return PrepareShaderParametersImpl(Shader.GetRHIShader(false),
			*ShaderType::GetParametersMetadata(), Content->GetParameterBindings(), &Parameters);
	}

}
