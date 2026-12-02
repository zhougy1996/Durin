#include "NativePropertyControlTestSupport.h"
#include "DObject/Package.h"
#include "Editor/TransactionRecordTestSupport.h"

using namespace Durin::Tests::ObjectState;

namespace
{
	// The synthetic transaction participant has fields unsupported by package serialization.
	auto SimulatePackageSave(Durin::DPackage& Package) -> void
	{
		Package.ClearDirty();
		Durin::OnPackageSaved().Broadcast(Package);
	}

	class FManagementProbeChange final : public Durin::FCommandChange
	{
	public:
		~FManagementProbeChange() override { if (OnDestroy) OnDestroy(); }
		auto Apply(Durin::DObject*) -> void override {}
		auto Revert(Durin::DObject*) -> void override {}
		auto ToString() const -> std::string override { if (OnDescribe) OnDescribe(); return "Management probe"; }
		auto AddReferencedObjects(Durin::FReferenceCollector& Collector) -> void override
		{
			if (OnInspect) OnInspect();
			Durin::DObject* Object = Reference.Get();
			if (Object) Collector.AddReferencedObject(Object);
			if (Object != Reference.Get()) Reference = Object;
		}
		Durin::TObjectPtr<Durin::DObject> Reference;
		auto GetAllocatedSize() const -> size_t override { if (OnMeasure) OnMeasure(); return AllocatedBytes; }
		size_t AllocatedBytes = 0;
		std::function<void()> OnInspect;
		std::function<void()> OnDestroy;
		std::function<void()> OnMeasure;
		std::function<void()> OnDescribe;
	};

	class FExpiringChange final : public Durin::FCommandChange
	{
	public:
		FExpiringChange(int& InValue, const bool& InExpired) : Value(InValue), Expired(InExpired) {}
		auto HasExpired(const Durin::DObject*) const noexcept -> bool override { return Expired; }
		auto Apply(Durin::DObject*) -> void override { ++Value; }
		auto Revert(Durin::DObject*) -> void override { --Value; }
		auto ToString() const -> std::string override { return "Expiring change"; }
	private:
		int& Value;
		const bool& Expired;
	};

	class FSwapValueChange final : public Durin::FSwapChange
	{
	public:
		explicit FSwapValueChange(int InValue) : Value(InValue) {}

		auto Execute(Durin::DObject* Target) -> std::unique_ptr<Durin::FChange> override
		{
			auto& Participant = *Durin::Cast<DTransactionRecordParticipant>(Target);
			return std::make_unique<FSwapValueChange>(std::exchange(Participant.Value, Value));
		}

		auto ToString() const -> std::string override { return std::to_string(Value); }

	private:
		int Value;
	};

	class FInvalidSwapChange final : public Durin::FSwapChange
	{
	public:
		explicit FInvalidSwapChange(bool bInNullInverse) : bNullInverse(bInNullInverse) {}
		auto Execute(Durin::DObject*) -> std::unique_ptr<Durin::FChange> override
		{
			if (bNullInverse) return nullptr;
			return std::make_unique<FManagementProbeChange>();
		}
		auto ToString() const -> std::string override { return "Invalid swap"; }

	private:
		bool bNullInverse;
	};

	auto RecordPair(Durin::DTransactor& Buffer, DTransactionRecordParticipant& First,
		DTransactionRecordParticipant& Second, Durin::DObject* Dependency) -> bool
	{
		Durin::Tests::FBufferRecording Scope(&Buffer, {.Description = "Edit two owners"});
		return Scope.IsOutstanding()
			&& Durin::Tests::RecordTestEdit(Buffer, First, std::make_unique<FParticipantDelta>(3, Dependency))
			&& Durin::Tests::RecordTestEdit(Buffer, Second, std::make_unique<FParticipantDelta>(5, Dependency));
	}
}

TEST(FTransBufferTests, UndoAndRedoSkipConsecutiveExpiredTransactions)
{
	using namespace Durin;
	InitializeDObjectSystem();
	int Value = 0, ExpiringValue = 0;
	bool Expired = false;
	Tests::FTestTransactorOwner Buffer;
	ASSERT_NE(Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)), 0u);
	for (int Index = 0; Index < 2; ++Index)
		ASSERT_NE(Tests::RecordTestEdit(*Buffer, std::make_unique<FExpiringChange>(ExpiringValue, Expired)), 0u);
	ASSERT_NE(Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 2)), 0u);
	Expired = true;
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_EQ(Value, 1);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Buffer->GetUndoCount(), 4u);
	EXPECT_EQ(Value, 0);
	EXPECT_EQ(ExpiringValue, 2);
	ASSERT_TRUE(Buffer->Redo());
	ASSERT_EQ(Value, 1);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Buffer->GetUndoCount(), 0u);
	EXPECT_EQ(Value, 2);
	EXPECT_EQ(ExpiringValue, 2);
}

TEST(FTransBufferTests, AllExpiredHistoryReportsFailureAtEachBoundary)
{
	using namespace Durin;
	InitializeDObjectSystem();
	int Value = 0;
	bool Expired = false;
	Tests::FTestTransactorOwner Buffer;
	for (int Index = 0; Index < 2; ++Index)
		ASSERT_NE(Tests::RecordTestEdit(*Buffer, std::make_unique<FExpiringChange>(Value, Expired)), 0u);
	Expired = true;
	int UndoNotifications = 0, RedoNotifications = 0;
	auto CheckFailure = [](const FTransactionContext& Context, bool Success) {
		EXPECT_FALSE(Success);
		EXPECT_EQ(Context.TransactionId, 0u);
	};
	const auto Undo = Buffer->OnUndo().AddLambda([&](const auto& Context, bool Success) {
		++UndoNotifications;
		CheckFailure(Context, Success);
	});
	const auto Redo = Buffer->OnRedo().AddLambda([&](const auto& Context, bool Success) {
		++RedoNotifications;
		CheckFailure(Context, Success);
	});
	EXPECT_FALSE(Buffer->Undo());
	EXPECT_EQ(Buffer->GetUndoCount(), 2u);
	EXPECT_FALSE(Buffer->CanUndo());
	EXPECT_EQ(UndoNotifications, 1);
	EXPECT_EQ(Value, 2);
	EXPECT_FALSE(Buffer->Redo());
	EXPECT_EQ(Buffer->GetUndoCount(), 0u);
	EXPECT_FALSE(Buffer->CanRedo());
	EXPECT_EQ(RedoNotifications, 1);
	EXPECT_EQ(Value, 2);
	Buffer->OnUndo().Remove(Undo);
	Buffer->OnRedo().Remove(Redo);
}

TEST(FTransBufferTests, MixedTransactionRechecksExpiryBeforeExecutingEachCommand)
{
	using namespace Durin;
	InitializeDObjectSystem();
	int CommandValue = 0;
	bool Expired = false;
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Mixed expiry"});
	ASSERT_NE(Tests::RecordTestEdit(*Buffer, std::make_unique<FExpiringChange>(CommandValue, Expired)), 0u);
	ASSERT_TRUE(Target->Modify());
	Target->Value = 7;
	ASSERT_TRUE(Scope.End());
	// The first record is live during candidate selection, then expires before Undo applies it.
	const auto Started = Buffer->OnTransactionStateChanged().AddLambda([&](const auto&, auto State) {
		if (State == ETransactionStateEventType::UndoRedoStarted) Expired = true;
	});
	EXPECT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	EXPECT_EQ(CommandValue, 1);
	Buffer->OnTransactionStateChanged().Remove(Started);
	EXPECT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 7);
	EXPECT_EQ(CommandValue, 1);
}

TEST(FTransBufferTests, ModifyReportsBaselineFailureImmediatelyAtEitherDepth)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(GetTransientPackage(), "FailingBaseline"));
	ASSERT_EQ(Buffer->Begin("test", "Outer"), 0);
	Target->bFailSave = true;
	const auto Error = std::format("Transaction {} during SaveObject: .*FailingBaseline.*Injected capture failure", GUndo->GetContext().TransactionId);
	EXPECT_DEATH((void)Target->Modify(false), Error);
	ASSERT_EQ(Buffer->Begin("test", "Inner"), 1);
	EXPECT_DEATH((void)Target->Modify(false), Error);
	Buffer->Cancel();
}

TEST(FTransBufferTests, FinalCaptureFaultReportsOriginalRecord)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> First(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Second(NewObject<DTransactionRecordParticipant>());
	ASSERT_EQ(Buffer->Begin("test", "Final capture failure"), 0);
	const auto Id = GUndo->GetContext().TransactionId;
	ASSERT_TRUE(First->Modify()); First->Value = 1;
	ASSERT_TRUE(Second->Modify()); Second->Value = 2;
	Second->bFailSave = true;
	EXPECT_DEATH((void)Buffer->End(), std::format("Transaction {} during Finalize record 1: .*Injected capture failure", Id));
	Second->bFailSave = false;
	Buffer->Cancel();
}

TEST(FTransBufferTests, AdmissionFailurePreservesHistoryAndOwningScope)
{
	using namespace Durin;
	InitializeDObjectSystem();
	for (bool bJoined : {false, true})
	{
		Tests::FTestEditorTransactorOwner Buffer;
		int Value = 0;
		ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
		const auto Id = Buffer->GetUndoContext().TransactionId;
		ASSERT_TRUE(Buffer->Undo());
		std::optional<FScopedTransaction> Outer(std::in_place, "Outer", bJoined);
		auto* Original = GUndo;
		if (bJoined)
			EXPECT_THROW(GUndo->StoreUndo(nullptr, std::make_unique<FManagementProbeChange>()), std::invalid_argument);
		else
			EXPECT_EQ(GUndo, nullptr);
		EXPECT_EQ(GUndo, Original);
		EXPECT_EQ(Outer->IsOutstanding(), bJoined);
		EXPECT_EQ(Value, 0);
		EXPECT_EQ(Buffer->IsActive(), bJoined);
		EXPECT_TRUE(Buffer->CanTransact());
		Outer.reset();
		EXPECT_EQ(Buffer->GetUndoContext().TransactionId, 0u);
		EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Id);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_EQ(Value, 1);
	}
}

TEST(FTransBufferTests, CustomDescriptionsAreReadOnlyOnDemand)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Replay details"});
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	auto Change = std::make_unique<FManagementProbeChange>();
	auto* Probe = Change.get();
	Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::move(Change));
	int Queries = 0;
	Probe->OnDescribe = [&] {
		if (++Queries > 1) return;
		EXPECT_EQ(Buffer->GetTransactionDescription(0), "Replay details");
		Buffer->Reset();
		EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	};
	ASSERT_TRUE(Scope.End());
	const auto Id = Buffer->GetUndoContext().TransactionId;
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 0);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Id);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, 0u);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Queries, 0);
	ASSERT_NE(Buffer->GetTransaction(0), nullptr);
	EXPECT_TRUE(Buffer->GetTransactionDescription(1).empty());
	EXPECT_EQ(Buffer->GetTransactionDescription(0), "Test custom change\nManagement probe");
	EXPECT_EQ(Queries, 1);
	EXPECT_EQ(Value, 1);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, 0u);
	EXPECT_TRUE(Buffer->CanTransact());
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_EQ(GUndo, nullptr);
}

TEST(FTransBufferTests, DescribingOlderEntryCanRecordIntoActiveTransaction)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	auto Older = std::make_unique<FManagementProbeChange>();
	auto* Probe = Older.get();
	ASSERT_NE(Tests::RecordTestEdit(*Buffer, std::move(Older)), 0u);
	TStrongObjectPtr<DTransactionRecordParticipant> Edited(NewObject<DTransactionRecordParticipant>());
	ASSERT_EQ(Buffer->Begin("test", "Active edit"), 0);
	Probe->OnDescribe = [&] {
		ASSERT_TRUE(Edited->Modify(false));
		ASSERT_TRUE(GUndo->ContainsObject(Edited.Get()));
		Edited->Value = 8;
	};
	EXPECT_EQ(Buffer->GetTransactionDescription(0), "Management probe");
	Probe->OnDescribe = {};
	ASSERT_EQ(Buffer->End(), 1);
	ASSERT_EQ(Buffer->GetQueueLength(), 2u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Edited->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Edited->Value, 8);
}

TEST(FTransBufferTests, SwapChangesReplaceTheirInverseInMixedReplayOrder)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Mixed edit"});
	Target->Value = 10;
	Durin::GUndo->StoreUndo(Target.Get(), std::make_unique<FSwapValueChange>(0));
	Target->Value = 30;
	Durin::GUndo->StoreUndo(Target.Get(), std::make_unique<FTestCustomChange>(Target->Value, 10, 30));
	Target->Value = 70;
	Durin::GUndo->StoreUndo(Target.Get(), std::make_unique<FSwapValueChange>(30));
	ASSERT_TRUE(Scope.End());
	const auto Id = Buffer->GetUndoContext().TransactionId;
	EXPECT_EQ(Buffer->GetTransactionDescription(0), "0\nTest custom change\n30");

	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Id);
	EXPECT_EQ(Buffer->GetTransactionDescription(0), "10\nTest custom change\n70");

	Target->Value = 5;
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 70);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	EXPECT_EQ(Buffer->GetTransactionDescription(0), "5\nTest custom change\n30");
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 5);
}

TEST(FTransBufferTests, InvalidSwapInverseTerminatesReplay)
{
	auto Run = [](bool bNullInverse) {
		using namespace Durin;
		InitializeDObjectSystem();
		Tests::FTestTransactorOwner Buffer;
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Invalid swap"});
		Durin::GUndo->StoreUndo(NewObject<DObject>(), std::make_unique<FInvalidSwapChange>(bNullInverse));
		ASSERT_TRUE(Scope.End());
		(void)Buffer->Undo();
	};

	EXPECT_DEATH(Run(true), "swap change must return a non-null swap inverse");
	EXPECT_DEATH(Run(false), "swap change must return a non-null swap inverse");
}

TEST(FTransBufferTests, LifecycleCallbacksSeeActiveTailThenRestoredRedoBranch)
{
	using namespace Durin;
	using EState = ETransactionStateEventType;
	InitializeDObjectSystem();
	for (const bool Cancel : {false, true})
	{
		Tests::FTestTransactorOwner Buffer;
		int Value = 0;
		for (int Before = 0; Before < 3; ++Before)
			ASSERT_TRUE(Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, Before, Before + 1)));
		const auto* First = Buffer->GetTransaction(0);
		const auto* Second = Buffer->GetTransaction(1);
		const auto* Third = Buffer->GetTransaction(2);
		ASSERT_TRUE(Buffer->Undo());
		ASSERT_TRUE(Buffer->Undo());
		const auto PreviousBytes = Buffer->GetUndoSize();
		std::vector<std::optional<EState>> Seen;
		FTransactionId Id = 0;
		auto CheckRestored = [&] {
			EXPECT_EQ(Buffer->GetQueueLength(), 3u);
			EXPECT_EQ(Buffer->GetUndoCount(), 2u);
			EXPECT_EQ(Buffer->GetTransaction(1), Second);
			EXPECT_EQ(Buffer->GetTransaction(2), Third);
			EXPECT_EQ(Buffer->GetUndoSize(), PreviousBytes);
		};
		const auto State = Buffer->OnTransactionStateChanged().AddLambda([&](const FTransactionContext& Context, EState Event) {
			Seen.push_back(Event);
			if (Event == EState::TransactionStarted) Id = Context.TransactionId;
			if (Event == EState::TransactionCanceled)
			{
				EXPECT_EQ(Buffer->End(), 0);
				Buffer->Cancel();
			}
			EXPECT_EQ(Context.TransactionId, Id);
			if (Event == EState::PostTransactionFinalized)
			{
				EXPECT_EQ(GUndo, nullptr);
				EXPECT_EQ(Context.OperationId, 0u);
				CheckRestored();
			}
			else
			{
				EXPECT_NE(Context.OperationId, 0u);
				ASSERT_NE(GUndo, nullptr);
				EXPECT_EQ(GUndo->GetContext().TransactionId, Id);
				EXPECT_EQ(Buffer->GetQueueLength(), 2u);
				EXPECT_EQ(Buffer->GetUndoCount(), 0u);
				EXPECT_EQ(Buffer->GetTransaction(0), First);
				EXPECT_EQ(Buffer->GetTransaction(1), GUndo);
				EXPECT_EQ(Buffer->FindTransactionIndex(Id), 1);
				EXPECT_EQ(Buffer->FindTransactionIndex(Second->GetId()), INDEX_NONE);
				EXPECT_EQ(Buffer->GetUndoContext(false).TransactionId, Id);
				EXPECT_FALSE(Buffer->CanRedo());
			}
		});
		const auto Changed = Buffer->OnUndoBufferChanged().AddLambda([&] {
			Seen.push_back(std::nullopt);
			if (!GUndo) CheckRestored();
		});
		ASSERT_EQ(Buffer->Begin("Edit", "Candidate"), 0);
		EXPECT_FALSE(Buffer->CanUndo());
		EXPECT_EQ(Buffer->GetUndoContext().TransactionId, 0u);
		ASSERT_EQ(Buffer->Begin("Edit", "Nested"), 1);
		ASSERT_EQ(Buffer->End(), 2);
		if (Cancel) Buffer->Cancel();
		else ASSERT_EQ(Buffer->End(), 1);
		const std::vector<std::optional<EState>> Expected = Cancel
			? std::vector<std::optional<EState>>{EState::TransactionStarted, std::nullopt, EState::TransactionCanceled, std::nullopt}
			: std::vector<std::optional<EState>>{EState::TransactionStarted, std::nullopt, EState::PreTransactionFinalized,
				EState::TransactionFinalized, std::nullopt, EState::PostTransactionFinalized};
		EXPECT_EQ(Seen, Expected);
		Buffer->OnTransactionStateChanged().Remove(State);
		Buffer->OnUndoBufferChanged().Remove(Changed);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_EQ(Value, 2);
	}
}

