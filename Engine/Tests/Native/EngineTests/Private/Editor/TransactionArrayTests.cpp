#include "Editor/TransactionRecordTestSupport.h"

#include "Components/SplineComponent.h"

using namespace Durin;
using namespace Durin::Tests::ObjectState;

namespace
{
	template<typename Edit>
	void CheckArrayHistory(Edit ApplyEdit, const std::vector<int32>& Expected, size_t Records, int32 ExpectedValue = 7)
	{
		InitializeDObjectSystem();
		Tests::FTestTransactorOwner Buffer;
		TStrongObjectPtr<DTransactionRecordParticipant> Object(NewObject<DTransactionRecordParticipant>(nullptr, "ArrayOwner"));
		const std::vector<int32> Original{1, 2, 3};
		Object->Numbers = Original;
		Object->Value = 7;
		{
			Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Edit array owner"});
			ApplyEdit(*Object);
		}
		ASSERT_EQ(Buffer->GetQueueLength(), 1u);
		ASSERT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), Records);
		EXPECT_EQ(Object->Numbers, Expected);
		EXPECT_EQ(Object->Value, ExpectedValue);
		for (int Cycle = 0; Cycle < 2; ++Cycle)
		{
			SCOPED_TRACE(Cycle);
			ASSERT_TRUE(Buffer->Undo());
			EXPECT_EQ(Object->Numbers, Original);
			EXPECT_EQ(Object->Value, 7);
			EXPECT_FALSE(Buffer->CanUndo());
			ASSERT_TRUE(Buffer->Redo());
			EXPECT_EQ(Object->Numbers, Expected);
			EXPECT_EQ(Object->Value, ExpectedValue);
			EXPECT_FALSE(Buffer->CanRedo());
			EXPECT_EQ(Buffer->GetQueueLength(), 1u);
		}
	}

	auto SaveNumbers(DTransactionRecordParticipant& Owner, size_t Index, ETransactionArrayOperation Operation)
		-> FTransactionCaptureResult
	{
		return GUndo->SaveArray({.Object = &Owner, .Member = Owner.GetClass()->FindPropertyByName("Numbers"),
			.Index = Index, .Count = 1, .Operation = Operation});
	}
}

TEST(FTransactionArrayTests, ConsecutiveHeadInsertions)
{
	CheckArrayHistory([](auto& Owner) {
		ASSERT_TRUE(SaveNumbers(Owner, 0, ETransactionArrayOperation::Insert));
		Owner.Numbers.insert(Owner.Numbers.begin(), 4);
		ASSERT_TRUE(SaveNumbers(Owner, 0, ETransactionArrayOperation::Insert));
		Owner.Numbers.insert(Owner.Numbers.begin(), 5);
	}, {5, 4, 1, 2, 3}, 2);
}

TEST(FTransactionArrayTests, ConsecutiveHeadRemovals)
{
	CheckArrayHistory([](auto& Owner) {
		ASSERT_TRUE(SaveNumbers(Owner, 0, ETransactionArrayOperation::Remove));
		Owner.Numbers.erase(Owner.Numbers.begin());
		ASSERT_TRUE(SaveNumbers(Owner, 0, ETransactionArrayOperation::Remove));
		Owner.Numbers.erase(Owner.Numbers.begin());
	}, {3}, 2);
}

TEST(FTransactionArrayTests, RepeatedWritesToSameElement)
{
	CheckArrayHistory([](auto& Owner) {
		ASSERT_TRUE(SaveNumbers(Owner, 1, ETransactionArrayOperation::Replace));
		Owner.Numbers[1] = 4;
		ASSERT_TRUE(SaveNumbers(Owner, 1, ETransactionArrayOperation::Replace));
		Owner.Numbers[1] = 5;
	}, {1, 5, 3}, 2);
}

TEST(FTransactionArrayTests, SnapshotIgnoresArrayOnlyRecords)
{
	CheckArrayHistory([](auto& Owner) {
		std::vector<ETransactionObjectEventType> Events;
		Owner.TransactionObserver = [&](const FTransactionObjectEvent& Event) { Events.push_back(Event.Type); };
		EXPECT_TRUE(SaveNumbers(Owner, 1, ETransactionArrayOperation::Replace));
		Owner.Numbers[1] = 4;
		GUndo->SnapshotObject(&Owner);
		EXPECT_TRUE(Events.empty());
		Owner.TransactionObserver = {};
	}, {1, 4, 3}, 1);
}

