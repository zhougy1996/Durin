#include "Graph/MaterialGraphCatalog.h"
#include "DObject/Class.h"

#include "Graph/MaterialGraphValueTypes.h"
#include "Asset/AssetPicker.h"
#include "MaterialGraphExpressionRegistry.h"

namespace Durin::MaterialEditor
{
	auto MakeCreationAction(const DClass* ExpressionClass) -> FMaterialGraphCreationAction
	{
		const auto* Description = FindMaterialExpressionDescription(ExpressionClass);
		if (!Description || !CanCreateMaterialExpressionDirectly(*Description)) return {};
		const auto* Default = Cast<DMaterialExpression>(ExpressionClass->GetDefaultObject());
		std::string Keywords(Description->SearchKeywords);
		for (int32 Index = 0; const auto Output = Default->GetOutput(Index); ++Index)
		{
			if (!Keywords.empty()) Keywords += ' ';
			Keywords += GetProgramTypeName(Output->Type);
		}
		return {.Id = "expression:" + ExpressionClass->GetName(),
			.Name = std::string(Description->Name), .Category = std::string(Description->Category),
			.Keywords = std::move(Keywords), .Description = std::string(Description->Description),
			.Payload = Description->ExpressionClass};
	}

	auto MakeFunctionCreationAction(std::string Path) -> FMaterialGraphCreationAction
	{
		return {.Id = "function:" + Path,
			.Name = AssetPicker::GetAssetPathDisplayName(Path),
			.Category = "Functions",
			.Keywords = "function call " + Path, .Payload = std::move(Path)};
	}
	auto MakeCollectionParameterCreationAction(std::string Path,
		FGuid ParameterId, std::string ParameterName)
		-> FMaterialGraphCreationAction
	{
		const std::string CollectionName = AssetPicker::GetAssetPathDisplayName(Path);
		return {
			.Id = std::format("collection:{}:{}", Path, ParameterId.ToString()),
			.Name = ParameterName,
			.Category = "Parameters",
			.Keywords = "collection parameter " + CollectionName + " "
				+ ParameterName,
			.Description = "Reads " + ParameterName + " from " + CollectionName
				+ " in the current world.",
			.Payload = FMaterialGraphCollectionParameterCreation{
				std::move(Path), ParameterId, std::move(ParameterName)},
		};
	}
	auto MakePortCreationAction(bool bOutput, EMaterialProgramValueType Type) -> FMaterialGraphCreationAction
	{
		return {.Id = std::format("port:{}:{}", bOutput ? "output" : "input", static_cast<uint32>(Type)), .Name = bOutput ? "Function Output" : "Function Input",
			.Category = "Functions", .Keywords = "function port",
			.Payload = FMaterialGraphPortCreation{bOutput, Type}};
	}
	auto FMaterialGraphNodeDescriptor::GetConstantLiteral() const -> FMaterialProgramLiteral
	{
		const auto* Value = std::get_if<FMaterialParameterValue>(&Data);
		return Value ? ReadParameterLiteral(*Value) : FMaterialProgramLiteral{};
	}

	auto DefaultNodePresentation(const FMaterialGraphNodeDescriptor& Node, size_t Ordinal) -> FMaterialGraphNodePresentation
	{
		return {.NodeId = Node.Id, .X = Node.bMaterialOutput ? 1280 : static_cast<int32>(Ordinal % 4) * 320,
			.Y = Node.bMaterialOutput ? 0 : static_cast<int32>(Ordinal / 4) * 240};
	}
}