TEST(FTransBufferTests, BudgetTraversalBlocksRecursiveMeasurementAndHistoryWrites)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	auto Change = std::make_unique<FManagementProbeChange>();
	auto* Probe = Change.get();
	const auto Id = Tests::RecordTestEdit(*Buffer, std::move(Change));
	ASSERT_NE(Id, 0u);
	const auto Bytes = Buffer->GetUndoSize();
	int Visits = 0;
	Probe->OnMeasure = [&] {
		++Visits;
		EXPECT_EQ(Buffer->FindTransactionIndex(Id), 0);
		EXPECT_EQ(Buffer->GetUndoSize(), std::numeric_limits<size_t>::max());
		EXPECT_LT(Buffer->Begin("test", "During budget traversal"), 0);
		EXPECT_FALSE(Buffer->Undo());
		Buffer->Reset();
		EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	};
	EXPECT_EQ(Buffer->GetUndoSize(), Bytes);
	ASSERT_EQ(Buffer->Begin("test", "Budget preflight"), 0);
	EXPECT_EQ(Visits, 2);
	Probe->OnMeasure = {};
	Buffer->Cancel();
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
}

TEST(FTransBufferTests, SizeScanAllowsRecordingUntilItReachesTheActiveEntry)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	auto Older = std::make_unique<FManagementProbeChange>();
	auto* OlderProbe = Older.get();
	ASSERT_NE(Tests::RecordTestEdit(*Buffer, std::move(Older)), 0u);
	ASSERT_EQ(Buffer->Begin("test", "Active entry"), 0);
	auto& Recording = *static_cast<FTransaction*>(GUndo);
	TStrongObjectPtr<DTransactionRecordParticipant> Edited(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Blocked(NewObject<DTransactionRecordParticipant>());
	auto Active = std::make_unique<FManagementProbeChange>();
	auto* ActiveProbe = Active.get();
	Recording.StoreUndo(NewObject<DObject>(), std::move(Active));
	const auto Before = Buffer->GetUndoSize();
	OlderProbe->OnMeasure = [&] {
		ASSERT_TRUE(Edited->Modify(false));
		ASSERT_TRUE(Recording.ContainsObject(Edited.Get()));
		Edited->Value = 8;
	};
	int ActiveVisits = 0;
	ActiveProbe->OnMeasure = [&] {
		if (++ActiveVisits > 1) return;
		size_t Bytes = 0;
		EXPECT_FALSE(Recording.TryGetOwnedSize(Bytes));
		Blocked->Modify(false);
		EXPECT_FALSE(Recording.ContainsObject(Blocked.Get()));
		EXPECT_THROW(Recording.StoreUndo(Blocked.Get(), std::make_unique<FManagementProbeChange>()), std::runtime_error);
		EXPECT_EQ(Recording.GetRecordCount(), 2u);
	};
	const auto During = Buffer->GetUndoSize();
	OlderProbe->OnMeasure = {};
	ActiveProbe->OnMeasure = {};
	EXPECT_EQ(ActiveVisits, 1);
	EXPECT_LT(During, std::numeric_limits<size_t>::max());
	EXPECT_GT(During, Before);
	EXPECT_EQ(During, Buffer->GetUndoSize());
	ASSERT_EQ(Buffer->End(), 1);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Edited->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Edited->Value, 8);
}

TEST(FTransBufferTests, BeginSetsAsideOldestBudgetEntriesInOrder)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	std::vector<const FTransaction*> Original;
	for (int Before = 0; Before < 4; ++Before)
	{
		ASSERT_TRUE(Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, Before, Before + 1)));
		Original.push_back(Buffer->GetTransaction(Before));
	}
	const auto Bytes = Buffer->GetUndoSize();
	ASSERT_TRUE(Buffer->SetMemoryBudget(Bytes / 2 + 1));
	for (const bool Cancel : {true, false})
	{
		ASSERT_EQ(Buffer->Begin("Edit", "Under budget"), 0);
		ASSERT_EQ(Buffer->GetQueueLength(), 3u);
		EXPECT_EQ(Buffer->GetTransaction(0), Original[2]);
		EXPECT_EQ(Buffer->GetTransaction(1), Original[3]);
		EXPECT_EQ(Buffer->GetTransaction(2), GUndo);
		if (Cancel) Buffer->Cancel();
		else ASSERT_EQ(Buffer->End(), 1);
		ASSERT_EQ(Buffer->GetQueueLength(), Original.size());
		for (size_t Index = 0; Index < Original.size(); ++Index)
			EXPECT_EQ(Buffer->GetTransaction(Index), Original[Index]);
		EXPECT_EQ(Buffer->GetUndoSize(), Bytes);
		EXPECT_EQ(Buffer->GetUndoCount(), 0u);
	}
}

TEST(FTransBufferTests, BeginPublishesOnceAndEffectiveEndReleasesRetiredReferences)
{
	using namespace Durin;
	InitializeDObjectSystem();
	for (const bool RedoBranch : {false, true})
	{
		Tests::FTestTransactorOwner Buffer;
		auto* Dependency = NewObject<DObject>();
		const FObjectKey Key(Dependency);
		auto Old = std::make_unique<FManagementProbeChange>();
		auto* OldProbe = Old.get();
		Old->Reference = Dependency;
		ASSERT_TRUE(Tests::RecordTestEdit(*Buffer, std::move(Old)));
		const auto OldId = Buffer->GetUndoContext().TransactionId;
		if (RedoBranch) ASSERT_TRUE(Buffer->Undo());
		else ASSERT_TRUE(Buffer->SetMemoryBudget(0));
		Buffer->SetUndoBarrier();
		int Changes = 0;
		const auto Listener = Buffer->OnUndoBufferChanged().AddLambda([&] {
			++Changes;
			ASSERT_NE(GUndo, nullptr);
			EXPECT_EQ(Buffer->GetUndoContext(false).TransactionId, GUndo->GetContext().TransactionId);
			EXPECT_EQ(Buffer->GetQueueLength(), 1u);
			EXPECT_EQ(Buffer->GetUndoCount(), 0u);
		});
		ASSERT_EQ(Buffer->Begin("Edit", "New branch"), 0);
		EXPECT_EQ(Buffer->GetQueueLength(), 1u);
		const auto NewId = GUndo->GetContext().TransactionId;
		bool Released = false;
		OldProbe->OnDestroy = [&] {
			Released = true;
			EXPECT_FALSE(Buffer->CanTransact());
			EXPECT_FALSE(Buffer->Undo());
			EXPECT_EQ(Buffer->GetQueueLength(), 1u);
			EXPECT_EQ(Buffer->GetUndoCount(), 0u);
			EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 0);
			EXPECT_EQ(Buffer->FindTransactionIndex(OldId), INDEX_NONE);
			EXPECT_EQ(Buffer->FindTransactionIndex(NewId), 0);
			ASSERT_NE(Buffer->GetTransaction(0), nullptr);
			EXPECT_EQ(Buffer->GetTransaction(0)->GetId(), NewId);
			EXPECT_EQ(Buffer->GetUndoContext().TransactionId, NewId);
		};
		const auto CommittedBytes = Buffer->GetUndoSize();
		auto New = std::make_unique<FManagementProbeChange>();
		New->AllocatedBytes = 8192;
		Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::move(New));
		EXPECT_GT(Buffer->GetUndoSize(), CommittedBytes);
		EXPECT_EQ(Changes, 1);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_NE(ResolveObjectKey(Key), nullptr);
		EXPECT_EQ(Buffer->End(), 1);
		EXPECT_TRUE(Released);
		EXPECT_EQ(Changes, 1);
		Buffer->OnUndoBufferChanged().Remove(Listener);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(ResolveObjectKey(Key), nullptr);
		EXPECT_TRUE(Buffer->CanUndo());
	}
}

TEST(FTransBufferTests, PreTransactionFinalizedNestedEditJoinsTheOuterUndoEntry)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestEditorTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> First(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Second(NewObject<DTransactionRecordParticipant>());
	FTransactionId Id = 0;
	int Calls = 0;
	const auto Handle = Buffer->OnTransactionStateChanged().AddLambda([&](const FTransactionContext& Context, ETransactionStateEventType Event) {
		if (Event != ETransactionStateEventType::PreTransactionFinalized) return;
		++Calls;
		ASSERT_NE(GUndo, nullptr);
		EXPECT_EQ(Context.TransactionId, Id);
		EXPECT_EQ(GUndo->GetContext().OperationId, Context.OperationId);
		EXPECT_EQ(Buffer->GetQueueLength(), 1u);
		EXPECT_EQ(Buffer->GetTransaction(0), GUndo);
		EXPECT_EQ(Buffer->End(), 0);
		FScopedTransaction Inner("Nested edit");
		ASSERT_TRUE(Inner.IsOutstanding());
		EXPECT_EQ(GUndo->GetContext().TransactionId, Id);
		ASSERT_TRUE(Second->Modify());
		Second->Value = 22;
	});
	{
		FScopedTransaction Outer("Outer edit");
		ASSERT_TRUE(Outer.IsOutstanding());
		Id = GUndo->GetContext().TransactionId;
		ASSERT_TRUE(First->Modify());
		First->Value = 11;
	}
	Buffer->OnTransactionStateChanged().Remove(Handle);
	EXPECT_EQ(Calls, 1);
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	EXPECT_EQ(Buffer->GetUndoContext().Description, "Outer edit");
	EXPECT_EQ(First->Value, 11);
	EXPECT_EQ(Second->Value, 22);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(First->Value, 0);
	EXPECT_EQ(Second->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(First->Value, 11);
	EXPECT_EQ(Second->Value, 22);
}

TEST(FTransBufferTests, TransactionFinalizedCapturesNewObjectForUndoAndRedo)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestEditorTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> First(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Late(NewObject<DTransactionRecordParticipant>());
	int CommandValue = 0;
	std::vector<int> ValuesDuringCommand;
	const auto Handle = Buffer->OnTransactionStateChanged().AddLambda([&](const FTransactionContext&, ETransactionStateEventType Event) {
		if (Event == ETransactionStateEventType::TransactionFinalized)
		{
			ASSERT_NE(GUndo, nullptr);
			EXPECT_FALSE(GUndo->ContainsObject(Late.Get()));
			const auto& Recording = *static_cast<FTransaction*>(GUndo);
			const auto& Index = FTransBufferTestAccess::ObjectRecords(Recording);
			ASSERT_FALSE(Index.empty());
			EXPECT_EQ(Index.size(), 1u);
			EXPECT_TRUE(Late->Modify(false));

			EXPECT_EQ(Index.size(), 2u);
			EXPECT_TRUE(GUndo->ContainsObject(Late.Get()));
			Late->Value = 22;
			auto Command = std::make_unique<FTestCustomChange>(CommandValue, 0, 1);
			Command->ReplayProbe = [&] { ValuesDuringCommand.push_back(First->Value); };
			GUndo->StoreUndo(Late.Get(), std::move(Command));
			CommandValue = 1;
		}
		if (Event == ETransactionStateEventType::PostTransactionFinalized)
			EXPECT_FALSE(Late->Modify(false));
	});
	{
		FScopedTransaction Outer("Late capture");
		ASSERT_TRUE(First->Modify(false));
		First->Value = 11;
	}
	Buffer->OnTransactionStateChanged().Remove(Handle);
	EXPECT_EQ(Late->Value, 22);
	ASSERT_NE(Buffer->GetTransaction(0), nullptr);
	EXPECT_EQ(FTransBufferTestAccess::ObjectRecords(*Buffer->GetTransaction(0)).size(), 2u);
	EXPECT_TRUE(Buffer->GetTransaction(0)->ContainsObject(Late.Get()));
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(First->Value, 0);
	EXPECT_EQ(Late->Value, 0);
	EXPECT_EQ(CommandValue, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(First->Value, 11);
	EXPECT_EQ(Late->Value, 22);
	EXPECT_EQ(CommandValue, 1);
	EXPECT_EQ(ValuesDuringCommand, (std::vector<int>{11, 11}));
}

TEST(FTransBufferTests, HistoryNotificationsRecordEditsWhileProtectingTheQueue)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> OnQueue(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> OnFailure(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> OnCancel(NewObject<DTransactionRecordParticipant>());
	auto Edit = [&](DTransactionRecordParticipant& Target) {
		ASSERT_NE(GUndo, nullptr);
		EXPECT_EQ(GUndo->GetContext().HistoryId, Buffer->GetHistoryId());
		EXPECT_LT(Buffer->GetUndoSize(), std::numeric_limits<size_t>::max());
		EXPECT_FALSE(Buffer->CanTransact());
		ASSERT_TRUE(Target.Modify(false));
		EXPECT_TRUE(GUndo->ContainsObject(&Target));
		++Target.Value;
	};
	const auto Queue = Buffer->OnUndoBufferChanged().AddLambda([&] { if (GUndo) Edit(*OnQueue.Get()); });
	const auto Failed = Buffer->OnUndo().AddLambda([&](const FTransactionContext&, bool Succeeded) {
		if (!Succeeded) Edit(*OnFailure.Get());
	});
	const auto State = Buffer->OnTransactionStateChanged().AddLambda([&](const FTransactionContext&, ETransactionStateEventType Event) {
		if (Event == ETransactionStateEventType::TransactionCanceled) Edit(*OnCancel.Get());
	});
	ASSERT_EQ(Buffer->Begin("Edit", "Listener edits"), 0);
	EXPECT_FALSE(Buffer->Undo());
	ASSERT_EQ(Buffer->End(), 1);
	EXPECT_EQ(OnQueue->Value, 1);
	EXPECT_EQ(OnFailure->Value, 1);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(OnQueue->Value, 0);
	EXPECT_EQ(OnFailure->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(OnQueue->Value, 1);
	EXPECT_EQ(OnFailure->Value, 1);
	ASSERT_EQ(Buffer->Begin("Edit", "Canceled listener edits"), 0);
	Buffer->Cancel();
	EXPECT_EQ(OnCancel->Value, 1);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_FALSE(Buffer->GetTransaction(0)->ContainsObject(OnCancel.Get()));
	Buffer->OnTransactionStateChanged().Remove(State);
	Buffer->OnUndo().Remove(Failed);
	Buffer->OnUndoBufferChanged().Remove(Queue);
}

TEST(FTransBufferTests, PreFinalizeCancellationUnwindsBeforeReplacement)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	ASSERT_EQ(Buffer->Begin("test", "Old edit"), 0);
	const auto Handle = Buffer->OnTransactionStateChanged().AddLambda([&](const FTransactionContext&, ETransactionStateEventType Event) {
		if (Event == ETransactionStateEventType::PreTransactionFinalized) Buffer->Cancel();
	});
	EXPECT_EQ(Buffer->End(), 1);
	Buffer->OnTransactionStateChanged().Remove(Handle);
	EXPECT_EQ(GUndo, nullptr);
	ASSERT_EQ(Buffer->Begin("test", "Replacement"), 0);
	EXPECT_EQ(GUndo->GetContext().Description, "Replacement");
	EXPECT_TRUE(Buffer->IsActive());
	Buffer->Cancel();
}

TEST(FTransBufferTests, PreFinalizeFaultIsTerminal)
{
	auto Run = [&] {
		using namespace Durin;
		InitializeDObjectSystem();
		Tests::FTestTransactorOwner Buffer;
		int Value = 0;
		ASSERT_TRUE(Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
		ASSERT_EQ(Buffer->Begin("test", "Throwing listener"), 0);
		const auto Handle = Buffer->OnTransactionStateChanged().AddLambda([&](const FTransactionContext&, ETransactionStateEventType Event) {
			if (Event != ETransactionStateEventType::PreTransactionFinalized) return;
			Value = 2;
			throw std::runtime_error("Pre-finalize failed");
		});
		Buffer->End();
	};
	EXPECT_DEATH(Run(), "Pre-finalize failed");
}

TEST(FTransBufferTests, FinalizedPropertyObserverFaultIsTerminal)
{
	auto Run = [&] {
		using namespace Durin;
		InitializeDObjectSystem();
		Tests::FTestEditorTransactorOwner Buffer;
		TStrongObjectPtr<DTransactionRecordParticipant> Object(NewObject<DTransactionRecordParticipant>());
		auto* Property = Object->GetClass()->FindPropertyByName("Value");
		ASSERT_NE(Property, nullptr);
		Object->Value = 37;
		FPropertyValueSnapshot Proposed;
		ASSERT_TRUE(CapturePropertyValue(Property, Object.Get(), 0, Proposed));
		Object->Value = 0;
		Durin::PropertyEditor::FPropertyControl Edit;
		ASSERT_TRUE(Edit.BeginGesture(Durin::PropertyEditor::MakePropertyHandle(FPropertyEditTarget::ForMember(Object.Get(), Property)), true));
		ASSERT_TRUE(Durin::Testing::ApplyControlInput(Edit, Proposed));
		Object->TransactionObserver = [](const auto&) { throw std::runtime_error("Finalization observer failed"); };
		Edit.Finish(false);
	};
	EXPECT_DEATH(Run(), "Finalization observer failed");
}

TEST(FTransBufferTests, UndoWithoutRedoRetiresCommandsUnderGuard)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	const auto Id = Buffer->GetUndoContext().TransactionId;
	auto Change = std::make_unique<FManagementProbeChange>();
	auto* Probe = Change.get();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Change)));
	Probe->OnMeasure = [] { throw std::runtime_error("Discarded command measured during Undo"); };
	bool Destroyed = false;
	Probe->OnDestroy = [&] {
		Destroyed = true;
		EXPECT_TRUE(GIsTransacting.load());
		EXPECT_EQ(Buffer->GetQueueLength(), 1u);
		EXPECT_EQ(Buffer->GetUndoCount(), 0u);
		EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
		EXPECT_FALSE(Buffer->Undo());
		EXPECT_FALSE(Buffer->CanTransact());
		Buffer->Reset(); EXPECT_FALSE(Buffer->CanTransact());
		EXPECT_FALSE(Buffer->CanRedo());
	};
	ASSERT_TRUE(Buffer->Undo(false));
	EXPECT_TRUE(Destroyed);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	EXPECT_FALSE(Buffer->CanRedo());
	EXPECT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 0);
}

