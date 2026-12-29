#include "Components/InstancedStaticMeshComponent.h"
#include "Editor/TransactionRecordTestSupport.h"
#include "DObject/ObjectKey.h"
#include "DObject/Package.h"

#include "Components/SplineComponent.h"

using namespace Durin;
using namespace Durin::Tests::ObjectState;

TEST(FTransactionArrayTests, SplineComponentMutationsDoNotRecordUndo)
{
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
	auto Point = *Spline->GetSplinePoint(0);
	Point.Position.y += 4.0;
	const auto Count = Spline->GetNumSplinePoints();
	Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Set a spline point without recording it"});
	ASSERT_TRUE(Scope.IsOutstanding());
	ASSERT_TRUE(Spline->SetSplinePoint(0, Point));
	ASSERT_TRUE(Spline->InsertSplinePoint(1, FSplinePoint({2.0, 3.0, 0.0})));
	ASSERT_TRUE(Scope.End());
	EXPECT_EQ(*Spline->GetSplinePoint(0), Point);
	EXPECT_EQ(Spline->GetNumSplinePoints(), Count + 1);
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
}

TEST(FSplineTransactionTests, SinglePointEditRecordsComponentAndRebuildsEvaluation)
{
	std::optional<size_t> SmallHistorySize;
	for (const size_t Count : {size_t{8}, size_t{128}})
	{
		SCOPED_TRACE(Count);
		Tests::FTestTransactorOwner Buffer;
		TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
		std::vector<FSplinePoint> Points;
		Points.reserve(Count);
		for (size_t Index = 0; Index < Count; ++Index) Points.emplace_back(FVector3(double(Index), 0, 0));
		ASSERT_TRUE(Spline->SetSplinePoints(std::move(Points)));
		constexpr uint32 Index = 3;
		const auto Before = *Spline->GetSplinePoint(Index);
		auto After = Before;
		After.Position.y = 4;
		{
			Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Move a spline point"});
			ASSERT_TRUE(Spline->Modify(false));
			ASSERT_TRUE(Spline->SetSplinePoint(Index, After));
			ASSERT_TRUE(Scope.End());
		}
		const auto* Entry = Buffer->GetTransaction(0);
		ASSERT_NE(Entry, nullptr);
		EXPECT_TRUE(Entry->ContainsObject(Spline.Get()));
		if (SmallHistorySize) EXPECT_GT(Buffer->GetUndoSize(), *SmallHistorySize);
		else SmallHistorySize = Buffer->GetUndoSize();
		for (int Cycle = 0; Cycle < 2; ++Cycle)
		{
			ASSERT_TRUE(Buffer->Undo());
			EXPECT_EQ(*Spline->GetSplinePoint(Index), Before);
			EXPECT_EQ(Spline->GetLocationAtSplineInputKey(Before.InputKey, ESplineCoordinateSpace::Local), Before.Position);
			ASSERT_TRUE(Buffer->Redo());
			EXPECT_EQ(*Spline->GetSplinePoint(Index), After);
			EXPECT_EQ(Spline->GetLocationAtSplineInputKey(After.InputKey, ESplineCoordinateSpace::Local), After.Position);
		}
		EXPECT_EQ(Spline->GetNumSplinePoints(), Count);
	}
}

