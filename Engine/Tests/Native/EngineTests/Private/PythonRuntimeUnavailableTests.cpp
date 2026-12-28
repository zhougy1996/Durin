#include "PythonRuntime.h"
#include "Panels/PythonScriptPanel.h"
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
        MainFrame::FPythonScriptPanel Panel(*Host, [] {});
        EXPECT_FALSE(Panel.RunFile("unavailable.py"));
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
