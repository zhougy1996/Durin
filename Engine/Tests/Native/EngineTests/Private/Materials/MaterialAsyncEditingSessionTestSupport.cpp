#include "TypedMaterialGraphTestFixture.h"
#include "Widgets/MaterialEditingSession.h"
#include "MaterialGraphOperations.h"
#include "Asset/AssetCompilingManager.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialFunction.h"
#include "NativeDObjectTestSupport.h"
#include "NativeTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/MountPathTestSupport.h"

#include <gtest/gtest.h>


using namespace Durin;
using namespace Durin::MaterialEditor;

// Runs inside the existing async-manager fixture, which owns the process-wide
// compiler startup/shutdown ordering.
auto QualifyMaterialEditingSessionAsync() -> void
{
	Testing::FScopedMountRegistryFixture MountRegistry;
	Testing::RegisterMountPointForTests("/ApplyAsync/",
		Testing::GetTestWorkDirectory().generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ApplyAsync/Material", Path));
	auto* Package = CreatePackage(Path);
	ASSERT_TRUE(Package);
	auto* Source = NewObject<DMaterial>(Package, "Material");
	struct FCleanup
	{
		DMaterial* Source;
		DPackage* Package;
		~FCleanup()
		{
			MarkAsGarbage(Source);
			MarkAsGarbage(Package);
		}
	} Cleanup{Source, Package};
	FMaterialEditingSession Session;
	std::string Error;
	ASSERT_TRUE(Session.Initialize(*Source, EMaterialEditCompileMode::Manual, Error)) << Error;
	auto* Draft = Session.GetWorkingMaterial();
	FAssetCompilingManager::Get().FinishCompilationForObject(*Draft);
	const auto Original = Source->CaptureRootInputs();
	const auto SourceRevision = Source->GetMaterialCompileDebugInfo().AuthoredRevision;
	const TStrongObjectPtr<DMaterialFunction> Callee(NewObject<DMaterialFunction>());
	const auto& Output = Callee->GetFunctionSignature().Outputs.front();
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>({41, 1, 1, 1});
	Call->FunctionOutputs = {{Output.Id, Output.Type}};
	const std::array<DMaterialExpression*, 1> Expressions{Call.Get()};
	auto Invalid = Original;
	Invalid.bUseMaterialAttributes = true;
	Invalid.Attributes = {Call.Get(), 0, Output.Id};
	ASSERT_TRUE(Draft->SetMaterialExpressions(Expressions, Invalid));
	EXPECT_FALSE(Session.FinishAndApply(Error));
	EXPECT_FALSE(Error.empty());
	EXPECT_EQ(Draft->GetMaterialCompileStatus().State, EMaterialCompileState::Failed);
	EXPECT_EQ(Source->CaptureRootInputs(), Original);
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_TRUE(Session.HasUnappliedChanges());
	EXPECT_EQ(Source->GetMaterialCompileDebugInfo().AuthoredRevision, SourceRevision);

	Error.clear();
	auto Outputs = Original;
	Outputs.Get(EMaterialProperty::MP_Roughness).SetConstant({0.242713f});
	ASSERT_TRUE(Draft->SetMaterialExpressions({}, Outputs));
	ASSERT_TRUE(Draft->GetMaterialCompileStatus().HasUnsubmittedEdits());
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_TRUE(Draft->IsCompilationFinished());
	EXPECT_EQ(CaptureMaterialOutputBindings(*Source), CaptureMaterialOutputBindings(Outputs));
	EXPECT_FALSE(Session.HasUnappliedChanges());

	// Automatic deadlines must be serviced for transient drafts even when their
	// document is hidden; the source must remain unchanged after completion.
	Draft->SetEditCompileMode(EMaterialEditCompileMode::Automatic);
	Outputs.Get(EMaterialProperty::MP_Roughness).SetConstant({0.452719f});
	ASSERT_TRUE(Draft->SetMaterialExpressions({}, Outputs));
	std::this_thread::sleep_for(std::chrono::milliseconds(450));
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_FALSE(Draft->GetMaterialCompileStatus().HasScheduledEdits());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Draft);
	EXPECT_TRUE(Draft->GetMaterialCompileStatus().IsCurrent());
	EXPECT_NE(Source->CaptureRootInputs(), Outputs);
	// Evicting resident maps leaves the draft's installed map valid for Apply.
	const auto Request = Draft->GetMaterialCompileDebugInfo().RequestId;
	FMaterialShaderMap::ClearCache();
	ASSERT_TRUE(RequestMaterialRecompile(*Draft));
	ASSERT_TRUE(Draft->IsCompilationFinished());
	Error.clear();
	ASSERT_TRUE(Session.FinishAndApply(Error)) << Error;
	EXPECT_TRUE(Draft->IsCompilationFinished());
	EXPECT_EQ(Draft->GetMaterialCompileDebugInfo().RequestId, Request);
	EXPECT_EQ(CaptureMaterialOutputBindings(*Source), CaptureMaterialOutputBindings(Outputs));
}
