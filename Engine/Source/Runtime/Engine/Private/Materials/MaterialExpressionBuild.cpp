#include "DObject/Class.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "MaterialExpressionGraphBuilder.h"

#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"
#include "Materials/MaterialFunction.h"

namespace Durin::MIR
{
	FGraphBuilder::FGraphBuilder(std::span<DMaterialExpression* const> Expressions,
		FBuildEnvironment Environment)
		: Impl(std::make_unique<FGraphBuilderImpl>(Expressions, std::move(Environment)))
	{
	}

	FGraphBuilder::~FGraphBuilder() = default;

	auto FGraphBuilder::Finish(std::span<const FMaterialExpressionInput> Roots) -> FBuildResult
	{
		return Impl->Finish(Roots);
	}

	auto FGraphBuilder::ValidateFunction(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult
	{
		return FGraphBuilderImpl(Expressions).ValidateFunction(DeriveMaterialFunctionSignature(Expressions));
	}

	FGraphBuilderImpl::FGraphBuilderImpl(std::span<DMaterialExpression* const> InExpressions, FBuildEnvironment InEnvironment)
	{
		// Public builders may outlive the caller's pointer array.
		if (InExpressions.size() > MaterialProgramMaxNodeCount)
		{
			Fail("Expression collection exceeds the authored node bound.");
			return;
		}
		Shared->Environment = std::move(InEnvironment);
		Shared->RootExpressions.assign(InExpressions.begin(), InExpressions.end());
		Admit(Shared->RootExpressions);
	}

	FGraphBuilderImpl::FGraphBuilderImpl(const FMaterialExpressionCollection& Collection, FBuildEnvironment InEnvironment,
		bool bInCompileReachableOnly) : bCompileReachableOnly(bInCompileReachableOnly)
	{
		Shared->Environment = std::move(InEnvironment);
		Admit(Collection.Expressions);
	}

#if DURIN_WITH_EDITORONLY_DATA
	FGraphBuilderImpl::FGraphBuilderImpl(FGraphBuilderImpl& Parent, const DMaterialFunction& Function, FFunctionState& State, FGuid CallId)
		: bCompileReachableOnly(Parent.bCompileReachableOnly), Shared(Parent.Shared), bFunction(true),
		  FunctionPath(State.Owner.AssetPath), CallPath(Parent.CallPath), ExpressionIndices(State.ExpressionIndices)
	{
		CallPath.push_back(CallId);
		Admit(Function.GetExpressionCollection().Expressions);
	}
#endif

	auto FGraphBuilderImpl::Admit(std::span<const TObjectPtr<DMaterialExpression>> InExpressions) -> void
	{
		check(IsInGameThread());
		if (InExpressions.size() > MaterialProgramMaxNodeCount)
		{
			Fail("Expression collection exceeds the authored node bound.");
			return;
		}
		Expressions = InExpressions;
		// Repeated calls share membership, while values and bindings are invocation-local.
		if (!ExpressionIndices.empty()) return;
		uint64 AuthoredLinks = 0;
		ExpressionIndices.reserve(InExpressions.size());
		std::unordered_map<FGuid, FMaterialParameterDefinition> ParameterOwners;
		std::unordered_set<FName> ParameterNames;
		std::map<FGuid, std::pair<FName, bool>> StaticBoolDeclarations;
		std::unordered_map<FName, FGuid> StaticBoolNames;
		for (DMaterialExpression* Expression : Expressions)
		{
			if (!IsValid(Expression) || !Expression->Id.IsValid()
				|| !ExpressionIndices.emplace(Expression->Id, static_cast<uint32>(ExpressionIndices.size())).second)
			{
				Fail("Expression collection contains a null owner, invalid GUID, or duplicate GUID.");
				return;
			}
			if (bCompileReachableOnly) continue;
			if (const auto* StaticBool = Cast<DMaterialExpressionStaticBool>(Expression))
			{
				const auto Existing = StaticBoolDeclarations.find(StaticBool->DeclarationId);
				const auto ExistingName = StaticBoolNames.find(StaticBool->Name);
				if (!StaticBool->DeclarationId.IsValid() || StaticBool->Name.IsNone()
					|| (Existing == StaticBoolDeclarations.end()
						&& StaticBoolDeclarations.size() >= MaterialMaxStaticBoolDeclarations)
					|| (Existing != StaticBoolDeclarations.end()
						&& Existing->second != std::pair{StaticBool->Name, StaticBool->DefaultValue})
					|| (ExistingName != StaticBoolNames.end()
						&& ExistingName->second != StaticBool->DeclarationId))
				{
					Fail("Static bool declarations require unique valid GUIDs and names and are bounded to 32 per root.");
					return;
				}
				StaticBoolDeclarations.emplace(StaticBool->DeclarationId,
					std::pair{StaticBool->Name, StaticBool->DefaultValue});
				StaticBoolNames.emplace(StaticBool->Name, StaticBool->DeclarationId);
			}

			AuthoredLinks += Expression->GetAuthoredInputCount();
			if (AuthoredLinks > MaterialProgramMaxLinkCount)
			{
				Fail("Expression collection exceeds the authored input/link bound.");
				return;
			}
			if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression))
			{
				if (bFunction || !Parameter->Metadata.Id.IsValid())
				{
					Fail("Parameter expressions require valid parameter GUIDs and a material owner.");
					return;
				}
				const auto Definition = Parameter->GetParameterDefinition();
				const auto [Owner, bInserted] = ParameterOwners.emplace(Definition.Id, Definition);
				if ((!bInserted && Owner->second != Definition)
					|| (bInserted && !ParameterNames.insert(Definition.Name).second)
					|| !ValidateMaterialParameterDefinitions(std::span(&Definition, 1)))
				{
					Fail("Parameter expression metadata or default is invalid.");
					return;
				}
			}
		}
		if (ParameterOwners.size() > MaterialMaxParameterDefinitionCount)
		{
			Fail("Expression collection exceeds the parameter declaration bound.");
			return;
		}
		for (const auto& [Id, Definition] : ParameterOwners)
			if (ExpressionIndices.contains(Id))
			{
				Fail("Parameter identity must be distinct from expression identity.");
				return;
			}
	}

	auto FGraphBuilderImpl::Fail(std::string Message, FGuid PortId) -> uint32
	{
		if (Result.Diagnostics.empty())
		{
			Result.Diagnostics.push_back({.LocationKind = EMaterialProgramDiagnosticLocationKind::Node,
				.NodeId = CurrentExpressionId, .Message = std::move(Message),
				.PortId = PortId.IsValid() ? PortId : DiagnosticPort, .FunctionAssetPath = FunctionPath, .CallPath = CallPath});
		}
		return InvalidIndex;
	}

	auto FGraphBuilderImpl::ReportMissingOutput(const DMaterialExpression& Expression,
		const FMaterialExpressionInput& Input) -> void
	{
		if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(&Expression))
		{
			if (Input.OutputIndex < 0 || static_cast<size_t>(Input.OutputIndex) >= Call->FunctionOutputs.size())
				Fail("Function call output index is not bound.");
		}
		else if (Cast<DMaterialExpressionTextureSample2D>(&Expression) || Cast<DMaterialExpressionTextureSampleParameter2D>(&Expression))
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
		if (!Result.Diagnostics.empty() || Built.contains(Expression.Id)) return;
		if (bFunction && Cast<DMaterialExpressionCustomOutput>(&Expression))
		{
			Fail("Functions cannot declare a custom material output.");
			return;
		}
		if (Active.size() >= MaterialProgramMaxDepth || !Active.insert(Expression.Id).second)
		{
			Fail("Expression inputs contain a cycle or exceed the traversal depth bound.");
			return;
		}
		const TGuardValue Source(CurrentExpressionId, Expression.Id);
		if (const auto* Parameter = Cast<DMaterialExpressionParameter>(&Expression))
		{
			const auto Definition = Parameter->GetParameterDefinition();
			if (Definition.Type == EMaterialParameterType::Texture)
				Shared->TextureUsages[Definition.Name] = Definition.TextureUsage;
		}
		Expression.Build(Emitter);
		Active.erase(Expression.Id);
		if (Result.Diagnostics.empty()) Built.insert(Expression.Id);
	}

	auto FGraphBuilderImpl::Resolve(const FMaterialExpressionInput& Input) -> FValue
	{
		check(IsInGameThread());
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		const FGuid SourceId = Input.GetExpressionId();
		const auto Found = ExpressionIndices.find(SourceId);
		if (Found == ExpressionIndices.end() || Expressions[Found->second].Get() != Input.Expression.Get())
			return Fail("Expression input is disconnected or refers to a missing expression.");
		BuildExpression(*Input.Expression);
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		if (const auto Value = Values.find({SourceId, Input.OutputIndex}); Value != Values.end()) return Value->second;
		const TGuardValue Source(CurrentExpressionId, SourceId);
		ReportMissingOutput(*Input.Expression, Input);
		return InvalidIndex;
	}

	auto FGraphBuilderImpl::BuildAllExpressions() -> void
	{
		for (DMaterialExpression* Expression : Expressions)
		{
			if (!Result.Diagnostics.empty()) return;
			BuildExpression(*Expression);
		}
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

	auto BuildGraph(std::span<DMaterialExpression* const> Expressions,
		std::span<const FMaterialExpressionInput> Roots, FBuildEnvironment Environment) -> FBuildResult
	{
		FGraphBuilderImpl Context(Expressions, std::move(Environment));
		return Context.Finish(Roots);
	}
}
