#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialFunctionTypes.h"
#include "Materials/MaterialIR.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialTypes.h"
#include "RHIFeatureLevel.h"

namespace Durin
{
	class DMaterialParameterCollection;
	class DMaterialExpressionFunctionCall;
	class DMaterialExpressionFunctionOutput;
	struct FMaterialCustomOutputDefinition;
	namespace MIR
	{
		// References borrow immutable values from the current module.
		using FValueRef = const FValue*;

		// Attribute storage lives in the build session shared by all function invocations.
		using FAttributes = std::vector<FValueRef>;
		struct FExpressionValue
		{
			FExpressionValue() = default;
			FExpressionValue(FValueRef Ref, bool bDecodeNormal = false) : Value(FNodeRef{Ref, bDecodeNormal}) {}
			FExpressionValue(std::same_as<bool> auto bStaticBool) : Value(bStaticBool) {}
			auto GetAttributes() const -> const FAttributes*
			{
				const auto* Fields = std::get_if<const FAttributes*>(&Value);
				return Fields ? *Fields : nullptr;
			}
			auto GetRef() const -> FValueRef
			{
				const auto* Node = std::get_if<FNodeRef>(&Value);
				return Node ? Node->Ref : nullptr;
			}
			auto NeedsNormalDecode() const -> bool
			{
				const auto* Node = std::get_if<FNodeRef>(&Value);
				return Node && Node->bDecodeNormal;
			}
			auto GetStaticBool() const -> const bool* { return std::get_if<bool>(&Value); }
		private:
			friend class FEmitter;
			explicit FExpressionValue(const FAttributes& Attributes) : Value(&Attributes) {}
			auto IsValid(const FValueList& Values) const -> bool
			{
				const auto* Node = std::get_if<FNodeRef>(&Value);
				return !Node || (Node->Ref && Values.IndexOf(*Node->Ref));
			}
			struct FNodeRef { FValueRef Ref; bool bDecodeNormal; };
			std::variant<FNodeRef, bool, const FAttributes*> Value = FNodeRef{};
		};

		struct FBuildEnvironment
		{
			EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
			ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
			std::vector<FMaterialStaticBoolValue> StaticBools;
		};
		// Detached result. No expression, texture, or callee object is retained.
		struct FBuildResult
		{
			// Completed outcome; diagnostics and payload emptiness do not define success.
			bool bSucceeded = false;
			FModule IR;
			std::vector<uint32> Roots;
			std::vector<FMaterialCompilerParameterDeclaration> Parameters;
			std::vector<FMaterialParameterCollectionLayout> Collections;
			std::vector<FMaterialProgramDiagnostic> Diagnostics;
			explicit operator bool() const { return bSucceeded; }
		};

		class FGraphBuilderImpl;