TEST(FTransactionArrayTests, StructuralEditsAndSiblingField)
{
	CheckArrayHistory([](auto& Owner) {
		ASSERT_TRUE(SaveNumbers(Owner, 0, ETransactionArrayOperation::Insert));
		Owner.Numbers.insert(Owner.Numbers.begin(), 4);
		ASSERT_TRUE(Owner.Modify());
		Owner.Value = 42;
		ASSERT_TRUE(SaveNumbers(Owner, 1, ETransactionArrayOperation::Remove));
		Owner.Numbers.erase(Owner.Numbers.begin() + 1);
	}, {4, 2, 3}, 2, 42);
}

TEST(FTransactionArrayTests, SplineComponentMutationsDoNotRecordUndo)
{
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(nullptr, NAME_None, EObjectFlags::Transactional));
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
	InitializeDObjectSystem();
	std::optional<size_t> SmallHistorySize;
	for (const size_t Count : {size_t{8}, size_t{128}})
	{
		SCOPED_TRACE(Count);
		Tests::FTestTransactorOwner Buffer;
		TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(nullptr, NAME_None, EObjectFlags::Transactional));
		std::vector<FSplinePoint> Points;
		Points.reserve(Count);
		for (size_t Index = 0; Index < Count; ++Index) Points.emplace_back(FVector3(double(Index), 0, 0));
		ASSERT_TRUE(Spline->SetSplinePoints(std::move(Points)));
		constexpr uint32 Index = 3;
		const auto Before = *Spline->GetSplinePoint(Index);
		auto After = Before;
		After.Position.y = 4;
		const auto TopologyRevision = Spline->GetSplineTopologyRevision();
		{
			Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Move a spline point"});
			ASSERT_TRUE(Spline->Modify(false));
			ASSERT_TRUE(Spline->SetSplinePoint(Index, After));
			ASSERT_TRUE(Scope.End());
		}
		const auto* Entry = Buffer->GetTransaction(0);
		ASSERT_NE(Entry, nullptr);
		EXPECT_EQ(Entry->GetRecordCount(), 1u);
		EXPECT_TRUE(Entry->ContainsObject(Spline.Get()));
		EXPECT_TRUE(Entry->ContainsObject(Spline.Get(), /*bWholeObjectOnly=*/true));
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
		EXPECT_GT(Spline->GetSplineTopologyRevision(), TopologyRevision);
	}
}

TEST(FSplineTransactionTests, StructuralEditsRecordOneComponentAndRestorePointOrder)
{
	InitializeDObjectSystem();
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
			TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(nullptr, NAME_None, EObjectFlags::Transactional));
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
			EXPECT_EQ(Entry->GetRecordCount(), 1u);
			EXPECT_TRUE(Entry->ContainsObject(Spline.Get(), /*bWholeObjectOnly=*/true));
			const auto UndoSize = Buffer->GetUndoSize();
			const auto Topology = Spline->GetSplineTopologyRevision();
			ASSERT_TRUE(Buffer->Undo());
			EXPECT_EQ(Spline->GetSplinePoints(), Before);
			EXPECT_GT(Spline->GetSplineTopologyRevision(), Topology);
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
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DSplineComponent> Spline(NewObject<DSplineComponent>(nullptr, NAME_None, EObjectFlags::Transactional));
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
	EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Spline->GetSplinePoints(), Before);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Spline->GetSplinePoints(), Changed);
}

TEST(FTransactionArrayTests, WholeObjectCapturesArrayEditAndDeletion)
{
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	auto* Object = NewObject<DTransactionRecordParticipant>(nullptr, "ArrayDeleteOwner");
	Object->Numbers = {1, 2};
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Edit range and delete owner"});
		ASSERT_TRUE(Object->Modify());
		Object->Numbers[1] = 3;
		Object->Value = 42;
		Object->MarkAsGarbage();
	}
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(Buffer->Undo());
		ASSERT_TRUE(IsValid(Object));
		EXPECT_EQ(Object->Numbers, (std::vector<int32>{1, 2}));
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_TRUE(Object->IsGarbage());
		EXPECT_EQ(Object->Numbers, (std::vector<int32>{1, 3}));
		EXPECT_EQ(Object->Value, 42);
	}
}
