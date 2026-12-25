#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Property.h"
#include "Math/NumericValue.h"

namespace Durin::PropertyEditor
{
	inline auto AllowsNumericSpin(const FProperty& Field) -> bool
	{
		return Field.GetMetaData("NoSpinbox") != "true";
	}

	inline auto PropertyUnitLabel(EPropertyUnit Unit) -> std::string_view
	{
		switch (Unit)
		{
		case EPropertyUnit::Percent: return "%";
		case EPropertyUnit::Degrees: return "deg";
		case EPropertyUnit::Radians: return "rad";
		case EPropertyUnit::Seconds: return "s";
		case EPropertyUnit::Milliseconds: return "ms";
		case EPropertyUnit::Meters: return "m";
		case EPropertyUnit::Centimeters: return "cm";
		case EPropertyUnit::Millimeters: return "mm";
		case EPropertyUnit::Kilometers: return "km";
		default: return {};
		}
	}

	inline auto PropertyNumberValue(const FPropertyMetadataNumber& Number) -> std::optional<FNumericValue>
	{
		switch (Number.Kind)
		{
		case EPropertyMetadataNumericKind::Signed: return Number.Signed;
		case EPropertyMetadataNumericKind::Unsigned: return Number.Unsigned;
		case EPropertyMetadataNumericKind::Float: return Number.Float;
		case EPropertyMetadataNumericKind::Double: return Number.Double;
		default: return {};
		}
	}

	inline auto PropertyDragSpeed(const FPropertyMetadata& Metadata, double DefaultSpeed) -> double
	{
		return PropertyNumberValue(Metadata.Step).value_or(DefaultSpeed).AsDouble();
	}
}
