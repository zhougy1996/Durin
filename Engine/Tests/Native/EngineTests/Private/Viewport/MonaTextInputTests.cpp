#include "Application/TextInputMethod.h"
#include "gtest/gtest.h"
#include "ApplicationCoreGlobals.h"
#include "Application/GenericApplication.h"
#include "Application/GenericApplicationMessageHandler.h"
#include "Window/GenericWindow.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MonaWidgetRoot.h"

#include <Windows.h>
#include <imm.h>

namespace Durin
{
	// Exercise the real HWND bridge without acquiring foreground focus or sending desktop input.
	TEST(FMonaTextInput, CompositionFollowsTheFocusedFieldAndClientGeometry)
	{
		struct FHost final : FGenericApplication, FGenericApplicationMessageHandler
		{
			FMonaWidgetRoot Root;
			std::shared_ptr<FGenericWindow> Window = MakePlatformWindow();
			auto FindWindowByNativeWindowHandle(void* Native) -> std::shared_ptr<FGenericWindow> override
			{
				return Native == Window->GetOSNativeWindowHandle() ? Window : nullptr;
			}
			auto GetTextInputContext(const std::shared_ptr<FGenericWindow>&) -> std::shared_ptr<ITextInputMethodContext> override
			{
				return std::dynamic_pointer_cast<ITextInputMethodContext>(Root.GetFocus());
			}
		};
		ASSERT_TRUE(InitializeApplicationCore());
		struct FRestore
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			~FRestore() { GApp = Previous; ShutdownApplicationCore(); }
		} Restore;
		auto Host = std::make_shared<FHost>();
		GApp = Host;
		Host->SetMessageHandler(Host.get());
		auto Definition = std::make_shared<FGenericWindowDefinition>();
		Definition->WidthDesiredOnScreen = 480;
		Definition->HeightDesiredOnScreen = 80;
		Host->Window->Initialize(Definition);
		auto Native = static_cast<HWND>(Host->Window->GetOSNativeWindowHandle());
		ASSERT_TRUE(Native);
		auto Field = MNew<MEditableText>({.Text = "中文", .OnCommit = MEditableText::FCommit{}});
		auto& Root = Host->Root;
		ASSERT_TRUE(Root.SetSurface({240, 40}, 1) && Root.SetContent(Field) && Root.SetFocus(Field));
		Root.Update();
		SendMessageW(Native, WM_IME_STARTCOMPOSITION, 0, 0);
		ASSERT_TRUE(Field->GetMarkedRange());
		auto Query = [&] {
			IMECHARPOSITION Position{sizeof(IMECHARPOSITION)};
			EXPECT_TRUE(SendMessageW(Native, WM_IME_REQUEST, IMR_QUERYCHARPOSITION, LPARAM(&Position)));
			ScreenToClient(Native, &Position.pt);
			return Position;
		};
		const auto First = Query();
		EXPECT_GT(First.cLineHeight, 0u);
		ASSERT_TRUE(Root.SetSurface({240, 40}, 2));
		Root.Update();
		RefreshTextInputMethod(Native);
		EXPECT_NEAR(Query().pt.x, First.pt.x * 2, 2);
		SendMessageW(Native, WM_IME_ENDCOMPOSITION, 0, 0);
		EXPECT_FALSE(Field->GetMarkedRange());
		EXPECT_EQ(Field->GetCurrentText(), "中文");
		SendMessageW(Native, WM_IME_STARTCOMPOSITION, 0, 0);
		ASSERT_TRUE(Field->GetMarkedRange());
		Root.SetFocus({});
		RefreshTextInputMethod(Native);
		EXPECT_FALSE(Field->GetMarkedRange());
	}
}
