#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"

#include "RHIDefinitions.h"
#include "Shader/MaterialShaderIdentity.h"
#include "Shader/Shader.h"
#include "Shader/ShaderMapPreparation.h"
#include "VertexFactory.h"
#include "Materials/MaterialBindingSchema.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "RHIFeatureLevel.h"

namespace Durin
{
	class FMaterialShaderMap;
	class FMeshMaterialShaderMapPayload;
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
		const FVertexFactoryType* (*VertexFactory)() = nullptr;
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

	class FMaterialShader : public FShader
	{
	public:
		ENGINE_API auto InitializeParameterBindings() -> FShaderOperationResult override;
		using FShader::FShader;
		auto GetAcceptedParameterBindings() const -> std::span<const FMaterialShaderBinding> { return AcceptedBindings; }
		auto SetAcceptedParameterBindings(std::span<const FMaterialShaderBinding> Bindings) -> void
		{ AcceptedBindings.assign(Bindings.begin(), Bindings.end()); OnAcceptedParameterBindings(); }
	protected:
		virtual auto OnAcceptedParameterBindings() -> void {}
	private:
		std::vector<FMaterialShaderBinding> AcceptedBindings;
	};

	class FMaterialShaderType : public FShaderType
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

		ENGINE_API static auto GetTypeList()
			-> const std::vector<const FMaterialShaderType*>&;
		auto GetMaterialEntryDescriptor() const -> const FMaterialShaderEntryDescriptor* { return Description ? &*Description : nullptr; }
		ENGINE_API auto ShouldCompileMaterialPermutation(const FMaterialShaderPermutationParameters& Parameters) const -> bool;
		ENGINE_API auto ModifyMaterialCompilationEnvironment(const FMaterialShaderPermutationParameters& Parameters, FShaderCompileOptions& Options) const -> void;
	private:
		std::optional<FMaterialShaderEntryDescriptor> Description;
		bool (*MaterialPolicy)(const FMaterialShaderPermutationParameters&) = nullptr;
		void (*MaterialEnvironment)(const FMaterialShaderPermutationParameters&, FShaderCompileOptions&) = nullptr;

	};

	class FMeshMaterialShader : public FMaterialShader
	{
	public:
		using FMaterialShader::FMaterialShader;
	};

	class FMeshMaterialShaderType final : public FMaterialShaderType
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

		ENGINE_API static auto GetTypeList()
			-> const std::vector<const FMeshMaterialShaderType*>&;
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
	auto MakeMaterialShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		const FShaderParametersMetadata* InParametersMetadata = nullptr)
		-> FMaterialShaderType
	{
		static_assert(std::derived_from<ShaderType, FMaterialShader>);
		return FMaterialShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint,
			&CreateDefaultShaderInstance<ShaderType>,
			&ShouldCompileMaterialShaderPermutation<ShaderType>,
			&ModifyMaterialShaderCompilationEnvironment<ShaderType>,
			InParametersMetadata, GetMaterialCompilationDescription<ShaderType>(),
			&ShouldCompileMaterialPermutation<ShaderType>, &ModifyMaterialCompilationEnvironment<ShaderType>);
	}

	#define DURIN_DECLARE_MATERIAL_SHADER(ShaderClass, SuperClass, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		ShaderClass(const FShaderType* InType, FShaderMapBase* InShaderMap, const FShaderReflectionData& InReflection) \
			: SuperClass(InType, InShaderMap, InReflection) {} \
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
			&ShouldCompileMaterialShaderPermutation<ShaderType>,
			&ModifyMaterialShaderCompilationEnvironment<ShaderType>,
			InParametersMetadata, GetMaterialCompilationDescription<ShaderType>(),
			&ShouldCompileMaterialPermutation<ShaderType>, &ModifyMaterialCompilationEnvironment<ShaderType>);
	}

	#define DURIN_DECLARE_MESH_MATERIAL_SHADER(ShaderClass, SuperClass, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		ShaderClass(const FShaderType* InType, FShaderMapBase* InShaderMap, const FShaderReflectionData& InReflection) \
			: SuperClass(InType, InShaderMap, InReflection) {} \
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
		friend class FMeshMaterialShaderMap;
		friend class FMaterialShaderMap;
		static constexpr size_t NumFrequencies = static_cast<size_t>(EShaderFrequency::Count);
		std::array<const FShaderType*, NumFrequencies> ShaderType{};
		std::array<uint32, NumFrequencies> PermutationId{};
	};

	// Cache entries are grouped by program and keyed by the complete query.
	struct FMaterialShaderQuery
	{
		FMaterialShaderTypes Types;
		FMeshMaterialShaderMapIdentity Identity;
		const FVertexFactoryType* VertexFactoryType = nullptr;
		uint32 MeshPassKey = 0;
		// An empty request selects the vertex stage from the accepted material program.
		std::string FixedVertexRuntimeRequest;
		std::string FixedFragmentRuntimeRequest;
		auto operator==(const FMaterialShaderQuery&) const -> bool = default;
	};

	struct FMeshMaterialShaderMapCompileInput
	{
		FMeshMaterialShaderMapIdentity Identity;
		FShaderTargetIdentity Target;
		const FVertexFactoryType* VertexFactoryType = nullptr;
		uint32 MeshPassKey = 0;
		uint32 MeshPermutationId = 0;
		FMaterialShaderTypes ShaderTypes;
		FShaderCompileOptions CompileOptions;
		std::string FixedShaderRuntimeRequest;
		std::string FixedFragmentRuntimeRequest;
		// The pass selects ShaderTypes; generated code and bindings share one accepted map.
		std::shared_ptr<const FMaterialShaderMap> AcceptedMap;
		bool bUseFixedVertexStage = false;
		bool bCreateRHIShaders = true;
	};

	struct FMaterialShaders;

	class FMeshMaterialShaderMap
	{
	public:
		FMeshMaterialShaderMap() = default;
		explicit operator bool() const { return Payload != nullptr; }

		// Native admission can yield Pending; OutShaders is published only on success.
		ENGINE_API static auto TryCompile(const std::shared_ptr<const FMaterialShaderMap>& Program,
			const FMaterialShaderQuery& Query, const FShaderCompileOptions& Options, FMaterialShaders& OutShaders) -> FShaderMapQueryResult;
		// Startup/tool assembly with explicit synchronous fixed-stage compilation.
		ENGINE_API static auto TryCompileSync(FMeshMaterialShaderMapCompileInput Input, FMeshMaterialShaderMap& OutMap) -> FShaderCompletion;

		ENGINE_API auto GetIdentity() const
			-> const FMeshMaterialShaderMapIdentity&;
		ENGINE_API auto GetCompatibilityHash() const -> FXxHash128;
		ENGINE_API auto GetCompatibilityText() const -> std::string_view;
		ENGINE_API auto GetPipelineLayout() const
			-> const FPipelineLayoutDesc&;

	private:
		static auto Compile(FMeshMaterialShaderMapCompileInput Input, FMeshMaterialShaderMap& OutMap,
			bool bSynchronous) -> FShaderMapQueryResult;
		static auto Assemble(const FMeshMaterialShaderMapCompileInput& Input, std::span<const FShaderType* const> Stages,
			const FShaderCompilerOutput& CompilerOutput,
			std::span<const FMaterialShaderEntryRequest* const> Entries, FMeshMaterialShaderMap& OutMap) -> FShaderMapQueryResult;

		explicit FMeshMaterialShaderMap(
			std::shared_ptr<FMeshMaterialShaderMapPayload> InPayload)
			: Payload(std::move(InPayload)) {}

		ENGINE_API auto GetShader(EShaderFrequency Frequency) const -> FShader*;
		std::shared_ptr<FMeshMaterialShaderMapPayload> Payload;
		friend struct FMaterialShaders;
		template<typename ShaderType> friend class TMaterialShaderRef;
	};

	template<typename ShaderType>
	class TMaterialShaderRef
	{
	public:
		TMaterialShaderRef() = default;
		explicit TMaterialShaderRef(const FMeshMaterialShaderMap& Map)
			: Owner(Map)
		{
			static_assert(std::derived_from<ShaderType, FMaterialShader>);
			const auto& Type = ShaderType::StaticType();
			auto* Base = Owner.GetShader(Type.GetFrequency());
			if (Base && Base->GetType() == &Type) Shader = dynamic_cast<ShaderType*>(Base);
		}

		auto GetShader() const -> ShaderType* { return Shader; }
		auto GetRHIShader(bool bRequired = true) const -> FRHIShader*
		{
			return Shader ? Shader->GetOrCreateRHIShader(bRequired) : nullptr;
		}
		auto GetIdentity() const -> const FMeshMaterialShaderMapIdentity&
		{
			return Owner.GetIdentity();
		}
		auto GetReflection() const -> const FShaderReflectionData&
		{
			check(Shader);
			return Shader->GetReflection();
		}
		explicit operator bool() const { return Shader != nullptr; }

	private:
		FMeshMaterialShaderMap Owner;
		ShaderType* Shader = nullptr;
		friend struct FMaterialShaders;
	};

	// Keep the selected stages alive even after the runtime cache changes generation.
	struct FMaterialShaders
	{
		explicit operator bool() const { return bool(Owner); }
		auto GetIdentity() const -> const FMeshMaterialShaderMapIdentity& { return Owner.GetIdentity(); }
		auto GetPipelineLayout() const -> const FPipelineLayoutDesc& { return Owner.GetPipelineLayout(); }

		auto GetShader(EShaderFrequency Frequency) const -> FShader* { return Owner.GetShader(Frequency); }
		ENGINE_API auto MatchesShaderTypes(const FMaterialShaderTypes& Types) const -> bool;
		ENGINE_API auto UsesMaterialView() const -> bool;

		template<typename ShaderType>
		auto TryGetShader(EShaderFrequency Frequency, TMaterialShaderRef<ShaderType>& OutShader) const -> bool
		{
			static_assert(std::derived_from<ShaderType, FMaterialShader>);
			auto* Shader = dynamic_cast<ShaderType*>(GetShader(Frequency));
			if (!Shader) return false;
			OutShader.Owner = Owner;
			OutShader.Shader = Shader;
			return true;
		}

	private:
		friend class FMeshMaterialShaderMap;
		FMeshMaterialShaderMap Owner;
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

	template<typename ShaderType>
	auto SetShaderParameters(
		FRHIComputeCommandList& RHICmdList,
		const TMaterialShaderRef<ShaderType>& Shader,
		const typename ShaderType::FParameters& Parameters) -> void
	{
		SetShaderParameters(
			RHICmdList,
			TShaderRef<ShaderType>(Shader.GetShader(),
				Shader.GetShader() ? Shader.GetShader()->GetShaderMap() : nullptr),
			Parameters);
	}
}
