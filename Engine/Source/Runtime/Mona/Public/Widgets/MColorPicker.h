#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaButtonStyle.h"

#include "Math/Color.h"
#include "Widgets/MNumericDrag.h"
#include "Widgets/MPressable.h"

namespace Durin
{
	class MColorBlock final : public MLeafWidget
	{
	public:
		struct FArguments { bool ShowAlpha = true; };
		auto Construct(FArguments Args) -> void
		{
			ShowAlpha = Args.ShowAlpha;
		}
		MONA_API auto SetColor(FLinearColor Value) -> void;

	private:
		auto ComputeDesiredSize() const -> FVector2f override { return {32, 16}; }
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		FLinearColor Color{0, 0, 0};
		bool ShowAlpha;
	};

	// A popup is one edit, including all field edits and pointer gestures within it.
	class MColorPicker final : public MPressable
	{
	public:
		using FEdit = std::function<bool(EMonaEdit, FLinearColor)>;
		struct FArguments
		{
			FLinearColor Color;
			bool ShowAlpha = true;
			FEdit OnEdit;
		};
		MONA_API auto Construct(FArguments Args) -> void;
		MONA_API auto SetColor(FLinearColor Value) -> void;
		MONA_API static auto FormatHex(FLinearColor Value, bool ShowAlpha) -> std::string;
		MONA_API static auto ParseHex(std::string_view Text, float Alpha, bool ShowAlpha) -> std::optional<FLinearColor>;

	private:
		auto ApplyStyle(const FMonaButtonStyle& Style) -> void { ApplyFrame(Style.Frame); }
		MONA_API auto Activate(EMonaInputSource Source) -> void override;
		MONA_API auto OnPopupDismissed() -> void override;
		std::shared_ptr<MColorBlock> Block;
		FEdit Edit;
		FLinearColor Color{0, 0, 0};
		std::optional<FLinearColor> Original;
		bool ShowAlpha = true;

	protected:
		MONA_API auto OnStyleChanged() -> void override;
	};
}
