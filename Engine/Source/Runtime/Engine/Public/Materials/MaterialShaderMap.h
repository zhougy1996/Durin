#pragma once
#include "CoreMinimal.h"
#include "Containers/ContainersFwd.h"
#include "Misc/TargetIdentity.h"
#include "RHIDefinitions.h"
#include "EngineAPI.h"
#include "Hash/XxHash.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialPreshader.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "RHIFeatureLevel.h"
#include "ShaderCore.h"
#include "Shader/Shader.h"
#include "Shader/ShaderDiagnostics.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	class DMaterialInterface;
	class FMaterialRenderRepresentation;
	struct FMaterialUniformInputs;
	struct FMaterialShaders;
	struct FMaterialShaderTypes;
	class FVertexFactoryType;
	struct FMaterial;
	struct FMaterialPSOPrecacheParams;
	struct FPSOPrecacheData;
#if DURIN_WITH_EDITOR
	struct FMaterialCompilerDependency
	{
		std::string VirtualPath;
		FXxHash128 ContentHash;
	};
#endif

	struct FMaterialShaderRecord;

	struct FMaterialSceneTextureRequirement
	{
		EMaterialSceneTextureId InputId;
		EMaterialSceneTextureFilter Filter;
		auto operator<=>(const FMaterialSceneTextureRequirement&) const = default;
	};
	// Shared uniform binding contract produced by material translation.
	struct FUniformExpressionData
	{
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
		ENGINE_API auto FindInput(EMaterialParameterType Type, const FMaterialFieldKey& Id) const -> std::optional<FMaterialInputIndex>;
		ENGINE_API auto Matches(const FMaterialInputIndex& Input, const FMaterialParameterValue& Value) const -> bool;
		FMaterialRenderLayout Layout;
	private:
		friend struct FUniformProgramAdmission;
		auto FitsResourceLimits(const FMaterialResourceLimits& Limits) const -> bool;
		auto Validate(const FMaterialResourceLimits& Limits) const -> FMaterialLayoutValidationResult;
		auto ValidatePreshader() const -> bool;
	};

	using FUniformProgram = std::shared_ptr<const struct FUniformExpressionSet>;
	using FUniformProgramResult = std::expected<FUniformProgram, FMaterialLayoutValidationResult>;

	struct FUniformExpressionSet final : FUniformExpressionData
	{
		FUniformExpressionSet(const FUniformExpressionSet&) = delete;
		ENGINE_API static auto Evaluate(FUniformProgram Expressions,
			const FMaterialUniformInputs& Parameters, FMaterialRenderRepresentation& Out) -> bool;
	private:
		friend struct FUniformProgramAdmission;
		auto RunPreshader(std::span<const std::array<float, 4>> Inputs, std::span<std::byte> Outputs,
			std::span<std::array<float, 4>> Scratch) const -> bool;
		explicit FUniformExpressionSet(FUniformExpressionData&& Data) : FUniformExpressionData(std::move(Data)) {}
	};

	struct FMaterialShaderSelectionContext
	{
		FShaderTargetIdentity Target;
		EMaterialQualityLevel Quality;
		ERHIFeatureLevel FeatureLevel;
		bool bIncludeEditorPasses;
		auto operator==(const FMaterialShaderSelectionContext&) const -> bool = default;
	};

	struct FMaterialCompilationOutput
	{
		// Schemas only. Paths and defaults belong to each requesting material.
		std::vector<FMaterialParameterCollectionLayout> CollectionLayouts;
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		bool bIncludeEditorPasses = true;
		EMaterialDomain Domain = EMaterialDomain::Surface;
		FMaterialStaticProperties StaticProperties;
		bool bModifiesMeshPosition = false;
		std::vector<FMaterialSceneTextureRequirement> SceneTextures;

		bool RequiresDeferredSceneTextures() const
		{
			return std::ranges::any_of(SceneTextures, [](const auto& Read) {
				return Read.InputId == EMaterialSceneTextureId::AmbientOcclusion ||
					MaterialSceneTextures[size_t(Read.InputId)].GBuffer != EMaterialGBufferRead::None;
			});
		}

		auto GetShaderSelection(FShaderTargetIdentity Target) const -> FMaterialShaderSelectionContext
		{
			return {Target, Quality, FeatureLevel, bIncludeEditorPasses};
		}
	};
	class FMaterialShaderMap final : private FShaderMapBase
	{
		FMaterialCompilationOutput CompilationOutput;
		FMaterialShaderMapId ShaderMapId;
		bool bIsComplete = false;
		FUniformProgram UniformProgram;
#if DURIN_WITH_EDITOR
		std::vector<FMaterialShaderRecord> CookShaders;
#endif
	public:
		ENGINE_API ~FMaterialShaderMap();
		FShaderTargetIdentity Target;
#if DURIN_WITH_EDITOR
		std::vector<FMaterialCompilerDependency> Dependencies;
		float CompileTime = 0;
#endif
		FMaterialShaderMap(const FMaterialShaderMap&) = delete;
		auto operator=(const FMaterialShaderMap&) -> FMaterialShaderMap& = delete;
		auto GetCompilationOutput() const -> const FMaterialCompilationOutput& { return CompilationOutput; }
		using FShaderMapBase::GetResource;
		// Coverage of the selected variants, independent of outstanding compilation work.
		auto IsComplete() const -> bool { return bIsComplete; }

		// Pass processors supply their selected shader type. Shared vertex entries serve multiple passes.
		ENGINE_API auto TryGetShaders(const FMaterialShaderTypes& Types, const FVertexFactoryType* Factory,
			FMaterialShaders& Out) const -> bool;
		auto GetUniformProgram() const -> const FUniformProgram& { return UniformProgram; }
		auto GetUniformExpressionSet() const -> const FUniformExpressionSet& { return *UniformProgram; }
		ENGINE_API auto HasCompatibleParameters(const DMaterialInterface& Owner) const -> bool;
		auto MaterialModifiesMeshPosition() const -> bool { return CompilationOutput.bModifiesMeshPosition; }
		ENGINE_API auto IsCompleteDefaultSurface() const -> bool;
		ENGINE_API auto CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params) const -> std::vector<FPSOPrecacheData>;
		ENGINE_API auto FindParameterInput(EMaterialParameterType Type, const FMaterialParameterInfo& Info) const -> std::optional<FMaterialInputIndex>;
		ENGINE_API static auto CanBlendPostProcessPrograms(const FMaterialShaderMap* A, const FMaterialShaderMap* B) -> bool;
		ENGINE_API auto GetShaderMapId() const -> FMaterialShaderMapId;
	private:
#if DURIN_WITH_EDITOR
		friend struct FMaterialShaderMapCompilation;
#endif
		friend struct FMaterialCookedMapCodec;
		FMaterialShaderMap();
		auto Finalize(std::vector<FMaterialShaderRecord> Shaders, std::vector<FShaderCode> Stages, const FShaderCookedLibrary* Library) -> FShaderOperationResult;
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
