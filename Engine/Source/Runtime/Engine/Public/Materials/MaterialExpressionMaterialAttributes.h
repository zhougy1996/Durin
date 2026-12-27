#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionNumeric.h"

#include "MaterialExpressionMaterialAttributes.gen.h"

namespace Durin
{
	// Unconnected fields inherit the material attribute definition.

	DCLASS()
	class DMaterialExpressionMakeMaterialAttributes : public DMaterialExpressionNumeric
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionMakeMaterialAttributes(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionInput BaseColor;
		DPROPERTY()
		FMaterialExpressionInput Normal;
		DPROPERTY()
		FMaterialExpressionInput Metallic;
		DPROPERTY()
		FMaterialExpressionInput Roughness;
		DPROPERTY()
		FMaterialExpressionInput AmbientOcclusion;
		DPROPERTY()
		FMaterialExpressionInput EmissiveColor;
		DPROPERTY()
		FMaterialExpressionInput Opacity;
		DPROPERTY()
		FMaterialExpressionInput OpacityMask;
		DPROPERTY()
		FMaterialExpressionInput WorldPositionOffset;
		DPROPERTY()
		FMaterialExpressionInput Specular;
		DPROPERTY()
		FMaterialExpressionInput ClearCoat;
		DPROPERTY()
		FMaterialExpressionInput ClearCoatRoughness;
		DPROPERTY()
		FMaterialExpressionInput Refraction;


		ENGINE_API auto GetExpressionInputForProperty(EMaterialProperty Property) const -> const FMaterialExpressionInput*;
		auto GetExpressionInputForProperty(EMaterialProperty Property) -> FMaterialExpressionInput*
			{ return const_cast<FMaterialExpressionInput*>(std::as_const(*this).GetExpressionInputForProperty(Property)); }

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			const auto Definitions = FMaterialAttributeDefinitionMap::GetDefinitions();
			if (Index < 0 || static_cast<size_t>(Index) >= Definitions.size()) return {};
			const auto& Definition = Definitions[Index];
			return {.Name = Definition.Name, .Type = GetMaterialSurfaceOutputType(Definition.Property),
				.bAllowImplicitCast = MaterialAttributeAllowsImplicitCast(Definition.Property)};
		}
#if DURIN_WITH_EDITORONLY_DATA
		using Super::GetInput;
		ENGINE_API auto GetInput(int32 Index) -> FMaterialExpressionInput* override;
		auto IsInputConnectionRequired(int32 Index) const -> bool override { return false; }
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::MaterialAttributes);
		}
#endif
		ENGINE_API auto Serialize(FArchive& Ar) -> void override;
		ENGINE_API auto VisitStoredInputs(const FStoredInputVisitor& Visit) -> void override;
		auto GetAuthoredInputCount() const -> uint32 override { return uint32(FMaterialAttributeDefinitionMap::GetDefinitions().size()); }

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};

	// Selects stable output attributes from one aggregate surface.
	DCLASS()
	class DMaterialExpressionGetMaterialAttributes : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialExpressionGetMaterialAttributes(const FObjectInitializer& Initializer);

		DPROPERTY()
		FMaterialExpressionInput Surface;

		DPROPERTY()
		std::vector<FGuid> AttributeIDs;
		auto IsSelected(EMaterialProperty Property) const -> bool
			{ return std::ranges::contains(AttributeIDs, FMaterialAttributeDefinitionMap::GetID(Property)); }

		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			if (Index == 0)
				return {.Name = "Material Attributes", .Type = EMaterialProgramValueType::MaterialAttributes,
					.CatalogAlias = "Attributes"};
			return {};
		}
#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			if (Index < 0) return {};
			for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
			{
				if (!std::ranges::contains(AttributeIDs, Definition.AttributeID)) continue;
				if (Index-- == 0)
					return FMaterialExpressionOutput{Definition.Name, Definition.Semantics.Type,
						static_cast<uint8>(Definition.Property), Definition.AttributeID};
			}
			return {};
		}
