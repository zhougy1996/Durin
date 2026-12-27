#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpression.h"

#include "MaterialExpressionCustomData.gen.h"

namespace Durin
{
	// The number of consecutive custom-data channels is the type of this external read.
	DCLASS(Abstract, NoClassDefaultObject)
	class DMaterialExpressionCustomData : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionCustomData(const FObjectInitializer& Initializer) : Super(Initializer) {}
		DPROPERTY(Edit)
		uint32 ComponentCount = 1;

		auto GetReadType() const -> std::optional<EMaterialProgramValueType>
		{
			if (ComponentCount < 1 || ComponentCount > 4) return {};
			return static_cast<EMaterialProgramValueType>(ComponentCount - 1);
		}
#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			if (const auto Type = GetReadType(); Index == 0 && Type)
				return FMaterialExpressionOutput{.Name = {}, .Type = *Type};
			return {};
		}
#endif
	};

	DCLASS()
	class DMaterialExpressionPrimitiveCustomData : public DMaterialExpressionCustomData
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionPrimitiveCustomData(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		ENGINE_API auto GetKeywords() const -> std::string_view override;
		auto IsRegisteredForEditorCreation() const -> bool override { return false; }

		DPROPERTY(Edit)
		uint32 DataIndex = 0;
#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	DCLASS()
	class DMaterialExpressionInstanceCustomData : public DMaterialExpressionCustomData
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionInstanceCustomData(const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		ENGINE_API auto GetKeywords() const -> std::string_view override;
		auto IsRegisteredForEditorCreation() const -> bool override { return false; }

		DPROPERTY(Edit)
		uint32 DataIndex = 0;
#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
