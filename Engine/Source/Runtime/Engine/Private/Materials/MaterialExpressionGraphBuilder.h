#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialFunctionTypes.h"

#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialProgramCompiler.h"
#include "MaterialValueBuilder.h"

namespace Durin { class DMaterialFunction; struct FMaterialGraphRoots; }

namespace Durin::MIR
{
	struct FBuildResult
	{
		FModule IR;
		std::vector<FMaterialCompilerParameterDeclaration> Parameters;
		std::vector<FMaterialParameterCollectionLayout> Collections;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
	};

	// One synchronous build owns the IR and every function invocation.
	class FGraphBuilderImpl
	{
	public:
		explicit FGraphBuilderImpl(const FMaterialCompilerEnvironment& Environment);
		FGraphBuilderImpl(const FGraphBuilderImpl&) = delete;
		auto operator=(const FGraphBuilderImpl&) -> FGraphBuilderImpl& = delete;
		auto BuildExpression(const DMaterialExpression& Expression, std::optional<int32> OutputIndex = {}) -> FExpressionValue;
		auto Finish() -> FBuildResult;
		auto FinishFunctionPreview(const DMaterialFunction& Preview, FGuid OutputId,
			const FMaterialGraphRoots* Demanded) -> FBuildResult;
		template<typename RootOwner>
		auto FinishSurface(const RootOwner& Outputs, EMaterialDomain Domain = EMaterialDomain::Surface,
			const FMaterialGraphRoots* Demanded = nullptr, FValueRef PreviewOutput = nullptr) -> FBuildResult;
	private:
		auto FunctionPreviewInput(EMaterialProgramValueType Type) -> FExpressionValue;
		auto FunctionPreviewColor(const FExpressionValue& Value, EMaterialProgramValueType Type) -> FValueRef;
		friend class FEmitter;
		auto Resolve(const FMaterialExpressionInput& Input) -> FExpressionValue;
		auto Fail(std::string Message) -> FValueRef;
		auto BindRoot(FValueRef Root) -> std::optional<uint32>;
		struct FSubgraphContext;
		struct FExpressionState
		{
			bool bBuilt = false;
			std::map<int32, FExpressionValue> Outputs;
			std::unique_ptr<FSubgraphContext> Subgraph;
		};
		struct FSubgraphContext
		{
			FSubgraphContext* Parent = nullptr;
			const DMaterialExpressionFunctionCall* Call = nullptr;
			const DMaterialFunction* Function = nullptr;
			std::unordered_map<const DMaterialExpression*, FExpressionState> Expressions;
			decltype(Expressions)::value_type* Current = nullptr;
		};
		auto RegisterFunction(const DMaterialFunction* Function) -> void;
		auto ResolveFunctionOutput(FSubgraphContext& Child, int32 Index) -> FExpressionValue;
		const FMaterialCompilerEnvironment& Environment;
		FBuildResult Result;
		FEmitter Emitter{*this};
		// Values borrow attributes across invocations. Appending must preserve their addresses.
		std::deque<FAttributes> AttributeValues;
		FModuleBuilder Module;
		FValueBuilder Values{Module};
		std::unordered_set<const DMaterialFunction*> Functions;
		FSubgraphContext RootContext;
		FSubgraphContext* Context = &RootContext;
		uint32 TraversalDepth = 0;
	};

}
#endif
