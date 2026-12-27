#pragma once
#include "CoreMinimal.h"
#include "RHIDefinitions.h"
#include "EngineAPI.h"
#include "Hash/XxHash.h"
#include "Materials/MaterialBindingSchema.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialPreshader.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "RHIFeatureLevel.h"
#include "ShaderCore.h"
#include "Shader/ShaderDiagnostics.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	class DMaterialInterface;
	class FMaterialRenderRepresentation;
	struct FMaterialInstanceParameterSet;
	class FShaderType;
	class FShaderCookedLibrary;
	class FShaderMapBase;
	struct FMaterialShaders;
	struct FMaterialShaderTypes;
	class FVertexFactoryType;
	class FShaderCompilingManager;
	struct FMaterial;
	struct FMaterialPSOPrecacheParams;
	struct FPSOPrecacheData;
	struct FMaterialCompilerEnvironment;
	struct FMaterialShaderMapLayout;
	struct FMaterialTranslatedProgram;
	struct FShaderCompilerOutput;
	class FShaderBuildHandle;
	enum class EMaterialProgramStatus : uint8;
	namespace DerivedData { class FRequestOwner; }
	struct FMaterialGraphCapture;


	struct FMaterialCompilerDependency
	{
		std::string VirtualPath;
		FXxHash128 ContentHash;

		auto operator==(const FMaterialCompilerDependency&) const
			-> bool = default;
	};

	struct FMaterialProgramRequirements
	{
		bool bMaterialView = false;
		bool bMaterialPrimitive = false;
		bool bCameraPosition = false;
		bool bViewport = false;
		bool bViewTransforms = false;
		bool bObjectTransforms = false;
		bool bBoundsCenter = false;
		bool bTangentFrame = false;
		bool bVertexNormal = false;
		auto operator==(const FMaterialProgramRequirements&) const -> bool = default;
	};

	// Logical renderer input only; Surface entries currently require none.
	struct FMaterialSceneTextureRequirement
	{
		EMaterialSceneTextureId InputId;
		EMaterialSceneTextureFilter Filter;
		bool bRequired = true;
		auto operator==(const FMaterialSceneTextureRequirement&) const -> bool = default;
	};
	// Conservative evaluation closure; reflection may remove, but never add, reads.
	struct FMaterialEntryRequirements
	{
		std::vector<FGuid> AttributeIDs;
		std::vector<uint16> ResourceIndices;
		std::vector<FGuid> CollectionIDs;
		std::vector<FMaterialSceneTextureRequirement> SceneTextures;
		std::vector<FMaterialValueSemantics> Interpolators;
		bool bUsesWPO = false;
		bool bUsesMask = false;
		FMaterialProgramRequirements Context;
		bool RequiresDeferredSceneTextures() const
		{
			return std::ranges::any_of(SceneTextures, [](const auto& Read) {
				return Read.InputId == EMaterialSceneTextureId::AmbientOcclusion ||
					MaterialSceneTextures[size_t(Read.InputId)].GBuffer != EMaterialGBufferRead::None;
			});
		}
		auto operator==(const FMaterialEntryRequirements&) const -> bool = default;
	};
	struct FMaterialMeshPermutation
	{
		std::string VertexFactoryType;
		uint32 MeshPassKey = 0;
		uint32 MeshPermutationId = 0;
		auto operator==(const FMaterialMeshPermutation&) const -> bool = default;
	};

	// Owned execution identity and analyzed requirements, independent of worker order.
	struct FMaterialShaderEntryRequest
	{
		FMaterialShaderPermutationIdentity Shader;
		std::optional<FMaterialMeshPermutation> Mesh;
		FMaterialEntryRequirements Requirements;
		std::vector<FMaterialShaderBinding> Bindings;
		FXxHash128 ParameterSchemaIdentity{};
		FXxHash128 ParameterMapIdentity{};
		auto MatchesVariant(const FMaterialShaderVariant& Variant) const -> bool
		{
			return Shader.ShaderType == Variant.ShaderType && Shader.PermutationId == Variant.PermutationId
				&& (Mesh ? Mesh->VertexFactoryType == Variant.VertexFactoryType : Variant.VertexFactoryType.empty());
		}
		auto GetVariant() const -> FMaterialShaderVariant
		{ return {Shader.ShaderType, Shader.PermutationId, Mesh ? Mesh->VertexFactoryType : std::string{}}; }
		auto operator==(const FMaterialShaderEntryRequest&) const -> bool = default;
	};
	// Shared uniform binding contract produced by material translation.
	struct FUniformExpressionSet
	{
		// The evaluated snapshot shares the accepted layout's lifetime with the shader map.
		ENGINE_API static auto Evaluate(std::shared_ptr<const FUniformExpressionSet> Expressions,
			const FMaterialInstanceParameterSet& Parameters, FMaterialRenderRepresentation& Out) -> bool;

		std::vector<FMaterialNumericParameter> NumericParameters;
		std::vector<FMaterialTextureParameter> TextureParameters;
		FMaterialPreshader Preshader;
		auto InputCount() const -> size_t { return NumericParameters.size() + TextureParameters.size(); }
		template<class F> auto VisitInputs(F&& Visit) const -> void
		{
			for (uint32 I = 0; I < NumericParameters.size(); ++I)
				Visit(FMaterialInputIndex{I, NumericParameters[I].Type, NumericParameters[I].Id});
			for (uint32 I = 0; I < TextureParameters.size(); ++I)
				Visit(FMaterialInputIndex{I, EMaterialParameterType::Texture, TextureParameters[I].Id});
		}
		ENGINE_API auto FindInput(const FMaterialFieldKey& Id) const -> std::optional<FMaterialInputIndex>;
		ENGINE_API auto Matches(const FMaterialInputIndex& Input, const FMaterialParameterValue& Value) const -> bool;
		ENGINE_API auto Validate(const FMaterialCompilerResourceLimits& Limits = {}) const -> FMaterialLayoutValidationResult;
		ENGINE_API static auto DeclareInputs(std::span<const FMaterialCompilerParameterDeclaration> Parameters)
			-> std::expected<FUniformExpressionSet, FMaterialLayoutValidationResult>;
		ENGINE_API auto Finalize(const FMaterialCompilerResourceLimits& Limits = {})
			-> FMaterialLayoutValidationResult;
		FMaterialRenderLayout Layout;
		// Schemas only; paths and defaults belong to each requesting material.
		std::vector<FMaterialParameterCollectionLayout> CollectionLayouts;
	private:
		// A null input set performs structural admission without executing arithmetic.
		auto RunPreshader(const FMaterialInstanceParameterSet* Inputs, std::span<std::byte> Outputs) const -> bool;
	};
	// Immutable analyzed module shared by translation and runtime artifacts.
	struct FMaterialCompilationOutput
	{
		FUniformExpressionSet UniformExpressionSet;
		uint32 BindingSchemaVersion = MaterialBindingSchemaVersion;
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		bool bIncludeEditorPasses = true;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		FMaterialStaticProperties StaticProperties;
		FMaterialProgramRequirements Requirements;
		std::vector<FMaterialShaderEntryRequest> Entries;
	};
	struct FMaterialCompiledShader
	{
		FShaderCode Stage;
		FMaterialShaderVariant Variant;
	};

	// Only these fields cross the publication boundary.
	struct FMaterialShaderMapContent
	{
		FMaterialCompilationOutput CompilationOutput;
		std::vector<FMaterialCompilerDependency> Dependencies;
		// Authored stages or unpublished Cooked input. Shared maps transfer metadata to ShaderContent.
		std::vector<FMaterialCompiledShader> CompiledShaders;
		FMaterialShaderMapId ShaderMapId;
		std::string CompilerIdentity;
		FShaderTargetIdentity Target;
		uint32 PassContractVersion = MaterialPassContractVersion;
		FMaterialShaderEntrySet RequiredEntries;
		std::optional<uint32> LiveValueCount;
		// Elapsed seconds for this map's shader-job stage; retained hits reuse this value.
		float CompileTime = 0;
	private:
		friend class FMaterialShaderMap;
		std::shared_ptr<const FShaderMapBase> ShaderContent;
		bool bModifiesMeshPosition = false;
	};

	class FMaterialShaderMap final : public FMaterialShaderMapContent
	{
	public:
		ENGINE_API FMaterialShaderMap();
		ENGINE_API ~FMaterialShaderMap();
		// Copies finalized program content.
		ENGINE_API FMaterialShaderMap(const FMaterialShaderMap& Other);
		auto operator=(const FMaterialShaderMap&) -> FMaterialShaderMap& = delete;
		auto GetCompilationOutput() const -> const FMaterialCompilationOutput& { return CompilationOutput; }

		// Pass processors supply their selected shader type. Shared vertex entries serve multiple passes.
		auto FindCompiledShader(const FMaterialShaderVariant& Variant) const -> const FMaterialCompiledShader*
		{
			const auto It = std::ranges::find(CompiledShaders, Variant, &FMaterialCompiledShader::Variant);
			return It == CompiledShaders.end() ? nullptr : &*It;
		}
		ENGINE_API auto TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
			FMaterialShaders& Out) const -> bool;
		ENGINE_API auto FindShaderIndex(const FShaderType& Type, const FVertexFactoryType* Factory,
			uint32 PermutationId) const -> std::optional<size_t>;
		auto GetUniformExpressionSet() const -> const FUniformExpressionSet& { return CompilationOutput.UniformExpressionSet; }
		ENGINE_API auto HasCompatibleParameters(const DMaterialInterface& Owner) const -> bool;
		auto MaterialModifiesMeshPosition() const -> bool { return bModifiesMeshPosition; }
		ENGINE_API auto IsCompleteDefaultSurface() const -> bool;
		ENGINE_API auto IsComplete(const FMaterialShaderEntrySet& Required) const -> bool;
		ENGINE_API auto CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params) const -> std::vector<FPSOPrecacheData>;
		ENGINE_API auto FindParameterInput(const FMaterialParameterInfo& Info) const -> std::optional<FMaterialInputIndex>;
		ENGINE_API static auto CanBlendPostProcessPrograms(const FMaterialShaderMap* A, const FMaterialShaderMap* B) -> bool;
		ENGINE_API auto GetShaderMapId() const -> FMaterialShaderMapId;
		// Looks up a resident map. An invalid or evicted ID returns null.
		ENGINE_API static auto FindId(FMaterialShaderMapId Identity) -> std::shared_ptr<const FMaterialShaderMap>;
		// Returns the map to use, including when residency limits prevent retention.
		// An absent map or invalid ID returns null.
		ENGINE_API static auto Register(std::shared_ptr<const FMaterialShaderMap> ShaderMap)
			-> std::shared_ptr<const FMaterialShaderMap>;
		ENGINE_API static auto ClearCache() -> void;
		ENGINE_API auto GetRetainedBytes() const -> uint64;
		// Finalize generated stages on an unpublished map, without touching the device.
		ENGINE_API auto FinalizeContent(const FMaterialShaderMapLayout* Layout = nullptr, const FShaderCookedLibrary* Library = nullptr) -> FShaderOperationResult;
		// Called on an unpublished map during assembly.
		ENGINE_API auto SetCollectionLayouts(std::span<const FMaterialParameterCollectionLayout> Collections) -> void;