TEST(FTransBufferTests, ResetPurgesActiveScopesWithoutReentryOrChangingReason)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	DTransactor& Transactor = *Buffer;
	static_assert(std::is_same_v<decltype(Transactor.Reset()), void>);
	static_assert(std::is_same_v<decltype(Transactor.ContainsPieObjects()), bool>);
	static_assert(std::is_same_v<decltype(Transactor.GetCurrentUndoBarrier()), int32>);
	(void)MakeSoftPath(); FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/ActiveResetPackage", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Target"));
	Package->ClearDirty();
	std::string Reason(256, 'R'); const auto OriginalReason = Reason;
	int Destroyed = 0;
	ITransaction* Recording = nullptr;
	auto OnDestroy = [&](bool bPending) {
		return [&, bPending] {
			++Destroyed; Reason.assign(Reason.size(), 'X');
			ASSERT_FALSE(Transactor.CanTransact()); EXPECT_FALSE(Transactor.CanUndo());
			EXPECT_EQ(Transactor.GetQueueLength(), 0u); EXPECT_EQ(Transactor.GetUndoSize(), 0u);
			EXPECT_EQ(Transactor.GetUndoContext().TransactionId, 0u); EXPECT_EQ(Transactor.GetRedoContext().TransactionId, 0u);
			EXPECT_EQ(Transactor.GetTransaction(0), nullptr);
			EXPECT_EQ(Transactor.GetUndoCount(), 0u);
			EXPECT_EQ(Transactor.GetCurrentUndoBarrier(), -1);
			std::string Unavailable;
			EXPECT_FALSE(Transactor.CanUndo(&Unavailable));
			EXPECT_EQ(Unavailable, OriginalReason);
			Transactor.Reset(); EXPECT_FALSE(Transactor.CanTransact()); EXPECT_LT(Transactor.Begin("Probe", "Reentry"), 0);
			EXPECT_TRUE(Transactor.ContainsPieObjects());
			if (bPending)
			{
				EXPECT_FALSE(Recording->BeginOperation()); EXPECT_FALSE(Recording->EndOperation());
			}
		};
	};
	auto HistoryChange = std::make_unique<FManagementProbeChange>(); auto* HistoryProbe = HistoryChange.get();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(Transactor, std::move(HistoryChange))); Transactor.SetUndoBarrier();
	auto RedoChange = std::make_unique<FManagementProbeChange>();
	auto* RedoProbe = RedoChange.get();
	ASSERT_TRUE(Tests::RecordTestEdit(Transactor, std::move(RedoChange)));
	ASSERT_TRUE(Transactor.Undo());
	Durin::Tests::FBufferRecording Outer(&Transactor, {.Description = "Pending outer"});
	Durin::Tests::FBufferRecording Inner(&Transactor, {.Description = "Pending inner"});
	ASSERT_TRUE(Target->Modify()); Target->Value = 37;
	auto PendingChange = std::make_unique<FManagementProbeChange>(); auto* PendingProbe = PendingChange.get();
	Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::move(PendingChange)); Recording = GUndo;
	HistoryProbe->OnDestroy = OnDestroy(false);
	PendingProbe->OnDestroy = OnDestroy(true);
	RedoProbe->OnDestroy = OnDestroy(false);
	Transactor.Reset(Reason); EXPECT_EQ(Destroyed, 3);
	EXPECT_EQ(Transactor.GetQueueLength(), 0u); EXPECT_EQ(Transactor.GetUndoSize(), 0u);
	EXPECT_EQ(Transactor.GetCurrentUndoBarrier(), -1); EXPECT_EQ(GUndo, nullptr);
	EXPECT_FALSE(Transactor.IsActive());
	EXPECT_EQ(Target->Value, 37); EXPECT_TRUE(Package->IsDirty()); std::string Explanation; EXPECT_FALSE(Transactor.CanUndo(&Explanation)); EXPECT_EQ(Explanation, OriginalReason);
	EXPECT_EQ(Inner.End(), 0); Outer.Cancel();
	ASSERT_GE(Transactor.Begin("Replacement", "New recording"), 0); EXPECT_TRUE(Transactor.IsActive()); Transactor.Cancel();
}

TEST(FTransBufferTests, TransientPieEndKeepsDestructorsGuarded)
{
	using namespace Durin;
	InitializeDObjectSystem();

	Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	ASSERT_TRUE(Buffer->Undo()); const auto RedoId = Buffer->GetRedoContext().TransactionId;
	TStrongObjectPtr<DPackage> Package(NewObject<DPackage>(nullptr, "/Temp/Tests/RejectedQueryPie"));
	Package->SetPlayInEditor(true);
	auto* Dependency = NewObject<DObject>(Package.Get(), "Dependency"); const FObjectKey Key(Dependency);
	Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Rejected finalization"});
	ITransaction* Recording = GUndo;
	auto Change = std::make_unique<FManagementProbeChange>(); Change->Reference = Dependency;
	int Destroyed = 0;
	Change->OnDestroy = [&, Recording] {
		++Destroyed; ASSERT_FALSE(Buffer->CanTransact());
		Buffer->Reset(); EXPECT_FALSE(Buffer->CanTransact()); EXPECT_LT(Buffer->Begin("Reentry", "Destructor"), 0);
		EXPECT_FALSE(Recording->BeginOperation());
		ASSERT_NE(Buffer->GetTransaction(0), nullptr);
		EXPECT_EQ(Buffer->GetTransaction(0)->GetId(), RedoId);
		EXPECT_EQ(Buffer->FindTransactionIndex(RedoId), 0);
		EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
		EXPECT_FALSE(Buffer->Redo());
		RequestGarbageCollection(); EXPECT_TRUE(IsGarbageCollectionRequested()); EXPECT_NE(ResolveObjectKey(Key), nullptr);
	};
	Durin::GUndo->StoreUndo(Dependency, std::move(Change));
	EXPECT_EQ(Scope.End(), 1);
	EXPECT_EQ(Destroyed, 1); EXPECT_TRUE(Buffer->CanTransact());
	EXPECT_EQ(Buffer->GetQueueLength(), 1u); EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
	CollectGarbage(Durin::EObjectFlags::Standalone); EXPECT_EQ(ResolveObjectKey(Key), nullptr); EXPECT_TRUE(Buffer->Redo());
}

TEST(FTransBufferTests, EndReplayAndRedoBranchReplacementSkipMeasurement)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	auto Change = std::make_unique<FManagementProbeChange>();
	Change->OnMeasure = [] { ADD_FAILURE() << "Unexpected history measurement"; };
	const auto Id = Tests::RecordTestEdit(*Buffer, std::move(Change));
	ASSERT_NE(Id, 0u);
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_EQ(Buffer->Begin("Edit", "Temporary branch"), 0);
	Buffer->Cancel();
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Id);
	ASSERT_TRUE(Buffer->Redo());
}

TEST(FTransBufferTests, AggregateSizeOverflowRejectsBudgetedBeginAndZeroBudgetCanSetAsideAllEntries)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	auto First = std::make_unique<FManagementProbeChange>();
	auto* FirstProbe = First.get();
	ASSERT_TRUE(Tests::RecordTestEdit(*Buffer, std::move(First)));
	auto Second = std::make_unique<FManagementProbeChange>();
	auto* SecondProbe = Second.get();
	const auto Head = Tests::RecordTestEdit(*Buffer, std::move(Second));
	ASSERT_NE(Head, 0u);
	FirstProbe->AllocatedBytes = SecondProbe->AllocatedBytes = std::numeric_limits<size_t>::max() / 2;
	Buffer->SetUndoBarrier();
	EXPECT_EQ(Buffer->GetUndoSize(), std::numeric_limits<size_t>::max());
	EXPECT_LT(Buffer->Begin("Edit", "Cannot measure total"), 0);
	EXPECT_EQ(Buffer->GetQueueLength(), 2u);
	EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 2);
	ASSERT_TRUE(Buffer->SetMemoryBudget(0));
	ASSERT_EQ(Buffer->Begin("Edit", "Preflight zero budget"), 0);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 0);
	Buffer->Cancel();
	EXPECT_EQ(Buffer->GetQueueLength(), 2u);
	Buffer->RemoveUndoBarrier();
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Head);
}

TEST(FTransBufferTests, ScopedDestructionTerminatesOnFinalizationFault)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	auto EndScope = [&]
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Destructor finalization"});
		auto* Target = NewObject<DTransactionRecordParticipant>();
		ASSERT_TRUE(Target->Modify());
		Target->bFailSave = true;
	};
	EXPECT_DEATH(EndScope(), "Injected capture failure");
}
TEST(FTransBufferTests, ExposesReflectedIdentityAndProductionMemoryBudget)
{
	InitializeDObjectSystem();
	EXPECT_TRUE(Durin::DTransactor::StaticClass()->HasAnyClassFlags(
		Durin::EClassFlags::Abstract));
	EXPECT_FALSE(Durin::DTransBuffer::StaticClass()->HasAnyClassFlags(
		Durin::EClassFlags::Abstract));
	auto* Buffer = Durin::NewObject<Durin::DTransBuffer>();
	ASSERT_NE(Buffer, nullptr);
	EXPECT_TRUE(Buffer->IsA<Durin::DTransactor>());
	EXPECT_EQ(Buffer->GetMemoryBudget(), 64u * 1024u * 1024u);
}

TEST(FTransBufferTests, CompositeParticipantsReceiveHooksWithoutEditingGcDependencies)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> First(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Second(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Dependency(NewObject<DTransactionRecordParticipant>());
	ASSERT_TRUE(RecordPair(*Buffer, *First, *Second, Dependency.Get()));
	const auto* Transaction = Buffer->GetTransaction(0);
	ASSERT_NE(Transaction, nullptr);
	EXPECT_TRUE(Transaction->ContainsObject(First.Get()));
	EXPECT_TRUE(Transaction->ContainsObject(Second.Get()));
	EXPECT_FALSE(Transaction->ContainsObject(Dependency.Get()));
	EXPECT_EQ(Transaction->GetTransactionObjects().size(), 2u);
	const auto FirstKey = FObjectKey(First.Get());
	First = TStrongObjectPtr<DTransactionRecordParticipant>(nullptr);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	auto* FirstObject = static_cast<DTransactionRecordParticipant*>(ResolveObjectKey(FirstKey));
	ASSERT_NE(FirstObject, nullptr);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(FirstObject->Value, 0);
	EXPECT_EQ(Second->Value, 0);
	EXPECT_EQ(FirstObject->UndoBegins, 1);
	EXPECT_EQ(FirstObject->UndoCompletions, 1);
	EXPECT_EQ(Second->UndoBegins, 1);
	EXPECT_EQ(Second->UndoCompletions, 1);
	EXPECT_EQ(Dependency->UndoBegins, 0);
	EXPECT_EQ(Dependency->UndoCompletions, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(FirstObject->Value, 3);
	EXPECT_EQ(Second->Value, 5);
	EXPECT_EQ(FirstObject->UndoCompletions, 2);
	Buffer->Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(ResolveObjectKey(FirstKey), nullptr);
}

TEST(FTransBufferTests, TransientPackageEditsReplayWithoutPackageDirtyHistory)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	auto* Package = Target->GetPackage();
	ASSERT_EQ(Package, GetTransientPackage());
	const auto Before = Target->Value;
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Edit transient object"});
		ASSERT_TRUE(Target->Modify());
		Target->Value = Before + 1;
	}
	ASSERT_TRUE(Buffer->GetTransaction(0));
	EXPECT_TRUE(Buffer->GetTransaction(0)->GetAffectedPackages().empty());
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, Before);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, Before + 1);
	EXPECT_FALSE(Package->IsDirty());
}

TEST(FTransBufferTests, CompositeCommandsReceiveTheirRetainedParticipants)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DPackage> FirstPackage(NewObject<DPackage>(nullptr, "/Temp/Tests/ParticipantPackageFirst"));
	TStrongObjectPtr<DPackage> SecondPackage(NewObject<DPackage>(nullptr, "/Temp/Tests/ParticipantPackageSecond"));
	TStrongObjectPtr<DTransactionRecordParticipant> First(NewObject<DTransactionRecordParticipant>(FirstPackage.Get(), "First"));
	TStrongObjectPtr<DTransactionRecordParticipant> Second(NewObject<DTransactionRecordParticipant>(SecondPackage.Get(), "Second"));
	ASSERT_TRUE(RecordPair(*Buffer, *First, *Second, nullptr));
	const auto Packages = Buffer->GetTransaction(0)->GetAffectedPackages();
	EXPECT_EQ(Packages.size(), 2u);
	EXPECT_TRUE(std::ranges::contains(Packages, FirstPackage.Get()));
	EXPECT_TRUE(std::ranges::contains(Packages, SecondPackage.Get()));
	auto* Retained = Second.Get();
	MarkAsGarbage(Retained);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(First->Value, 0);
	EXPECT_EQ(Retained->Value, 0);
	EXPECT_TRUE(Retained->IsGarbage());
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(First->Value, 3);
	EXPECT_EQ(Retained->Value, 5);
}

TEST(FTransBufferTests, RuntimeBoundaryPreservesOperationContextAndRejectsInvalidRequests)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	ASSERT_EQ(Buffer->Begin("runtime", "Runtime command"), 0);
	ITransaction& Recording = *GUndo;
	EXPECT_THROW(Recording.StoreUndo(nullptr, std::make_unique<FManagementProbeChange>()), std::invalid_argument);
	EXPECT_THROW(Recording.StoreUndo(Target.Get(), nullptr), std::invalid_argument);
	EXPECT_EQ(static_cast<FTransaction&>(Recording).GetRecordCount(), 0u);
	Recording.SetPrimaryObject(Target.Get());
	const auto Context = Recording.GetContext();
	EXPECT_NE(Context.TransactionId, 0u);
	EXPECT_NE(Context.OperationId, 0u);
	EXPECT_EQ(Context.PrimaryObject, Target.Get());
	EXPECT_FALSE(Recording.BeginOperation());
	ASSERT_EQ(Buffer->Begin("nested", "Nested"), 1);
	EXPECT_EQ(GUndo->GetContext().OperationId, Context.OperationId);
	EXPECT_EQ(Buffer->End(), 2);
	EXPECT_FALSE(Recording.ContainsPieObjects());
	std::vector<uint64> ReplayOperations;
	auto Change = std::make_unique<FTestCustomChange>(Target->Value, 0, 9);
	Change->ReplayProbe = [&] {
		ReplayOperations.push_back(Buffer->GetTransaction(0)->GetContext().OperationId);
	};
	Target->Value = 9;
	Recording.StoreUndo(Target.Get(), std::move(Change));
	EXPECT_EQ(Buffer->End(), 1);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetContext().OperationId, 0u);
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_TRUE(Buffer->Redo());
	ASSERT_EQ(ReplayOperations.size(), 2u);
	EXPECT_NE(ReplayOperations[0], 0u);
	EXPECT_NE(ReplayOperations[0], ReplayOperations[1]);
	EXPECT_NE(ReplayOperations[0], Context.OperationId);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetContext().OperationId, 0u);
}

TEST(FTransBufferTests, ModifyUsesVirtualSerializationAndOneRecordPerObject)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Target->NativeValue = 5;
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Native and reflected data"});
		ASSERT_TRUE(Target->Modify(false));
		Target->Value = 1;
		ASSERT_TRUE(Target->Modify());
		EXPECT_EQ(Target->SerializationSaves, 1);
		Target->Value = 3; Target->SessionValue = 9; Target->NativeValue = 7;
	}
	EXPECT_EQ(Target->SerializationSaves, 2);
	ASSERT_EQ(Buffer->GetQueueLength(), 1u); EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Value, 0); EXPECT_EQ(Target->SessionValue, 0); EXPECT_EQ(Target->NativeValue, 5);
	EXPECT_EQ(Target->SerializationSaves, 3);
	EXPECT_EQ(Target->SerializationLoads, 1);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Value, 3); EXPECT_EQ(Target->SessionValue, 9); EXPECT_EQ(Target->NativeValue, 7);
	EXPECT_EQ(Target->SerializationSaves, 4);
	EXPECT_EQ(Target->SerializationLoads, 2);
}

TEST(FTransBufferTests, PublicStandaloneAndTransactionalAloneDoNotEnterHistory)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Flags only"});
		ASSERT_TRUE(Target->Modify(false));
		Target->SetFlags(EObjectFlags::Public | EObjectFlags::Standalone);
		Target->ClearFlags(EObjectFlags::Transactional);
	}
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	EXPECT_FALSE(Buffer->CanUndo());
}

TEST(FTransBufferTests, TransientOnlyEditReplaysTopLevelAssetMembership)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/TransientFlag", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	ASSERT_TRUE(Package);
	TStrongObjectPtr<DTransactionRecordParticipant> Asset(NewObject<DTransactionRecordParticipant>(Package.Get(), "Export"));
	ASSERT_EQ(Package->FindTopLevelAsset("Export"), Asset.Get());
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Transient flag"});
		ASSERT_TRUE(Asset->Modify(false));
		Asset->SetTransient(true);
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Package->FindTopLevelAsset("Export"), nullptr);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_FALSE(Asset->HasAnyObjectFlags(EObjectFlags::Transient));
	EXPECT_EQ(Package->FindTopLevelAsset("Export"), Asset.Get());
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_TRUE(Asset->HasAnyObjectFlags(EObjectFlags::Transient));
	EXPECT_EQ(Package->FindTopLevelAsset("Export"), nullptr);
}

