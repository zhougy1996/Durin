#pragma once

#include "CoreMinimal.h"
#include "EditorStyleAPI.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	struct FEditorTypeface
	{
		std::string Family;
		uint16 Weight;
		float Size, LineHeight, Baseline;
		auto operator==(const FEditorTypeface&) const -> bool = default;
	};

	// Mona tints are packed linear AABBGGRR. Dimensions are logical units.
	struct FEditorTheme
	{
		EDITORSTYLE_API static auto ForPreferences(bool Light, float Scale) -> FEditorTheme;

		uint32 Panel = 0xff0b0908;
		uint32 Raised = 0xff151210;
		uint32 Popup = 0xff100e0c;
		uint32 Input = 0xff060504;
		uint32 Separator = 0xff030303;
		uint32 Foreground = 0xffd9d2cb;
		uint32 Muted = 0xff80776f;
		uint32 Disabled = 0xff49413c;
		uint32 Hover = 0xff29231e;
		uint32 Pressed = 0xff401d05;
		uint32 InactiveSelection = 0xff26201b;
		uint32 Handle = 0xff3a332e;
		uint32 Selection = 0xff693009;
		uint32 Focus = 0xffff810e;
		uint32 Warning = 0xff218aff;
		uint32 Running = 0xff80bf51;
		float Spacing = 3;
		float ControlHeight = 26;
		float RowHeight = 24;
		float CornerRadius = 4;
		float FocusWidth = 1.5f;
		FEditorTypeface Body{"Segoe UI", 400, 14, 20, 15};
		FEditorTypeface Heading{"Segoe UI", 600, 15, 21, 16};
		FEditorTypeface Caption{"Segoe UI", 400, 12, 18, 14};
		FEditorTypeface Numeric{"Consolas", 400, 14, 20, 15};
		FEditorTypeface Shortcut{"Segoe UI", 400, 13, 18, 14};
		auto operator==(const FEditorTheme&) const -> bool = default;
	};

	class FEditorStyle
	{
	public:
		FEditorStyle() = default;
		DURIN_NONCOPYABLE(FEditorStyle)
		EDITORSTYLE_API static auto Get() -> FEditorStyle&;
		EDITORSTYLE_API auto Publish(const FEditorTheme& Theme) -> bool;
		auto GetSource() const -> std::shared_ptr<const FMonaStyleSource> { return Source; }
		auto Shutdown() -> void { Source.reset(); Active.reset(); }

	private:
		std::optional<FEditorTheme> Active;
		std::shared_ptr<FMonaStyleSource> Source;
	};
}
