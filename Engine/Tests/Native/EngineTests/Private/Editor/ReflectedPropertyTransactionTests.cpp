#include "PropertyEditor/PropertyHandle.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "ReflectedPropertyEditingTestSupport.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Editor/EditorTransactionTestSupport.h"

TEST(FReflectedPropertyHandleTests, MultiObjectValidationPrecedesPublicationAndNotifications)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	auto* A = NewObject<DReflectedTransactionTestObject>();
	auto* B = NewObject<DReflectedTransactionTestObject>();
	A->Value = 1;
	B->Value = 2;
	DObject* Objects[]{A, B};
	auto Handle = MakePropertyHandle(Objects, "Value");
	ASSERT_TRUE(Handle);
	B->PreChange = [&](FPropertyEditProposal&) -> std::expected<void, FObjectValidationError> {
		EXPECT_EQ(A->Value, 1);
		return std::unexpected(FObjectValidationError{.Code = EObjectValidationError::PropertyRejected,
			.PropertyReason = EPropertyEditRejection::Rejected});
	};
	EXPECT_EQ(Handle->SetValue(7), FPropertyAccess::Fail);
	EXPECT_FALSE(Handle->GetLastError().empty());
	EXPECT_EQ(A->PreChangeCount, 1u);
	EXPECT_EQ(B->PreChangeCount, 1u);
	EXPECT_TRUE(A->Changes.empty() && B->Changes.empty());
	EXPECT_EQ(A->Value, 1);
	EXPECT_EQ(B->Value, 2);
	EXPECT_EQ(History->GetQueueLength(), 0u);
	B->PreChange = {};
	ASSERT_EQ(Handle->SetValue(7), FPropertyAccess::Success);
	ASSERT_EQ(Handle->SetValue(7), FPropertyAccess::Success);
	EXPECT_EQ(A->Changes.size(), 1u);
	EXPECT_EQ(B->Changes.size(), 1u);
	ASSERT_EQ(History->GetQueueLength(), 1u);
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->Value, 1);
	EXPECT_EQ(B->Value, 2);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(A->Value, 7);
	EXPECT_EQ(B->Value, 7);
	MarkAsGarbage(B);
	int32 Current = 11;
	EXPECT_EQ(Handle->GetValue(Current), FPropertyAccess::Fail);
	EXPECT_EQ(Handle->SetValue(9), FPropertyAccess::Fail);
	EXPECT_EQ(A->Value, 7);
}

