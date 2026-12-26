#include "DObject/Class.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "MaterialExpressionGraphBuilder.h"

#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"

namespace Durin::MIR
{
	FGraphBuilderImpl::FGraphBuilderImpl(FBuildEnvironment InEnvironment)
		: Environment(std::move(InEnvironment))
	{
		check(IsInGameThread());
	}

	auto FGraphBuilderImpl::Fail(std::string Message, FGuid PortId) -> uint32
	{
		if (Result.Diagnostics.empty())
		{
			Result.Diagnostics.push_back({.LocationKind = EMaterialProgramDiagnosticLocationKind::Node,
				.NodeId = Context->CurrentExpression ? Context->CurrentExpression->Id : FGuid{}, .Message = std::move(Message),
				.PortId = PortId.IsValid() ? PortId : Context->DiagnosticPort, .FunctionAssetPath = Context->FunctionPath, .CallPath = Context->CallPath});
		}
		return InvalidIndex;
	}

	auto FGraphBuilderImpl::ReportMissingOutput(const DMaterialExpression& Expression,
		const FMaterialExpressionInput& Input) -> void
	{
		if (Cast<DMaterialExpressionTextureSample2D>(&Expression) || Cast<DMaterialExpressionTextureSampleParameter2D>(&Expression))
		{
			const auto Opcode = Cast<DMaterialExpressionTextureSampleParameter2D>(&Expression)
				? MIR::FInstruction{MIR::EAuthoring::TextureSampleParameter2D} : MIR::FInstruction{MIR::FTextureRead{EMaterialTextureReadMode::Implicit, MIR::ETexture::TextureSample2D, false}};
			if (!FindMaterialSampleOutput(Opcode, Input.OutputIndex)) Fail("Sample expression output selector is invalid.");
		}
		else if (const auto* Attributes = Cast<DMaterialExpressionGetMaterialAttributes>(&Expression))
		{
			const auto* Definition = std::in_range<uint8>(Input.OutputIndex)
				? FMaterialAttributeDefinitionMap::Find(static_cast<EMaterialProperty>(Input.OutputIndex)) : nullptr;
			if (!Definition || !Attributes->IsSelected(Definition->Property))
				Fail("Surface attribute output is not selected.");
		}
		else if (Input.OutputIndex != 0)
		{
			if (Cast<DMaterialExpressionFunctionInput>(&Expression)) Fail("Function input terminal has only its primary output.");
			else if (Cast<DMaterialExpressionFunctionOutput>(&Expression)) Fail("Function output terminal has only its primary output.");
			else Fail("Expression has only its primary output.");
		}
		// Keep existing selector diagnostics for known nodes. Registered outputs, including
		// those of new expression classes, are accepted without a central node-type schema.
		if (Result.Diagnostics.empty()) Fail("Expression Build did not register the requested output.", Input.GetOutputId());
	}

	auto FGraphBuilderImpl::BuildExpression(const DMaterialExpression& Expression) -> void
	{
		const FExpressionKey Key{Context, &Expression};
		if (!Result.Diagnostics.empty() || Built.contains(Key)) return;
		if (Context->Function && Cast<DMaterialExpressionCustomOutput>(&Expression))
		{
			Fail("Functions cannot declare a custom material output.");
			return;
		}
		if (Active.size() >= MaterialProgramMaxDepth || !Active.insert(Key).second)
		{
			Fail("Expression inputs contain a cycle or exceed the traversal depth bound.");
			return;
		}
		const TGuardValue Source(Context->CurrentExpression, &Expression);
		if (const auto* Parameter = Cast<DMaterialExpressionParameter>(&Expression))
		{
			const auto Definition = Parameter->GetParameterDefinition();
			if (Definition.Type == EMaterialParameterType::Texture)
				TextureUsages[Definition.Name] = Definition.TextureUsage;
		}
		Expression.Build(Emitter);
		Active.erase(Key);
		if (Result.Diagnostics.empty()) Built.insert(Key);
	}

	auto FGraphBuilderImpl::Resolve(const FMaterialExpressionInput& Input) -> FValue
	{
		check(IsInGameThread());
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		const auto* Source = Input.Expression.Get();
		if (!IsValid(Source))
			return Fail("Expression input is disconnected or refers to a missing expression.");
		BuildExpression(*Source);
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		const FExpressionKey Key{Context, Source};
		if (const auto Value = Values.find({Key, Input.OutputIndex}); Value != Values.end()) return Value->second;
		const TGuardValue Scope(Context->CurrentExpression, Source);
#if DURIN_WITH_EDITORONLY_DATA
		if (const auto Child = Subgraphs.find(Key); Child != Subgraphs.end())
			return ResolveFunctionOutput(Child->second, Input.OutputIndex);
#endif
		ReportMissingOutput(*Source, Input);
		return InvalidIndex;
	}

	auto FGraphBuilderImpl::Finish(std::span<const FMaterialExpressionInput> Roots) -> FBuildResult
	{
		if (Roots.size() > MaterialFunctionMaxOutputs) Fail("Expression root count exceeds the bound.");
		if (Result.Diagnostics.empty()) for (const auto& Root : Roots) Result.Roots.push_back(Emitter.ResolveIndex(Root));
		if (!Result.Diagnostics.empty())
		{
			Result.IR = {};
			Result.Roots.clear();
			Result.Parameters.clear();
			Result.Collections.clear();
			Result.Sources.clear();
		}
		else
		{
			std::ranges::sort(Result.Parameters, {}, &FMaterialCompilerParameterDeclaration::Id);
			std::ranges::sort(Result.Collections, {}, &FMaterialParameterCollectionLayout::CollectionId);
			Result.bSucceeded = true;
		}
		return std::move(Result);
	}

	auto BuildGraph(std::span<const FMaterialExpressionInput> Roots, FBuildEnvironment Environment) -> FBuildResult
	{
		return FGraphBuilderImpl(std::move(Environment)).Finish(Roots);
	}
}
