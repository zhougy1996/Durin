#include "Editor/TransactionRecordTestSupport.h"

using namespace Durin::Tests::ObjectState;

TEST(FTransactionObjectRecordTests, CollectorTraversalRetainsTargetAndBothObjectFieldKinds)
{
	InitializeDObjectSystem();
	auto* Owner = Durin::NewObject<DTransactionRecordOwner>();
	Durin::TStrongObjectPtr<Durin::DObject> OwnerRoot(Owner);
	auto* Outer = Durin::NewObject<Durin::DObject>();
	auto* Target = Durin::NewObject<DTransactionRecordParticipant>(Outer, Durin::FName("TransactionRecordTarget"));
	auto* Sibling = Durin::NewObject<Durin::DObject>(Outer, Durin::FName("TransactionRecordSibling"));
	auto* Hard = Durin::NewObject<Durin::DObject>();
	auto* Weak = Durin::NewObject<Durin::DObject>();
	const Durin::FObjectKey SiblingHandle = Durin::FObjectKey(Sibling);
	const Durin::FObjectKey WeakHandle = Durin::FObjectKey(Weak);
	Target->Hard = Hard;
	Target->Weak = Weak;
	auto HardRecord = CaptureRecord(Target);
	FCountingReferenceCollector CountingCollector;
	HardRecord.AddReferencedObjects(CountingCollector);
	EXPECT_TRUE(std::ranges::contains(CountingCollector.References, Target));
	EXPECT_TRUE(std::ranges::contains(CountingCollector.References, Hard));
	EXPECT_TRUE(std::ranges::contains(CountingCollector.References, Weak));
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
	EXPECT_EQ(Durin::ResolveObjectKey(WeakHandle), Weak);

	const Durin::FObjectKey TargetHandle = Durin::FObjectKey(Target);
	const Durin::FObjectKey OuterHandle = Durin::FObjectKey(Outer);
	const Durin::FObjectKey HardHandle = Durin::FObjectKey(Hard);
	Owner->Records.clear();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(TargetHandle), nullptr);
	EXPECT_EQ(Durin::ResolveObjectKey(OuterHandle), nullptr);
	EXPECT_EQ(Durin::ResolveObjectKey(HardHandle), nullptr);
	EXPECT_EQ(Durin::ResolveObjectKey(WeakHandle), nullptr);
}

TEST(FTransactionObjectRecordTests, MarkedGarbageTargetIsNotRescued)
{
	InitializeDObjectSystem();
	auto* Owner = Durin::NewObject<DTransactionRecordOwner>();
	Durin::TStrongObjectPtr<Durin::DObject> OwnerRoot(Owner);
	auto* Target = Durin::NewObject<DTransactionRecordParticipant>();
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
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	std::vector<std::string> Trace; Target->CaptureTrace = &Trace;
	Target->bAnnotationEnabled = true; Target->SupplementalValue = 17;
	auto Record = FRecordAccess::Capture(*Target); ASSERT_TRUE(Record);
	ASSERT_EQ(Trace.size(), 2u); EXPECT_EQ(Trace[0], "annotation"); EXPECT_EQ(Trace[1], "serialize");
	EXPECT_EQ(Target->AnnotationCaptures, 1u);
	Target->SupplementalValue = 29; Record->CaptureAfter();
	EXPECT_TRUE(Record->HasChanges());
	Target->CaptureTrace = nullptr;
}

TEST(FTransactionObjectRecordTests, DataSizeCountsOnlyThePrimarySerializedPayload)
{
	using namespace Durin; using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Target->bAnnotationEnabled = true; Target->AnnotationBytes = std::numeric_limits<size_t>::max();
	const auto Baseline = CaptureSerializedObject(*Target);
	ASSERT_TRUE(Baseline && Baseline->SerializedObject);
	const auto Bytes = Baseline->SerializedObject->SerializedData->size();
	Tests::FTestTransactorOwner Buffer;
	ASSERT_EQ(Buffer->Begin("test", "Count payload"), 0);
	ASSERT_TRUE(Target->Modify(false));
	Target->Numbers = {1, 2, 3};
	ASSERT_EQ(Buffer->End(), 1);
	ASSERT_NE(Buffer->GetTransaction(0), nullptr);
	EXPECT_EQ(Buffer->GetTransaction(0)->DataSize(), Bytes);
	EXPECT_EQ(Buffer->GetUndoSize(), Bytes);
}

TEST(FTransactionObjectRecordTests, DefaultAnnotationCompletionCallsBaseObjectCompletion)
{
	using namespace Durin;
	InitializeDObjectSystem();
	TStrongObjectPtr<DTransactionRecordParticipant> Target(NewObject<DTransactionRecordParticipant>());
	Target->bAnnotationEnabled = true;
	auto Annotation = Target->FindOrCreateTransactionAnnotation();
	ASSERT_TRUE(Annotation);
	Target->DObject::PostEditUndo(Annotation);
	EXPECT_EQ(Target->PropertyNotifications, 1);
	EXPECT_EQ(Target->UndoCompletions, 0);
}

