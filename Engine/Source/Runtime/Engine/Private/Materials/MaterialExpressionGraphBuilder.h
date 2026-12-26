#pragma once

#include "CoreMinimal.h"
#include "Texture/TextureDefines.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"

#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialFunctionValidation.h"

namespace Durin { class DMaterialFunction; struct FMaterialGraphRoots; }

namespace Durin::MIR
{
	// One graph invocation. Child invocations share IR storage, but own bindings and caches.
	class FGraphBuilderImpl
	{
	public:
		explicit FGraphBuilderImpl(std::span<DMaterialExpression* const> Expressions, FBuildEnvironment Environment = {});
		explicit FGraphBuilderImpl(const FMaterialExpressionCollection& Collection,
			FBuildEnvironment Environment = {}, bool bCompileReachableOnly = false);
		FGraphBuilderImpl(const FGraphBuilderImpl&) = delete;
		auto operator=(const FGraphBuilderImpl&) -> FGraphBuilderImpl& = delete;
		// Local authoring validation checks typed links without requiring available callee bodies.
		template<typename RootOwner>
		static auto ValidateSurface(std::span<DMaterialExpression* const> Expressions,
			const RootOwner& Outputs, FXxHash128* OutCodeFingerprint = nullptr) -> FMaterialProgramValidationResult;
		auto ValidateFunction(const FMaterialFunctionSignature& Declared,
			EMaterialFunctionValidationMode Mode = EMaterialFunctionValidationMode::Editing) -> FMaterialProgramValidationResult;
		auto Finish(std::span<const FMaterialExpressionInput> Roots) -> FBuildResult;
		auto TakeFunctionOwners(const DMaterialFunction* Preview) -> std::vector<FMaterialFunctionOwnerStamp>;
		auto FinishFunctionPreview(const DMaterialFunction& Function, FGuid OutputId,
			const FMaterialGraphRoots* Demanded) -> FBuildResult;
		template<typename RootOwner>
		auto FinishSurface(const RootOwner& Outputs, EMaterialDomain Domain = EMaterialDomain::Surface,
			const FMaterialGraphRoots* Demanded = nullptr, std::optional<uint32> PreviewOutput = {}) -> FBuildResult;
	private:
		auto FunctionPreviewInput(EMaterialProgramValueType Type) -> FValue;
		auto FunctionPreviewColor(const FValue& Value, EMaterialProgramValueType Type) -> uint32;
		auto BuildCustomOutputs(const FMaterialGraphRoots* Demanded) -> void;
		friend class FEmitter;
		auto Resolve(const FMaterialExpressionInput& Input) -> FValue;
		auto FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void;
		auto Fail(std::string Message, FGuid PortId = {}) -> uint32;
		struct FFunctionState
		{
			FMaterialFunctionOwnerStamp Owner;
			std::unordered_map<FGuid, uint32> ExpressionIndices;
		};
		struct FSharedState
		{
			FBuildResult Result;
			// Appending a surface must preserve earlier references, even after a child builder exits.
			std::deque<FAttributes> Attributes;
			std::vector<uint32> Depths;
			uint32 LinkCount = 0;
			std::vector<const DMaterialFunction*> ActiveFunctions;
			std::map<const DMaterialFunction*, FFunctionState> Functions;
			std::unordered_map<FGuid, uint32> RootExpressionIndices;
			FBuildEnvironment Environment;
			std::vector<TObjectPtr<DMaterialExpression>> RootExpressions;
			std::unordered_map<FName, ETextureUsage> TextureUsages;
		};
#if DURIN_WITH_EDITORONLY_DATA
		FGraphBuilderImpl(FGraphBuilderImpl& Parent, const DMaterialFunction& Function, FFunctionState& State, FGuid CallId);
#endif
		auto Admit(std::span<const TObjectPtr<DMaterialExpression>> InExpressions) -> void;
		bool bCompileReachableOnly = false;
		std::optional<EMaterialFunctionValidationMode> ValidationMode;
		bool bFunctionPreview = false;
		std::map<std::pair<EMaterialProgramValueType, EMaterialEvaluationStage>, FValue> ValidationInputs;
		auto ValidationInput(EMaterialProgramValueType Type, EMaterialEvaluationStage Stages) -> FValue;
#if DURIN_WITH_EDITORONLY_DATA
		auto CheckFunctionSignature(const DMaterialFunction& Function) -> void;
		auto BindFunctionCall(const DMaterialExpressionFunctionCall& Call,
			const DMaterialFunction* Function, FGraphBuilderImpl* Child) -> void;
#endif
		auto BuildAllExpressions() -> void;
		std::shared_ptr<FSharedState> Shared = std::make_shared<FSharedState>();
		FBuildResult& Result = Shared->Result;
		bool bFunction = false;
		std::string FunctionPath;
		std::vector<FGuid> CallPath;
		FGuid CurrentExpressionId{};
		FEmitter Emitter{*this};
		FGuid DiagnosticPort{};
		std::map<FGuid, FValue> BoundInputs;
		// Traverse in authored order. GUIDs identify members, not the order of emitted instructions.
		std::span<const TObjectPtr<DMaterialExpression>> Expressions;
		std::unordered_map<FGuid, uint32>& ExpressionIndices = Shared->RootExpressionIndices;
		std::map<std::pair<FGuid, int32>, FValue> Values;
		std::set<FGuid> Active;
		std::set<FGuid> Built;
		auto BuildExpression(const DMaterialExpression& Expression) -> void;
		auto ReportMissingOutput(const DMaterialExpression& Expression, const FMaterialExpressionInput& Input) -> void;
	};

}
