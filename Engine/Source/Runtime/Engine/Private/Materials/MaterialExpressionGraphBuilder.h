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
		explicit FGraphBuilderImpl(std::span<DMaterialExpression* const> Expressions,
			FBuildEnvironment Environment = {}, bool bCompileReachableOnly = false);
		FGraphBuilderImpl(const FGraphBuilderImpl&) = delete;
		auto operator=(const FGraphBuilderImpl&) -> FGraphBuilderImpl& = delete;
		// Local authoring validation checks typed links without requiring available callee bodies.
		template<typename RootOwner>
		static auto ValidateSurface(std::span<DMaterialExpression* const> Expressions,
			const RootOwner& Outputs, FXxHash128* OutCodeFingerprint = nullptr) -> FMaterialProgramValidationResult;
		static auto ValidateFunction(std::span<DMaterialExpression* const> Expressions,
			EMaterialFunctionValidationMode Mode = EMaterialFunctionValidationMode::Editing) -> FMaterialProgramValidationResult;
		auto Resolve(const FMaterialExpressionInput& Input) -> FValue;
		auto ResolveIndex(const FMaterialExpressionInput& Input) -> uint32;
		auto ValidCast(uint32 Code, EMaterialProgramValueType DestType) -> uint32;
		auto FunctionInput(FGuid PortId) -> FValue;
		auto FunctionOutput(FGuid PortId, const FMaterialExpressionInput& Source) -> FValue;
		auto FunctionCall(const DMaterialExpressionFunctionCall& Call, FEmitter& Emitter) -> void;
		auto Aggregate(uint32 Prototype, const FEmitter::FAttributeAssignment& Assignment) -> uint32;
		auto Attribute(uint32 Aggregate, EMaterialProperty Property) -> uint32;
		auto Emit(FNode Node) -> uint32;
		auto Literal(std::span<const float> Components) -> uint32;
		auto Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension = EMaterialTextureDimension::Texture2D) -> uint32;
		auto CollectionParameter(const DMaterialParameterCollection& Collection,
			FGuid ParameterId) -> uint32;
		auto Numeric(FInstruction Instruction, EMaterialProgramValueType Type,
			std::span<const FMaterialNumericInputView> Inputs) -> uint32;
		auto Transform(ETransform Operation, const FMaterialNumericInput& Input,
			EMaterialCoordinateSpace Source, EMaterialCoordinateSpace Destination) -> uint32;
		auto StaticBool(FGuid DeclarationId, bool DefaultValue) -> FValue;
		auto StaticSwitch(const FMaterialExpressionInput& Condition,
			const FMaterialNumericInput& FalseValue,
			const FMaterialNumericInput& TrueValue) -> FValue;
		auto QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
			const FMaterialExpressionInput& High) -> FValue;
		auto FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
			const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> FValue;
		auto Coordinates() -> uint32;
		auto Fail(std::string Message, FGuid PortId = {}) -> uint32;
		auto GetNode(uint32 Index) const -> const FNode& { return Result.IR.Nodes.at(Index); }
		auto Finish(std::span<const FMaterialExpressionInput> Roots) -> FBuildResult;
		auto TakeFunctionOwners(const DMaterialFunction* Preview) -> std::vector<FMaterialFunctionOwnerStamp>;
		auto FinishFunctionPreview(const DMaterialFunction& Function, const FMaterialFunctionPort& Output,
			const FMaterialGraphRoots* Demanded) -> FBuildResult;
		template<typename RootOwner>
		auto FinishSurface(const RootOwner& Outputs, EMaterialDomain Domain = EMaterialDomain::Surface,
			const FMaterialGraphRoots* Demanded = nullptr, std::optional<uint32> PreviewOutput = {}) -> FBuildResult;
	private:
		auto FunctionPreviewInput(EMaterialProgramValueType Type) -> FValue;
		auto FunctionPreviewColor(const FValue& Value, EMaterialProgramValueType Type) -> uint32;
		auto BuildCustomOutputs(const FMaterialGraphRoots* Demanded) -> void;
		friend class FEmitter;
		auto AttributeLiteral(EMaterialProperty Property, const FMaterialProgramLiteral& Value) -> uint32;
		struct FSharedState
		{
			FBuildResult Result;
			std::vector<uint32> Depths;
			uint32 LinkCount = 0;
			std::vector<const DMaterialFunctionInterface*> ActiveFunctions;
			std::map<const DMaterialFunctionInterface*, FFunctionBody> Functions;
			std::unordered_map<FName, ETextureUsage> TextureUsages;
		};
		FGraphBuilderImpl(FGraphBuilderImpl& Parent,
			const FFunctionBody& Body, FGuid CallId);
		auto Admit(std::span<DMaterialExpression* const> InExpressions) -> void;
		bool bCompileReachableOnly;
		std::optional<EMaterialFunctionValidationMode> ValidationMode;
		bool bFunctionPreview = false;
		std::map<std::pair<EMaterialProgramValueType, EMaterialEvaluationStage>, uint32> ValidationInputs;
		auto ValidationInput(EMaterialProgramValueType Type, EMaterialEvaluationStage Stages) -> uint32;
#if DURIN_WITH_EDITORONLY_DATA
		auto BindFunctionCall(const DMaterialExpressionFunctionCall& Call, FEmitter& Emitter, FGraphBuilderImpl* Child) -> void;
#endif
		auto BuildAllExpressions() -> void;
		uint64 AuthoredLinks = 0;
		auto MatchesType(const FValue& Value, EMaterialProgramValueType Type) const -> bool;
		auto TryValidCast(FValue Value, EMaterialProgramValueType DestType) -> FValue;
		auto ResolveNumericInput(const FMaterialNumericInput& Input) -> uint32;
		auto ResolveNumericLink(const FMaterialExpressionInput& Input) -> uint32;
		auto ResolveOptionalChoice(const FMaterialExpressionInput& Input,
			const FMaterialNumericInput& DefaultValue) -> FValue;
		std::shared_ptr<FSharedState> Shared;
		FBuildResult& Result;
		std::vector<uint32>& Depths;
		uint32& LinkCount;
		FBuildEnvironment Environment;
		const FMaterialFunctionSignature* Signature = nullptr;
		std::string FunctionPath;
		std::vector<FGuid> CallPath;
		std::vector<FGuid> PortStack;
		std::map<FGuid, FValue> BoundInputs;
		using FOutputKey = std::pair<FGuid, int32>;
		// Traverse in authored order. GUIDs identify members, not the order of emitted instructions.
		std::vector<DMaterialExpression*> Expressions;
		std::unordered_map<FGuid, uint32> ExpressionIndices;
		std::map<FOutputKey, FValue> Values;
		std::set<FGuid> Active;
		std::set<FGuid> Built;
		auto BuildExpression(const DMaterialExpression& Expression) -> void;
		auto ReportMissingOutput(const DMaterialExpression& Expression, const FMaterialExpressionInput& Input) -> void;
		std::vector<FGuid> SourceStack;
	};

}