TEST(FTransactionObjectRecordTests, UndoRedoRestoreTheGeneratedNameAndExactKey)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DObject> Owner(NewObject<DObject>());
	auto* Child = NewObject<DTransactionRecordParticipant>(Owner.Get(), "Original");
	const FObjectKey Key(Child);
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Generate child name"});
		ASSERT_TRUE(Child->Modify());
		ASSERT_TRUE(Child->Rename(NAME_None));
	}
	const FName Generated = Child->GetFName();
	ASSERT_FALSE(Generated.IsNone());
	ASSERT_NE(Generated, FName("Original"));
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(Buffer->Undo());
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), "Original"), Child);
		EXPECT_EQ(Key.ResolveObjectPtr(), Child);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), Generated), Child);
		EXPECT_EQ(Key.ResolveObjectPtr(), Child);
	}
}

TEST(FTransactionObjectRecordTests, UndoOuterMoveDisplacesOccupantAndPreservesBothKeys)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DObject> From(NewObject<DObject>());
	TStrongObjectPtr<DObject> To(NewObject<DObject>());
	const FName Name("Slot");
	auto* Moved = NewObject<DTransactionRecordParticipant>(From.Get(), Name);
	const FObjectKey MovedKey(Moved);
	{
		Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Move child"});
		ASSERT_TRUE(Moved->Modify());
		ASSERT_TRUE(Moved->Rename(NAME_None, To.Get()));
		ASSERT_EQ(Moved->GetFName(), Name);
	}
	TStrongObjectPtr<DObject> Occupant(NewObject<DObject>(From.Get(), Name));
	const FObjectKey OccupantKey(Occupant.Get());
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_TRUE(Buffer->Undo());
	const FName Displaced = Occupant->GetFName();
	EXPECT_NE(Displaced, Name);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(From.Get(), Name), Moved);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(To.Get(), Name), nullptr);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(From.Get(), Displaced), Occupant.Get());
	EXPECT_EQ(MovedKey.ResolveObjectPtr(), Moved);
	EXPECT_EQ(OccupantKey.ResolveObjectPtr(), Occupant.Get());

	// Occupy the redo destination with the same independent object.
	ASSERT_TRUE(Occupant->Rename(Name, To.Get()));
	ASSERT_TRUE(Buffer->Redo());
	EXPECT_NE(Occupant->GetFName(), Name);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(From.Get(), Name), nullptr);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(To.Get(), Name), Moved);
	EXPECT_EQ(GDObjectArray.FindObjectWithOuter(To.Get(), Occupant->GetFName()), Occupant.Get());
	EXPECT_EQ(MovedKey.ResolveObjectPtr(), Moved);
	EXPECT_EQ(OccupantKey.ResolveObjectPtr(), Occupant.Get());
}

TEST(FTransactionObjectRecordTests, UndoDeletionRestoresLivenessAndReferencesAcrossGC)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Tests::FTestTransactorOwner Buffer;
	TStrongObjectPtr<DTransactionRecordParticipant> Owner(NewObject<DTransactionRecordParticipant>());
	auto* Child = NewObject<DTransactionRecordParticipant>(Owner.Get(), "DeleteChild");
	const FObjectKey Key(Child);
	const std::array Classes{DTransactionRecordParticipant::StaticClass()};
	ASSERT_TRUE(Private::CreateClassDefaultObjectsForBatch(Classes));
	Child->Value = 17;
	Owner->Hard = Child;
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Remove child"});
		ASSERT_TRUE(Child->Modify());
		ASSERT_TRUE(Owner->Modify());
		Owner->Hard = nullptr;
		Child->MarkAsGarbage();
	}
	const FName OriginalName = Child->GetFName();
	CollectGarbage(EObjectFlags::Standalone);
	ASSERT_EQ(GDObjectArray.Resolve(Key), Child);
	auto* Rebuilt = NewObject<DTransactionRecordParticipant>(Owner.Get(), OriginalName);
	ASSERT_EQ(Rebuilt, Child);
	ASSERT_EQ(FObjectKey(Rebuilt), Key);
	Rebuilt->Value = 41;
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
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(ResolveObjectKey(Key), Cycle == 0 ? Child : nullptr);
		ASSERT_EQ(GDObjectArray.Resolve(Key), Child);
		ASSERT_TRUE(Buffer->Undo());
		EXPECT_EQ(ResolveObjectKey(Key), Child);
		EXPECT_EQ(Owner->Hard.Get(), Child);
		EXPECT_EQ(Child->Value, 17);
		EXPECT_EQ(Child->GetFName(), OriginalName);
		EXPECT_EQ(GDObjectArray.FindObjectWithOuter(Owner.Get(), OriginalName), Child);
		CollectGarbage(EObjectFlags::Standalone);
		ASSERT_TRUE(Buffer->Redo());
		EXPECT_EQ(GDObjectArray.Resolve(Key), Child);
		EXPECT_EQ(Child->Value, 41);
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
	TStrongObjectPtr<DTransactionRecordParticipant> Owner(NewObject<DTransactionRecordParticipant>());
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
	auto* Child = NewObject<DTransactionRecordParticipant>();
	{
		Durin::Tests::FBufferRecording Scope(Buffer.Get(), {.Description = "Delete without changing fields"});
		ASSERT_TRUE(Child->Modify());
		Child->MarkAsGarbage();
	}
	ASSERT_EQ(Buffer->GetQueueLength(), 1u);
	Child->bFailLoadOnce = true;
	EXPECT_DEATH((void)Buffer->Undo(), "during Undo");
}
