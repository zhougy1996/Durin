#include "Editor/TransactionRecordTestSupport.h"

using namespace Durin::Tests::ObjectState;

TEST(FTransactionObjectRecordTests, CollectorTraversalRetainsTargetAndHardReferences)
{
	InitializeDObjectSystem();
	auto* Owner = Durin::NewObject<DTransactionRecordOwner>(nullptr, Durin::FName("TransactionRecordOwner"));
	Durin::TStrongObjectPtr<Durin::DObject> OwnerRoot(Owner);
	auto* Outer = Durin::NewObject<Durin::DObject>(nullptr, Durin::FName("TransactionRecordOuter"));
	auto* Target = Durin::NewObject<DTransactionRecordParticipant>(Outer, Durin::FName("TransactionRecordTarget"));
	auto* Sibling = Durin::NewObject<Durin::DObject>(Outer, Durin::FName("TransactionRecordSibling"));
	auto* Hard = Durin::NewObject<Durin::DObject>(nullptr, Durin::FName("TransactionRecordHard"));
	auto* Weak = Durin::NewObject<Durin::DObject>(nullptr, Durin::FName("TransactionRecordWeak"));
	const Durin::FObjectKey SiblingHandle = Durin::FObjectKey(Sibling);
	const Durin::FObjectKey WeakHandle = Durin::FObjectKey(Weak);
	Target->Hard = Hard;
	Target->Weak = Weak;
	auto HardRecord = CaptureRecord(Target);
	FCountingReferenceCollector CountingCollector;
	HardRecord.AddReferencedObjects(CountingCollector);
	EXPECT_TRUE(std::ranges::contains(CountingCollector.References, Target));
	EXPECT_TRUE(std::ranges::contains(CountingCollector.References, Hard));
	EXPECT_FALSE(std::ranges::contains(CountingCollector.References, Weak));
	Owner->Records.push_back(std::move(HardRecord));
	Owner->Records.push_back(Owner->Records.front());
	Owner->Records.erase(Owner->Records.begin());
	Owner->Records.push_back(CaptureRecord(Target));
	Target->Hard = nullptr;
	Target->Weak = nullptr;

	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_TRUE(Contains(Target));
	EXPECT_TRUE(Contains(Outer));
	EXPECT_TRUE(Contains(Hard));
	EXPECT_EQ(Durin::ResolveObjectKey(SiblingHandle), nullptr);
	EXPECT_EQ(Durin::ResolveObjectKey(WeakHandle), nullptr);

	const Durin::FObjectKey TargetHandle = Durin::FObjectKey(Target);
	const Durin::FObjectKey OuterHandle = Durin::FObjectKey(Outer);
	const Durin::FObjectKey HardHandle = Durin::FObjectKey(Hard);
	Owner->Records.clear();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(TargetHandle), nullptr);
	EXPECT_EQ(Durin::ResolveObjectKey(OuterHandle), nullptr);
	EXPECT_EQ(Durin::ResolveObjectKey(HardHandle), nullptr);
}

TEST(FTransactionObjectRecordTests, MarkedGarbageTargetIsNotRescued)
{
	InitializeDObjectSystem();
	auto* Owner = Durin::NewObject<DTransactionRecordOwner>(nullptr, Durin::FName("GarbageRecordOwner"));
	Durin::TStrongObjectPtr<Durin::DObject> OwnerRoot(Owner);
	auto* Target = Durin::NewObject<DTransactionRecordParticipant>(nullptr, Durin::FName("GarbageRecordTarget"));
	Owner->Records.push_back(CaptureRecord(Target));
	const Durin::FObjectKey Handle = Durin::FObjectKey(Target);
	Durin::MarkAsGarbage(Target);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(Handle), nullptr);
	EXPECT_EQ(Owner->Records.front().GetTarget().Resolve(), nullptr);
}

TEST(FTransactionObjectRecordTests, AnnotationPrecedesSerializationAndCountsAsAChange)
{
	using namespace Durin; using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(nullptr, "AnnotationCaptureOwner"));
	std::vector<std::string> Trace; Target->CaptureTrace = &Trace;
	Target->bAnnotationEnabled = true; Target->SupplementalValue = 17;
	auto Record = FRecordAccess::Capture(*Target); ASSERT_TRUE(Record);
	ASSERT_EQ(Trace.size(), 2u); EXPECT_EQ(Trace[0], "annotation"); EXPECT_EQ(Trace[1], "serialize");
	EXPECT_EQ(Target->AnnotationCaptures, 1u);
	Target->SupplementalValue = 29; Record->CaptureAfter();
	EXPECT_TRUE(Record->HasChanges());
	Target->CaptureTrace = nullptr;
}