TEST(FSplineTransactionTests, StructuralEditsRecordOneComponentAndRestorePointOrder)
{
	using FEdit = bool (*)(DSplineComponent&);
	constexpr std::array<FEdit, 5> Edits{
		[](DSplineComponent& Spline) { return Spline.InsertSplinePoint(2, FSplinePoint({2, 3, 0})); },
		[](DSplineComponent& Spline) { return Spline.RemoveSplinePoint(2); },
		[](DSplineComponent& Spline) { return Spline.RemoveSplinePoints(std::array<uint32, 3>{1, 3, 4}); },
		[](DSplineComponent& Spline) { return Spline.MoveSplinePoint(2, 1); },
		[](DSplineComponent& Spline) { return Spline.MoveSplinePoint(1, 5); },
	};
	std::array<size_t, Edits.size()> UndoSizes{}, RedoSizes{};
	for (size_t EditIndex = 0; EditIndex < Edits.size(); ++EditIndex)
	{
		for (const size_t Count : {size_t{8}, size_t{128}})
		{
			SCOPED_TRACE(std::format("edit {}, curve points {}", EditIndex, Count));
			Tests::FTestTransactorOwner Buffer;
			TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
			std::vector<FSplinePoint> Points;
			Points.reserve(Count);
			for (size_t Index = 0; Index < Count; ++Index)
				Points.emplace_back(FVector3(static_cast<double>(Index), 0, 0));
			ASSERT_TRUE(Spline->SetSplinePoints(std::move(Points)));
			const auto Before = Spline->GetSplinePoints();
			{
				Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Edit spline topology"});
				ASSERT_TRUE(Spline->Modify(false));
				ASSERT_TRUE(Edits[EditIndex](*Spline.Get()));
				ASSERT_TRUE(Scope.End());
			}
			const auto After = Spline->GetSplinePoints();
			ASSERT_NE(After, Before);
			ASSERT_EQ(Buffer->GetQueueLength(), 1u);
			const auto* Entry = Buffer->GetTransaction(0);
			ASSERT_NE(Entry, nullptr);
			EXPECT_TRUE(Entry->ContainsObject(Spline.Get()));
			const auto UndoSize = Buffer->GetUndoSize();
			ASSERT_TRUE(Buffer->Undo());
			EXPECT_EQ(Spline->GetSplinePoints(), Before);
			EXPECT_EQ(Spline->GetEvaluationData()->GetNumSegments(), Spline->GetNumSplineSegments());
			EXPECT_FALSE(Buffer->CanUndo());
			const auto RedoSize = Buffer->GetUndoSize();
			ASSERT_TRUE(Buffer->Redo());
			EXPECT_EQ(Spline->GetSplinePoints(), After);
			EXPECT_EQ(Spline->GetEvaluationData()->GetNumSegments(), Spline->GetNumSplineSegments());
			EXPECT_FALSE(Buffer->CanRedo());
			if (Count == 8)
			{
				UndoSizes[EditIndex] = UndoSize;
				RedoSizes[EditIndex] = RedoSize;
			}
			else
			{
				EXPECT_GT(UndoSize, UndoSizes[EditIndex]);
				EXPECT_GT(RedoSize, RedoSizes[EditIndex]);
			}
		}
	}
}

TEST(FSplineTransactionTests, RejectedSplineSplitLeavesEarlierPointEditIntact)
{
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
	const auto Before = Spline->GetSplinePoints();
	auto Changed = Before;
	Changed[0].Position.y += 4.0;
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Edit a spline point"});
		ASSERT_TRUE(Spline->Modify(false));
		ASSERT_TRUE(Spline->SetSplinePoint(0, Changed[0]));
		auto Previous = Changed[0];
		Previous.LeaveTangent.y += 2.0;
		auto Inserted = Previous;
		EXPECT_FALSE(Spline->InsertSplinePointWithNeighbors(1, Inserted, Previous, Changed[1]));
		EXPECT_EQ(Spline->GetSplinePoints(), Changed);
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Spline->GetSplinePoints(), Before);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Spline->GetSplinePoints(), Changed);
}

TEST(FTransactionArrayTests, WholeObjectCapturesArrayEditAndDeletion)
{
	Tests::FTestTransactorOwner Buffer;
	auto* Object = NewObject<DTransactionRecordParticipant>();
	const FObjectKey ObjectKey(Object);
	Object->Numbers = {1, 2};
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Edit array and delete owner"});
		ASSERT_TRUE(Object->Modify());
		Object->Numbers[1] = 3;
		Object->Value = 42;
		Object->MarkAsGarbage();
	}
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(Buffer->Undo());
		ASSERT_EQ(ObjectKey.ResolveObjectPtr(), Object);
		EXPECT_EQ(Object->Numbers, (std::vector<int32>{1, 2}));
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_TRUE(Object->IsGarbage());
		EXPECT_EQ(Object->Numbers, (std::vector<int32>{1, 3}));
		EXPECT_EQ(Object->Value, 42);
	}
}

TEST(FTransactionArrayTests, UndoAndRedoRestoreInstanceIdsAfterRemoval)
{
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DInstancedStaticMeshComponent> Component(NewObject<DInstancedStaticMeshComponent>(
		Durin::GetTransientPackage(), NAME_None, EObjectFlags::Transactional));
	const std::array<FStaticMeshRenderInstance, 3> Rows{{{.Id = 90}, {.Id = 2}, {.Id = 75}}};
	ASSERT_TRUE(Component->SetRenderInstances(Rows));
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Remove a mesh instance"});
		ASSERT_TRUE(Component->Modify(false));
		ASSERT_TRUE(Component->RemoveRenderInstance(2));
		ASSERT_TRUE(Scope.End());
	}
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_TRUE(std::ranges::equal(Component->ExportRenderInstances(), Rows));
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_FALSE(Component->SetInstanceCustomData(2, 0, std::array{1.f}));
	ASSERT_TRUE(Component->SetInstanceCustomData(75, 0, std::array{4.f}));
	auto Expected = std::vector{Rows.front(), Rows.back()};
	Expected.back().CustomData.Values[0] = 4.f;
	EXPECT_EQ(Component->ExportRenderInstances(), Expected);
}
