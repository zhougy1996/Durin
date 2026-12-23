#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaStyle
	{
		std::string Family = "Segoe UI";
		float FontSize = 16;
		float Padding = 8;
		uint32 Foreground = 0xfff6f3ed;
		uint32 Background = 0xff392d24;
		uint32 Focus = 0xffedc36a;
		uint32 Pressed = 0xff786138;
		auto operator==(const FMonaStyle&) const -> bool = default;
	};

	// UTF-8 byte range of the formatted number. Plain labels have an empty range.
	struct FMonaTextRun
	{
		std::string Text;
		size_t NumberBegin = 0;
		size_t NumberEnd = 0;
		auto operator==(const FMonaTextRun&) const -> bool = default;
	};

	class MLabel : public MLeafWidget
	{
	public:
		MONA_API explicit MLabel(std::string InText, FMonaStyle InStyle = {});
		MONA_API auto SetText(std::string Value) -> void;
		MONA_API auto SetStyle(FMonaStyle Value) -> void;

	protected:
		MONA_API auto SetTextRun(FMonaTextRun Value) -> void;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		auto GetStyle() const -> const FMonaStyle& { return Style; }

	private:
		FMonaTextRun Run;
		FMonaStyle Style;
		mutable std::shared_ptr<const FMonaTextMask> Mask;
	};

	class MButton final : public MLabel
	{
	public:
		MButton(std::string Caption, std::function<void()> OnClick, FMonaStyle Style = {})
			: MLabel(std::move(Caption), std::move(Style)), Click(std::move(OnClick)) {}

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		std::function<void()> Click;
		bool bPressed = false;
	};

	enum class EMonaEdit { Begin, Preview, Commit, Cancel };

	struct FMonaNumber
	{
		std::optional<double> Minimum;
		std::optional<double> Maximum;
		double Step = 1;
		int Precision = 0;
		std::string Caption;
		std::string Units;
	};

	class MNumericDrag final : public MLabel
	{
	public:
		using FEdit = std::function<void(EMonaEdit, int32)>;
		MONA_API MNumericDrag(int32 Initial, int32 Min, int32 Max, FEdit OnEdit, FMonaStyle InStyle = {});
		// Return the accepted value after validation, or nullopt to abort the gesture.
		using FNumericEdit = std::function<std::optional<double>(EMonaEdit, double)>;
		MONA_API MNumericDrag(double Initial, FMonaNumber Format, FNumericEdit OnEdit, FMonaStyle InStyle = {});
		// Only detached, idle controls may switch editing targets.
		MONA_API auto RebindNumber(double Initial, FMonaNumber Format, FNumericEdit OnEdit) -> bool;
		auto GetNumber() const -> double { return Value; }
		MONA_API auto SetNumber(double NewValue) -> void;
		MONA_API auto GetValue() const -> int32;
		MONA_API auto SetValue(int32 NewValue) -> void;

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		auto Display(double Next) -> void;
		auto Preview(double Next) -> void;
		auto Finish(bool bAccept) -> void;
		FMonaNumber Format;
		double Value = 0;
		double Original = 0;
		double Proposed = 0;
		float Origin = 0;
		bool bEditing = false;
		bool bChanged = false;
		FNumericEdit Edit;
	};

	class MScrollBox final : public MVerticalBox
	{
	public:
		MONA_API auto ScrollBy(float Delta) -> void;
		auto GetOffset() const -> float { return Offset; }

	protected:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONA_API auto RevealChild(const MWidget& Child) -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		mutable float Offset = 0;
		mutable std::vector<float> RowEnds;
	};
}
