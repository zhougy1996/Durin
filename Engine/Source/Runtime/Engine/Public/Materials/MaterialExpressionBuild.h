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
	struct FMaterialCustomOutputDefinition;
	namespace MIR
	{
		inline constexpr uint32 InvalidIndex = 0xffffffffu;
		struct FTextureDefault
		{
			FMaterialSamplerState Sampler;
			EMaterialTextureFallback Fallback = EMaterialTextureFallback::White;
			EMaterialTextureDimension Dimension = EMaterialTextureDimension::Texture2D;
		};
		struct FStaticBoolReference
		{
			FGuid DeclarationId;
			bool DefaultValue = false;
		};

		// Function texture defaults are values, not fake resource nodes or IR indices.
		struct FValue
		{
			std::variant<uint32, FTextureDefault, FStaticBoolReference> Value = InvalidIndex;
			FValue() = default;
			FValue(uint32 Index) : Value(Index) {}
			FValue(FTextureDefault Texture) : Value(std::move(Texture)) {}
			FValue(FStaticBoolReference StaticBool) : Value(std::move(StaticBool)) {}
			auto GetIndex() const -> const uint32* { return std::get_if<uint32>(&Value); }
			auto GetTexture() const -> const FTextureDefault* { return std::get_if<FTextureDefault>(&Value); }
			auto GetStaticBool() const -> const FStaticBoolReference* { return std::get_if<FStaticBoolReference>(&Value); }
		};

		// Supplied by the owning function collection. The provider may not load assets.
		struct FFunctionBody
		{
			FMaterialFunctionSignature Signature;
			std::vector<DMaterialExpression*> Expressions;
			std::string AssetPath;
			uint64 Revision = 0;
		};
		struct FBuildEnvironment
		{
			std::function<std::optional<FFunctionBody>(const DMaterialFunctionInterface&)> FindFunction;
			EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
			ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
			std::vector<FMaterialStaticBoolValue> StaticBools;
		};
		struct FFunctionDependency
		{
			std::string AssetPath;
			uint64 Revision = 0;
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
			std::vector<FFunctionDependency> Dependencies;
			std::vector<FMaterialProgramDiagnostic> Diagnostics;
			explicit operator bool() const { return bSucceeded; }
		};

		class FGraphBuilderImpl;

		// A call-local emission interface. The builder owns traversal and invocation state.
		// Register every output during Build; never retain the emitter beyond that call.
		class FEmitter
		{
		public:
			FEmitter(const FEmitter&) = delete;
			auto operator=(const FEmitter&) -> FEmitter& = delete;
			ENGINE_API auto SetCustomOutputs(const FMaterialCustomOutputDefinition& Definition,
				std::span<const std::optional<FValue>> Args) -> void;
			ENGINE_API auto IsCompilingMaterial() const -> bool;
			ENGINE_API auto Output(int32 Index, FValue Value) -> void;
			ENGINE_API auto Resolve(const FMaterialExpressionInput& Input) -> FValue;
			ENGINE_API auto InputDefaultFloat(const FMaterialExpressionInput& Input, float Default) -> uint32;
			ENGINE_API auto ResolveNumericInput(const FMaterialNumericInput& Input) -> uint32;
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
			ENGINE_API auto FunctionInput(FGuid PortId) -> FValue;
			ENGINE_API auto FunctionOutput(FGuid PortId, const FMaterialExpressionInput& Source) -> FValue;
			ENGINE_API auto FunctionCall(const DMaterialExpressionFunctionCall& Call) -> void;
			// Called in property order. An empty assignment inherits the prototype or definition default.
			using FAttributeAssignment = std::function<std::optional<uint32>(EMaterialProperty)>;
			ENGINE_API auto Aggregate(uint32 Prototype, const FAttributeAssignment& Assignment) -> uint32;
			ENGINE_API auto Attribute(uint32 Aggregate, EMaterialProperty Property) -> uint32;
			ENGINE_API auto Emit(FNode Node) -> uint32;
			ENGINE_API auto CallShaderFunctionFile(std::string_view Source, FShaderFunction Signature,
				std::span<const uint32> Arguments) -> uint32;
			ENGINE_API auto CallShaderFunction(const FShaderFunctionCall& Function, std::span<const uint32> Arguments) -> uint32;
			ENGINE_API auto Literal(std::span<const float> Components) -> uint32;
			ENGINE_API auto Parameter(FName Name, EMaterialParameterType Type, EMaterialTextureDimension Dimension = EMaterialTextureDimension::Texture2D) -> uint32;
			ENGINE_API auto CollectionParameter(
				const DMaterialParameterCollection& Collection, FGuid ParameterId) -> uint32;
			ENGINE_API auto Numeric(FInstruction Instruction, EMaterialProgramValueType Type,
				std::initializer_list<FMaterialNumericInputView> Inputs) -> uint32;
			ENGINE_API auto Transform(ETransform Operation,
				const FMaterialNumericInput& Input, EMaterialCoordinateSpace Source,
				EMaterialCoordinateSpace Destination) -> uint32;
			ENGINE_API auto StaticBool(FGuid DeclarationId, bool DefaultValue) -> FValue;
			ENGINE_API auto StaticSwitch(const FMaterialExpressionInput& Condition,
				const FMaterialNumericInput& FalseValue,
				const FMaterialNumericInput& TrueValue) -> FValue;
			ENGINE_API auto QualitySwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& Low,
				const FMaterialExpressionInput& High) -> FValue;
			ENGINE_API auto FeatureLevelSwitch(const FMaterialNumericInput& DefaultValue, const FMaterialExpressionInput& ES3_1,
				const FMaterialExpressionInput& SM5, const FMaterialExpressionInput& SM6) -> FValue;
			ENGINE_API auto Coordinates() -> uint32;
			ENGINE_API auto IsNormalTexture(FValue Value) const -> bool;
			ENGINE_API auto Fail(std::string Message, FGuid PortId = {}) -> void;
			ENGINE_API auto GetNode(uint32 Index) const -> const FNode&;
		private:
			friend class FGraphBuilderImpl;
			FEmitter(FGraphBuilderImpl& InBuilder, FGuid InExpressionId)
				: Builder(InBuilder), ExpressionId(InExpressionId) {}
			FGraphBuilderImpl& Builder;
			const FGuid ExpressionId;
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
