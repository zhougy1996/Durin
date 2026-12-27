#pragma once

#include "CoreMinimal.h"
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
		inline constexpr uint32 InvalidIndex = 0xffffffffu;
		// Attribute storage lives in the build session shared by all function invocations.
		using FAttributes = std::vector<uint32>;
		struct FExpressionValue
		{
			FExpressionValue() = default;
			FExpressionValue(uint32 Index, bool bDecodeNormal = false) : Value(FNodeRef{Index, bDecodeNormal}) {}
			FExpressionValue(std::same_as<bool> auto bStaticBool) : Value(bStaticBool) {}
			auto GetAttributes() const -> const FAttributes*
			{
				const auto* Fields = std::get_if<const FAttributes*>(&Value);
				return Fields ? *Fields : nullptr;
			}
			auto GetIndex() const -> uint32
			{
				const auto* Node = std::get_if<FNodeRef>(&Value);
				return Node ? Node->Index : InvalidIndex;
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
			auto IsValid(size_t NodeCount) const -> bool
			{
				const auto* Node = std::get_if<FNodeRef>(&Value);
				return !Node || Node->Index < NodeCount;
			}
			struct FNodeRef { uint32 Index; bool bDecodeNormal; };
			std::variant<FNodeRef, bool, const FAttributes*> Value = FNodeRef{InvalidIndex, false};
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
		// Register every output during Build. Numeric handles identify build occurrences,
		// not module indices. Resolve them with GetValue only during this build.
		class FEmitter
		{
		public:
			FEmitter(const FEmitter&) = delete;
			auto operator=(const FEmitter&) -> FEmitter& = delete;
			ENGINE_API auto SetCustomOutputs(const FMaterialCustomOutputDefinition& Definition,
				std::span<const FMaterialExpressionInput> Inputs) -> void;
			ENGINE_API auto Output(int32 Index, FExpressionValue Value) -> void;
			ENGINE_API auto Resolve(const FMaterialExpressionInput& Input) -> FExpressionValue;
			ENGINE_API auto InputDefaultFloat(const FMaterialExpressionInput& Input, float Default) -> uint32;
			// DefaultWidth constrains retained constants only. The consumer checks the connected value.
			ENGINE_API auto ResolveNumericInput(const FMaterialNumericInput& Input, uint32 DefaultWidth = 0) -> uint32;
			ENGINE_API auto ResolveIndex(const FMaterialExpressionInput& Input) -> uint32;
			// Casts an emitted value or reports an error. Numeric casts can truncate
			// trailing lanes or replicate a scalar to the requested vector width.
			ENGINE_API auto ValidCast(uint32 Code, EMaterialProgramValueType DestType) -> uint32;
			ENGINE_API auto CastNumericOperand(uint32 Value, EMaterialProgramValueType Width) -> uint32;
			auto Add(uint32 A, uint32 B) -> uint32 { return BinaryArithmetic(EOperator::Add, A, B); }
			auto Subtract(uint32 A, uint32 B) -> uint32 { return BinaryArithmetic(EOperator::Subtract, A, B); }
			auto Multiply(uint32 A, uint32 B) -> uint32 { return BinaryArithmetic(EOperator::Multiply, A, B); }
			auto Divide(uint32 A, uint32 B) -> uint32 { return BinaryArithmetic(EOperator::Divide, A, B); }
			ENGINE_API auto Constant(float Value) -> uint32;
			ENGINE_API auto Channel(uint32 Value, uint8 Lane) -> uint32;
			ENGINE_API auto Vector2(uint32 X, uint32 Y) -> uint32;
			ENGINE_API auto Vector3(uint32 X, uint32 Y, uint32 Z) -> uint32;
			ENGINE_API auto UVChannel(uint32 Index) -> uint32;
			ENGINE_API auto TransformDirection(uint32 Value, EMaterialCoordinateSpace From, EMaterialCoordinateSpace To) -> uint32;
			ENGINE_API auto LerpWithScalarWeight(uint32 A, uint32 B, uint32 Alpha) -> uint32;
			ENGINE_API auto UnaryArithmetic(EOperator Operation, uint32 Input) -> uint32;
			ENGINE_API auto BinaryArithmetic(EOperator Operation, uint32 Left, uint32 Right) -> uint32;
			ENGINE_API auto TernaryArithmetic(EOperator Operation, uint32 A, uint32 B, uint32 C) -> uint32;
			ENGINE_API auto FunctionInput(const FMaterialFunctionPort& Port) -> FExpressionValue;
			ENGINE_API auto FunctionOutput(const DMaterialExpressionFunctionOutput& Terminal) -> void;
			ENGINE_API auto FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void;
			ENGINE_API auto MakeAttributes(FAttributes Values) -> FExpressionValue;
			ENGINE_API auto ResolveAttributes(const FMaterialExpressionInput& Input) -> const FAttributes*;
			// Operands must already match the instruction signature.
			auto Emit(FOperationView Operation, EMaterialProgramValueType Type, std::initializer_list<uint32> Uses) -> uint32
			{
				return Emit(Operation, Type, std::span<const uint32>(Uses));
			}
			ENGINE_API auto Emit(FOperationView Operation,
				EMaterialProgramValueType Type = EMaterialProgramValueType::Float,
				std::span<const uint32> Uses = {}) -> uint32;
			ENGINE_API auto CallShaderFunctionFile(std::string_view Source, FShaderFunction Signature,
				std::span<const uint32> Arguments) -> uint32;
			ENGINE_API auto CallShaderFunction(const FShaderFunctionCall& Function, std::span<const uint32> Arguments) -> uint32;
			ENGINE_API auto Literal(std::span<const float> Components) -> uint32;
			ENGINE_API auto Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension = EMaterialTextureDimension::Texture2D) -> uint32;
			ENGINE_API auto CollectionParameter(
				const DMaterialParameterCollection& Collection, FGuid ParameterId) -> uint32;
			ENGINE_API auto StaticBool(FGuid DeclarationId, bool DefaultValue) -> FExpressionValue;
			ENGINE_API auto StaticSwitch(const FMaterialExpressionInput& Condition,
				const FMaterialNumericInput& FalseValue,
				const FMaterialNumericInput& TrueValue) -> uint32;
			ENGINE_API auto QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
				const FMaterialExpressionInput& High) -> uint32;
			ENGINE_API auto FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
				const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> uint32;
			ENGINE_API auto Fail(std::string Message) -> void;
			ENGINE_API auto GetValue(uint32 Index) const -> const FValue&;
		private:
			friend class FGraphBuilderImpl;
			explicit FEmitter(FGraphBuilderImpl& InBuilder) : Builder(InBuilder) {}
			auto AttributeDefaults(const FMaterialAttributeValues& Defaults) -> FExpressionValue;
			auto FunctionValue(FExpressionValue Value, const FMaterialFunctionPort& Port) -> FExpressionValue;
			auto ResolveSwitchInput(const FMaterialNumericInput& DefaultValue,
				const FMaterialExpressionInput& Override = {}) -> uint32;
			FGraphBuilderImpl& Builder;
		};

		// Follow connected inputs synchronously on the owning thread.
		[[nodiscard]] ENGINE_API auto BuildSurface(const FMaterialRootInputs& Outputs,
			FBuildEnvironment Environment = {}) -> FBuildResult;
		[[nodiscard]] ENGINE_API auto BuildGraph(
			std::span<const FMaterialExpressionInput> Roots,
			FBuildEnvironment Environment = {}) -> FBuildResult;
	}
}
