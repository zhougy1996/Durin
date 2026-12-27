#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialExpression.h"

#include "MaterialExpressionConstant.gen.h"

namespace Durin
{
	// Owns a concrete scalar constant value.
	DCLASS(AsyncConstruct, AsyncRestore)
	class DMaterialExpressionScalarConstant : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionScalarConstant(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;

		DPROPERTY(Edit)
		float Value = 0.0f;

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};

	// Owns a concrete vector2 constant value.
	DCLASS(AsyncConstruct, AsyncRestore)
	class DMaterialExpressionVector2Constant : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionVector2Constant(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float2);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto IsShownInPalette() const -> bool override { return false; }

		DPROPERTY(Edit)
		FVector2 Value{0.0};

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};

	// Owns a concrete vector3 constant value.
	DCLASS(AsyncConstruct, AsyncRestore)
	class DMaterialExpressionVector3Constant : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionVector3Constant(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float3);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto IsShownInPalette() const -> bool override { return false; }

		DPROPERTY(Edit)
		FVector3 Value{0.0};

		// Serialized by older material graphs. Float3 constants have no coordinate-space type.
		DPROPERTY()
		bool bTangentSpaceNormal = false;

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};

	// Owns a concrete vector4 constant value.
	DCLASS(AsyncConstruct, AsyncRestore)
	class DMaterialExpressionVector4Constant : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionVector4Constant(const FObjectInitializer& Initializer) : Super(Initializer) {}

#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::Float4);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto IsShownInPalette() const -> bool override { return false; }

		DPROPERTY(Edit)
		FVector4 Value{0.0};

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};
}