		// The graph builder owns this interface and the current expression identity.
		// Register every output during Build. References borrow the current module.
		class FEmitter
		{
		public:
			FEmitter(const FEmitter&) = delete;
			auto operator=(const FEmitter&) -> FEmitter& = delete;
			ENGINE_API auto SetCustomOutputs(const FMaterialCustomOutputDefinition& Definition,
				std::span<const FMaterialExpressionInput> Inputs) -> void;
			ENGINE_API auto Output(int32 Index, FExpressionValue Value) -> void;
			ENGINE_API auto Resolve(const FMaterialExpressionInput& Input) -> FExpressionValue;
			ENGINE_API auto InputDefaultFloat(const FMaterialExpressionInput& Input, float Default) -> FValueRef;
			// DefaultWidth constrains retained constants only. The consumer checks the connected value.
			ENGINE_API auto ResolveNumericInput(const FMaterialNumericInput& Input, uint32 DefaultWidth = 0) -> FValueRef;
			ENGINE_API auto ResolveValue(const FMaterialExpressionInput& Input) -> FValueRef;
			// Casts an emitted value or reports an error. Numeric casts can truncate
			// trailing lanes or replicate a scalar to the requested vector width.
			ENGINE_API auto ValidCast(FValueRef Code, EMaterialProgramValueType DestType) -> FValueRef;
			ENGINE_API auto CastNumericOperand(FValueRef Value, EMaterialProgramValueType Width) -> FValueRef;
			auto Add(FValueRef A, FValueRef B) -> FValueRef { return BinaryArithmetic(EOperator::Add, A, B); }
			auto Subtract(FValueRef A, FValueRef B) -> FValueRef { return BinaryArithmetic(EOperator::Subtract, A, B); }
			auto Multiply(FValueRef A, FValueRef B) -> FValueRef { return BinaryArithmetic(EOperator::Multiply, A, B); }
			auto Divide(FValueRef A, FValueRef B) -> FValueRef { return BinaryArithmetic(EOperator::Divide, A, B); }
			ENGINE_API auto Constant(float Value) -> FValueRef;
			ENGINE_API auto Channel(FValueRef Value, uint8 Lane) -> FValueRef;
			ENGINE_API auto Vector2(FValueRef X, FValueRef Y) -> FValueRef;
			ENGINE_API auto Vector3(FValueRef X, FValueRef Y, FValueRef Z) -> FValueRef;
			ENGINE_API auto UVChannel(uint32 Index) -> FValueRef;
			ENGINE_API auto TransformDirection(FValueRef Value, EMaterialCoordinateSpace From, EMaterialCoordinateSpace To) -> FValueRef;
			ENGINE_API auto LerpWithScalarWeight(FValueRef A, FValueRef B, FValueRef Alpha) -> FValueRef;
			ENGINE_API auto UnaryArithmetic(EOperator Operation, FValueRef Input) -> FValueRef;
			ENGINE_API auto BinaryArithmetic(EOperator Operation, FValueRef Left, FValueRef Right) -> FValueRef;
			ENGINE_API auto TernaryArithmetic(EOperator Operation, FValueRef A, FValueRef B, FValueRef C) -> FValueRef;
			ENGINE_API auto FunctionInput(const FMaterialFunctionPort& Port) -> FExpressionValue;
			ENGINE_API auto FunctionOutput(const DMaterialExpressionFunctionOutput& Terminal) -> void;
			ENGINE_API auto FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void;
			ENGINE_API auto MakeAttributes(FAttributes Values) -> FExpressionValue;
			ENGINE_API auto ResolveAttributes(const FMaterialExpressionInput& Input) -> const FAttributes*;
			// Operands must already match the instruction signature.
			ENGINE_API auto Emit(FValue&& Value, std::span<const FValueRef> Inputs = {}) -> FValueRef;
			auto Emit(FValue&& Value, std::initializer_list<FValueRef> Inputs) -> FValueRef
			{
				return Emit(std::move(Value), std::span(Inputs));
			}
			ENGINE_API auto CallShaderFunctionFile(std::string_view Source, FShaderFunction Signature,
				std::span<const FValueRef> Arguments) -> FValueRef;
			ENGINE_API auto Literal(std::span<const float> Components) -> FValueRef;
			ENGINE_API auto Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension = EMaterialTextureDimension::Texture2D) -> FValueRef;
			ENGINE_API auto CollectionParameter(
				const DMaterialParameterCollection& Collection, FGuid ParameterId) -> FValueRef;
			ENGINE_API auto StaticBool(FGuid DeclarationId, bool DefaultValue) -> FExpressionValue;
			ENGINE_API auto StaticSwitch(const FMaterialExpressionInput& Condition,
				const FMaterialNumericInput& FalseValue,
				const FMaterialNumericInput& TrueValue) -> FValueRef;
			ENGINE_API auto QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
				const FMaterialExpressionInput& High) -> FValueRef;
			ENGINE_API auto FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
				const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> FValueRef;
			ENGINE_API auto Fail(std::string Message) -> void;
		private:
			friend class FGraphBuilderImpl;
			explicit FEmitter(FGraphBuilderImpl& InBuilder) : Builder(InBuilder) {}
			auto AttributeDefaults(const FMaterialAttributeValues& Defaults) -> FExpressionValue;
			auto FunctionValue(FExpressionValue Value, const FMaterialFunctionPort& Port) -> FExpressionValue;
			auto ResolveSwitchInput(const FMaterialNumericInput& DefaultValue,
				const FMaterialExpressionInput& Override = {}) -> FValueRef;
			FGraphBuilderImpl& Builder;
		};

		// Follow connected inputs synchronously on the owning thread.
		[[nodiscard]] ENGINE_API auto BuildSurface(const FMaterialRootInputs& Outputs,
			FBuildEnvironment Environment = {}, EMaterialDomain Domain = EMaterialDomain::Surface) -> FBuildResult;
		[[nodiscard]] ENGINE_API auto BuildGraph(
			std::span<const FMaterialExpressionInput> Roots,
			FBuildEnvironment Environment = {}) -> FBuildResult;
	}
}
#endif