TEST(FTransactionObjectRecordTests, AnnotationAllocationOverflowRejectsAccounting)
{
	using namespace Durin; using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(nullptr, "AnnotationOverflowOwner"));
	Target->bAnnotationEnabled = true; Target->AnnotationBytes = std::numeric_limits<size_t>::max();
	auto Record = FRecordAccess::Capture(*Target); ASSERT_TRUE(Record);
	size_t Bytes = 0; EXPECT_FALSE(Record->TryGetAllocatedSize(Bytes));
}

TEST(FTransactionObjectRecordTests, DefaultAnnotationCompletionCallsBaseObjectCompletion)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>(nullptr, "DefaultAnnotation"));
	Target->bAnnotationEnabled = true;
	auto Annotation = Target->FindOrCreateTransactionAnnotation();
	ASSERT_TRUE(Annotation);
	Target->DObject::PostEditUndo(Annotation);
	EXPECT_EQ(Target->PropertyNotifications, 1);
	EXPECT_EQ(Target->UndoCompletions, 0);
}

TEST(FTransactionObjectRecordTests, UndoDeletionRestoresLivenessAndReferencesAcrossGC)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Owner(NewObject<DTransactionRecordParticipant>(nullptr, "DeleteOwner"));
	auto* Child = NewObject<DTransactionRecordParticipant>(Owner.Get(), "DeleteChild");
	const FObjectKey Key(Child);
	const std::array Classes{DTransactionRecordParticipant::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	Child->Value = 17;
	Owner->Hard = Child;
	int Events = 0;
	Child->TransactionObserver = [&](const FTransactionObjectEvent& Event) {
		if (Event.Type != ETransactionObjectEventType::UndoRedo || !Event.Change.bHasPendingKillChange) return;
		++Events;
		EXPECT_EQ(Child->UndoCompletions, Events);
		EXPECT_EQ(Child->PropertyNotifications, (Events + 1) / 2);
		if (!Child->IsGarbage())
		{
			EXPECT_EQ(Event.Change.OriginalObject, Key);
			EXPECT_EQ(Event.Change.ChangedProperties, (std::vector<FName>{"Value"}));
		}
	};
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Remove child"});
		ASSERT_TRUE(Child->Modify());
		ASSERT_TRUE(Owner->Modify());
		Owner->Hard = nullptr;
		Child->MarkAsGarbage();
	}
	const FName OriginalName = Child->GetFName();
	TStrongObjectPtr<DTransactionRecordParticipant> Replacement(NewObject<DTransactionRecordParticipant>(Owner.Get(), OriginalName));
	ASSERT_EQ(Replacement->GetFName(), OriginalName);
	ASSERT_NE(FObjectKey(Replacement.Get()), Key);
	Replacement->Value = 41;
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(ResolveObjectKey(Key), nullptr);
		ASSERT_EQ(GDObjectArray.Resolve(Key), Child);
		ASSERT_TRUE(Buffer->Undo());
		EXPECT_EQ(ResolveObjectKey(Key), Child);
		EXPECT_EQ(Owner->Hard.Get(), Child);
		EXPECT_EQ(Child->Value, 17);
		EXPECT_EQ(Child->GetFName(), OriginalName);
		EXPECT_NE(Replacement->GetFName(), OriginalName);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_TRUE(IsValid(Replacement.Get()));
		EXPECT_EQ(Replacement->Value, 41);
		EXPECT_TRUE(Child->IsGarbage());
		EXPECT_EQ(Owner->Hard.Get(), nullptr);
	}
	EXPECT_EQ(Events, 4);
	Buffer->Reset();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(GDObjectArray.Resolve(Key), nullptr);
}

TEST(FTransactionObjectRecordTests, ApplyBeforeCancelRestoresDeletedObjectAndItsOwner)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Owner(NewObject<DTransactionRecordParticipant>(nullptr, "CancelOwner"));
	auto* Child = NewObject<DTransactionRecordParticipant>(Owner.Get(), "CancelChild");
	Owner->Hard = Child;
	Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Cancel deletion"});
	ASSERT_TRUE(Owner->Modify());
	ASSERT_TRUE(Child->Modify());
	Owner->Hard = nullptr;
	Child->MarkAsGarbage();
	GUndo->Apply();
	Scope.Cancel();
	EXPECT_FALSE(Child->IsGarbage());
	EXPECT_EQ(Owner->Hard.Get(), Child);
	EXPECT_EQ(Buffer->GetQueueLength(), 0u);
}

TEST(FTransactionObjectRecordTests, FailedDeleteUndoTerminatesExecution)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	auto* Child = NewObject<DTransactionRecordParticipant>(nullptr, "RetryDeletedChild");
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Delete without changing fields"});
		ASSERT_TRUE(Child->Modify());
		Child->MarkAsGarbage();
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	Child->bFailLoadOnce = true;
	EXPECT_DEATH((void)Buffer->Undo(), "during Undo");
}