TEST(FTransBufferTests, ReplayRestoresPropertyNameOuterAndTransientWhilePreservingCurrentFlags)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DObject> First(NewObject<DObject>()), Second(NewObject<DObject>());
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(First.Get(), "BeforeMetadata"));
	const auto Key = FObjectKey(Target.Get());
	const auto OtherFlags = EObjectFlags::Public | EObjectFlags::Standalone | EObjectFlags::Transactional;
	Target->SetFlags(EObjectFlags::Public);
	const auto OriginalFlags = Target->GetObjectFlags();
	std::optional<EObjectFlags> FinalizedFlags, ReplayFlags;
	Target->TransactionObserver = [&](const FTransactionObjectEvent& Event) {
		if (Event.Type == ETransactionObjectEventType::Finalized) FinalizedFlags = Event.Change.OriginalFlags;
		if (Event.Type == ETransactionObjectEventType::UndoRedo) ReplayFlags = Event.Change.OriginalFlags;
	};
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Metadata"});
		ASSERT_TRUE(Target->Modify(false));
		ASSERT_TRUE(Target->Rename("AfterMetadata", Second.Get()));
		Target->Value = 42;
		Target->SetTransient(true);
	}
	ASSERT_EQ(FinalizedFlags, OriginalFlags);
	Target->ClearFlags(EObjectFlags::Public | EObjectFlags::Transactional);
	Target->SetFlags(EObjectFlags::Standalone);
	const auto PreUndoFlags = Target->GetObjectFlags();
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(ReplayFlags, PreUndoFlags);
	EXPECT_EQ(Target->Value, 0);
	EXPECT_EQ(Target->GetFName(), FName("BeforeMetadata"));
	EXPECT_EQ(Target->GetOuter(), First.Get());
	EXPECT_FALSE(Target->HasAnyObjectFlags(EObjectFlags::Transient));
	EXPECT_EQ(Target->GetObjectFlags() & OtherFlags, EObjectFlags::Standalone);
	EXPECT_EQ(FObjectKey(Target.Get()), Key);
	Target->ClearFlags(EObjectFlags::Standalone);
	Target->SetFlags(EObjectFlags::Public | EObjectFlags::Transactional);
	const auto PreRedoFlags = Target->GetObjectFlags();
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(ReplayFlags, PreRedoFlags);
	EXPECT_EQ(Target->Value, 42);
	EXPECT_EQ(Target->GetFName(), FName("AfterMetadata"));
	EXPECT_EQ(Target->GetOuter(), Second.Get());
	EXPECT_TRUE(Target->HasAnyObjectFlags(EObjectFlags::Transient));
	EXPECT_EQ(Target->GetObjectFlags() & OtherFlags, EObjectFlags::Public | EObjectFlags::Transactional);
	EXPECT_EQ(FObjectKey(Target.Get()), Key);
	Target->TransactionObserver = {};
}

TEST(FTransBufferTests, WholeObjectFlipRetainsLivePreUndoStateForRedo)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Flip state"}); ASSERT_TRUE(Target->Modify()); Target->Value = 1; Target->NativeValue = 2; }
	Target->Value = 11; Target->NativeValue = 22;
	std::vector<size_t> CallbackCounts;
	Target->Trace = [&](std::string_view Phase) {
		if (Phase == "pre" || Phase == "post") CallbackCounts.push_back(Buffer->GetUndoCount());
	};
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Value, 0); EXPECT_EQ(Target->NativeValue, 0);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Value, 11); EXPECT_EQ(Target->NativeValue, 22);
	Target->Trace = {};
	EXPECT_EQ(CallbackCounts, (std::vector<size_t>{1, 1, 0, 0}));
}

TEST(FTransBufferTests, NativeReplayFaultIsTerminal)
{
	using namespace Durin;
	InitializeDObjectSystem();
	for (bool bUndo : {true, false})
	{
		SCOPED_TRACE(bUndo);
		Tests::FTestTransactorOwner Buffer;
		TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
		{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Native replay failure"}); ASSERT_TRUE(Target->Modify()); Target->Value = 1; }
		const auto Id = Buffer->GetUndoContext().TransactionId;
		if (!bUndo) ASSERT_TRUE(Buffer->Undo());
		Target->Value = 11; Target->NativeValue = 22;
		Target->bFailLoadOnce = bUndo;
		Target->bThrowLoadOnce = !bUndo;
		if (bUndo)
			EXPECT_DEATH((void)Buffer->Undo(), std::format("Transaction {} during Undo record 0: .*Injected transaction object load failure", Id));
		else
			EXPECT_DEATH((void)Buffer->Redo(), std::format("Transaction {} during Redo record 0: .*Injected native transaction load exception", Id));
	}
}

TEST(FTransBufferTests, InverseCaptureFaultReportsOriginalRecord)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> First(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Second(NewObject<DTransactionRecordParticipant>());
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Inverse capture failure"});
		ASSERT_TRUE(First->Modify()); First->Value = 1;
		ASSERT_TRUE(Second->Modify()); Second->Value = 2;
	}
	const auto Id = Buffer->GetUndoContext().TransactionId;
	bool bFailCapture = true;
	First->Trace = [&](std::string_view Event) {
		if (Event == "pre" && bFailCapture) First->bFailSave = Second->bFailSave = true;
	};
	EXPECT_DEATH((void)Buffer->Undo(), std::format("Transaction {} during Undo record 1: .*Injected capture failure", Id));
	bFailCapture = false;
	ASSERT_TRUE(Buffer->Undo());
	bFailCapture = true;
	EXPECT_DEATH((void)Buffer->Redo(), std::format("Transaction {} during Redo record 0: .*Injected capture failure", Id));
}

TEST(FTransBufferTests, UndoReportsExpiredExternalHardReferenceAtItsRecord)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	auto* Referenced = NewObject<DObject>();
	Target->Hard = Referenced;
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Clear reference"});
		ASSERT_TRUE(Target->Modify(false));
		Target->Hard = nullptr;
	}
	MarkAsGarbage(Referenced);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_DEATH((void)Buffer->Undo(), "during Undo record 0: .*hard reference no longer resolves");
}

TEST(FTransBufferTests, WholeObjectContainersPreserveExcludedFieldsOfMatchingElements)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Target->NestedArray = {{.Count = 1, .Session = 2, .Ignored = 3}};
	Target->NestedMap["same"] = {.Count = 4, .Session = 5, .Ignored = 6};
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Nested container projection"}); ASSERT_TRUE(Target->Modify());
		Target->NestedArray[0] = {.Count = 10, .Session = 20, .Ignored = 30};
		Target->NestedArray.push_back({.Count = 11});
		Target->NestedMap["same"] = {.Count = 40, .Session = 50, .Ignored = 60};
		Target->NestedMap["added"] = {.Count = 12};
	}
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_EQ(Target->NestedArray.size(), 1u);
	EXPECT_EQ(Target->NestedArray[0].Count, 1); EXPECT_EQ(Target->NestedArray[0].Session, 2); EXPECT_EQ(Target->NestedArray[0].Ignored, 30);
	ASSERT_EQ(Target->NestedMap.size(), 1u);
	EXPECT_EQ(Target->NestedMap.at("same").Count, 4); EXPECT_EQ(Target->NestedMap.at("same").Session, 5); EXPECT_EQ(Target->NestedMap.at("same").Ignored, 60);
	Target->NestedArray[0].Ignored = 31; Target->NestedMap.at("same").Ignored = 61;
	ASSERT_TRUE(Buffer->Redo());
	ASSERT_EQ(Target->NestedArray.size(), 2u); ASSERT_EQ(Target->NestedMap.size(), 2u);
	EXPECT_EQ(Target->NestedArray[0].Count, 10); EXPECT_EQ(Target->NestedArray[0].Ignored, 31);
	EXPECT_EQ(Target->NestedMap.at("same").Count, 40); EXPECT_EQ(Target->NestedMap.at("same").Ignored, 61);
}

TEST(FTransBufferTests, ThrowingWholeObjectNotificationTerminatesUndo)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Observer exception"}); ASSERT_TRUE(Target->Modify()); Target->Value = 4; }
	Target->bThrowPropertyNotification = true;
	EXPECT_DEATH((void)Buffer->Undo(), "during Undo");
}

TEST(FTransBufferTests, MultipleWholeCapturesCoalesceAcrossNestedMemberEdits)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	auto RecordEdit = [&](int32& Value, int32 Next) -> bool {
		if (!Target->Modify(false)) return false;
		Value = Next;
		return true;
	};
	{
		Durin::Tests::FBufferRecording Outer(Buffer.Get(), {"test", "Multiple members"});
		ASSERT_TRUE(RecordEdit(Target->Value, 1));
		{ Durin::Tests::FBufferRecording Inner(Buffer.Get(), {"test", "Nested member"}); ASSERT_TRUE(RecordEdit(Target->SessionValue, 2)); }
		ASSERT_TRUE(RecordEdit(Target->Value, 3));
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Value, 0); EXPECT_EQ(Target->SessionValue, 0);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Value, 3); EXPECT_EQ(Target->SessionValue, 2);
	{
		Durin::Tests::FBufferRecording Outer(Buffer.Get(), {"test", "Modify before nested member edit"}); ASSERT_TRUE(Target->Modify());
		ASSERT_TRUE(RecordEdit(Target->Value, 4)); Target->NativeValue = 6;
	}
	EXPECT_EQ(Buffer->GetTransaction(1)->GetRecordCount(), 1u);
	const auto Loads = Target->SerializationLoads;
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Value, 3); EXPECT_EQ(Target->NativeValue, 0); EXPECT_EQ(Target->SerializationLoads, Loads + 1);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Value, 4); EXPECT_EQ(Target->NativeValue, 6);
}

TEST(FTransBufferTests, IsTransientQueriesFinalizedRecordsWithoutRemovingThem)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	FTransaction Transaction(42, {.Description = "Unchanged baseline"});
	const ITransaction& Query = Transaction;
	EXPECT_TRUE(Query.IsTransient());
	ASSERT_TRUE(Transaction.BeginOperation());
	Transaction.SaveObject(Target.Get());
	Transaction.Finalize();
	ASSERT_TRUE(Transaction.EndOperation());
	ASSERT_EQ(Transaction.GetRecordCount(), 1u);
	const auto Saves = Target->SerializationSaves;
	EXPECT_TRUE(Query.IsTransient());
	EXPECT_EQ(Transaction.GetRecordCount(), 1u);
	EXPECT_EQ(Target->SerializationSaves, Saves);
}

TEST(FTransBufferTests, FindTransactionIndexTracksPublishedUndoAndRedoEntries)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	const auto Record = [&](int32 Value) {
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Indexed edit"});
		EXPECT_TRUE(Target->Modify());
		Target->Value = Value;
		const auto Id = GUndo->GetContext().TransactionId;
		EXPECT_EQ(Buffer->FindTransactionIndex(Id), static_cast<int32>(Buffer->GetQueueLength() - 1));
		return Id;
	};
	const auto First = Record(1);
	const auto Second = Record(2);
	EXPECT_EQ(Buffer->FindTransactionIndex(0), INDEX_NONE);
	EXPECT_EQ(Buffer->FindTransactionIndex(First), 0);
	EXPECT_EQ(Buffer->FindTransactionIndex(Second), 1);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Buffer->FindTransactionIndex(Second), 1);
	const auto Branch = Record(3);
	EXPECT_EQ(Buffer->FindTransactionIndex(Second), INDEX_NONE);
	ASSERT_EQ(Buffer->FindTransactionIndex(Branch), 1);
	EXPECT_EQ(Buffer->GetTransaction(1)->GetId(), Branch);
	Buffer->Reset();
	EXPECT_EQ(Buffer->FindTransactionIndex(First), INDEX_NONE);
	EXPECT_EQ(Buffer->FindTransactionIndex(Branch), INDEX_NONE);
}

TEST(FTransBufferTests, NativeOnlyChangeRetainsHistoryAndUnchangedNativeStatePrunes)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Native state"}); ASSERT_TRUE(Target->Modify()); Target->NativeValue = 13; }
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->NativeValue, 0);
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Native no-op"}); ASSERT_TRUE(Target->Modify()); Target->NativeValue = 7; Target->NativeValue = 0; }
	EXPECT_EQ(Buffer->GetQueueLength(), 1u); EXPECT_TRUE(Buffer->CanRedo());
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->NativeValue, 13);
}

TEST(FTransBufferTests, ScopedModifyRecordsChangedMembersAndPrunesNoOps)
{
	InitializeDObjectSystem();
	auto* Buffer = Durin::NewObject<Durin::DTransBuffer>();
	Durin::TStrongObjectPtr<Durin::DObject> BufferRoot(Buffer);
	auto* Target = Durin::NewObject<DTransactionRecordParticipant>();
	Durin::TStrongObjectPtr<Durin::DObject> TargetRoot(Target);

	{
		Durin::Tests::FBufferRecording NoChange(Buffer, {"test", "No change"});
		(void)Target->Modify();
		(void)Target->Modify();
		EXPECT_EQ(NoChange.End(), 1);
	}
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);

	{
		Durin::Tests::FBufferRecording Change(Buffer, {"test", "Change value"});
		(void)Target->Modify();
		Target->Value = 42;
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 42);

	{
		Durin::Tests::FBufferRecording Canceled(Buffer, {"test", "Canceled value"});
		(void)Target->Modify();
		Target->Value = 81;
		Canceled.Cancel();
		EXPECT_FALSE(Buffer->IsActive());
	}
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Target->Value, 81);
}

TEST(FTransBufferTests, UndoCountTracksUndoneEntriesAcrossReplayAndBranchReplacement)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	auto ExpectCounts = [&](size_t Undoable, size_t Undone) {
		EXPECT_EQ((Buffer->GetQueueLength() - Buffer->GetUndoCount()), Undoable);
		EXPECT_EQ(Buffer->GetUndoCount(), Undone);
		EXPECT_EQ(Buffer->GetQueueLength(), Undoable + Undone);
	};
	auto Commit = [&] {
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Change value"});
		EXPECT_TRUE(Target->Modify());
		++Target->Value;
	};
	ExpectCounts(0, 0);
	Commit(); Commit(); Commit();
	ExpectCounts(3, 0);
	ASSERT_TRUE(Buffer->Undo());
	ExpectCounts(2, 1);
	ASSERT_TRUE(Buffer->Undo());
	ExpectCounts(1, 2);
	ASSERT_TRUE(Buffer->Undo());
	ExpectCounts(0, 3);
	ASSERT_TRUE(Buffer->Redo());
	ExpectCounts(1, 2);
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Cancel recording"});
		Scope.Cancel();
	}
	ExpectCounts(1, 2);
	Commit();
	ExpectCounts(2, 0);
	EXPECT_FALSE(Buffer->CanRedo());
	Buffer->Reset();
	ExpectCounts(0, 0);
}

TEST(FTransBufferTests, EditorScopeIsImmobileAndCancelIsIdempotent)
{
	using namespace Durin;
	static_assert(!std::is_move_constructible_v<FScopedTransaction>);
	static_assert(!std::is_move_assignable_v<FScopedTransaction>);
	InitializeDObjectSystem();
	Tests::FTestEditorTransactorOwner Editor;
	FScopedTransaction Scope("Cancel");
	ASSERT_TRUE(Scope.IsOutstanding());
	{
		FScopedTransaction Disabled("Disabled", false);
		EXPECT_FALSE(Disabled.IsOutstanding());
		Disabled.Cancel();
		EXPECT_TRUE(Editor->IsActive());
	}
	Scope.Cancel();
	Scope.Cancel();
	EXPECT_FALSE(Scope.IsOutstanding());
	EXPECT_FALSE(Editor->IsActive());
}

TEST(FTransBufferTests, MaintainsCursorAndBranchIds)
{
	InitializeDObjectSystem();
	auto* Buffer = Durin::NewObject<Durin::DTransBuffer>();
	Durin::TStrongObjectPtr<Durin::DObject> BufferRoot(Buffer);
	auto* Target = Durin::NewObject<DTransactionRecordParticipant>();
	Durin::TStrongObjectPtr<Durin::DObject> TargetRoot(Target);
	auto Commit = [&](std::string Description) {
		Durin::Tests::FBufferRecording Scope(Buffer, {"test", std::move(Description)});
		(void)Target->Modify();
		++Target->Value;
		Scope.End();
		return Buffer->GetUndoContext().TransactionId;
	};

	const auto First = Commit("First");
	const auto Second = Commit("Second");
	ASSERT_TRUE(First);
	ASSERT_TRUE(Second);
	EXPECT_LT(First, Second);
	EXPECT_TRUE(Buffer->Undo());
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, First);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Second);
	EXPECT_TRUE(Buffer->Redo());
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Second);
	EXPECT_TRUE(Buffer->Undo());
	const auto Branch = Commit("Branch");
	EXPECT_EQ(Buffer->GetUndoCount(), 0u);
	EXPECT_EQ(Buffer->GetQueueLength(), 2u);
	EXPECT_GT(Branch, Second);

	EXPECT_EQ(Buffer->GetQueueLength(), 2u);
	EXPECT_EQ(Buffer->GetUndoContext(false).Description, "Branch");

	Buffer->Reset();
	const auto AfterReset = Commit("After reset");
	EXPECT_GT(AfterReset, Branch);
}

TEST(FTransBufferTests, OversizedRecordingSurvivesBudgetAndHistoryRetainsTheTargetAcrossGC)
{
	InitializeDObjectSystem();
	auto* Buffer = Durin::NewObject<Durin::DTransBuffer>();
	Durin::TStrongObjectPtr<Durin::DObject> BufferRoot(Buffer);
	auto* Target = Durin::NewObject<DTransactionRecordParticipant>();
	Durin::TStrongObjectPtr<Durin::DObject> TargetRoot(Target);
	Durin::FTransBufferTestAccess::InitializeMemoryBudget(*Buffer, 1);
	Durin::Tests::FBufferRecording Oversized(Buffer, {"test", "Oversized"});
	(void)Target->Modify();
	Target->Numbers.push_back(1);
	ASSERT_TRUE(Oversized.End());
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_GT(Buffer->GetUndoSize(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_TRUE(Target->Numbers.empty());
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Numbers, std::vector<int32>{1});

	Durin::Tests::FBufferRecording Valid(Buffer, {"test", "Stale"});
	(void)Target->Modify();
	++Target->Value;
	ASSERT_TRUE(Valid.End());
	TargetRoot = Durin::TStrongObjectPtr<Durin::DObject>(nullptr);
	Durin::MarkAsGarbage(Target);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	EXPECT_TRUE(Target->IsGarbage());
}

TEST(FTransBufferTests, CancellationEvictionAndDestructionReleaseCollectorEdges)
{
	InitializeDObjectSystem();
	auto* Buffer = Durin::NewObject<Durin::DTransBuffer>();
	Durin::FTransBufferTestAccess::InitializeMemoryBudget(*Buffer, 1);
	Durin::TStrongObjectPtr<Durin::DObject> BufferRoot(Buffer);
	auto MakeTarget = [](std::string_view Name) {
		return Durin::NewObject<DTransactionRecordParticipant>(Durin::GetTransientPackage(), Durin::FName(Name));
	};

	auto* Canceled = MakeTarget("CanceledTarget");
	const auto CanceledHandle = Durin::FObjectKey(Canceled);
	{
		Durin::Tests::FBufferRecording Scope(Buffer, {"test", "Canceled"});
		(void)Canceled->Modify();
		Scope.Cancel();
		EXPECT_FALSE(Buffer->IsActive());
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(CanceledHandle), nullptr);

	auto Commit = [&](DTransactionRecordParticipant* Target, std::string Description) {
		Durin::Tests::FBufferRecording Scope(Buffer, {"test", std::move(Description)});
		(void)Target->Modify();
		++Target->Value;
		EXPECT_TRUE(Scope.End());
	};
	auto* Evicted = MakeTarget("EvictedTarget");
	const auto EvictedHandle = Durin::FObjectKey(Evicted);
	Commit(Evicted, "Evicted");
	auto* Retained = MakeTarget("RetainedTarget");
	Durin::TStrongObjectPtr<Durin::DObject> RetainedRoot(Retained);
	Commit(Retained, "Retained");
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(EvictedHandle), nullptr);

	const auto RetainedHandle = Durin::FObjectKey(Retained);
	RetainedRoot = Durin::TStrongObjectPtr<Durin::DObject>(nullptr);
	Buffer->BeginDestroy();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(RetainedHandle), nullptr);
}

