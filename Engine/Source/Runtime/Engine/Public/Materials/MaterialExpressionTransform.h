#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"

#include "MaterialExpressionTransform.gen.h"

namespace Durin
{
	DCLASS()
	class DMaterialExpressionTransformPosition : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionTransformPosition(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float3);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;

		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			if (Index == 0) return {.Name = "Input", .Type = EMaterialProgramValueType::Float3};
			return {};
		}
		DPROPERTY()
		FMaterialNumericInput Input{3};
		DPROPERTY()
		EMaterialCoordinateSpace Source = EMaterialCoordinateSpace::Object;
		DPROPERTY()
		EMaterialCoordinateSpace Destination = EMaterialCoordinateSpace::World;
#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	DCLASS()
	class DMaterialExpressionTransformDirection : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionTransformDirection(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float3);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;

		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			if (Index == 0) return {.Name = "Input", .Type = EMaterialProgramValueType::Float3};
			return {};
		}
		DPROPERTY()
		FMaterialNumericInput Input{3};
		DPROPERTY()
		EMaterialCoordinateSpace Source = EMaterialCoordinateSpace::Object;
		DPROPERTY()
		EMaterialCoordinateSpace Destination = EMaterialCoordinateSpace::World;
#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};

	DCLASS()
	class DMaterialExpressionTransformNormal : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionTransformNormal(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float3);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;

		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			if (Index == 0) return {.Name = "Input", .Type = EMaterialProgramValueType::Float3};
			return {};
		}
		DPROPERTY()
		FMaterialNumericInput Input{3};
		DPROPERTY()
		EMaterialCoordinateSpace Source = EMaterialCoordinateSpace::Object;
		DPROPERTY()
		EMaterialCoordinateSpace Destination = EMaterialCoordinateSpace::World;
#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
