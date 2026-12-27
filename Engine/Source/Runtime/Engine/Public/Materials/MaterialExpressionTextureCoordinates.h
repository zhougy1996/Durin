#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"

#include "MaterialExpressionTextureCoordinates.gen.h"

namespace Durin
{
	// Reads one mesh UV channel as a Float2; transforms belong to upstream math nodes.
	DCLASS()
	class DMaterialExpressionTextureCoordinates : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionTextureCoordinates(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float2);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		ENGINE_API auto GetKeywords() const -> std::string_view override;

		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			if (Index == 0) return {.Name = "Channel", .Type = EMaterialProgramValueType::Float, .bAllowImplicitCast = true};
			return {};
		}

		DPROPERTY()
		FMaterialNumericInput Channel;

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};
}