TEST(FTransBufferTests, CollectorRetainsPendingAndHistoryEdgesAndReleasesBranches)
{
	InitializeDObjectSystem();
	auto* Buffer = Durin::NewObject<Durin::DTransBuffer>();
	Durin::TStrongObjectPtr<Durin::DObject> BufferRoot(Buffer);
	auto* First = Durin::NewObject<DTransactionRecordParticipant>();
	auto* Hard = Durin::NewObject<Durin::DObject>();
	auto* Weak = Durin::NewObject<Durin::DObject>();
	First->Hard = Hard;
	First->Weak = Weak;
	const auto FirstHandle = Durin::FObjectKey(First);
	const auto HardHandle = Durin::FObjectKey(Hard);
	const auto WeakHandle = Durin::FObjectKey(Weak);
	{
		Durin::Tests::FBufferRecording Scope(Buffer, {"test", "First GC"});
		(void)First->Modify();
		First->Hard = nullptr;
		First->Weak = nullptr;
		Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		EXPECT_NE(Durin::ResolveObjectKey(FirstHandle), nullptr);
		EXPECT_NE(Durin::ResolveObjectKey(HardHandle), nullptr);
		EXPECT_EQ(Durin::ResolveObjectKey(WeakHandle), Weak);
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_NE(Durin::ResolveObjectKey(FirstHandle), nullptr);
	EXPECT_NE(Durin::ResolveObjectKey(HardHandle), nullptr);
	ASSERT_TRUE(Buffer->Undo());

	auto* Second = Durin::NewObject<DTransactionRecordParticipant>();
	Durin::TStrongObjectPtr<Durin::DObject> SecondRoot(Second);
	{
		Durin::Tests::FBufferRecording Scope(Buffer, {"test", "Branch GC"});
		(void)Second->Modify();
		++Second->Value;
	}
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(FirstHandle), nullptr);
	EXPECT_EQ(Durin::ResolveObjectKey(HardHandle), nullptr);
	EXPECT_EQ(Durin::ResolveObjectKey(WeakHandle), nullptr);
	Buffer->Reset();
	SecondRoot = Durin::TStrongObjectPtr<Durin::DObject>(nullptr);
	const auto SecondHandle = Durin::FObjectKey(Second);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(SecondHandle), nullptr);
}

TEST(FTransBufferTests, DetachedOwnedChildSurvivesCollectionUndoRedoAndReleasesWithHistory)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Buffer = NewObject<DTransBuffer>();
	TStrongObjectPtr<DObject> BufferRoot(Buffer);
	auto* Owner = NewObject<DTransactionRecordParticipant>();
	TStrongObjectPtr<DObject> OwnerRoot(Owner);
	auto* Child = NewObject<DTransactionRecordParticipant>(Owner, "Expression");
	Child->Value = 71;
	Owner->Hard = Child;
	auto* HistoryOuter = NewObject<DObject>();
	const auto ChildHandle = FObjectKey(Child);
	const auto HistoryHandle = FObjectKey(HistoryOuter);
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, *Owner, std::make_unique<FDetachedChildChange>(Owner, Child, HistoryOuter)));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(ResolveObjectKey(ChildHandle), Child);
	EXPECT_EQ(Child->GetOuter(), HistoryOuter);
	EXPECT_EQ(Owner->Hard.Get(), nullptr);
	EXPECT_TRUE(GDObjectArray.GetObjectsWithOuter(Owner, EObjectQueryScope::LiveOnly).empty());
	ASSERT_TRUE(Buffer->Undo());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Owner->Hard.Get(), Child);
	EXPECT_EQ(Child->GetOuter(), Owner);
	EXPECT_EQ(Child->Value, 71);
	ASSERT_TRUE(Buffer->Redo());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(ResolveObjectKey(ChildHandle), Child);
	EXPECT_EQ(Child->GetOuter(), HistoryOuter);
	Buffer->Reset();
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(ResolveObjectKey(ChildHandle), nullptr);
	EXPECT_EQ(ResolveObjectKey(HistoryHandle), nullptr);
	EXPECT_EQ(Owner->Hard.Get(), nullptr);
}

TEST(FTransBufferTests, SynchronousChangesJoinNestedRecordingAndPreserveOuterContext)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	int Value = 1;
	const auto Outer = BeginRecording(*Buffer, {"outer", "Grouped edit"});
	ASSERT_TRUE(Outer);
	const auto Inner = BeginRecording(*Buffer, {"inner", "Ignored description"});
	ASSERT_TRUE(Inner);
	auto First = std::make_unique<FTestCustomChange>(Value, 1, 2);

	const auto Joined = Durin::Tests::RecordTestEdit(*Buffer, std::move(First));
	ASSERT_TRUE(Joined);
	EXPECT_EQ(Joined, Outer.TransactionId);
	EXPECT_EQ(Joined, Outer.TransactionId);
	EXPECT_EQ(Value, 2);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->End());
	auto Second = std::make_unique<FTestCustomChange>(Value, 2, 3);
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Second)));
	EXPECT_FALSE(Buffer->Undo());
	ASSERT_TRUE(Buffer->End());
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetUndoContext(false).Description, "Grouped edit");
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 1);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Value, 3);
}

TEST(FTransBufferTests, CancelingJoinedChangeDiscardsRecordingWithoutRevertingEdits)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestEditorTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	int CommandValue = 0;
	std::optional<FScopedTransaction> Outer(std::in_place, "Outer edit");
	ASSERT_TRUE(Outer->IsOutstanding());
	ASSERT_TRUE(Target->Modify(false));
	Target->Value = 1;
	{
		FScopedTransaction Inner("Custom edit");
		ASSERT_TRUE(Inner.IsOutstanding());
		CommandValue = 2;
		GUndo->StoreUndo(Target.Get(), std::make_unique<FTestCustomChange>(CommandValue, 0, 2));
		Inner.Cancel();
		EXPECT_FALSE(Inner.IsOutstanding());
	}
	EXPECT_TRUE(Outer->IsOutstanding());
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_EQ(GUndo, nullptr);
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	EXPECT_EQ(Target->Value, 1);
	EXPECT_EQ(CommandValue, 2);
	EXPECT_FALSE(Target->Modify(false));
	{
		Outer.reset();
		FScopedTransaction Replacement("Replacement edit");
		ASSERT_TRUE(Replacement.IsOutstanding());

		ASSERT_TRUE(Target->Modify(false));
		Target->Value = 3;
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 1);
	EXPECT_EQ(CommandValue, 2);
}

TEST(FTransBufferTests, JoinedAppliedChangeAndPropertyCaptureShareTheVisibleCandidate)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	int Value = 1;
	const auto Prior = Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 2));
	ASSERT_TRUE(Prior);
	ASSERT_TRUE(Buffer->Undo());
	Durin::Tests::FBufferRecording Outer(Buffer.Get(), {.Description = "Property and applied change"});
	ASSERT_TRUE(Target->Modify());
	Target->Value = 42;
	Value = 3;
	auto Change = std::make_unique<FTestCustomChange>(Value, 1, 3);
	Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::move(Change));
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, 0u);
	ASSERT_NE(Buffer->GetTransaction(0), nullptr);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetId(), GUndo->GetContext().TransactionId);
	EXPECT_FALSE(Buffer->Redo());
	ASSERT_TRUE(Outer.End());
	EXPECT_EQ(Buffer->GetUndoCount(), 0u);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 1);
	EXPECT_EQ(Target->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Value, 3);
	EXPECT_EQ(Target->Value, 42);
}

TEST(FTransBufferTests, GroupedRedoFaultReportsItsRecord)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	auto* FirstTarget = NewObject<DTransactionRecordParticipant>();
	auto* FailedTarget = NewObject<DTransactionRecordParticipant>();
	int Value = 1;
	const auto Outer = BeginRecording(*Buffer);
	auto First = std::make_unique<FTestCustomChange>(Value, 1, 2, FirstTarget);
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(First)));
	auto Bad = std::make_unique<FTestCustomChange>(Value, 2, 3, FailedTarget);
	auto* FailedCommand = Bad.get();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Bad)));
	ASSERT_TRUE(Buffer->End());
	ASSERT_TRUE(Buffer->Undo());
	FailedCommand->bThrowRedo = true;
	EXPECT_DEATH((void)Buffer->Redo(), "during Redo record 1");
}

TEST(FTransBufferTests, ResetReleasesCustomReferences)
{
	InitializeDObjectSystem();
	auto* Buffer = Durin::NewObject<Durin::DTransBuffer>();
	Durin::TStrongObjectPtr<Durin::DObject> BufferRoot(Buffer);
	auto* Referenced = Durin::NewObject<Durin::DObject>();
	const Durin::FObjectKey Handle = Durin::FObjectKey(Referenced);
	int Value = 1;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(
		Value, 1, 2, Referenced)));
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_NE(Durin::ResolveObjectKey(Handle), nullptr);
	Buffer->Reset("Release custom references");
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(Handle), nullptr);
}

TEST(FTransBufferTests, SnapshotOfRetainedGarbageReplaysWithoutResurrectingIt)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/SnapshotRetry", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	auto* Missing = NewObject<DTransactionRecordParticipant>(Package.Get(), "MissingSnapshot");
	auto* Live = NewObject<DTransactionRecordParticipant>(Package.Get(), "SurvivingSnapshot");
	int Value = 1;
	Package->ClearDirty();
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Mixed targets"});
		ASSERT_TRUE(Missing->Modify());
		ASSERT_TRUE(Live->Modify());
		Missing->Value = 11;
		Live->Value = 22;
		Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::make_unique<FTestCustomChange>(Value, 0, 1));
	}
	Missing->MarkAsGarbage();
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_TRUE(Missing->IsGarbage());
	EXPECT_EQ(Missing->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_TRUE(Missing->IsGarbage());
	EXPECT_EQ(Missing->Value, 11);
}

TEST(FTransBufferTests, PartialUndoFaultReportsOriginalRecord)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	int First = 1, Second = 2;
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Partial Undo"});
		auto Failing = std::make_unique<FTestCustomChange>(First, 0, 1);
		Failing->bFailUndo = true;
		Failing->ReplayProbe = [&] {
			if (Second != 0) throw std::runtime_error("Second record has not been undone");
		};
		Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::move(Failing));
		Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::make_unique<FTestCustomChange>(Second, 0, 2));
	}
	const auto Id = Buffer->GetUndoContext().TransactionId;
	EXPECT_DEATH((void)Buffer->Undo(), std::format("Transaction {} during Undo record 0: .*Injected mutation failure", Id));
}

TEST(FTransBufferTests, MissingCustomCommandFaultIdentifiesItsRecord)
{
	using namespace Durin;
	int Value = 1;
	InitializeDObjectSystem();
	FTransaction Transaction(42, {.Description = "Typed validation"});
	FTransBufferTestAccess::AddCommand(Transaction, std::make_unique<FTestCustomChange>(Value, 1, 2));
	FTransBufferTestAccess::AddCommand(Transaction, std::unique_ptr<FChange>{});
	EXPECT_DEATH(Transaction.Apply(), "record 1:");
	FTransaction Retry(43, {.Description = "Valid retry"});
	FTransBufferTestAccess::AddCommand(Retry, std::make_unique<FTestCustomChange>(Value, 1, 2));
	ITransaction& Standalone = Retry;
	Standalone.Apply();
	EXPECT_EQ(Value, 1);
	Standalone.Apply();
	EXPECT_EQ(Value, 2);
}

TEST(FTransBufferTests, DirectRedoFaultReportsOriginalRecord)
{
	using namespace Durin;
	int First = 1, Second = 2;
	InitializeDObjectSystem();
	FTransaction Transaction(43, {.Description = "Partial Redo"});
	FTransBufferTestAccess::AddCommand(Transaction, std::make_unique<FTestCustomChange>(First, 1, 10));
	auto FailingChange = std::make_unique<FTestCustomChange>(Second, 2, 20);
	FailingChange->bFailRedo = true;
	FTransBufferTestAccess::AddCommand(Transaction, std::move(FailingChange));
	Transaction.Apply();
	EXPECT_DEATH(Transaction.Apply(), "Transaction 43 during Redo record 1");
}

TEST(FTransBufferTests, CustomCleanupFaultTerminatesRedo)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	TStrongObjectPtr<DTransactionRecordParticipant> Participant(NewObject<DTransactionRecordParticipant>());
	int Value = 0;
	auto Change = std::make_unique<FTestCustomChange>(Value, 0, 1, Participant.Get());
	auto* Replay = Change.get();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Change)));
	ASSERT_TRUE(Buffer->Undo());
	Replay->bFailRedo = true;
	Replay->bFailCleanup = true;
	EXPECT_DEATH((void)Buffer->Redo(), "during Redo");
}

TEST(FTransBufferTests, ThrowingReplayReportsOriginalCause)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	TStrongObjectPtr<DTransactionRecordParticipant> Participant(NewObject<DTransactionRecordParticipant>());
	int Value = 0;
	auto Change = std::make_unique<FTestCustomChange>(Value, 0, 1, Participant.Get());
	auto* Replay = Change.get();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Change)));
	ASSERT_TRUE(Buffer->Undo());
	Replay->bThrowRedo = true;
	EXPECT_DEATH((void)Buffer->Redo(), "replay exception fixture");
}

TEST(FTransBufferTests, CancelAndEmptyEndRestoreTheBudgetPrefix)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Measurement;
	int MeasurementValue = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Measurement, std::make_unique<FTestCustomChange>(MeasurementValue, 0, 1)));
	TStrongObjectPtr<DTransBuffer> Buffer(NewObject<DTransBuffer>());
	FTransBufferTestAccess::InitializeMemoryBudget(*Buffer, Measurement->GetUndoSize() + 1);
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	auto Growing = std::make_unique<FTestCustomChange>(Value, 1, 2);
	Growing->bGrowOnRedo = true;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Growing)));
	EXPECT_EQ(Value, 2);
	EXPECT_EQ(Buffer->GetQueueLength(), 2u);
	EXPECT_GT(Buffer->GetUndoSize(), Buffer->GetMemoryBudget());
	const auto Head = Buffer->GetUndoContext().TransactionId;
	const auto Bytes = Buffer->GetUndoSize();
	const auto Canceled = BeginRecording(*Buffer, {.Description = "Canceled over-budget edit"});
	ASSERT_TRUE(Canceled);
	EXPECT_EQ(Buffer->GetUndoContext(false).TransactionId, GUndo->GetContext().TransactionId);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	Buffer->Cancel(Canceled.Index);
	EXPECT_FALSE(Buffer->IsActive());
	const auto NoOp = BeginRecording(*Buffer, {.Description = "No-op over-budget edit"});
	ASSERT_TRUE(NoOp);
	EXPECT_EQ(Buffer->End(), 1);
	auto Failing = std::make_unique<FTestCustomChange>(Value, 2, 3);
	Failing->bFailRedo = true;
	EXPECT_THROW(Durin::Tests::RecordTestEdit(*Buffer, std::move(Failing)), std::runtime_error);
	EXPECT_EQ(Buffer->GetUndoSize(), Bytes);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Head);
	EXPECT_EQ(Buffer->GetQueueLength(), 2u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 1);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Value, 2);
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 2, 3)));
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 2);
}

TEST(FTransBufferTests, ByteBudgetDoesNotImposeAnEntryCountLimit)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	for (int Index = 0; Index < 300; ++Index)
		ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, Index, Index + 1)));
	EXPECT_EQ(Buffer->GetQueueLength(), 300u);
	EXPECT_LT(Buffer->GetUndoSize(), Buffer->GetMemoryBudget());
	for (int Index = 0; Index < 300; ++Index) ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 0);
	for (int Index = 0; Index < 300; ++Index) ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Value, 300);
}

TEST(FTransBufferTests, OldHistoryAtTheByteBudgetIsTrimmedBeforeAppending)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Measurement;
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Measurement, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	Tests::FTestTransactorOwner Buffer("ExactByteBudget", Measurement->GetUndoSize());
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 2)));
	EXPECT_EQ(Buffer->GetUndoSize(), Buffer->GetMemoryBudget());
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 2, 3)));
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 2);
}

TEST(FTransBufferTests, RedoBranchReplacementDoesNotAlsoTrimTheUndoPrefix)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Measurement;
	int MeasurementValue = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Measurement, std::make_unique<FTestCustomChange>(MeasurementValue, 0, 1)));
	Tests::FTestTransactorOwner Buffer("OverBudgetRedo", Measurement->GetUndoSize() + 1);
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	auto Growing = std::make_unique<FTestCustomChange>(Value, 1, 2);
	Growing->bGrowOnRedo = true;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Growing)));
	ASSERT_GT(Buffer->GetUndoSize(), Buffer->GetMemoryBudget());
	ASSERT_TRUE(Buffer->Undo());
	const auto UndoId = Buffer->GetUndoContext().TransactionId;
	const auto RedoId = Buffer->GetRedoContext().TransactionId;
	const auto Canceled = BeginRecording(*Buffer, {.Description = "Canceled branch"});
	ASSERT_TRUE(Canceled);
	Buffer->Cancel(Canceled.Index);
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, UndoId);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 3)));
	EXPECT_EQ(Buffer->GetQueueLength(), 2u);
	EXPECT_EQ(Buffer->GetUndoCount(), 0u);
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 0);
}