TEST(FReflectedPropertyHandleTests, PostEditUndoDefaultsToFullObjectChange)
{
	auto* Object = Durin::NewObject<DReflectedTransactionTestObject>();
	Object->Durin::DObject::PostEditUndo();
	ASSERT_EQ(Object->Changes.size(), 1u);
	EXPECT_EQ(Object->Changes.front().MemberProperty, nullptr);
	EXPECT_EQ(Object->Changes.front().LeafProperty, nullptr);
	Durin::MarkObjectHierarchyAsGarbage(Object);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyHandleTests, PostEditUndoRunsOncePerObjectAfterAllFieldsAreRestored)
{
	auto* First = Durin::NewObject<DReflectedTransactionTestObject>();
	auto* Second = Durin::NewObject<DReflectedTransactionTestObject>();
	FTestTransactorOwner Transactions;
	const Durin::FGuid ChangedGuid = Durin::FGuid::NewGuid();
	{
		Durin::FScopedTransaction Transaction("test", "Change multiple objects", nullptr);
		(void)First->Modify();
		(void)Second->Modify();
		First->Value = 11;
		First->GuidValue = ChangedGuid;
		Second->Value = 22;
	}
	EXPECT_EQ(First->PostUndoCount, 0u);
	EXPECT_EQ(Second->PostUndoCount, 0u);
	EXPECT_EQ(First->PreUndoCount, 0u);
	EXPECT_EQ(Second->PreUndoCount, 0u);
	auto ExpectBeforeUndo = [&] {
		EXPECT_EQ(First->Value, 11);
		EXPECT_EQ(First->GuidValue, ChangedGuid);
		EXPECT_EQ(Second->Value, 22);
	};
	First->PreUndo = ExpectBeforeUndo;
	Second->PreUndo = ExpectBeforeUndo;
	auto ExpectRestored = [&] {
		EXPECT_EQ(First->Value, 0);
		EXPECT_EQ(First->GuidValue, Durin::FGuid{});
		EXPECT_EQ(Second->Value, 0);
	};
	First->PostUndo = ExpectRestored;
	Second->PostUndo = ExpectRestored;
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(First->PostUndoCount, 1u);
	EXPECT_EQ(Second->PostUndoCount, 1u);
	EXPECT_EQ(First->PreUndoCount, 1u);
	EXPECT_EQ(Second->PreUndoCount, 1u);
	auto ExpectReapplied = [&] {
		EXPECT_EQ(First->Value, 11);
		EXPECT_EQ(First->GuidValue, ChangedGuid);
		EXPECT_EQ(Second->Value, 22);
	};
	First->PostUndo = ExpectReapplied;
	Second->PostUndo = ExpectReapplied;
	First->PreUndo = ExpectRestored;
	Second->PreUndo = ExpectRestored;
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(First->PostUndoCount, 2u);
	EXPECT_EQ(Second->PostUndoCount, 2u);
	EXPECT_EQ(First->PreUndoCount, 2u);
	EXPECT_EQ(Second->PreUndoCount, 2u);
	Transactions.Get()->Reset();
	Durin::MarkObjectHierarchyAsGarbage(First);
	Durin::MarkObjectHierarchyAsGarbage(Second);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyHandleTests, PostEditUndoSeesRestoredStateDespiteNewEditRejection)
{
	auto* First = Durin::NewObject<DReflectedTransactionTestObject>();
	auto* Second = Durin::NewObject<DReflectedTransactionTestObject>();
	FTestTransactorOwner Transactions;
	{
		Durin::FScopedTransaction Transaction("test", "Rejected undo", nullptr);
		(void)First->Modify();
		(void)Second->Modify();
		First->Value = 11;
		Second->Value = 22;
	}
	First->PreChange = [](Durin::FPropertyEditProposal&) -> std::expected<void, Durin::FObjectValidationError> {
		return std::unexpected(Durin::FObjectValidationError{
			.Code = Durin::EObjectValidationError::PropertyRejected,
			.PropertyReason = Durin::EPropertyEditRejection::Rejected});
	};
	auto ExpectRestored = [&] {
		EXPECT_EQ(First->Value, 0);
		EXPECT_EQ(Second->Value, 0);
	};
	First->PostUndo = ExpectRestored;
	Second->PostUndo = ExpectRestored;
	EXPECT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(First->PostUndoCount, 1u);
	EXPECT_EQ(Second->PostUndoCount, 1u);
	ExpectRestored();
	EXPECT_TRUE(Transactions.Get()->CanRedo());
	Transactions.Get()->Reset();
	Durin::MarkObjectHierarchyAsGarbage(First);
	Durin::MarkObjectHierarchyAsGarbage(Second);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyHandleTests, ReplayBypassesProposalValidationForEveryTarget)
{
	auto* First = Durin::NewObject<DReflectedTransactionTestObject>();
	auto* Second = Durin::NewObject<DReflectedTransactionTestObject>();
	FTestTransactorOwner Transactions;
	{
		Durin::FScopedTransaction Transaction("test", "Reject first replay record", nullptr);
		(void)First->Modify();
		(void)Second->Modify();
		First->Value = 11;
		Second->Value = 22;
	}
	Second->PreChange = [](Durin::FPropertyEditProposal&) -> std::expected<void, Durin::FObjectValidationError> {
		return std::unexpected(Durin::FObjectValidationError{
			.Code = Durin::EObjectValidationError::PropertyRejected,
			.PropertyReason = Durin::EPropertyEditRejection::Rejected});
	};
	EXPECT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(First->Value, 0);
	EXPECT_EQ(Second->Value, 0);
	EXPECT_EQ(First->PreChangeCount, 0u);
	EXPECT_EQ(First->PreUndoCount, 1u);
	EXPECT_EQ(First->PostUndoCount, 1u);
	EXPECT_EQ(Second->PreUndoCount, 1u);
	EXPECT_EQ(Second->PostUndoCount, 1u);
	Second->PreChange = {};
	ASSERT_TRUE(Transactions.Get()->Redo());
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(First->Value, 0);
	EXPECT_EQ(Second->Value, 0);
	EXPECT_EQ(First->PreUndoCount, 3u);
	EXPECT_EQ(First->PostUndoCount, 3u);
	Transactions.Get()->Reset();
	Durin::MarkObjectHierarchyAsGarbage(First);
	Durin::MarkObjectHierarchyAsGarbage(Second);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FReflectedPropertyHandleTests, ContinuousCommitCreatesOneUndoRedoTransaction)
{
	auto* Object = Durin::NewObject<DReflectedTransactionTestObject>();
	Durin::TStrongObjectPtr<Durin::DObject> ObjectRoot(Object);
	auto* Property = DReflectedTransactionTestObject::FindProperty("Value");
	Object->Value = 7;
	auto Capture = [&](int32 Value) {
		const int32 Saved = Object->Value;
		Object->Value = Value;
		Durin::FPropertyValueSnapshot Snapshot;
		EXPECT_TRUE(Durin::CapturePropertyValue(Property, Object, 0, Snapshot));
		Object->Value = Saved;
		return Snapshot;
	};
	FTestTransactorOwner Transactions;
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Object, Property));
	ASSERT_TRUE(Session);

	EXPECT_TRUE(Session->SetValueFromSnapshot(Capture(11), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	EXPECT_TRUE(Session->SetValueFromSnapshot(Capture(19), Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	EXPECT_TRUE(Session->CommitInteractiveChange());
	EXPECT_TRUE(Transactions.Get()->CanUndo());
	EXPECT_FALSE(Transactions.Get()->CanRedo());
	EXPECT_EQ(Transactions.Get()->GetUndoContext(false).Description, "Edit Value");

	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 7);
	EXPECT_FALSE(Transactions.Get()->CanUndo());
	EXPECT_TRUE(Transactions.Get()->CanRedo());
	ASSERT_EQ(Object->Changes.size(), 3u);
	EXPECT_EQ(Object->Changes[2].ChangeType, Durin::EPropertyChangeType::ValueSet);
	EXPECT_EQ(Object->Changes[2].Origin, Durin::EPropertyChangeOrigin::Edit);
	EXPECT_EQ(Object->PostUndoCount, 1u);

	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object->Value, 19);
	EXPECT_TRUE(Transactions.Get()->CanUndo());
	EXPECT_FALSE(Transactions.Get()->CanRedo());
	EXPECT_EQ(Object->Changes.size(), 3u);
	EXPECT_EQ(Object->PostUndoCount, 2u);
}

TEST(FReflectedPropertyHandleTests, SynchronizesPackageDirtyStateAtSavedRevision)
{
	Durin::DPackage* Package = MakeReflectedRevisionTestPackage();
	Durin::Testing::FScopedMountRegistryFixture MountFixture;
	Durin::Testing::RegisterMountPointForTests("/ReflectedRevisionTests/", Durin::Testing::GetTestWorkDirectory().generic_string());
	auto* Object = Durin::NewObject<DReflectedTransactionTestObject>(Package, "PropertyEditTarget");
	auto* Property = DReflectedTransactionTestObject::FindProperty("Value");
	Object->Value = 7;
	const Durin::FPropertyEditTarget Target =
		Durin::FPropertyEditTarget::ForMember(Object, Property);
	Object->Value = 19;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Object, 0, Proposed));
	Object->Value = 7;
	FTestTransactorOwner Transactions;
	Package->ClearDirty();

	auto Session = Durin::PropertyEditor::MakePropertyHandle(Target);
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	ASSERT_TRUE(Session->CommitInteractiveChange());
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 7);
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object->Value, 19);
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Durin::Tests::SaveTransactionTestPackage(*Package));
	EXPECT_FALSE(Package->IsDirty());
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_TRUE(Package->IsDirty());
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_FALSE(Package->IsDirty());
}

