#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "QueuedMaterialTestSupport.h"
#include "MaterialCompileGate.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialFunction.h"
#include "MaterialShaderInventoryTestSupport.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

// Asset compiler shutdown is terminal for the process. Keep it in a dedicated
// target so ordinary lifecycle cases can run independently and in any order.
TEST(FMaterialCompileShutdownTests, ShutdownDrainsFunctionOwnersAndQueuedMaterials)
{
	using namespace Durin;
	FModuleManager::Get().LoadModule("RenderCore");
	InitializeAssetCompilingManager();
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	const auto Output = Function->GetFunctionSignature().Outputs.front();
	std::array<TStrongObjectPtr<DMaterial>, 2> Materials;
	for (auto& Material : Materials)
	{
		Material = TStrongObjectPtr<DMaterial>(NewObject<DMaterial>());
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		TStrongObjectPtr<DMaterialExpressionFunctionCall> Call(NewObject<DMaterialExpressionFunctionCall>());
		Call->Id = FGuid::NewGuid();
		Call->Function = Function.Get();
		Call->FunctionOutputs = {{Output.Id, Output.Type}};
		const std::array<DMaterialExpression*, 1> Expressions{Call.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Attributes = {Call.Get(), 0, Output.Id};
		Outputs.bUseMaterialAttributes = true;
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	}
	{
		Testing::FMaterialCompileGate Gate;
		for (auto& Material : Materials) ASSERT_TRUE(RequestMaterialRecompile(*Material));
		ASSERT_TRUE(Gate.WaitForStart());
		EXPECT_GE(GetMaterialCompilationStatistics().OutstandingConsumerCount, 2u);
	}
	ASSERT_NO_FATAL_FAILURE(Testing::CheckQueuedMaterials(true));
	const auto Shutdown = GetMaterialCompilationStatistics();
	EXPECT_FALSE(Shutdown.bAcceptingRequests);
	EXPECT_EQ(Shutdown.InFlightCount, 0u);
	EXPECT_EQ(Shutdown.OutstandingConsumerCount, 0u);
	EXPECT_EQ(Shutdown.PendingPublicationCount, 0u);
	EXPECT_EQ(Shutdown.RetainedProgramCount, 0u);
	EXPECT_EQ(Shutdown.RetainedProgramBytes, 0u);
}
