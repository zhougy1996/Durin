#pragma once

#include "Math/Color.h"
#include "Widgets/MControls.h"

namespace Durin
{
	class MColorBlock final : public MLeafWidget
	{
	public:
		explicit MColorBlock(bool InShowAlpha = true) : ShowAlpha(InShowAlpha) {}
		MONA_API auto SetColor(FLinearColor Value) -> void;

	private:
		auto ComputeDesiredSize() const -> FVector2f override { return {32, 16}; }
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		FLinearColor Color{0, 0, 0};
		bool ShowAlpha;
	};

	// A popup is one edit, including all field edits and pointer gestures within it.
	class MColorPicker final : public TMonaStyled<MPressable, &FMonaStyles::Button>
	{
	public:
		using FEdit = std::function<bool(EMonaEdit, FLinearColor)>;
		MONA_API static auto Create(FLinearColor Initial, bool ShowAlpha, FEdit Edit) -> std::shared_ptr<MColorPicker>;
		MONA_API auto SetColor(FLinearColor Value) -> void;
		MONA_API static auto FormatHex(FLinearColor Value, bool ShowAlpha) -> std::string;
		MONA_API static auto ParseHex(std::string_view Text, float Alpha, bool ShowAlpha) -> std::optional<FLinearColor>;

	private:
		auto ApplyStyle(const FMonaButtonStyle& Style) -> void override { ApplyFrame(Style.Frame); }
		MONA_API auto Activate(EMonaInputSource Source) -> void override;
		MONA_API auto OnPopupDismissed() -> void override;
		std::shared_ptr<MColorBlock> Block;
		FEdit Edit;
		FLinearColor Color{0, 0, 0};
		std::optional<FLinearColor> Original;
		bool ShowAlpha = true;
	};
}