TEST(FReflectedPropertyHandleTests, StandaloneWriteReleasesReplacedReference)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	using FNode = DMaterialExpressionMakeMaterialAttributes;
	TStrongObjectPtr<FNode> Owner(NewObject<FNode>());
	TWeakObjectPtr<FNode> Previous(NewObject<FNode>());
	Owner->BaseColor.Expression = Previous.Get();
	const auto Handle = MakePropertyHandle(*Owner, "BaseColor");
	ASSERT_EQ(Handle->SetValue(FMaterialExpressionInput{}, EPropertyValueSetFlags::NotTransactable), FPropertyAccess::Success);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Previous.IsValid());
}

TEST(FReflectedPropertyHandleTests, OrdinaryWritesAllowMissingHistoryAndRejectReplayCallbacks)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	auto* Package = MakeReflectedRevisionTestPackage();
	TStrongObjectPtr<DReflectedTransactionTestObject> Object(NewObject<DReflectedTransactionTestObject>(Package, "OptionalHistory"));
	const auto Handle = MakePropertyHandle(*Object, "Value");
	ASSERT_EQ(Handle->SetValue(7), FPropertyAccess::Success);
	ASSERT_EQ(Object->Value, 7);

	FTestTransactorOwner History;
	ASSERT_EQ(Handle->SetValue(19), FPropertyAccess::Success);
	int ReplayCallbacks = 0;
	const auto Listener = History.Get()->OnTransactionStateChanged().AddLambda(
		[&](const FTransactionContext&, ETransactionStateEventType Event) {
			if (Event == ETransactionStateEventType::UndoRedoStarted)
			{
				++ReplayCallbacks;
				EXPECT_EQ(Handle->SetValue(23), FPropertyAccess::Fail);
			}
		});
	EXPECT_TRUE(History.Get()->Undo());
	EXPECT_EQ(Object->Value, 7);
	EXPECT_TRUE(History.Get()->Redo());
	EXPECT_EQ(Object->Value, 19);
	EXPECT_EQ(ReplayCallbacks, 2);
	History.Get()->OnTransactionStateChanged().Remove(Listener);
}