TEST(FTransBufferTests, NativeBeginEndAndInnerCancelUseUEActiveCounts)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	EXPECT_EQ(Buffer->Begin("test", "Outer"), 0);
	ASSERT_TRUE(Target->Modify()); Target->Value = 1;
	const auto Inner = Buffer->Begin("test", "Inner"); EXPECT_EQ(Inner, 1);
	ASSERT_TRUE(Target->Modify()); Target->Value = 2;
	Buffer->Cancel(Inner);
	EXPECT_FALSE(Buffer->IsActive()); EXPECT_EQ(Buffer->End(), 0);
	EXPECT_EQ(Buffer->GetQueueLength(), 0u); EXPECT_EQ(Target->Value, 2);
	EXPECT_EQ(GUndo, nullptr);
	EXPECT_EQ(Buffer->Begin("test", "Next"), 0);
	EXPECT_EQ(Buffer->Begin("test", "Nested"), 1);
	EXPECT_EQ(Buffer->End(), 2); EXPECT_TRUE(Buffer->IsActive());
	EXPECT_EQ(Buffer->End(), 1); EXPECT_FALSE(Buffer->IsActive());
}

TEST(FTransBufferTests, TransientAndNonTransactionalFiltersAreIndependent)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Filters"});
	  ASSERT_TRUE(Target->Modify()); Target->SessionValue = 10; Target->UnrecordedValue = 20; }
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->SessionValue, 0); EXPECT_EQ(Target->UnrecordedValue, 20);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->SessionValue, 10);
}

TEST(FTransBufferTests, HistoricalRestoreDoesNotRunNewEditValidation)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Original edit"}); ASSERT_TRUE(Target->Modify()); Target->Value = 17; }
	Target->bRejectNewEdits = true;
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Value, 0);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Value, 17);
	EXPECT_EQ(Target->ValidationCalls, 0);
}

TEST(FTransBufferTests, ModifyMarksDirtyWithoutRequiringAnActiveRecording)
{
	using namespace Durin;
	InitializeDObjectSystem();
	(void)MakeSoftPath(); FPackagePath PackagePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/ModifyDirty", PackagePath));
	TStrongObjectPtr<DPackage> Package(CreatePackage(PackagePath));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Target"));
	Package->ClearDirty(); EXPECT_FALSE(Target->Modify(false)); EXPECT_FALSE(Package->IsDirty());
	EXPECT_FALSE(Target->Modify()); EXPECT_TRUE(Package->IsDirty());
	Package->ClearDirty(); Target->ClearFlags(EObjectFlags::Transactional);
	Tests::FTestTransactorOwner Buffer; EXPECT_EQ(Buffer->Begin("test", "Unrecorded"), 0);
	EXPECT_FALSE(Target->Modify()); Target->Value = 5; EXPECT_EQ(Buffer->End(), 1);
	EXPECT_EQ(Buffer->GetQueueLength(), 0u); EXPECT_TRUE(Package->IsDirty());
}

TEST(FTransBufferTests, DirtyTransitionRecordsPackageBeforeObjectAndPreservesSavedBaseline)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/DirtyTransition", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Target"));
	Package->ClearDirty();
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Change dirty bit only"});
		Target->MarkPackageDirty();
		EXPECT_TRUE(GUndo->ContainsObject(Package.Get()));
		EXPECT_FALSE(GUndo->ContainsObject(Target.Get()));
	}
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(Buffer->CanUndo());
	Package->ClearDirty();
	bool bObservedPackageFirst = false;
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Default Modify"});
		const auto Listener = OnAssetPackagesChanged().AddLambda([&](const Durin::FPackagePath*) {
			bObservedPackageFirst = GUndo->ContainsObject(Package.Get()) && !GUndo->ContainsObject(Target.Get());
		});
		const bool bRecorded = Target->Modify();
		OnAssetPackagesChanged().Remove(Listener);
		ASSERT_TRUE(bRecorded);
		EXPECT_TRUE(bObservedPackageFirst);
		Target->Value = 1;
	}
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_FALSE(Package->IsDirty());
	EXPECT_EQ(Target->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_EQ(Target->Value, 1);
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Clear before object capture"});
		Package->SetDirtyFlag(false);
		ASSERT_TRUE(Target->Modify(false));
		Target->Value = 2;
	}
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_FALSE(Package->IsDirty());
}

TEST(FTransBufferTests, UndoRestoresPackageMarkedBeforeAnEditInAnotherPackage)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/DirtyOnlyParticipant", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Package->ClearDirty();
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Mark separate package"});
		Package->MarkDirty();
		Package->MarkDirty();
		ASSERT_TRUE(Target->Modify(false));
		Target->Value = 7;
	}
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 7);
	EXPECT_TRUE(Package->IsDirty());

	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Edit while dirty"});
		ASSERT_TRUE(Target->Modify(false));
		Package->SetDirtyFlag(false);
		Package->MarkDirty();
		Target->Value = 8;
	}
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 7);
	EXPECT_TRUE(Package->IsDirty());
}

TEST(FTransBufferTests, ModifyFalsePreservesCleanPackageThroughCommitUndoAndRedo)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath();
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/ModifyFalse", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Target"));
	Package->ClearDirty();

	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Capture only"});
		ASSERT_TRUE(Target->Modify(false));
	}
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	EXPECT_FALSE(Package->IsDirty());

	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Edit value"});
		ASSERT_TRUE(Target->Modify(false));
		Target->Value = 17;
		EXPECT_FALSE(Package->IsDirty());

	}
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 17);
	EXPECT_FALSE(Package->IsDirty());
}

TEST(FTransBufferTests, ReplayDelegatesReportDirectionAndAppliedContextSynchronously)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	const auto Id = Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1));
	ASSERT_NE(Id, 0u);
	int Undone = 0, Redone = 0;
	auto CheckCurrent = [&](const FTransactionContext& Context) {
		EXPECT_FALSE(Buffer->CanUndo());
		EXPECT_FALSE(Buffer->CanRedo());
		EXPECT_EQ(Buffer->GetUndoContext().TransactionId, 0u);
		EXPECT_EQ(Buffer->GetRedoContext().TransactionId, 0u);
		const auto Index = Buffer->FindTransactionIndex(Context.TransactionId);
		ASSERT_EQ(Index, 0);
		EXPECT_EQ(Buffer->GetTransaction(Index)->GetContext().OperationId, Context.OperationId);
	};
	std::vector<ETransactionStateEventType> States;
	const auto StateHandle = Buffer->OnTransactionStateChanged().AddLambda([&](const auto& Context, auto State) {
		EXPECT_EQ(Context.TransactionId, Id);
		EXPECT_NE(Context.OperationId, 0u);
		CheckCurrent(Context);
		if (State == ETransactionStateEventType::UndoRedoStarted)
		{
			EXPECT_FALSE(Buffer->CanTransact());
			EXPECT_LT(Buffer->Begin("test", "Edit during replay"), 0);
			EXPECT_FALSE(Buffer->Undo());
			EXPECT_FALSE(Buffer->Redo());
		}
		States.push_back(State);
	});
	const auto Undo = Buffer->OnUndo().AddLambda([&](const FTransactionContext& Context, bool bSucceeded) {
		EXPECT_TRUE(bSucceeded);
		ASSERT_FALSE(States.empty());
		EXPECT_EQ(States.back(), ETransactionStateEventType::UndoRedoStarted);
		EXPECT_EQ(Context.TransactionId, Id);
		EXPECT_EQ(Value, 0);
		EXPECT_NE(Context.OperationId, 0u);
		CheckCurrent(Context);
		++Undone;
	});
	const auto Redo = Buffer->OnRedo().AddLambda([&](const FTransactionContext& Context, bool bSucceeded) {
		EXPECT_TRUE(bSucceeded);
		ASSERT_FALSE(States.empty());
		EXPECT_EQ(States.back(), ETransactionStateEventType::UndoRedoStarted);
		EXPECT_EQ(Context.TransactionId, Id);
		EXPECT_EQ(Value, 1);
		EXPECT_NE(Context.OperationId, 0u);
		CheckCurrent(Context);
		++Redone;
	});
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Id);
	EXPECT_EQ(Undone, 1);
	EXPECT_EQ(Redone, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	EXPECT_EQ(Redone, 1);
	EXPECT_EQ(States, (std::vector{ETransactionStateEventType::UndoRedoStarted, ETransactionStateEventType::UndoRedoFinalized,
		ETransactionStateEventType::UndoRedoStarted, ETransactionStateEventType::UndoRedoFinalized}));
	Buffer->OnTransactionStateChanged().Remove(StateHandle);
	Buffer->OnUndo().Remove(Undo);
	Buffer->OnRedo().Remove(Redo);
	int Failures = 0;
	const auto Empty = Buffer->OnRedo().AddLambda([&](const auto& Context, bool bSucceeded) {
		ASSERT_EQ(++Failures, 1);
		EXPECT_FALSE(bSucceeded);
		EXPECT_EQ(Context.TransactionId, 0u);
		EXPECT_FALSE(GIsTransacting.load());
		EXPECT_FALSE(Buffer->Redo());
		EXPECT_FALSE(Buffer->Undo());
	});
	EXPECT_FALSE(Buffer->Redo());
	EXPECT_EQ(Failures, 1);
	EXPECT_EQ(Buffer->GetUndoCount(), 0u);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	EXPECT_EQ(Value, 1);
	Buffer->OnRedo().Remove(Empty);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 0);
}

TEST(FTransBufferTests, CommandBeforeModifyReplaysOnlyTheRecordedCommand)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestEditorTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Target->bAnnotationEnabled = true;
	int ObjectEvents = 0;
	Target->TransactionObserver = [&](const auto&) { ++ObjectEvents; };
	{
		FScopedTransaction Outer("Command first");
		ASSERT_TRUE(Outer.IsOutstanding());
		Target->Value = 1;
		GUndo->StoreUndo(Target.Get(), std::make_unique<FTestCustomChange>(Target->Value, 0, 1));
		{
			FScopedTransaction Inner("Modify participant");
			ASSERT_TRUE(Inner.IsOutstanding());
			ASSERT_TRUE(Target->Modify());
			EXPECT_EQ(Target->SerializationSaves, 0);
			// This later write is outside the endpoints recorded by the command.
			Target->Value = 2;
		}
		EXPECT_TRUE(Outer.IsOutstanding());
		EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 1u);
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		ASSERT_TRUE(Buffer->Undo());
		EXPECT_EQ(Target->Value, 0);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_EQ(Target->Value, 1);
	}
	EXPECT_EQ(ObjectEvents, 0);
	EXPECT_EQ(Target->UndoBegins, 4);
	EXPECT_EQ(Target->UndoCompletions, 4);
	EXPECT_EQ(Target->AnnotationCompletions, 0);
}

TEST(FTransBufferTests, ExplicitParticipantsSuppressSnapshotsAndCollectorOnlyDependenciesCanBeCaptured)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	auto* First = NewObject<DTransactionRecordParticipant>();
	auto* Second = NewObject<DTransactionRecordParticipant>();
	auto* Dependency = NewObject<DTransactionRecordParticipant>();
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Composite command and dependency edit"});
		ASSERT_TRUE(RecordPair(*Buffer, *First, *Second, Dependency));
		EXPECT_TRUE(GUndo->ContainsObject(First));
		EXPECT_TRUE(GUndo->ContainsObject(Second));
		EXPECT_FALSE(GUndo->ContainsObject(Dependency));
		ASSERT_TRUE(First->Modify());
		ASSERT_TRUE(Second->Modify(false));
		EXPECT_EQ(First->SerializationSaves, 0);
		EXPECT_EQ(Second->SerializationSaves, 0);
		ASSERT_TRUE(Dependency->Modify());
		EXPECT_EQ(Dependency->SerializationSaves, 1);
		EXPECT_TRUE(GUndo->ContainsObject(Dependency));
		Dependency->Value = 9;
	}
	ASSERT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 3u);
	const auto Saves = Dependency->SerializationSaves;
	const auto Loads = Dependency->SerializationLoads;
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Dependency->SerializationSaves, Saves + 1);
	EXPECT_EQ(Dependency->SerializationLoads, Loads + 1);
	EXPECT_EQ(First->Value, 0);
	EXPECT_EQ(Second->Value, 0);
	EXPECT_EQ(Dependency->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Dependency->SerializationSaves, Saves + 2);
	EXPECT_EQ(Dependency->SerializationLoads, Loads + 2);
	EXPECT_EQ(First->Value, 3);
	EXPECT_EQ(Second->Value, 5);
	EXPECT_EQ(Dependency->Value, 9);
}

TEST(FTransBufferTests, BatchCaptureRetainsOneIndexedBaselinePerObject)
{
	using namespace Durin;
	InitializeDObjectSystem();
	for (const size_t Count : {64u, 256u})
	{
		Tests::FTestTransactorOwner Buffer;
		std::vector<TStrongObjectPtr<DTransactionRecordParticipant>> Objects;
		{
			Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Batch edit"});
			for (size_t Slot = 0; Slot < Count; ++Slot)
			{
				auto& Object = Objects.emplace_back(NewObject<DTransactionRecordParticipant>(Durin::GetTransientPackage(), FName(std::format("Batch{}_{}", Count, Slot))));
				ASSERT_TRUE(Object->Modify());
				Object->Value = 1;
			}
			auto* Recording = static_cast<FTransaction*>(GUndo);
			const auto& Index = FTransBufferTestAccess::ObjectRecords(*Recording);
			ASSERT_FALSE(Index.empty());
			ASSERT_EQ(Index.size(), Count);
			size_t BucketVisits = 0;
			for (const auto& Object : Objects)
			{
				ASSERT_TRUE(Object->Modify(false));
				ASSERT_TRUE(Object->Modify());
				EXPECT_EQ(Object->SerializationSaves, 1);
				const FPersistentObjectRef Key(Object.Get());
				BucketVisits += Index.bucket_size(Index.bucket(Key));
			}
			EXPECT_LE(BucketVisits, 8 * Count);
			EXPECT_EQ(Recording->GetRecordCount(), Count);
		}
		const auto* Retained = Buffer->GetTransaction(0);
		ASSERT_NE(Retained, nullptr);
		EXPECT_EQ(FTransBufferTestAccess::ObjectRecords(*Retained).size(), Count);
		EXPECT_TRUE(Retained->ContainsObject(Objects.back().Get()));
		ASSERT_TRUE(Buffer->Undo());
		ASSERT_TRUE(Buffer->Redo());
	}
}

TEST(FTransBufferTests, CanceledCaptureDoesNotSeedTheNextRecording)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	ASSERT_EQ(Buffer->Begin("test", "Discard"), 0);
	ASSERT_TRUE(Target->Modify(false));
	Target->Value = 5;
	Buffer->Cancel();
	EXPECT_EQ(GUndo, nullptr);
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	ASSERT_EQ(Buffer->Begin("test", "Keep"), 0);
	const auto& Recording = *static_cast<FTransaction*>(GUndo);
	EXPECT_TRUE(FTransBufferTestAccess::ObjectRecords(Recording).empty());
	EXPECT_FALSE(Recording.ContainsObject(Target.Get()));
	ASSERT_TRUE(Target->Modify(false));
	Target->Value = 8;
	ASSERT_EQ(Buffer->End(), 1);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 5);
}

TEST(FTransBufferTests, StandaloneObjectRecordsSurviveOperationEndAndDirectFinalize)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	for (const bool OpenOperation : {false, true})
	{
		FTransaction Transaction(42, {.Description = "Standalone"});
		if (OpenOperation) ASSERT_TRUE(Transaction.BeginOperation());
		Transaction.SaveObject(Target.Get());
		const auto& Index = FTransBufferTestAccess::ObjectRecords(Transaction);
		ASSERT_FALSE(Index.empty());
		Transaction.Finalize();
		if (OpenOperation)
		{
			EXPECT_EQ(Index.size(), 1u);
			ASSERT_TRUE(Transaction.EndOperation());
		}
		EXPECT_EQ(FTransBufferTestAccess::ObjectRecords(Transaction).size(), 1u);
		EXPECT_TRUE(Transaction.ContainsObject(Target.Get()));
	}
}

TEST(FTransBufferTests, ModifyBeforeCustomPreservesOrderedReplay)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestEditorTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(
		NewObject<DTransactionRecordParticipant>());
	std::vector<int32> ValuesBeforeCustomReplay;
	{
		FScopedTransaction Outer("Serialized then custom");
		ASSERT_TRUE(Outer.IsOutstanding());
		ASSERT_TRUE(Target->Modify());
		Target->Value = 1;
		{
			FScopedTransaction Inner("Append custom change");
			ASSERT_TRUE(Inner.IsOutstanding());
			auto Change = std::make_unique<FTestCustomChange>(Target->Value, 1, 2);
			Change->ReplayProbe = [&] { ValuesBeforeCustomReplay.push_back(Target->Value); };
			Target->Value = 2;
			GUndo->StoreUndo(Target.Get(), std::move(Change));
			ASSERT_TRUE(Target->Modify(false));
			EXPECT_EQ(Target->SerializationSaves, 1);
		}
		EXPECT_TRUE(Outer.IsOutstanding());
		EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 2u);
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		ASSERT_TRUE(Buffer->Undo());
		EXPECT_EQ(Target->Value, 0);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_EQ(Target->Value, 2);
	}
	EXPECT_EQ(ValuesBeforeCustomReplay, (std::vector<int32>{2, 2, 2, 2}));
}

