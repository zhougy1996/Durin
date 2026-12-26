#pragma once

#include "CoreMinimal.h"
#include "Texture/TextureDefines.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"

#include "Materials/MaterialExpressionBuild.h"

namespace Durin { class DMaterialFunction; struct FMaterialGraphRoots; }

namespace Durin::MIR
{
	// One synchronous build owns the IR and every function invocation.
	class FGraphBuilderImpl
	{
	public:
		explicit FGraphBuilderImpl(FBuildEnvironment Environment);
		FGraphBuilderImpl(const FGraphBuilderImpl&) = delete;
		auto operator=(const FGraphBuilderImpl&) -> FGraphBuilderImpl& = delete;
		auto Finish(std::span<const FMaterialExpressionInput> Roots) -> FBuildResult;
		auto TakeFunctionOwners() -> std::vector<FMaterialFunctionOwnerStamp>;
		auto FinishFunctionPreview(const DMaterialFunction& Preview, FGuid OutputId,
			const FMaterialGraphRoots* Demanded) -> FBuildResult;
		template<typename RootOwner>
		auto FinishSurface(const RootOwner& Outputs, EMaterialDomain Domain = EMaterialDomain::Surface,
			const FMaterialGraphRoots* Demanded = nullptr, std::optional<uint32> PreviewOutput = {}) -> FBuildResult;
	private:
		auto FunctionPreviewInput(EMaterialProgramValueType Type) -> FValue;
		auto FunctionPreviewColor(const FValue& Value, EMaterialProgramValueType Type) -> uint32;
		auto BuildCustomOutputs(std::span<const TObjectPtr<DMaterialExpression>> Expressions, const FMaterialGraphRoots* Demanded) -> void;
		friend class FEmitter;
		auto Resolve(const FMaterialExpressionInput& Input) -> FValue;
		auto Fail(std::string Message, FGuid PortId = {}) -> uint32;
		struct FSubgraphContext
		{
			FSubgraphContext* Parent = nullptr;
			const DMaterialExpressionFunctionCall* Call = nullptr;
			const DMaterialFunction* Function = nullptr;
			std::string FunctionPath;
			std::vector<FGuid> CallPath;
			const DMaterialExpression* CurrentExpression = nullptr;
			FGuid DiagnosticPort{};
		};
#if DURIN_WITH_EDITORONLY_DATA
		auto CheckFunctionSignature(const FSubgraphContext& Scope) -> void;
		auto ResolveFunctionOutput(FSubgraphContext& Child, int32 Index) -> FValue;
#endif
		FBuildEnvironment Environment;
		FBuildResult Result;
		FEmitter Emitter{*this};
		// Values borrow attributes across invocations. Appending must preserve their addresses.
		std::deque<FAttributes> AttributeValues;
		std::vector<uint32> Depths;
		uint32 LinkCount = 0;
		std::map<const DMaterialFunction*, FMaterialFunctionOwnerStamp> Functions;
		std::unordered_map<FName, ETextureUsage> TextureUsages;
		FSubgraphContext RootContext;
		FSubgraphContext* Context = &RootContext;
		using FExpressionKey = std::pair<const FSubgraphContext*, const DMaterialExpression*>;
		std::set<FExpressionKey> Active;
		std::set<FExpressionKey> Built;
		std::map<std::pair<FExpressionKey, int32>, FValue> Values;
		std::map<FExpressionKey, FSubgraphContext> Subgraphs;
		auto BuildExpression(const DMaterialExpression& Expression) -> void;
		auto ReportMissingOutput(const DMaterialExpression& Expression, const FMaterialExpressionInput& Input) -> void;
	};

}