TEST(FReflectedPropertyHandleTests, CancellingRecordingDuringModifyPublishesWithoutUndo)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	auto* Package = MakeReflectedRevisionTestPackage();
	auto* Object = NewObject<DReflectedTransactionTestObject>(Package, "RetiredRecordingTarget");
	Object->Value = 7;
	FTestTransactorOwner Transactions;
	const auto Handle = MakePropertyHandle(*Object, "Value");
	Package->ClearDirty();
	const auto Listener = OnAssetPackagesChanged().AddLambda([&](const Durin::FPackagePath*) {
		if (Package->IsDirty() && Transactions.Get()->IsActive()) Transactions.Get()->Cancel();
	});
	const auto Result = Handle->SetValue(19);
	OnAssetPackagesChanged().Remove(Listener);
	EXPECT_EQ(Result, FPropertyAccess::Success);
	ASSERT_EQ(Object->Changes.size(), 1u);
	EXPECT_EQ(Object->Changes.front().ChangeType, EPropertyChangeType::ValueSet);
	EXPECT_EQ(Object->Value, 19);
	EXPECT_TRUE(Package->IsDirty());
	EXPECT_FALSE(Transactions.Get()->CanUndo());
}

TEST(FReflectedPropertyHandleTests, FinalValueClosesDragAndAbandonedPreviewRestoresValue)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DReflectedTransactionTestObject> Object(NewObject<DReflectedTransactionTestObject>());
	Object->Value = 5;
	{
		const auto Handle = MakePropertyHandle(*Object, "Value");
		ASSERT_EQ(Handle->SetValue(7, EPropertyValueSetFlags::InteractiveChange), FPropertyAccess::Success);
		ASSERT_EQ(Handle->SetValue(9, EPropertyValueSetFlags::InteractiveChange), FPropertyAccess::Success);
		ASSERT_EQ(Handle->SetValue(9), FPropertyAccess::Success);
		EXPECT_FALSE(History.Get()->IsActive());
		ASSERT_TRUE(History.Get()->Undo());
		EXPECT_EQ(Object->Value, 5);
		EXPECT_FALSE(History.Get()->CanUndo());
		ASSERT_EQ(Handle->SetValue(11, EPropertyValueSetFlags::InteractiveChange), FPropertyAccess::Success);
		ASSERT_EQ(Object->Value, 11);
	}
	EXPECT_EQ(Object->Value, 5);
	EXPECT_FALSE(History.Get()->IsActive());
	EXPECT_FALSE(History.Get()->CanUndo());
}

