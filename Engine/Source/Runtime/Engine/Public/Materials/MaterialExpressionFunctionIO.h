#pragma once

#include "CoreMinimal.h"


#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialFunctionTypes.h"

#include "MaterialExpressionFunctionIO.gen.h"

namespace Durin
{
	// Owns the function port definition; the function signature is derived from terminals.
	DCLASS()
	class DMaterialExpressionFunctionInput : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFunctionInput(const FObjectInitializer& Initializer) : Super(Initializer) {}
		ENGINE_API auto IsAllowedIn(const DObject* MaterialOrFunction) const -> bool override;

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto RequiresAssetForCreation() const -> bool override { return true; }
#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			if (Index == 0) return FMaterialExpressionOutput{.Name = Port.Name, .Type = Port.Type};
			return {};
		}
		auto CanRenameNode() const -> bool override { return true; }
		auto GetEditableName() const -> std::string override { return Port.Name; }
		auto SetEditableName(std::string NewName) -> void override { Port.Name = std::move(NewName); }
#endif

		DPROPERTY()
		FMaterialFunctionPort Port;

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};

	// Owns the function port definition; the function signature is derived from terminals.
	DCLASS()
	class DMaterialExpressionFunctionOutput : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionFunctionOutput(const FObjectInitializer& Initializer) : Super(Initializer) {}
		ENGINE_API auto IsAllowedIn(const DObject* MaterialOrFunction) const -> bool override;

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto RequiresAssetForCreation() const -> bool override { return true; }
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			if (Index == 0) return {.Name = Port.Name, .Type = Port.Type, .bAllowImplicitCast = true};
			return {};
		}
#if DURIN_WITH_EDITORONLY_DATA
		auto CanRenameNode() const -> bool override { return true; }
		auto GetEditableName() const -> std::string override { return Port.Name; }
		auto SetEditableName(std::string NewName) -> void override { Port.Name = std::move(NewName); }
#endif

		DPROPERTY()
		FMaterialFunctionPort Port;

		DPROPERTY()
		FMaterialExpressionInput Source;

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};
}
