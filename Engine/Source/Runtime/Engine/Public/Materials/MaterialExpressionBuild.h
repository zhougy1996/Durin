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
		struct FTextureDefault
		{
			EMaterialTextureFallback Fallback = EMaterialTextureFallback::White;
			EMaterialProgramValueType Type = EMaterialProgramValueType::Texture2D;
		};
		struct FStaticBoolReference
		{
			FGuid DeclarationId;
			bool DefaultValue = false;
		};

		// Attribute storage lives in the build session shared by all function invocations.
		using FAttributes = std::vector<uint32>;
		struct FValue
		{
			FValue() = default;
			FValue(uint32 Index) : Value(Index) {}
			FValue(FTextureDefault Texture) : Value(std::move(Texture)) {}
			FValue(FStaticBoolReference StaticBool) : Value(std::move(StaticBool)) {}
			auto GetAttributes() const -> const FAttributes*
			{
				const auto* Fields = std::get_if<const FAttributes*>(&Value);
				return Fields ? *Fields : nullptr;
			}
			auto GetIndex() const -> uint32
			{
				const auto* Index = std::get_if<uint32>(&Value);
				return Index ? *Index : InvalidIndex;
			}
			auto GetTextureDefault() const -> const FTextureDefault* { return std::get_if<FTextureDefault>(&Value); }
			auto GetStaticBool() const -> const FStaticBoolReference* { return std::get_if<FStaticBoolReference>(&Value); }
		private:
			friend class FEmitter;
			explicit FValue(const FAttributes& Attributes) : Value(&Attributes) {}
			auto IsValid(size_t NodeCount) const -> bool
			{
				const auto* Index = std::get_if<uint32>(&Value);
				return !Index || *Index < NodeCount;
			}
			std::variant<uint32, FTextureDefault, FStaticBoolReference, const FAttributes*> Value = InvalidIndex;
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
			std::vector<FSource> Sources;
			std::vector<FMaterialProgramDiagnostic> Diagnostics;
			explicit operator bool() const { return bSucceeded; }
		};

		class FGraphBuilderImpl;

		// The graph builder owns this interface and the current expression identity.
		// Register every output during Build; never retain the emitter beyond that call.
		class FEmitter
		{
		public:
			FEmitter(const FEmitter&) = delete;
			auto operator=(const FEmitter&) -> FEmitter& = delete;
			ENGINE_API auto SetCustomOutputs(const FMaterialCustomOutputDefinition& Definition,
				std::span<const FMaterialExpressionInput> Inputs) -> void;
			ENGINE_API auto IsCompilingMaterial() const -> bool;
			ENGINE_API auto Output(int32 Index, FValue Value) -> void;
			ENGINE_API auto Resolve(const FMaterialExpressionInput& Input) -> FValue;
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
			ENGINE_API auto FunctionInput(const FMaterialFunctionPort& Port) -> FValue;
			ENGINE_API auto FunctionOutput(const DMaterialExpressionFunctionOutput& Terminal) -> void;
			ENGINE_API auto FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void;
			ENGINE_API auto MakeAttributes(FAttributes Values) -> FValue;
			ENGINE_API auto ResolveAttributes(const FMaterialExpressionInput& Input) -> const FAttributes*;
			// Operands must already match the instruction signature.
			ENGINE_API auto Emit(FNode Node) -> uint32;
			ENGINE_API auto CallShaderFunctionFile(std::string_view Source, FShaderFunction Signature,
				std::span<const uint32> Arguments) -> uint32;
			ENGINE_API auto CallShaderFunction(const FShaderFunctionCall& Function, std::span<const uint32> Arguments) -> uint32;
			ENGINE_API auto Literal(std::span<const float> Components) -> uint32;
			ENGINE_API auto Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension = EMaterialTextureDimension::Texture2D) -> uint32;
			ENGINE_API auto CollectionParameter(
				const DMaterialParameterCollection& Collection, FGuid ParameterId) -> uint32;
			ENGINE_API auto StaticBool(FGuid DeclarationId, bool DefaultValue) -> FValue;
			ENGINE_API auto StaticSwitch(const FMaterialExpressionInput& Condition,
				const FMaterialNumericInput& FalseValue,
				const FMaterialNumericInput& TrueValue) -> uint32;
			ENGINE_API auto QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
				const FMaterialExpressionInput& High) -> uint32;
			ENGINE_API auto FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
				const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> uint32;
			ENGINE_API auto IsNormalTexture(uint32 Index) const -> bool;
			ENGINE_API auto Fail(std::string Message, FGuid PortId = {}) -> void;
			ENGINE_API auto GetNode(uint32 Index) const -> const FNode&;
		private:
			friend class FGraphBuilderImpl;
			explicit FEmitter(FGraphBuilderImpl& InBuilder) : Builder(InBuilder) {}
			auto AttributeDefaults(const FMaterialAttributeValues& Defaults) -> FValue;
			auto FunctionValue(FValue Value, EMaterialProgramValueType Type, const FMaterialFunctionPort* Port) -> FValue;
			auto ResolveSwitchInput(const FMaterialNumericInput& DefaultValue,
				const FMaterialExpressionInput& Override = {}) -> uint32;
			FGraphBuilderImpl& Builder;
		};

		// Owning-thread, single-use build session. Finish publishes detached results.
		// Its lifetime must not cross a graph edit or an asynchronous dispatch.
		class FGraphBuilder
		{
		public:
			ENGINE_API explicit FGraphBuilder(std::span<DMaterialExpression* const> Expressions,
				FBuildEnvironment Environment = {});
			ENGINE_API ~FGraphBuilder();
			FGraphBuilder(const FGraphBuilder&) = delete;
			auto operator=(const FGraphBuilder&) -> FGraphBuilder& = delete;
			ENGINE_API auto Finish(std::span<const FMaterialExpressionInput> Roots) -> FBuildResult;
			ENGINE_API auto FinishSurface(const FMaterialRootInputs& Outputs) -> FBuildResult;
			// Local validation permits unavailable function bodies; opaque values never reach snapshots.
			ENGINE_API static auto ValidateSurface(std::span<DMaterialExpression* const> Expressions,
				const FMaterialRootInputs& Outputs, FXxHash128* OutCodeFingerprint = nullptr) -> FMaterialProgramValidationResult;
			ENGINE_API static auto ValidateFunction(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult;
		private:
			std::unique_ptr<FGraphBuilderImpl> Impl;
		};

		[[nodiscard]] ENGINE_API auto BuildGraph(
			std::span<DMaterialExpression* const> Expressions,
			std::span<const FMaterialExpressionInput> Roots,
			FBuildEnvironment Environment = {}) -> FBuildResult;
	}
}