#if DURIN_WITH_EDITOR
		// Commit stage records to an unpublished map only after validation.
		ENGINE_API auto ProcessCompilationResults(FMaterialTranslatedProgram Translation, FShaderCompilerOutput Output,
			std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> EMaterialProgramStatus;

	private:
		friend class FShaderCompilingManager;
		friend struct FMaterial;
		// Lookup, registration and attachment share the manager lock with publication.
		static auto FindCompiling(FMaterialShaderMapId Id) -> std::shared_ptr<FMaterialShaderMap>;
		static auto AcquireCompilingId(const std::shared_ptr<FMaterialShaderMap>& Map) -> void;
		static auto Compile(const std::shared_ptr<FMaterialShaderMap>& Map, const FMaterialGraphCapture& Capture,
			const FMaterialCompilerEnvironment& Environment,
			std::shared_ptr<const FMaterialShaderMapLayout> Selection) -> void;
		auto CompleteCompilation(EMaterialProgramStatus Status) -> void;

		// The manager holds this map until the last consumer detaches and all callbacks drain.
		uint64 CompilingId = 0;
		std::vector<std::shared_ptr<FMaterial>> CompilingMaterialDependencies;
		std::unique_ptr<DerivedData::FRequestOwner> Owner;
		std::shared_ptr<FShaderBuildHandle> ShaderJobs;
		std::shared_ptr<const FMaterialShaderMap> FinalizedShaderMap;
		std::vector<FMaterialProgramDiagnostic> CompileDiagnostics;
		std::atomic_bool bCanceled = false;
		bool bFinalized = false;
		bool Inline = false;
#endif
	};
}

template<>
struct std::hash<Durin::FMaterialShaderMapId>
{
	auto operator()(const Durin::FMaterialShaderMapId& Identity) const
		noexcept -> size_t
	{
		return std::hash<Durin::FXxHash128>{}(Identity.Digest);
	}
};
