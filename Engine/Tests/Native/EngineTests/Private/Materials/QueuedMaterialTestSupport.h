#include "CacheDispatchPrivate.h"
#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "ShaderBuildTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include "Materials/Material.h"
#include "Materials/MaterialProgramCompiler.h"
#include "MaterialProxyTestAccess.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialShaderMap.h"
#include "Threading/ThreadEvent.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
inline auto CheckQueuedMaterials(bool Shutdown) -> void
{
	using namespace Durin;
	struct FGateCache final : DerivedData::ICacheBackend
	{
		mutable FThreadEvent Entered, Release;
		auto Get(const DerivedData::FCacheGetBackendRequest&) const -> DerivedData::FCacheGetResult override { return std::optional<DerivedData::FCacheRecord>{}; }
		auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override
		{
			Entered.Trigger();
			Release.WaitFor(10);
			return DerivedData::GetCacheBackend().Put(Request);
		}
	};
	SCOPED_TRACE(Shutdown ? "shutdown before delivery" : "cancel one follower before delivery");
	FAssetCompilingManager::Get().FinishAllCompilation();
	FMaterialShaderMap::ClearCache();
	auto Cache = std::make_shared<FGateCache>(); ShaderBuildPrivate::ResetServiceForTests({.Cache = Cache});
	auto* A = NewObject<DMaterial>();
	auto* B = NewObject<DMaterial>();
	auto* Selected = NewObject<DMaterial>();
	for (auto* Material : {A, B, Selected}) Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	struct FRestore
	{
		std::shared_ptr<FGateCache> Cache;
		DMaterial* A;
		DMaterial* B;
		DMaterial* Selected;
		~FRestore()
		{
			Cache->Release.Trigger();
			FAssetCompilingManager::Get().FinishAllCompilation();
			ShaderBuildPrivate::ResetServiceForTests();
			for (auto* Material : {A, B, Selected}) MarkAsGarbage(Material);
			CollectGarbage(Durin::EObjectFlags::Standalone);
		}
	} Restore{Cache, A, B, Selected};
	FMaterialCompilerEnvironment Environment; ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
	auto Snapshot = SnapshotMaterialCompilerInput(*A, Environment); ASSERT_TRUE(Snapshot);
	const auto Before = GetMaterialCompilationStatistics();
	ASSERT_TRUE(FMaterialProxyTestAccess::Submit(*A, Snapshot.Snapshot->Input)); ASSERT_TRUE(Cache->Entered.WaitFor(5));
	ASSERT_TRUE(FMaterialProxyTestAccess::Submit(*B, Snapshot.Snapshot->Input));
	ASSERT_TRUE(FMaterialProxyTestAccess::Submit(*Selected, Snapshot.Snapshot->Input));
	const auto Id = FMaterialProxyTestAccess::LocalCompilingShaderMapId(*Selected);
	ASSERT_NE(Id, 0u);
	ASSERT_EQ(FMaterialProxyTestAccess::LocalCompilingShaderMapId(*A), Id);
	ASSERT_EQ(FMaterialProxyTestAccess::LocalCompilingShaderMapId(*B), Id);
	Cache->Release.Trigger();
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (GetMaterialCompilationStatistics().PendingPublicationCount < Before.PendingPublicationCount + 3
		&& std::chrono::steady_clock::now() < Deadline)
		std::this_thread::yield();
	ASSERT_EQ(GetMaterialCompilationStatistics().PendingPublicationCount, Before.PendingPublicationCount + 3);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Selected);
	ASSERT_TRUE(Selected->GetMaterialCompileStatus().IsCurrent());
	EXPECT_EQ(FMaterialProxyTestAccess::LocalCompilingShaderMapId(*Selected), 0u);
	EXPECT_EQ(FMaterialProxyTestAccess::LocalCompilingShaderMapId(*A), Id);
	EXPECT_EQ(FMaterialProxyTestAccess::LocalCompilingShaderMapId(*B), Id);
	ASSERT_EQ(GetMaterialCompilationStatistics().PendingPublicationCount, Before.PendingPublicationCount + 2);
	EXPECT_TRUE(HasPendingMaterialCompilation(*A)); EXPECT_TRUE(HasPendingMaterialCompilation(*B));
	EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, Before.OutstandingConsumerCount + 2);
	if (Shutdown)
	{
		ShutdownAssetCompilingManager();
		EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, 0u);
	}
	else
	{
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*A);
		EXPECT_FALSE(HasPendingMaterialCompilation(*A)); EXPECT_TRUE(HasPendingMaterialCompilation(*B));
		EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, Before.OutstandingConsumerCount + 1);
		FAssetCompilingManager::Get().FinishCompilationForObject(*B);
		ASSERT_TRUE(B->GetMaterialCompileStatus().IsCurrent());
		EXPECT_EQ(A->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
		EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, Before.OutstandingConsumerCount);
		const auto Delivered = GetMaterialCompilationStatistics();
		EXPECT_EQ(Delivered.CompletedRequests, Before.CompletedRequests + 2);
		EXPECT_EQ(Delivered.CanceledRequests, Before.CanceledRequests + 1);
		EXPECT_EQ(Delivered.FailedRequests, Before.FailedRequests);
	}
}
}