TEST(FTransBufferTests, DisabledScopeLeavesOuterCaptureAndLifetimeIntact)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestEditorTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(
		NewObject<DTransactionRecordParticipant>());
	{
		FScopedTransaction Outer("Outer");
		ASSERT_TRUE(Outer.IsOutstanding());
		auto* Recording = GUndo;
		{
			FScopedTransaction Disabled("Disabled", false);
			EXPECT_FALSE(Disabled.IsOutstanding());
			EXPECT_EQ(GUndo, Recording);
			ASSERT_TRUE(Target->Modify());
			Target->Value = 7;
			Disabled.Cancel();
			EXPECT_FALSE(Disabled.IsOutstanding());
		}
		EXPECT_TRUE(Outer.IsOutstanding());
		EXPECT_EQ(GUndo, Recording);
	}
	EXPECT_EQ(GUndo, nullptr);
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 7);
}

TEST(FTransBufferTests, NoOpAndCanceledRecordingPreserveRedoBranch)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(
		NewObject<DTransactionRecordParticipant>());
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Original"});
		ASSERT_TRUE(Target->Modify());
		Target->Value = 5;
	}
	ASSERT_TRUE(Buffer->Undo());
	const auto RedoId = Buffer->GetRedoContext().TransactionId;
	{
		Durin::Tests::FBufferRecording NoOp(Buffer.Get(), {"test", "No-op"});
		ASSERT_TRUE(Target->Modify());
		ASSERT_NE(Buffer->GetTransaction(0), nullptr);
		EXPECT_EQ(Buffer->GetTransaction(0)->GetId(), GUndo->GetContext().TransactionId);
		EXPECT_FALSE(Buffer->Redo());
	}
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 5);
	ASSERT_TRUE(Buffer->Undo());
	{
		Buffer->SetUndoBarrier();
		Durin::Tests::FBufferRecording Canceled(Buffer.Get(), {"test", "Canceled"});
		ASSERT_TRUE(Target->Modify());
		Target->Value = 3;
		const auto CanceledId = GUndo->GetContext().TransactionId;
		bool Released = false;
		auto Command = std::make_unique<FManagementProbeChange>();
		Command->OnDestroy = [&] {
			Released = true;
			EXPECT_FALSE(Buffer->Redo());
			EXPECT_EQ(Buffer->FindTransactionIndex(CanceledId), INDEX_NONE);
			EXPECT_EQ(Buffer->FindTransactionIndex(RedoId), 0);
			EXPECT_EQ(Buffer->GetQueueLength(), 1u);
			EXPECT_EQ(Buffer->GetUndoCount(), 1u);
			EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 0);
			EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
		};
		GUndo->StoreUndo(Target.Get(), std::move(Command));
		Canceled.Cancel();
		EXPECT_TRUE(Released);
		Buffer->RemoveUndoBarrier();
	}
	EXPECT_EQ(Target->Value, 3);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_EQ(Buffer->Begin("test", "Restored then canceled"), 0);
	ASSERT_TRUE(Target->Modify());
	Target->Value = 9;
	GUndo->Apply();
	Buffer->Cancel();
	EXPECT_EQ(Target->Value, 3);
	EXPECT_EQ(GUndo, nullptr);
	EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 5);
	ASSERT_TRUE(Buffer->Undo());
	{
		Durin::Tests::FBufferRecording Replacement(Buffer.Get(), {"test", "Replacement"});
		ASSERT_TRUE(Target->Modify());
		Target->Value = 7;
	}
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_NE(Buffer->GetRedoContext().TransactionId, RedoId);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 7);
}

TEST(FTransBufferTests, UndoWithoutRedoDiscardsTheRedoSuffix)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 2)));
	ASSERT_TRUE(Buffer->Undo()); ASSERT_TRUE(Buffer->Undo(false));
	EXPECT_EQ(Value, 0); EXPECT_EQ(Buffer->GetQueueLength(), 0u); EXPECT_FALSE(Buffer->CanRedo());
}

TEST(FTransBufferTests, UndoFlipsRecordedDirtyBitAndCancelPreservesLiveDirtyBit)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath(); FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/UnrecordedDirty", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Target"));
	Package->ClearDirty();
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Recorded"}); ASSERT_TRUE(Target->Modify()); Target->Value = 1; }
	EXPECT_FALSE(Target->Modify()); Target->UnrecordedValue = 9;
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Value, 0); EXPECT_FALSE(Package->IsDirty());
	SimulatePackageSave(*Package);
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Canceled"}); ASSERT_TRUE(Target->Modify()); Target->Value = 2; Scope.Cancel(); }
	EXPECT_EQ(Target->Value, 2); EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Redo()); EXPECT_TRUE(Package->IsDirty());
}

TEST(FTransBufferTests, PrimaryContextIsNotAnAffectedPackage)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath(); FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/PrimaryContext", Path));
	TStrongObjectPtr<DPackage> PrimaryPackage(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Primary(NewObject<DTransactionRecordParticipant>(PrimaryPackage.Get(), "Primary"));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	PrimaryPackage->ClearDirty();
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Unrelated context", Primary.Get()});
		ASSERT_TRUE(Target->Modify()); Target->Value = 1;
	}
	EXPECT_FALSE(PrimaryPackage->IsDirty());
	const auto* Transaction = Buffer->GetTransaction(0); ASSERT_NE(Transaction, nullptr);
	EXPECT_EQ(Transaction->GetContext().PrimaryObject, Primary.Get());
	EXPECT_EQ(Transaction->GetTransactionObjects(), std::vector<DObject*>{Target.Get()});
	ASSERT_TRUE(Buffer->Undo()); EXPECT_FALSE(PrimaryPackage->IsDirty());
}

TEST(FTransBufferTests, PrimaryObjectUsesHistoryCursorAndFirstEligibleObject)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	ASSERT_TRUE(Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	ASSERT_TRUE(Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 2)));
	TStrongObjectPtr<DTransactionRecordParticipant> First(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Second(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DObject> Ineligible(NewObject<DObject>());
	Ineligible->ClearFlags(EObjectFlags::Transactional);
	auto* CppPackage = FindOrCreateCppPackage("TransactionPrimaryTests");
	ASSERT_NE(CppPackage, nullptr);
	TStrongObjectPtr<DTransactionRecordParticipant> Cpp(NewObject<DTransactionRecordParticipant>(CppPackage, "Primary"));
	Cpp->SetFlags(EObjectFlags::Transactional);
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_TRUE(Buffer->Undo());
	Buffer->SetPrimaryUndoObject(Second.Get());
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, nullptr);
	Buffer->SetPrimaryUndoObject(nullptr);
	Buffer->SetPrimaryUndoObject(Ineligible.Get());
	Buffer->SetPrimaryUndoObject(Cpp.Get());
	EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, nullptr);
	Buffer->SetPrimaryUndoObject(First.Get());
	Buffer->SetPrimaryUndoObject(Second.Get());
	EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, First.Get());
	EXPECT_EQ(Buffer->GetRedoContext().PrimaryObject, nullptr);
	ASSERT_TRUE(Buffer->Redo());
	Buffer->SetPrimaryUndoObject(Second.Get());
	EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, Second.Get());
}

TEST(FTransBufferTests, TransactionFiltersApplyInsideReflectedStructs)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Nested field filters"});
		ASSERT_TRUE(Target->Modify()); Target->Nested.Count = 1; Target->Nested.Session = 2; Target->Nested.Ignored = 3;
	}
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Nested.Count, 0); EXPECT_EQ(Target->Nested.Session, 0); EXPECT_EQ(Target->Nested.Ignored, 3);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Nested.Count, 1); EXPECT_EQ(Target->Nested.Session, 2); EXPECT_EQ(Target->Nested.Ignored, 3);
	const auto Count = Buffer->GetQueueLength();
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Excluded field only"}); ASSERT_TRUE(Target->Modify()); Target->Nested.Ignored = 7; }
	EXPECT_EQ(Buffer->GetQueueLength(), Count);
}

TEST(FTransBufferTests, ExcludedStructReferencesDoNotAcquireHistoryRetention)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	auto* Referenced = NewObject<DObject>();
	TWeakObjectPtr<DObject> Weak(Referenced);
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Excluded reference"}); ASSERT_TRUE(Target->Modify());
		Target->Nested.Count = 1; Target->Nested.IgnoredReference = Referenced;
	}
	Target->Nested.IgnoredReference = nullptr; CollectGarbage(Durin::EObjectFlags::Standalone); EXPECT_FALSE(Weak.IsValid());
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Nested.Count, 0);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Nested.Count, 1);
}

TEST(FTransBufferTests, CleanApplyFailureRetiresOnlyItsOwnRecord)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	{
		Durin::Tests::FBufferRecording Outer(Buffer.Get(), {.Description = "Keep the outer edit"});
		ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
		auto Failed = std::make_unique<FTestCustomChange>(Value, 1, 2);
		Failed->bFailRedo = true;
		EXPECT_THROW(Durin::Tests::RecordTestEdit(*Buffer, std::move(Failed)), std::runtime_error);
		EXPECT_TRUE(Outer.IsOutstanding());
		EXPECT_EQ(Value, 1);
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetRecordCount(), 1u);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Value, 1);
}

TEST(FTransBufferTests, RedoWithOverflowRetainsHistoryUntilSizeIsNeeded)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	int Value = 0; auto Change = std::make_unique<FTestCustomChange>(Value, 0, 1); auto* Retained = Change.get();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Change))); ASSERT_TRUE(Buffer->Undo());
	Retained->bOverflowOnRedo = true;
	const auto Id = Buffer->GetRedoContext().TransactionId;
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Value, 1);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	EXPECT_EQ(Buffer->GetUndoSize(), std::numeric_limits<size_t>::max());
	EXPECT_LT(Buffer->Begin("Edit", "Budget check"), 0);
	EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Id);
	EXPECT_EQ(GUndo, nullptr);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 0);
	EXPECT_LT(Buffer->GetUndoSize(), std::numeric_limits<size_t>::max());
}

TEST(FTransBufferTests, UndoAndRedoShareAdmissionAndProtectTheReplayingRecord)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	int Value = 0; auto Change = std::make_unique<FTestCustomChange>(Value, 0, 1); auto* Retained = Change.get();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::move(Change)));
	const auto Id = Buffer->GetUndoContext().TransactionId;
	size_t ExpectedCount = 1;
	int Calls = 0;
	Retained->ReplayProbe = [&] {
		++Calls;
		EXPECT_EQ(Buffer->GetUndoCount(), ExpectedCount);
		EXPECT_EQ(Buffer->GetUndoContext(false).TransactionId, ExpectedCount ? 0u : Id);
		EXPECT_EQ(Buffer->GetUndoContext().TransactionId, 0u);
		EXPECT_EQ(Buffer->GetRedoContext().TransactionId, 0u);
		EXPECT_FALSE(Buffer->IsActive());
		EXPECT_EQ(GUndo, nullptr);
		EXPECT_FALSE(Buffer->CanTransact());
		EXPECT_FALSE(Buffer->CanUndo());
		EXPECT_FALSE(Buffer->CanRedo());
		EXPECT_FALSE(Buffer->Undo());
		EXPECT_FALSE(Buffer->Redo());
		EXPECT_LT(Buffer->Begin("test", "During replay"), 0);
		EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	};
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Value, 0);
	ExpectedCount = 0;
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Value, 1);
	ExpectedCount = 1;
	ASSERT_TRUE(Buffer->Undo(false));
	EXPECT_EQ(Calls, 3);
	EXPECT_EQ(Buffer->GetUndoCount(), 0u);
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
}

TEST(FTransBufferTests, GeneratedReferencesRemainOwnedByConstruction)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	auto* Before = NewObject<DObject>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::NoFlags, EObjectConstructionPurpose::Generated);
	auto* After = NewObject<DObject>(Durin::GetTransientPackage(), Durin::NAME_None, EObjectFlags::NoFlags, EObjectConstructionPurpose::Generated);
	Target->Hard = Before;
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"test", "Generated reference"}); ASSERT_TRUE(Target->Modify());
		Target->Value = 1; Target->Hard = After; MarkObjectHierarchyAsGarbage(Before);
	}
	CollectGarbage(Durin::EObjectFlags::Standalone); ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Value, 0); EXPECT_EQ(Target->Hard.Get(), After);
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Value, 1); EXPECT_EQ(Target->Hard.Get(), After);
	Buffer->Reset(); std::string Reason; EXPECT_FALSE(Buffer->CanUndo(&Reason)); EXPECT_FALSE(Reason.empty());
}

TEST(FTransBufferTests, SelfCanceledScopeAllowsImmediateReplacement)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestEditorTransactorOwner Buffer;
	std::optional<FScopedTransaction> Old(std::in_place, "Old");
	Old->Cancel();
	ASSERT_FALSE(Old->IsOutstanding());
	FScopedTransaction Replacement("Replacement");
	ASSERT_TRUE(Replacement.IsOutstanding());
	Old->Cancel();
	Old.reset();
	EXPECT_TRUE(Buffer->IsActive());
	Replacement.Cancel();
	EXPECT_FALSE(Buffer->IsActive());
}

TEST(FTransBufferTests, ExternallyCanceledScopesCannotCloseAReplacement)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestEditorTransactorOwner Buffer;
	std::optional<FScopedTransaction> Old(std::in_place, "Old");
	std::optional<FScopedTransaction> Nested(std::in_place, "Nested");
	ASSERT_TRUE(Old->IsRecording());
	ASSERT_TRUE(Nested->IsRecording());
	const auto OldOperation = GUndo->GetContext().OperationId;
	Buffer->Cancel();

	FScopedTransaction Replacement("Replacement");
	ASSERT_TRUE(Replacement.IsRecording());
	const auto NewOperation = GUndo->GetContext().OperationId;
	ASSERT_NE(NewOperation, OldOperation);
	EXPECT_FALSE(Old->IsRecording());
	EXPECT_FALSE(Nested->IsRecording());
	Nested->Cancel();
	Old.reset();
	ASSERT_TRUE(Replacement.IsRecording());
	EXPECT_EQ(GUndo->GetContext().OperationId, NewOperation);
	Replacement.Cancel();
	EXPECT_FALSE(Buffer->IsActive());
}

TEST(FTransBufferTests, ScopeCleanupAfterTransactorDestructionLeavesHistoryIdle)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Destroyed"});
	EXPECT_TRUE(Scope.IsOutstanding());
	Buffer->BeginDestroy();
	EXPECT_FALSE(Buffer->IsActive());
	EXPECT_FALSE(Buffer->CanTransact());
	EXPECT_LT(Buffer->Begin("test", "After destruction"), 0);
	EXPECT_EQ(Scope.End(), 0);
	EXPECT_EQ(nullptr, GUndo);
}

TEST(FTransBufferTests, OnlyOneBufferCanPublishTheCurrentRecording)
{
    using namespace Durin;
    using namespace Durin;
    InitializeDObjectSystem(); Tests::FTestTransactorOwner First("FirstRecording"), Second("SecondRecording");
    TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
    Durin::Tests::FBufferRecording Scope(First.Get(), {.Description = "First"});
    auto* Current = GUndo;
    ASSERT_NE(Current, nullptr);
    EXPECT_EQ(Second->Begin("test", "Competing"), -1);
    EXPECT_EQ(Second->GetQueueLength(), 0u);
    EXPECT_EQ(GUndo, Current);
    ASSERT_TRUE(Target->Modify()); Target->Value = 2;
    EXPECT_TRUE(Current->ContainsObject(Target.Get()));
    ASSERT_TRUE(Scope.End());
    EXPECT_EQ(GUndo, nullptr);
    Durin::Tests::FBufferRecording Next(Second.Get(), {.Description = "Second"});
    EXPECT_TRUE(Next.IsOutstanding());
    EXPECT_NE(GUndo, nullptr);
    Next.Cancel();
    EXPECT_EQ(GUndo, nullptr);
    ASSERT_TRUE(First->Undo()); EXPECT_EQ(Target->Value, 0);
}

TEST(FTransBufferTests, ContextQueriesFollowCursorAndAvailabilityThroughTheBaseInterface)
{
	using namespace Durin;
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer("ContextQueries");
	DTransactor* History = Buffer.Get();
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	auto Record = [&](std::string_view Description, int Value) {
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"ContextQuery", std::string(Description), Target.Get()});
		EXPECT_TRUE(Scope.IsOutstanding());
		EXPECT_TRUE(Target->Modify());
		Target->Value = Value;
	};
	EXPECT_TRUE(History->GetUndoContext().Description.empty());
	EXPECT_TRUE(History->GetRedoContext().Description.empty());
	Record("First", 1);
	Record("Second", 2);
	const auto SavedContext = History->GetUndoContext();
	EXPECT_EQ(SavedContext.Name, "ContextQuery");
	EXPECT_EQ(SavedContext.Description, "Second");
	EXPECT_EQ(SavedContext.PrimaryObject, Target.Get());
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(History->GetUndoContext().Description, "First");
	EXPECT_EQ(History->GetRedoContext().Description, "Second");
	{
		Durin::Tests::FBufferRecording Pending(Buffer.Get(), {.Description = "Pending"});
		EXPECT_TRUE(History->GetUndoContext().Description.empty());
		EXPECT_EQ(History->GetUndoContext(false).Description, "Pending");
		EXPECT_TRUE(History->GetRedoContext().Description.empty());
		Pending.Cancel();
	}
	EXPECT_EQ(History->GetRedoContext().Description, "Second");
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(History->GetUndoContext().Description, "Second");
	ASSERT_TRUE(History->Undo());
	Record("Branch", 3);
	EXPECT_EQ(History->GetUndoContext().Description, "Branch");
	EXPECT_TRUE(History->GetRedoContext().Description.empty());
	EXPECT_EQ(History->GetQueueLength(), 2u);
	History->Reset();
	EXPECT_TRUE(History->GetUndoContext(false).Description.empty());
	EXPECT_TRUE(History->GetRedoContext().Description.empty());
	EXPECT_EQ(SavedContext.Description, "Second");
}

