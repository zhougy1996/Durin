#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaFrameStyle.h"
#include "Styling/MonaTextStyle.h"

namespace Durin
{
	struct FMonaEditableStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Editable"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		FMonaLabelStyle Label;
		FMonaFrameStyle Frame;
		FMonaBrush Selection = FMonaBrush::Solid(0xff744930);
		FMonaBrush Error = FMonaBrush::Solid(0xff7777ff, {0, 2});
		FMonaBrush Caret = FMonaBrush::Solid(0xfff6f3ed, {1, 0});
		FMonaBrush ReadOnly = FMonaBrush::Solid(0xff999999, {3, 0});
		auto Brushes() const -> std::array<const FMonaBrush*, 4> { return {&Selection, &Error, &Caret, &ReadOnly}; }
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaEditableStyle&) const -> bool = default;
	};

	struct FMonaNumericStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Numeric"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		FMonaEditableStyle Field;
		FMonaBrush Range = FMonaBrush::Solid(0xffedc36a, {0, 2});
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaNumericStyle&) const -> bool = default;
	};
}
