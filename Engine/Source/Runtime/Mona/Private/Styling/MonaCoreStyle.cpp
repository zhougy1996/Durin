#include "Styling/MonaCoreStyle.h"

#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaComboStyle.h"
#include "Styling/MonaDockStyle.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaFrameStyle.h"
#include "Styling/MonaIconStyle.h"
#include "Styling/MonaSplitterStyle.h"
#include "Styling/MonaStyleRegistry.h"
#include "Styling/MonaTableStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaWindowStyle.h"

namespace Durin::MonaCoreStyle
{
	namespace
	{
		auto BuildDefaults() -> FMonaNamedStyleSet::FRevision
		{
			FMonaStyleSetBuilder Builder("CoreStyle");
			auto Add = [&](const char* Name, auto Value) {
				requiref(Builder.Add(Name, std::move(Value)), "Invalid CoreStyle entry '{}'", Name);
			};

			Add("Window", FMonaWindowStyle{});
			for (const auto* Name : {"Label", "Heading", "SecondaryText", "Caption", "Shortcut",
				"Status", "Alert", "ErrorText", "OverlayText"})
				Add(Name, FMonaLabelStyle{});
			Add("Border", FMonaFrameStyle{});
			for (const auto* Name : {"Button", "Primary", "Tool", "CheckedTool"})
				Add(Name, FMonaButtonStyle{});
			Add("CheckBox", FMonaCheckBoxStyle{});
			Add("Menu", FMonaComboStyle{});
			Add("Combo", FMonaComboStyle{});
			Add("Editable", FMonaEditableStyle{});
			Add("Numeric", FMonaNumericStyle{});
			Add("Dock", FMonaDockStyle{});
			Add("Splitter", FMonaSplitterStyle{});
			Add("TableRow", FMonaTableRowStyle{});
			Add("TableScrollBar", FMonaTableScrollBarStyle{});
			Add("TreeExpander", FMonaIconStyle::TreeArrow());
			Add("TreeRow", FMonaTableRowStyle{});
			Add("TreeSplitter", FMonaSplitterStyle{});
			Add("Folder", FMonaIconStyle{});
			Add("SharedFolder", FMonaIconStyle{});

			for (const auto* Name : {"MenuBar", "ToolBar", "Separator", "RunningOutline", "PausedOutline", "TreeGuide"})
				Add(Name, FMonaBrush{});
			Add("SuccessMark", FMonaBrush::Solid(0xff58b73a));
			Add("InfoMark", FMonaBrush::Solid(0xffe48c23));
			Add("WarningMark", FMonaBrush::Solid(0xff218aff));
			Add("ErrorMark", FMonaBrush::Solid(0xff3842ea));

			auto Revision = Builder.Build();
			requiref(Revision && Revision->GetFallbackKeys().IsEmpty(), "Invalid built-in Mona styles");
			return Revision;
		}

		struct FCorePublication
		{
			FMonaNamedStyleSet::FRevision Revision = BuildDefaults();

			FCorePublication()
			{
				requiref(MonaStyleRegistry::Register(Revision), "CoreStyle name already registered");
			}

			~FCorePublication()
			{
				MonaStyleRegistry::Unregister(Revision);
			}
		};
	}

	auto Get() -> FMonaNamedStyleSet::FRevision
	{
		static const FCorePublication Core;
		return Core.Revision;
	}
}