#endif
#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};

	DSTRUCT()
	struct FMaterialExpressionAttributeBinding
	{
		GENERATED_BODY()
		FMaterialExpressionAttributeBinding() = default;
		FMaterialExpressionAttributeBinding(EMaterialProperty InAttribute, FMaterialExpressionInput InSource)
			: AttributeID(FMaterialAttributeDefinitionMap::GetID(InAttribute))
		{
			Input = InSource;
		}

		DPROPERTY()
		FGuid AttributeID = FMaterialAttributeDefinitionMap::GetID(EMaterialProperty::MP_BaseColor);
		auto GetProperty() const -> EMaterialProperty
		{
			const auto* Definition = FMaterialAttributeDefinitionMap::Find(AttributeID);
			return Definition ? Definition->Property : static_cast<EMaterialProperty>(0xff);
		}

		DPROPERTY()
		FMaterialExpressionInput Input;


		auto operator==(const FMaterialExpressionAttributeBinding&) const -> bool = default;
	};

	// Overrides only selected attributes on one aggregate surface.
	DCLASS()
	class DMaterialExpressionSetMaterialAttributes : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionSetMaterialAttributes(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY()
		FMaterialExpressionInput Surface;

		DPROPERTY()
		std::vector<FMaterialExpressionAttributeBinding> Attributes;

#if DURIN_WITH_EDITORONLY_DATA
		using Super::GetInput;
		ENGINE_API auto GetInput(int32 Index) -> FMaterialExpressionInput* override;
		auto IsInputConnectionRequired(int32 Index) const -> bool override { return false; }
#endif
#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::MaterialAttributes);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			if (Index == 0)
				return {.Name = "Material Attributes", .Type = EMaterialProgramValueType::MaterialAttributes,
					.CatalogAlias = "Attributes"};
			// Override inputs use their stored material property selector plus one.
			if (Index < 0 || !std::in_range<uint8>(Index - 1)) return {};
			const auto Property = static_cast<EMaterialProperty>(Index - 1);
			const auto* Definition = FMaterialAttributeDefinitionMap::Find(Property);
			if (!Definition || !std::ranges::contains(Attributes, Definition->AttributeID, &FMaterialExpressionAttributeBinding::AttributeID))
				return {};
			return {.Name = Definition->Name, .Type = GetMaterialSurfaceOutputType(Property),
				.bAllowImplicitCast = MaterialAttributeAllowsImplicitCast(Property)};
		}

		ENGINE_API auto Serialize(FArchive& Ar) -> void override;
		ENGINE_API auto VisitStoredInputs(const FStoredInputVisitor& Visit) -> void override;
		auto GetAuthoredInputCount() const -> uint32 override { return 1 + static_cast<uint32>(Attributes.size()); }

#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif

	};

	DCLASS()
	class DMaterialExpressionBlendMaterialAttributes : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionBlendMaterialAttributes(const FObjectInitializer& Initializer) : Super(Initializer) {}
		DPROPERTY()
		FMaterialExpressionInput A;
		DPROPERTY()
		FMaterialExpressionInput B;
		DPROPERTY()
		FMaterialNumericInput Alpha;
#if DURIN_WITH_EDITORONLY_DATA
		auto GetOutput(int32 Index) const -> std::optional<FMaterialExpressionOutput> override
		{
			return SingleMaterialOutput(Index, EMaterialProgramValueType::MaterialAttributes);
		}
#endif
		ENGINE_API auto GetCreationName() const -> std::string_view override;
		ENGINE_API auto GetCreationDescription() const -> std::string_view override;
		ENGINE_API auto GetMenuCategory() const -> std::string_view override;
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			using Type = EMaterialProgramValueType;
			switch (Index)
			{
			case 0: return {"A", Type::MaterialAttributes};
			case 1: return {"B", Type::MaterialAttributes};
			case 2: return {.Name = "Alpha", .Type = Type::Float, .bAllowImplicitCast = true};
			default: return {};
			}
		}
#if DURIN_WITH_EDITOR
		ENGINE_API auto Build(MIR::FEmitter& Emitter) const -> void override;
#endif
	};
}