TEST(FReflectedPropertyHandleTests, ReplacingTheRecordingDuringProposalBlocksPublication)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner History;
	TStrongObjectPtr<DReflectedTransactionTestObject> Object(NewObject<DReflectedTransactionTestObject>());
	const auto Handle = MakePropertyHandle(*Object, "Value");
	auto Drag = MakePropertyHandle(*Object, "Value");
	ASSERT_TRUE(Drag);
	EXPECT_FALSE(History.Get()->IsActive());
	ASSERT_TRUE(Drag->SetValue(int32{0}, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	ASSERT_TRUE(History.Get()->IsActive());
	EXPECT_EQ(Handle->SetValue(4), FPropertyAccess::Fail);
	EXPECT_EQ(Object->PreChangeCount, 0u);
	Object->PreChange = [&](FPropertyEditProposal&) -> std::expected<void, FObjectValidationError> {
		History.Get()->Cancel();
		EXPECT_EQ(History.Get()->Begin("test", "Replacement"), 0);
		return {};
	};
	EXPECT_FALSE(Drag->SetValue(int32{8}, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
	EXPECT_EQ(Object->Value, 0);
	EXPECT_TRUE(Object->Changes.empty());
	EXPECT_TRUE(History.Get()->IsActive());
	EXPECT_EQ(History.Get()->End(), 1);
	EXPECT_FALSE(History.Get()->CanUndo());
}

TEST(FReflectedPropertyHandleTests, RetiringTargetInPreEditRejectsWrite)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	auto* Package = MakeReflectedRevisionTestPackage();
	auto* Object = NewObject<DReflectedTransactionTestObject>(Package, "RetiredProposalTarget");
	Object->Value = 7;
	const auto Handle = MakePropertyHandle(*Object, "Value");
	Package->ClearDirty();
	Object->PreChange = [&](FPropertyEditProposal&) -> std::expected<void, FObjectValidationError> {
		MarkAsGarbage(Object);
		return {};
	};
	EXPECT_EQ(Handle->SetValue(19, EPropertyValueSetFlags::NotTransactable), FPropertyAccess::Fail);
	EXPECT_EQ(Object->PreChangeCount, 1u);
	EXPECT_TRUE(Object->Changes.empty());
	EXPECT_EQ(Object->Value, 7);
	EXPECT_FALSE(Package->IsDirty());
}

TEST(FReflectedPropertyHandleTests, RetiringTargetDuringDirtyNotificationRejectsPublication)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	auto* Package = MakeReflectedRevisionTestPackage();
	auto* Object = NewObject<DReflectedTransactionTestObject>(Package, "RetiredPropertyTarget");
	Object->Value = 7;
	const auto Handle = MakePropertyHandle(*Object, "Value");
	Package->ClearDirty();
	const auto Listener = OnAssetPackagesChanged().AddLambda([&](const Durin::FPackagePath*) {
		if (Package->IsDirty() && IsValid(Object)) MarkAsGarbage(Object);
	});
	const auto Result = Handle->SetValue(19, EPropertyValueSetFlags::NotTransactable);
	OnAssetPackagesChanged().Remove(Listener);
	EXPECT_FALSE(IsValid(Object));
	EXPECT_EQ(Result, FPropertyAccess::Fail);
	EXPECT_EQ(Handle->GetLastError(), "The property edit target is unavailable.");
	EXPECT_EQ(Object->Value, 7);
	EXPECT_TRUE(Object->Changes.empty());
}

TEST(FReflectedPropertyHandleTests, ShutdownRequestDuringProposalAllowsPendingWriteAndRejectsNextEdit)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner Editor;
	auto* Object = NewObject<DReflectedTransactionTestObject>();
	Object->PreChange = [](FPropertyEditProposal&) -> std::expected<void, FObjectValidationError> {
		GEditor->RequestShutdown();
		return {};
	};
	const auto Handle = MakePropertyHandle(*Object, "Value");
	EXPECT_EQ(Handle->SetValue(19, EPropertyValueSetFlags::NotTransactable), FPropertyAccess::Success);
	EXPECT_EQ(Object->LastProposalFlags, EPropertyValueSetFlags::NotTransactable);
	EXPECT_EQ(Handle->SetValue(23, EPropertyValueSetFlags::NotTransactable), FPropertyAccess::Fail);
	EXPECT_EQ(Object->Value, 19);
	ASSERT_EQ(Object->Changes.size(), 1u);
	EXPECT_EQ(Object->Changes.front().ChangeType, EPropertyChangeType::ValueSet);
}

