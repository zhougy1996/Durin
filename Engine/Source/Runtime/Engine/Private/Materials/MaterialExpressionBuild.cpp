#if DURIN_WITH_EDITOR
#include "DObject/Class.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionIO.h"
#include "MaterialExpressionGraphBuilder.h"

#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"

namespace Durin::MIR
{
	FGraphBuilderImpl::FGraphBuilderImpl(const FMaterialCompilerEnvironment& InEnvironment)
		: Environment(InEnvironment)
	{
		check(IsInGameThread());
	}

	auto FGraphBuilderImpl::Fail(std::string Message) -> FValueRef
	{
		if (Result.Diagnostics.empty())
		{
			auto& Diagnostic = Result.Diagnostics.emplace_back();
			Diagnostic.Message = std::move(Message);
			if (Context->Current) Diagnostic.NodeId = Context->Current->first->Id;
			if (Context->Function) Diagnostic.FunctionAssetPath = Context->Function->GetObjectPath();
		}
		return {};
	}

	auto FGraphBuilderImpl::BuildExpression(const DMaterialExpression& Expression, std::optional<int32> OutputIndex) -> FExpressionValue
	{
		if (!Result.Diagnostics.empty()) return {};
		const auto [Entry, Inserted] = Context->Expressions.try_emplace(&Expression);
		// Entry pointers survive rehashing during recursive builds.
		const TGuardValue Scope(Context->Current, &*Entry);
		auto& State = Entry->second;
		if (Inserted)
		{
			if (TraversalDepth >= MaterialProgramMaxDepth) return Fail("Expression traversal depth exceeds the bound.");
			const TGuardValue Depth(TraversalDepth, TraversalDepth + 1);
			Expression.Build(Emitter);
			if (!Result.Diagnostics.empty()) return {};
			State.bBuilt = true;
		}
		else if (!State.bBuilt)
			return Fail("Expression inputs contain a cycle.");

		if (!OutputIndex) return {};
		if (State.Subgraph) return ResolveFunctionOutput(*State.Subgraph, *OutputIndex);
		if (const auto Value = State.Outputs.find(*OutputIndex); Value != State.Outputs.end()) return Value->second;
		return Fail(std::format("Expression did not register output {}.", *OutputIndex));
	}

	auto FGraphBuilderImpl::Resolve(const FMaterialExpressionInput& Input) -> FExpressionValue
	{
		check(IsInGameThread());
		if (!Result.Diagnostics.empty()) return {};
		const auto* Source = Input.Expression.Get();
		if (!IsValid(Source))
			return Fail("Expression input is disconnected or refers to a missing expression.");
		return BuildExpression(*Source, Input.OutputIndex);
	}

	auto FGraphBuilderImpl::BindRoot(FValueRef Root) -> std::optional<uint32>
	{
		if (!Root) return {};
		const auto Index = Values.BindRoot(Root);
		if (!Index) Fail("Material output exceeds the expanded link bound.");
		return Index;
	}

	auto FGraphBuilderImpl::Finish() -> FBuildResult
	{
		if (Result.Diagnostics.empty())
		{
			std::ranges::sort(Result.Parameters, {}, &FMaterialCompilerParameterDeclaration::Id);
			std::ranges::sort(Result.Collections, {}, &FMaterialParameterCollectionLayout::CollectionId);
			Result.IR = std::move(Module).Freeze();
		}
		return std::move(Result);
	}
}
#endif
