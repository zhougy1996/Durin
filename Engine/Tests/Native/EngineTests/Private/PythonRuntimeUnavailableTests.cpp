#include "PythonRuntime.h"
#include "Panels/PythonScriptPanel.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MControls.h"
#include "NativeDObjectTestSupport.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Tools/EditorToolSubsystem.h"
#include "Modules/ModuleManager.h"
#include "DObject/StrongObjectPtr.h"
#include <gtest/gtest.h>

TEST(FPythonRuntimeUnavailableTests, KeepsNativeEditorHostsUsableWithoutAnInterpreter)
{
    Durin::Testing::InitializeDObjectSystemForTests();
    ASSERT_TRUE(Durin::FModuleManager::Get().LoadModule("Engine"));
    ASSERT_TRUE(Durin::FModuleManager::Get().LoadModule("DurinEd"));
    ASSERT_TRUE(Durin::FModuleManager::Get().LoadModule("DurinPython"));
    Durin::TStrongObjectPtr<Durin::DEditorEngine> Host(Durin::NewObject<Durin::DEditorEngine>());
    ASSERT_NO_THROW(Durin::FEditorEngineTestAccess::StartEditor(*Host));
    EXPECT_NE(Host->GetEditorSubsystem<Durin::DEditorToolSubsystem>(), nullptr);
    {
        using namespace Durin;
        ASSERT_TRUE(FModuleManager::Get().LoadModule("ContentBrowser"));
        MainFrame::FPythonScriptPanel Panel(*Host);
        EXPECT_FALSE(Panel.RunFile("unavailable.py"));
        EXPECT_TRUE(Panel.TakeOpenRequest());
        EXPECT_FALSE(Panel.TakeOpenRequest());
        FMonaWidgetRoot Root;
        ASSERT_TRUE(Root.SetSurface({620, 240}, 2));
        const auto Body = Panel.GetContent();
        ASSERT_TRUE(Root.SetContent(Body));
        Root.Update();
        ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
        const auto Field = std::dynamic_pointer_cast<MEditableText>(Root.GetFocus());
        ASSERT_TRUE(Field);
        EXPECT_EQ(Field->GetText(), "unavailable.py");
        EXPECT_GE(Field->GetArrangedGeometry().GetLocalSize().y, 20);
        ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
        const auto Run = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
        ASSERT_TRUE(Run);
        EXPECT_EQ(Run->GetCaption(), "Run");
        Panel.ReleaseContent();
        EXPECT_NE(Panel.GetContent(), Body);
        Panel.Tick();
    }
    Durin::FPythonRuntime Runtime;
    auto Started = Runtime.Start();
    ASSERT_FALSE(Started);
    EXPECT_NE(std::string::npos, Started.error().find("unavailable"));
    EXPECT_FALSE(Runtime.GetJobResult(1));
    EXPECT_FALSE(Runtime.CancelJob(1));
    Runtime.Stop(); Runtime.Stop();
    Host->PreExit();
    Durin::MarkObjectHierarchyAsGarbage(Host.Get()); Host.Reset(); Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
