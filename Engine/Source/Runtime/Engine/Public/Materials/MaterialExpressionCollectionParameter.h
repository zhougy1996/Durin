#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpression.h"

#include "MaterialExpressionCollectionParameter.gen.h"

namespace Durin
{
	class DMaterialParameterCollection;

	// Reads one numeric declaration from the current world's collection snapshot.
	DCLASS()
	class DMaterialExpressionCollectionParameter : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionCollectionParameter(
			const FObjectInitializer& Initializer) : Super(Initializer) {}

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto RequiresAssetForCreation() const -> bool override { return true; }
#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override;
#endif

		DPROPERTY(Edit)
		TObjectPtr<DMaterialParameterCollection> Collection;

		DPROPERTY(Edit)
		FGuid ParameterId;

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