TEST(FTransBufferTests, EditorConvenienceScopesExposeContextsAndRetireBeforeReplacement)
{
    using namespace Durin;
    using namespace Durin;
    InitializeDObjectSystem();
    TStrongObjectPtr<DEditorEngine> First(NewObject<DEditorEngine>());
    ASSERT_TRUE(First->ActivateEditor());
    TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
    {
        FScopedTransaction Scope("test", "Editor edit", Target.Get());
        ASSERT_TRUE(Scope.IsOutstanding());
        ASSERT_TRUE(Target->Modify()); Target->Value = 3;
    }
    auto* Buffer = First->GetTransactor();
    EXPECT_EQ(Buffer->GetQueueLength(), 1u);
    EXPECT_EQ(Buffer->GetUndoContext().Description, "Editor edit");
    EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, Target.Get());
    ASSERT_TRUE(Buffer->Undo());
    EXPECT_EQ(Buffer->GetUndoCount(), 1u);
    EXPECT_EQ(Buffer->GetRedoContext().Description, "Editor edit");
    ASSERT_TRUE(Buffer->Redo());
    {
        FScopedTransaction BeforeShutdown("Before shutdown");
        ASSERT_TRUE(BeforeShutdown.IsOutstanding());
    }
    First->PreExit();
    EXPECT_EQ(GEditor, nullptr); EXPECT_EQ(GUndo, nullptr);
    TStrongObjectPtr<DEditorEngine> Second(NewObject<DEditorEngine>());
    ASSERT_TRUE(Second->ActivateEditor());
    FScopedTransaction Next("After shutdown");
    ASSERT_TRUE(Next.IsOutstanding());
    Next.Cancel(); Second->PreExit();
    EXPECT_EQ(GUndo, nullptr); EXPECT_EQ(GEditor, nullptr);
}

TEST(FTransBufferTests, UndoBarrierStackUsesOnlyTheTopCursorAndNeverBlocksRedo)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), -1);
	Buffer->RemoveUndoBarrier();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	Buffer->SetUndoBarrier();
	EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 1u);
	std::string Reason;
	EXPECT_FALSE(Buffer->CanUndo(&Reason)); EXPECT_FALSE(Reason.empty());
	EXPECT_FALSE(Buffer->Undo());
	EXPECT_EQ(Value, 1); EXPECT_TRUE(Buffer->GetUndoContext().Description.empty());
	EXPECT_FALSE(Buffer->GetUndoContext(false).Description.empty());
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 2)));
	Buffer->SetUndoBarrier();
	EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 2u);
	EXPECT_FALSE(Buffer->Undo());
	Buffer->RemoveUndoBarrier();
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Value, 1); EXPECT_FALSE(Buffer->Undo());
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Value, 2);
	Buffer->ClearUndoBarriers();
	ASSERT_TRUE(Buffer->Undo()); ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Value, 0);
	Buffer->SetUndoBarrier(); EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 0u);
	Buffer->Reset("Barrier reset"); EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), -1);
	EXPECT_FALSE(Buffer->CanUndo(&Reason)); EXPECT_EQ(Reason, "Barrier reset");
}

TEST(FTransBufferTests, RedoBranchReplacementAndUndoWithoutRedoPreserveBarrierAdmission)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	Buffer->SetUndoBarrier();
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 2)));
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 9)));
	EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 1u);
	ASSERT_TRUE(Buffer->Undo(false)); EXPECT_EQ(Value, 1);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u); EXPECT_FALSE(Buffer->CanRedo()); EXPECT_FALSE(Buffer->Undo());
	Buffer->RemoveUndoBarrier(); ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Value, 0);
}
TEST(FTransBufferTests, BudgetEvictionRemapsBarrierAndCancelRestoresIt)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	Buffer->SetUndoBarrier(); ASSERT_TRUE(Buffer->SetMemoryBudget(0));
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_EQ(Buffer->Begin("test", "Canceled budget"), 0);
	EXPECT_FALSE(Buffer->SetMemoryBudget(100)); Buffer->ClearUndoBarriers();
	Buffer->Cancel(); EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 1u);
	EXPECT_EQ(Buffer->GetQueueLength(), 1u);
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 1, 2)));
	EXPECT_EQ(Buffer->GetQueueLength(), 1u); EXPECT_EQ(Buffer->GetCurrentUndoBarrier(), 0u);
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Value, 1); EXPECT_FALSE(Buffer->Undo());
}

TEST(FTransBufferTests, PieOwnerAndBothSerializedSidesAreInspectedAndPreserveRedo)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DPackage> Package(NewObject<DPackage>(nullptr, "/Temp/Tests/PieInspection")); Package->SetPlayInEditor(true);
	TStrongObjectPtr<DTransactionRecordParticipant> Pie(NewObject<DTransactionRecordParticipant>(Package.Get(), "Pie"));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	TStrongObjectPtr<DTransactionRecordParticipant> Peer(NewObject<DTransactionRecordParticipant>());
	int Value = 0;
	ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1)));
	ASSERT_TRUE(Buffer->Undo()); const auto RedoId = Buffer->GetRedoContext().TransactionId;
	for (int Side = 0; Side != 3; ++Side)
	{
		Target->Hard = Side == 1 ? Pie.Get() : nullptr;
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "PIE transient"});
		ASSERT_TRUE(Peer->Modify());
		++Peer->Value;
		auto* Owner = Side == 0 ? Pie.Get() : Target.Get();
		ASSERT_TRUE(Owner->Modify()); Owner->Value += 1;
		Target->Hard = Side == 2 ? Pie.Get() : nullptr;
		EXPECT_EQ(GUndo->ContainsPieObjects(), Side != 2);
		EXPECT_EQ(Buffer->ContainsPieObjects(), Side != 2);
		EXPECT_EQ(Scope.End(), 1);
		EXPECT_EQ(Buffer->GetQueueLength(), 1u); EXPECT_EQ(Buffer->GetRedoContext().TransactionId, RedoId);
		EXPECT_EQ(Peer->Value, Side + 1);
		EXPECT_EQ(Owner->Value, Side == 0 ? 1 : Side); // discarded recording leaves live writes intact
	}
	EXPECT_FALSE(Buffer->ContainsPieObjects());
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Value, 1);
}

TEST(FTransBufferTests, PiePrimaryIsRejectedAndPieCommandOrAnnotationDependenciesKeepTheirEntries)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DPackage> Package(NewObject<DPackage>(nullptr, "/Temp/Tests/PieDependencies")); Package->SetPlayInEditor(true);
	TStrongObjectPtr<DObject> Pie(NewObject<DObject>(Package.Get(), "Dependency"));
	Pie->SetFlags(EObjectFlags::Transactional);
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {"test", "PIE primary", Pie.Get()});
		ASSERT_TRUE(Target->Modify());
		Target->Value = 1;
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	EXPECT_EQ(Buffer->GetUndoContext().PrimaryObject, nullptr);

	int Value = 0;
	ASSERT_TRUE(Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, 0, 1, Pie.Get())));
	ASSERT_EQ(Buffer->GetQueueLength(), 2u);

	Target->bAnnotationEnabled = true;
	Target->AnnotationReference = Pie.Get();
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "PIE annotation"});
		ASSERT_TRUE(Target->Modify());
		Target->Value = 3;
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 3u);
	EXPECT_FALSE(Buffer->ContainsPieObjects());
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 1);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Value, 0);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	EXPECT_FALSE(Buffer->ContainsPieObjects());
}

TEST(FTransBufferTests, WeakPieFieldMakesTheWholeTransactionTransient)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DPackage> Package(NewObject<DPackage>(nullptr, "/Temp/Tests/PieWeak")); Package->SetPlayInEditor(true);
	TStrongObjectPtr<DObject> Pie(NewObject<DObject>(Package.Get(), "WeakDependency"));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Target->Weak = Pie.Get();
	TStrongObjectPtr<DTransactionRecordParticipant> Peer(NewObject<DTransactionRecordParticipant>());
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Weak PIE"});
		ASSERT_TRUE(Peer->Modify());
		Peer->Value = 2;
		ASSERT_TRUE(Target->Modify());
		Target->Value = 1;
	}
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
	EXPECT_FALSE(Buffer->Undo());
	EXPECT_EQ(Peer->Value, 2);
	EXPECT_EQ(Target->Value, 1);
}

TEST(FTransBufferTests, HistoryAloneRetainsWeakFieldTargetThroughUndoAndRedo)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Owner(NewObject<DTransactionRecordParticipant>());
	auto* Target = NewObject<DObject>();
	const FObjectKey Key(Target);
	Owner->Weak = Target;
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Clear weak field"});
		ASSERT_TRUE(Owner->Modify());
		Owner->Weak = nullptr;
	}
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(ResolveObjectKey(Key), Target);
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Owner->Weak.Get(), Target);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Owner->Weak.Get(), nullptr);
	Buffer->Reset("Release weak field target");
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(ResolveObjectKey(Key), nullptr);
}

TEST(FTransBufferTests, ScopedStoreUndoRecordsAlreadyAppliedWritesWithoutApplyingAgain)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	int Value = 2; bool bApplied = false;
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {"Test", "Already applied"});
		Value = 7;
		auto Change = std::make_unique<FTestCustomChange>(Value, 2, 7);
		Change->ReplayProbe = [&] { bApplied = true; };
		Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::move(Change));
	}
	EXPECT_FALSE(bApplied); EXPECT_EQ(Value, 7);
	EXPECT_EQ(Buffer->GetTransaction(0)->GetContext().OperationId, 0u);
	ASSERT_TRUE(Buffer->Undo()); EXPECT_TRUE(bApplied); EXPECT_EQ(Value, 2);
}

TEST(FTransBufferTests, ReviewSaveDuringRecordingCannotMakeAnOldStateClean)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath(); FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/RecordingSaveFence", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Owner"));
	Package->ClearDirty();
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Save inside recording"});
		ASSERT_TRUE(Target->Modify()); Target->Value = 7;
		SimulatePackageSave(*Package);
	}
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Undo()); EXPECT_EQ(Target->Value, 0); EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Redo()); EXPECT_EQ(Target->Value, 7); EXPECT_FALSE(Package->IsDirty());
	SimulatePackageSave(*Package);
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Undo()); EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Redo()); EXPECT_FALSE(Package->IsDirty());
}

TEST(FTransBufferTests, UndoRestoresCapturedDirtyBitAfterUnrecordedEdits)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath(); FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/StandaloneOutsideWrites", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Owner"));
	Package->ClearDirty();
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Recorded"}); ASSERT_TRUE(Target->Modify()); Target->Value = 1; }
	EXPECT_FALSE(Target->Modify()); Target->UnrecordedValue = 17;
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Scoped command"});
		Target->Value = 2;
		Durin::GUndo->StoreUndo(Target.Get(), std::make_unique<FTestCustomChange>(Target->Value, 1, 2));
	}
	ASSERT_TRUE(Buffer->Undo()); ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0); EXPECT_EQ(Target->UnrecordedValue, 17); EXPECT_FALSE(Package->IsDirty());
}

TEST(FTransBufferTests, RejectedClosedTransactionSubmissionPreservesTheRecordedDirtyBit)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer, Foreign;
	(void)MakeSoftPath(); FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/RejectedOutsideWrites", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Owner"));
	Package->ClearDirty();
	ITransaction* Closed = nullptr;
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Recorded"}); Closed = GUndo; ASSERT_TRUE(Target->Modify()); Target->Value = 1; }
	EXPECT_FALSE(Target->Modify()); Target->UnrecordedValue = 29;
	ASSERT_EQ(Foreign->Begin("test", "Foreign scope"), 0);
	EXPECT_THROW(Closed->StoreUndo(Target.Get(), std::make_unique<FTestCustomChange>(Target->Value, 0, 1)), std::runtime_error);
	Foreign->Cancel(); ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->UnrecordedValue, 29); EXPECT_FALSE(Package->IsDirty());
}

TEST(FTransBufferTests, ReviewHistoryQueriesMatchGlobalAdmissionAndBarrierDiagnostics)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer, Foreign;
	int Value = 0;
	for (int Index = 0; Index != 2; ++Index)
		ASSERT_TRUE(Durin::Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(Value, Index, Index + 1)));
	ASSERT_TRUE(Buffer->Undo());
	ASSERT_EQ(Foreign->Begin("test", "Foreign scope"), 0);
	std::string Reason;
	EXPECT_FALSE(Buffer->CanUndo(&Reason)); EXPECT_FALSE(Reason.empty());
	EXPECT_FALSE(Buffer->CanRedo(&Reason)); EXPECT_FALSE(Reason.empty());
	Foreign->Cancel(); Buffer->SetUndoBarrier();
	EXPECT_FALSE(Buffer->CanUndo(&Reason));
	EXPECT_NE(Reason.find("barrier"), std::string::npos);
	EXPECT_FALSE(Buffer->Undo());
	ASSERT_TRUE(Buffer->Redo()); Buffer->RemoveUndoBarrier(); ASSERT_TRUE(Buffer->Undo()); ASSERT_TRUE(Buffer->Undo());
}

TEST(FTransBufferTests, LivePieInverseRemainsVisibleToHistoryInspection)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DPackage> Package(NewObject<DPackage>(nullptr, "/Temp/Tests/PieInverse")); Package->SetPlayInEditor(true);
	TStrongObjectPtr<DObject> Pie(NewObject<DObject>(Package.Get(), "Dependency"));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	for (const bool bUndo : {true, false})
	{
		{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Ordinary history"}); ASSERT_TRUE(Target->Modify()); Target->Value = 1; }
		if (!bUndo) ASSERT_TRUE(Buffer->Undo());
		Target->Hard = Pie.Get();
		ASSERT_TRUE(bUndo ? Buffer->Undo() : Buffer->Redo());
		EXPECT_EQ(Target->Value, bUndo ? 0 : 1);
		EXPECT_EQ(Target->Hard.Get(), nullptr);
		EXPECT_TRUE(Buffer->ContainsPieObjects());
		ASSERT_TRUE(bUndo ? Buffer->Redo() : Buffer->Undo());
		EXPECT_EQ(Target->Hard.Get(), Pie.Get());
		Target->Hard = nullptr;
		Target->Value = 0;
		Buffer->Reset();
	}
}
TEST(FTransBufferTests, SaveDuringReplayAdvancesTheDirtyFence)
{
	using namespace Durin;
	InitializeDObjectSystem(); Tests::FTestTransactorOwner Buffer;
	(void)MakeSoftPath(); FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TransactionTests/ReplaySaveFence", Path));
	TStrongObjectPtr<DPackage> Package(CreatePackage(Path));
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Package.Get(), "Owner"));
	Package->ClearDirty();
	{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Recorded"}); ASSERT_TRUE(Target->Modify()); Target->Value = 1; }
	Target->Trace = [&](std::string_view Event) {
		if (Event == "post") SimulatePackageSave(*Package);
	};
	ASSERT_TRUE(Buffer->Undo()); EXPECT_FALSE(Package->IsDirty());
	Target->Trace = {};
	SimulatePackageSave(*Package);
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Redo()); EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Buffer->Undo()); EXPECT_FALSE(Package->IsDirty());
}

TEST(FTransBufferTests, CompletionCallbacksKeepHistoryAndExchangeDirtyState)
{
	using namespace Durin;
	InitializeDObjectSystem();
	for (const bool FromObserver : {false, true})
	{
		Tests::FTestTransactorOwner Buffer;
		TStrongObjectPtr<DPackage> Package(NewObject<DPackage>(nullptr, MakeUniqueObjectName(nullptr, DPackage::StaticClass(), "/Temp/Tests/CompletionPieFence")));
		TStrongObjectPtr<DObject> Dependency(NewObject<DObject>(Package.Get(), "Dependency"));
		(void)MakeSoftPath(); FPackagePath Path;
		ASSERT_TRUE(FPackagePath::TryCreate(FromObserver ? "/TransactionTests/ObserverAsset" : "/TransactionTests/PostUndoAsset", Path));
		TStrongObjectPtr<DPackage> Asset(CreatePackage(Path));
		TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(Asset.Get(), "Owner"));
		Asset->ClearDirty();
		int PreviousValue = 0;
		const auto Previous = Tests::RecordTestEdit(*Buffer, std::make_unique<FTestCustomChange>(PreviousValue, 0, 1));
		ASSERT_NE(Previous, 0u);
		Target->Hard = Dependency.Get();
		{ Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Recorded"}); ASSERT_TRUE(Target->Modify()); Target->Value = 1; }
		const auto Head = Buffer->GetUndoContext().TransactionId;
		if (FromObserver) Target->TransactionObserver = [&](const auto&) { Package->SetPlayInEditor(true); };
		else Target->Trace = [&](std::string_view Event) { if (Event == "post") Package->SetPlayInEditor(true); };
		ASSERT_TRUE(Buffer->Undo());
		EXPECT_EQ(Target->Value, 0);
		EXPECT_TRUE(Buffer->CanTransact());
		EXPECT_FALSE(Asset->IsDirty());
		EXPECT_EQ(Buffer->GetQueueLength(), 2u);
		EXPECT_EQ(Buffer->GetUndoContext().TransactionId, Previous);
		EXPECT_EQ(Buffer->GetRedoContext().TransactionId, Head);
		EXPECT_TRUE(Buffer->ContainsPieObjects());
		Target->Trace = {};
		Target->TransactionObserver = {};
		ASSERT_EQ(Buffer->GetRedoContext().TransactionId, Head);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_EQ(Target->Value, 1);
		EXPECT_TRUE(Asset->IsDirty());
	}
}
TEST(FTransBufferTests, ReplayDoesNotCollectReferencesForPieInspection)
{
	using namespace Durin;
	InitializeDObjectSystem();
	int Inspections = 0;
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	auto Change = std::make_unique<FManagementProbeChange>();
	auto* Probe = Change.get();
	Probe->OnInspect = [&] { ++Inspections; };
	{
		Tests::FBufferRecording Recording(Buffer.Get(), {.Description = "Edit with native references"});
		Durin::GUndo->StoreUndo(Durin::NewObject<Durin::DObject>(), std::move(Change));
		ASSERT_TRUE(Target->Modify());
		Target->Value = 1;
		EXPECT_FALSE(GUndo->ContainsPieObjects());
		EXPECT_FALSE(Buffer->ContainsPieObjects());
	}
	ASSERT_TRUE(Buffer->Undo());
	EXPECT_EQ(Target->Value, 0);
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_EQ(Target->Value, 1);
	EXPECT_EQ(Inspections, 0);
	EXPECT_FALSE(Buffer->ContainsPieObjects());
	EXPECT_EQ(Inspections, 0);
	Probe->OnInspect = {};
}