TEST(FReflectedPropertyHandleTests, RecordedEditEnrollsOrdinaryTargetAndRestoresInitialPackageDirtyState)
{
	for (const bool bInitiallyDirty : {false, true})
	{
		SCOPED_TRACE(bInitiallyDirty ? "initially dirty" : "initially clean");
		auto* Package = MakeReflectedRevisionTestPackage();
		auto* Object = Durin::NewObject<DReflectedTransactionTestObject>(Package, "FocusedFallbackTarget");
		Durin::TStrongObjectPtr<Durin::DObject> ObjectRoot(Object);
		Object->ClearFlags(Durin::EObjectFlags::Transactional);
		auto* Property = DReflectedTransactionTestObject::FindProperty("Value");
		Object->Value = 19;
		Durin::FPropertyValueSnapshot Proposed;
		ASSERT_TRUE(Durin::CapturePropertyValue(Property, Object, 0, Proposed));
		Object->Value = 7;
		Package->ClearDirty();
		if (bInitiallyDirty) Package->MarkDirty();
		FTestTransactorOwner Transactions;
		auto Session = Durin::PropertyEditor::MakePropertyHandle(Durin::FPropertyEditTarget::ForMember(Object, Property));
		ASSERT_TRUE(Session);
		EXPECT_EQ(Package->IsDirty(), bInitiallyDirty);
		ASSERT_TRUE(Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
		EXPECT_TRUE(Object->HasAnyObjectFlags(Durin::EObjectFlags::Transactional));
		ASSERT_TRUE(Session->CommitInteractiveChange());
		EXPECT_TRUE(Package->IsDirty());
		ASSERT_TRUE(Transactions.Get()->Undo());
		EXPECT_EQ(Object->Value, 7);
		EXPECT_EQ(Package->IsDirty(), bInitiallyDirty);
		ASSERT_TRUE(Transactions.Get()->Redo());
		EXPECT_EQ(Object->Value, 19);
		EXPECT_TRUE(Package->IsDirty());
	}
}

TEST(FReflectedPropertyHandleTests, TransactionHistoryKeepsTargetAlive)
{
	auto* Object = Durin::NewObject<DReflectedTransactionTestObject>();
	const Durin::FObjectKey ObjectKey(Object);
	auto* Property = DReflectedTransactionTestObject::FindProperty("Value");
	Object->Value = 4;
	const auto Target = Durin::FPropertyEditTarget::ForMember(Object, Property);
	Object->Value = 12;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Object, 0, Proposed));
	Object->Value = 4;
	FTestTransactorOwner Transactions;
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Target);
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	ASSERT_TRUE(Session->CommitInteractiveChange());

	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(Durin::GDObjectArray.Resolve(ObjectKey), Object);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 4);
	Transactions.Get()->Reset();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(ObjectKey), nullptr);
}

TEST(FReflectedPropertyHandleTests, TransactionSnapshotsKeepObjectValuesAlive)
{
	auto* Owner = Durin::NewObject<DReflectedTransactionTestObject>();
	auto* Property = DReflectedTransactionTestObject::FindProperty("ObjectValue");
	Durin::DObject* Before = Durin::NewObject<Durin::DObject>();
	Durin::DObject* After = Durin::NewObject<Durin::DObject>();
	const Durin::FObjectKey OwnerKey(Owner);
	const Durin::FObjectKey BeforeKey(Before);
	const Durin::FObjectKey AfterKey(After);
	Owner->ObjectValue = After;
	Durin::FPropertyValueSnapshot Proposed;
	ASSERT_TRUE(Durin::CapturePropertyValue(Property, Owner, 0, Proposed));
	Owner->ObjectValue = Before;
	const auto Target = Durin::FPropertyEditTarget::ForMember(Owner, Property);
	FTestTransactorOwner Transactions;
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Target);
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValueFromSnapshot(Proposed, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange).has_value());
	ASSERT_TRUE(Session->CommitInteractiveChange());

	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(Durin::GDObjectArray.Resolve(OwnerKey), Owner);
	ASSERT_EQ(Durin::GDObjectArray.Resolve(BeforeKey), Before);
	ASSERT_EQ(Durin::GDObjectArray.Resolve(AfterKey), After);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Owner->ObjectValue.Get(), Before);
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Owner->ObjectValue.Get(), After);

	Transactions.Get()->Reset();
	Owner->ObjectValue = nullptr;
	Proposed = {};
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(OwnerKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(BeforeKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(AfterKey), nullptr);
}

