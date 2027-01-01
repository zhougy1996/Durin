#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaFrameStyle.h"
#include "Math/NumericValue.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MLabel;

	enum class EMonaEdit { Begin, Preview, PreviewText, Commit, Cancel };

	struct FMonaNumber
	{
		std::optional<FNumericValue> Minimum;
		std::optional<FNumericValue> Maximum;
		FNumericValue Step = 1;
		int Precision = 0;
		std::string Caption;
		std::string Units;
		bool bInteger = false;
		bool AllowSpin = true;
		std::optional<FNumericValue> SliderMinimum, SliderMaximum;
	};

	class MNumericDrag final : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		using FEdit = std::function<void(EMonaEdit, int32)>;
		using FNumericEdit = std::function<std::optional<FNumericValue>(EMonaEdit, FNumericValue)>;
		struct FArguments
		{
			TAttribute<FNumericValue> Value;
			FMonaNumber Format;
			FNumericEdit OnEdit;
			std::optional<FMonaNumericStyle> Style;
		};
		MONA_API auto Construct(FArguments Args) -> void;
		MONA_API static auto Integer(TAttribute<int32> Initial, int32 Min, int32 Max, FEdit OnEdit,
			std::optional<FMonaNumericStyle> Style = {}) -> FArguments;
		auto GetNumber() const -> double { return Value.AsDouble(); }
		auto GetNumericValue() const -> FNumericValue { return Value; }
		MONA_API auto SetNumber(TAttribute<FNumericValue> NewValue) -> void;
		// An empty value keeps the input type but requires an explicit text proposal.
		MONA_API auto SetOptionalNumber(TAttribute<std::optional<FNumericValue>> Source, std::string MixedLabel) -> void;
		auto IsUndetermined() const -> bool { return !Undetermined.empty(); }
		MONA_API auto GetValue() const -> int32;
		MONA_API auto SetValue(int32 NewValue) -> void;
		MONA_API auto IsEditingText() const -> bool;
		MONA_API auto HasValidationError() const -> bool;

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return !IsEditingText(); }
		MONA_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			return OnMouseButtonDown(Geometry, Event);
		}

		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnFocusLost(const FMonaFocusEvent& Event) -> void override;
		MONA_API auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override;
		auto UpdateSpin(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> double;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto InitializeStyle(std::optional<FMonaNumericStyle> Value) -> void;
		MONA_API auto OnStyleChanged() -> void override;

	private:
		class MNumberEditor;
		auto AcceptText(const std::string& Text) -> bool;
		auto ShowEditor() -> void;
		auto ShowDisplay(bool RestoreFocus) -> void;
		std::shared_ptr<MLabel> Caption, DisplayValue, Units;
		std::shared_ptr<MNumberEditor> Editor;
		MONA_API auto ApplyStyle(const FMonaNumericStyle& Value) -> void;
		std::shared_ptr<MHorizontalBox> Row;
		FMonaBrush Range;
		FMonaFrameStyle Frame;
		auto Stepped(double Steps) const -> FNumericValue;
		auto ApplyNumber(FNumericValue Next) -> void;
		auto Display(FNumericValue Next) -> void;
		auto Preview(FNumericValue Next, EMonaEdit Phase = EMonaEdit::Preview) -> bool;
		auto Finish(bool bAccept) -> void;
		FMonaNumber Format;
		std::string Undetermined;
		FNumericValue Value = 0;
		FNumericValue Original = 0;
		FNumericValue Proposed = 0;
		float Origin = 0;
		bool bEditing = false;
		bool bChanged = false;
		FNumericEdit Edit;
		std::unique_ptr<FMonaNumericStyle> LocalStyle;
	};
}