TEST(FReflectedPropertyHandleTests, FailedPreviewRestoreKeepsReflectedMemberUndoable)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	FTestTransactorOwner Transactions;
	TStrongObjectPtr<DReflectedTransactionTestObject> Object(NewObject<DReflectedTransactionTestObject>());
	const auto Target = FPropertyEditTarget::ForMember(Object.Get(), Object->FindProperty("Value"));
	Object->Value = 5;
	auto Session = Durin::PropertyEditor::MakePropertyHandle(Target);
	ASSERT_TRUE(Session);
	ASSERT_TRUE(Session->SetValue(int32{8}, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);

	// A foreign setter cannot enter this gesture. Reject the restore proposal itself.
	Object->PreChange = [&](FPropertyEditProposal&) -> std::expected<void, FObjectValidationError> {
		return std::unexpected(FObjectValidationError{.Code = EObjectValidationError::PropertyRejected,
			.PropertyReason = EPropertyEditRejection::Rejected});
	};
	const auto Handle = MakePropertyHandle(Target);
	EXPECT_EQ(Handle->SetValue(9), FPropertyAccess::Fail);
	EXPECT_FALSE(Session->CancelInteractiveChange());
	EXPECT_FALSE(Session->GetLastError().empty());
	EXPECT_FALSE(Transactions.Get()->IsActive());
	ASSERT_EQ(Object->Value, 8);
	ASSERT_EQ(Transactions.Get()->GetQueueLength(), 1u);
	Object->PreChange = {};
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 5);
	ASSERT_TRUE(Transactions.Get()->Redo());
	EXPECT_EQ(Object->Value, 8);
}

TEST(FReflectedPropertyHandleTests, NestedSessionsShareOneUndoWithoutClosingTheOuterScope)
{
	using namespace Durin;
	using namespace Durin::PropertyEditor;
	Tests::FTestEditorTransactorOwner History;
	TStrongObjectPtr<DReflectedTransactionTestObject> A(NewObject<DReflectedTransactionTestObject>());
	TStrongObjectPtr<DReflectedTransactionTestObject> B(NewObject<DReflectedTransactionTestObject>());
	{
		FScopedTransaction Outer("Batch");
		ASSERT_EQ(MakePropertyHandle(*A, "Value")->SetValue(7), FPropertyAccess::Success);
		{
			auto Edit = MakePropertyHandle(*B, "Value");
			ASSERT_TRUE(Edit);
			ASSERT_TRUE(Edit->SetValue(8, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
			ASSERT_TRUE(Edit->SetValue(9, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
			ASSERT_TRUE(Edit->CommitInteractiveChange());
		}
		EXPECT_TRUE(Outer.IsRecording());
	}
	ASSERT_EQ(History->GetQueueLength(), 1u);
	EXPECT_EQ(History->GetUndoContext().Description, "Batch");
	ASSERT_TRUE(History->Undo());
	EXPECT_EQ(A->Value, 0);
	EXPECT_EQ(B->Value, 0);
	ASSERT_TRUE(History->Redo());
	EXPECT_EQ(A->Value, 7);
	EXPECT_EQ(B->Value, 9);
}

TEST(FReflectedPropertyHandleTests, CancellingChangedNestedPreviewPreservesOuterUndo)
{
	using namespace Durin;
	FTestTransactorOwner Transactions;
	TStrongObjectPtr<DReflectedTransactionTestObject> Object(NewObject<DReflectedTransactionTestObject>());
	{
		FScopedTransaction Outer("Outer edit");
		ASSERT_TRUE(Object->Modify());
		Object->Value = 5;
		auto Session = PropertyEditor::MakePropertyHandle(*Object, "Value");
		ASSERT_TRUE(Session);
		ASSERT_TRUE(Session->SetValue(int32{8}, Durin::PropertyEditor::EPropertyValueSetFlags::InteractiveChange) == Durin::PropertyEditor::FPropertyAccess::Success);
		ASSERT_TRUE(Session->CancelInteractiveChange());
		EXPECT_EQ(Object->Value, 5);
		EXPECT_TRUE(Transactions.Get()->IsActive());
	}
	ASSERT_EQ(Transactions.Get()->GetQueueLength(), 1u);
	ASSERT_TRUE(Transactions.Get()->Undo());
	EXPECT_EQ(Object->Value, 0);
}
